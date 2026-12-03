#include "UsdWriter.h"

#include "ExportSession.h"
#include "GltfTextureStore.h"
#include "GltfVariantData.h"
#include "Material.h"
#include "SceneMesh.h"
#include "UsdStageWriter.h"
#include "Usd/UsdRuntime.h"

#include <assimp/material.h>
#include <assimp/scene.h>

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonObject>
#include <QSet>
#include <QTemporaryDir>

#include <algorithm>
#include <cmath>
#include <map>

namespace
{
constexpr unsigned kClampToEdge = 0x812F;
constexpr unsigned kClampToBorder = 0x812D;
constexpr unsigned kMirroredRepeat = 0x8370;

char wrapChar(unsigned wrap)
{
    if (wrap == kClampToEdge || wrap == kClampToBorder)
        return 'c';
    return wrap == kMirroredRepeat ? 'm' : 'r';
}

bool hasTexture(const Material::Texture& texture)
{
    return !texture.path.empty() || !texture.imageData.isNull();
}

// Describes the viewer's materials for UsdExport and collects their images in a GltfTextureStore (which writes PNG and JPEG files as they are
// and dedupes them); the image files themselves are written by UsdWriter::write once the asset paths are known.
class MaterialDescriber
{
public:
    MaterialDescriber(GltfTextureStore& store, ExportSession& session) : _store(store), _session(session) {}

    UsdExport::Material describe(const Material& material, const QString& fallbackName)
    {
        UsdExport::Material d;
        d.name = (material.name().isEmpty() ? fallbackName : material.name()).toUtf8().toStdString();

        const QVector3D albedo = material.albedoColor();
        d.diffuse[0] = albedo.x();
        d.diffuse[1] = albedo.y();
        d.diffuse[2] = albedo.z();
        d.opacity = std::min(1.0f, std::max(0.0f, material.opacity()));

        const Material::Texture& albedoTexture = material.texture(Material::TextureType::Albedo);
        if (hasTexture(albedoTexture))
        {
            d.diffuseTexture = texture(albedoTexture, 0, true);
            for (int i = 0; i < 3; ++i) // the colour factor multiplies the texture, as in glTF
                d.diffuseTexture.scale[i] = d.diffuse[i];
        }

        // Opacity: a separate opacity texture, else the albedo texture's alpha when the material blends or cuts out.
        const Material::BlendMode blend = material.blendMode();
        const Material::Texture& opacityTexture = material.texture(Material::TextureType::Opacity);
        if (hasTexture(opacityTexture))
        {
            d.opacityTexture = scalar(opacityTexture, material.packingFor(QStringLiteral("opacity")), d.opacity);
        }
        else if (blend != Material::BlendMode::Opaque && hasTexture(albedoTexture) && albedoTexture.hasAlpha)
        {
            d.opacityTexture = texture(albedoTexture, 3, false);
            for (int i = 0; i < 4; ++i)
                d.opacityTexture.scale[i] = d.opacity;
        }
        if (blend == Material::BlendMode::Masked)
            d.opacityThreshold = std::max(0.001f, material.alphaThreshold());
        else if (blend == Material::BlendMode::Additive || blend == Material::BlendMode::Multiply)
            _features.insert(QStringLiteral("additive or multiply blending (written as normal blending)"));

        d.metallic = material.metalness();
        d.roughness = material.roughness();
        // The viewer multiplies the factor by the texture (main_scene.frag: metallic * texMetallic, roughness * texRoughness), so a factor of 0
        // gives 0 whatever the texture holds: the constant is written and the texture left out (writing it at full strength would turn a
        // non-metal metallic, as the packed metallic-roughness image of a USD skin would).
        const Material::Texture& metallic = material.texture(Material::TextureType::Metallic);
        if (hasTexture(metallic) && d.metallic > 0.0f)
            d.metallicTexture = scalar(metallic, material.packingFor(QStringLiteral("metallic")), d.metallic);
        const Material::Texture& roughness = material.texture(Material::TextureType::Roughness);
        if (hasTexture(roughness) && d.roughness > 0.0f)
            d.roughnessTexture = scalar(roughness, material.packingFor(QStringLiteral("roughness")), d.roughness);
        const Material::Texture& occlusion = material.texture(Material::TextureType::AmbientOcclusion);
        if (hasTexture(occlusion))
            d.occlusionTexture = scalar(occlusion, material.packingFor(QStringLiteral("ao")), material.occlusionStrength());

        // Normal map: the tangent-space vector is stored as value * 0.5 + 0.5; the scale of the material multiplies x and y.
        const Material::Texture& normal = material.texture(Material::TextureType::Normal);
        if (hasTexture(normal))
        {
            d.normalTexture = texture(normal, 0, false);
            const float n = material.normalScale();
            const float scale[4] = { 2.0f * n, 2.0f * n, 2.0f, 1.0f };
            const float bias[4] = { -n, -n, -1.0f, 0.0f };
            for (int i = 0; i < 4; ++i)
            {
                d.normalTexture.scale[i] = scale[i];
                d.normalTexture.bias[i] = bias[i];
            }
        }

        // Emissive: colour times strength; a texture with a zero colour is shown as it is (as in the glTF writer).
        const QVector3D emissive = material.emissive() * material.emissiveStrength();
        d.emissive[0] = emissive.x();
        d.emissive[1] = emissive.y();
        d.emissive[2] = emissive.z();
        const Material::Texture& emissiveTexture = material.texture(Material::TextureType::Emissive);
        if (hasTexture(emissiveTexture))
        {
            d.emissiveTexture = texture(emissiveTexture, 0, true);
            const bool black = emissive.x() == 0.0f && emissive.y() == 0.0f && emissive.z() == 0.0f;
            for (int i = 0; i < 3; ++i)
                d.emissiveTexture.scale[i] = black ? 1.0f : d.emissive[i];
        }

        d.clearcoat = material.clearcoat();
        d.clearcoatRoughness = material.clearcoatRoughness();
        // glTF clearcoat textures: the intensity in the red channel, the roughness in the green channel (times the factors).
        const auto clearcoatChannel = [this](const Material::Texture& t, char channel, float factor) {
            UsdExport::TextureRef ref = texture(t, 0, false);
            ref.channel = channel;
            for (int i = 0; i < 4; ++i)
            {
                ref.scale[i] = factor;
                ref.bias[i] = 0.0f;
            }
            return ref;
        };
        const Material::Texture& clearcoatTexture = material.texture(Material::TextureType::ClearcoatColor);
        if (hasTexture(clearcoatTexture))
            d.clearcoatTexture = clearcoatChannel(clearcoatTexture, 'r', d.clearcoat == 0.0f ? 1.0f : d.clearcoat);
        const Material::Texture& clearcoatRoughnessTexture = material.texture(Material::TextureType::ClearcoatRoughness);
        if (hasTexture(clearcoatRoughnessTexture))
            d.clearcoatRoughnessTexture = clearcoatChannel(clearcoatRoughnessTexture, 'g', d.clearcoatRoughness == 0.0f ? 1.0f : d.clearcoatRoughness);
        if (hasTexture(material.texture(Material::TextureType::ClearcoatNormal)))
            _features.insert(QStringLiteral("clear coat normal map"));
        d.ior = material.ior();
        d.doubleSided = material.twoSided();

        // What UsdPreviewSurface has no input for.
        if (material.transmission() > 0.0f || hasTexture(material.texture(Material::TextureType::Transmission)))
            _features.insert(QStringLiteral("transmission"));
        const QVector3D sheen = material.sheenColor();
        if (sheen.x() != 0.0f || sheen.y() != 0.0f || sheen.z() != 0.0f)
            _features.insert(QStringLiteral("sheen"));
        if (material.iridescenceFactor() > 0.0f)
            _features.insert(QStringLiteral("iridescence"));
        if (material.anisotropyStrength() != 0.0f)
            _features.insert(QStringLiteral("anisotropy"));
        if (material.thicknessFactor() > 0.0f)
            _features.insert(QStringLiteral("volume (thickness, attenuation)"));
        if (material.isUnlit() || material.shadingModel() == Material::ShadingModel::Unlit)
            _features.insert(QStringLiteral("unlit shading (written as lit)"));
        return d;
    }

    QStringList unsupportedFeatures() const
    {
        QStringList list = _features.values();
        list.sort();
        return list;
    }

private:
    // The image of a texture (index into the store's images) with its sampling; -1 channel char means rgb.
    UsdExport::TextureRef texture(const Material::Texture& t, int channel, bool srgb)
    {
        UsdExport::TextureRef ref;
        const int textureIndex = _store.textureFor(t);
        if (textureIndex < 0)
            return ref;
        ref.image = _store.textures().at(textureIndex).toObject().value(QStringLiteral("source")).toInt(-1);
        if (channel > 0) // 0 keeps the rgb triple
            ref.channel = "rgba"[std::min(channel, 3)];
        ref.srgb = srgb;
        ref.wrapS = wrapChar(t.wrapS);
        ref.wrapT = wrapChar(t.wrapT);
        // The viewer keeps the glTF KHR_texture_transform values: the texture sample position is offset + R(rotation) * scale * (u, 1 - v) in
        // image space (V down). UsdTransform2d works on (u, v) with V up: scale, then rotation counter-clockwise, then translation. Both are
        // the same map when the rotation and the scale carry over and the translation becomes
        // (offset.x + sin(r) * scale.y, 1 - offset.y - cos(r) * scale.y).
        const float r = t.rotation, s = std::sin(r), c = std::cos(r);
        ref.uvScale[0] = t.scale.x;
        ref.uvScale[1] = t.scale.y;
        ref.uvTranslation[0] = t.offset.x + s * t.scale.y;
        ref.uvTranslation[1] = 1.0f - t.offset.y - c * t.scale.y;
        ref.uvRotationDegrees = r * 180.0f / 3.14159265358979f;
        if (t.texCoordIndex == 1)
            ref.uvSet = 1;
        else if (t.texCoordIndex > 1)
            _features.insert(QStringLiteral("textures on a UV set beyond the second (read from the first set)"));
        return ref;
    }

    // A scalar input read from one channel of a texture: value = factor * (invert ? 1 - (v * scale + bias) : v * scale + bias).
    UsdExport::TextureRef scalar(const Material::Texture& t, const Material::ChannelPacking& packing, float factor)
    {
        UsdExport::TextureRef ref = texture(t, 0, false);
        ref.channel = "rgba"[std::min(3, std::max(0, packing.channel))];
        for (int i = 0; i < 4; ++i)
        {
            if (packing.invert)
            {
                ref.scale[i] = -factor * packing.scale;
                ref.bias[i] = factor * (1.0f - packing.bias);
            }
            else
            {
                ref.scale[i] = factor * packing.scale;
                ref.bias[i] = factor * packing.bias;
            }
        }
        return ref;
    }

    GltfTextureStore& _store;
    ExportSession& _session;
    QSet<QString> _features;
};

QString safeName(const QString& text)
{
    QString out;
    for (const QChar c : text)
        out.append(c.isLetterOrNumber() || c == QLatin1Char('_') || c == QLatin1Char('-') || c == QLatin1Char('.') ? c : QLatin1Char('_'));
    return out.isEmpty() ? QStringLiteral("texture") : out;
}
} // namespace

ExportResult UsdWriter::write(const ExportRequest& request) const
{
    const bool binary = request.formatId == QLatin1String("usdc");
    const bool package = request.formatId == QLatin1String("usdz");
    if (!binary && !package && request.formatId != QLatin1String("usda"))
        return ExportResult::fail(QStringLiteral("UsdWriter does not write the format \"%1\"").arg(request.formatId));
    if (!request.scene || !request.scene->mRootNode)
        return ExportResult::fail(QStringLiteral("there is no scene to export"));
    if (!UsdRuntime::available())
        return ExportResult::fail(QStringLiteral("OpenUSD is not available in this installation: %1").arg(QString::fromStdString(UsdRuntime::unavailableReason())));

    ExportSession session(package ? QStringLiteral("usdz") : (binary ? QStringLiteral("usdc") : QStringLiteral("usda")));

    UsdExport::Options options;
    options.upAxis = request.upAxis == 'Z' ? 'Z' : 'Y';
    options.worldTransform = request.worldTransform;

    // The stage declares one unit: the one all exported files share. Mixed units are written as metres, unknown ones as millimetres, with the
    // coordinates unchanged.
    double metres = 0.0;
    bool mixed = false;
    for (const double m : request.metresPerSceneUnit)
    {
        if (!(m > 0.0))
            continue;
        if (metres == 0.0)
            metres = m;
        else if (std::fabs(m - metres) > metres * 1e-6)
            mixed = true;
    }
    if (mixed)
    {
        session.warn(QStringLiteral("the files in the scene use different length units; the USD declares metres per unit 1 and the coordinates are unchanged"));
        metres = 1.0;
    }
    else if (metres == 0.0)
    {
        // The viewer's own fallback for a scene without a recorded unit is millimetres (LengthUnits.h), as in the 3MF writer; STEP, IGES and BREP
        // imports, for one, record none although the file says millimetres.
        session.warn(QStringLiteral("the length unit of the scene is not known; the USD declares millimetres (metres per unit 0.001) and the coordinates are unchanged"));
        metres = 0.001;
    }
    options.metersPerUnit = metres;

    // The extension picks the encoding in OpenUSD; a name typed with another extension still gets what the format id says.
    const QFileInfo outputInfo(request.outputPath);
    const QString suffix = outputInfo.suffix().toLower();
    if (package)
    {
        if (suffix != QLatin1String("usdz"))
            session.warn(QStringLiteral("the file name does not end in .usdz; viewers may not recognise the package by name"));
    }
    else if (suffix != QLatin1String("usda") && suffix != QLatin1String("usdc") && suffix != QLatin1String("usd"))
        session.warn(QStringLiteral("the file name does not end in .usda, .usdc or .usd; OpenUSD may not read it back by name"));
    else if ((binary && suffix == QLatin1String("usda")) || (!binary && suffix == QLatin1String("usdc")))
        session.warn(QStringLiteral("the file extension (.%1) decides the encoding, not the selected format").arg(suffix));

    // Where the layer and the images go: next to the file (images in "<name>_textures") for .usda and .usdc, or in a temporary folder that is
    // packed into the .usdz.
    const QString base = safeName(outputInfo.completeBaseName());
    QTemporaryDir packageFolder;
    QString layerPath = request.outputPath;
    QString imageFolder = outputInfo.absolutePath() + QLatin1Char('/') + base + QStringLiteral("_textures");
    QString imageAssetPrefix = QStringLiteral("./") + base + QStringLiteral("_textures/");
    if (package)
    {
        if (!packageFolder.isValid())
            return ExportResult::fail(QStringLiteral("a temporary folder for the .usdz package could not be created"), session.warnings());
        layerPath = packageFolder.path() + QLatin1Char('/') + base + QStringLiteral(".usdc");
        imageFolder = packageFolder.path() + QStringLiteral("/textures");
        imageAssetPrefix = QStringLiteral("./textures/");
        options.usdzPath = request.outputPath.toUtf8().toStdString();
    }
    options.path = layerPath.toUtf8().toStdString();

    session.phase("1 materials");
    // Materials: one description per scene material; the first mesh that uses a material is its source (as in the glTF writer).
    GltfTextureStore store(session);
    MaterialDescriber describer(store, session);
    const unsigned materialCount = request.scene->mNumMaterials;
    options.materials.assign(materialCount, UsdExport::Material());
    options.materialDescribed.assign(materialCount, false);
    if (request.meshes && request.meshes->size() == request.scene->mNumMeshes)
    {
        for (unsigned i = 0; i < request.scene->mNumMeshes; ++i)
        {
            const aiMesh* mesh = request.scene->mMeshes[i];
            const SceneMesh* source = (*request.meshes)[i];
            if (!mesh || !source || mesh->mMaterialIndex >= materialCount || options.materialDescribed[mesh->mMaterialIndex])
                continue;
            const Material material = (source->hasVariants() && source->materialForVariant(-1)) ? *source->materialForVariant(-1) : source->getMaterial();
            QString fallbackName;
            aiString aiName;
            if (request.scene->mMaterials[mesh->mMaterialIndex] && request.scene->mMaterials[mesh->mMaterialIndex]->Get(AI_MATKEY_NAME, aiName) == aiReturn_SUCCESS)
                fallbackName = QString::fromUtf8(aiName.C_Str());
            options.materials[mesh->mMaterialIndex] = describer.describe(material, fallbackName);
            options.materialDescribed[mesh->mMaterialIndex] = true;
        }
    }
    // Material variants (KHR_materials_variants and the USD variant sets the viewer imported): the variant materials are described after the
    // scene's own, and every mesh lists which material each of its variants uses. The mesh's own material is the default (nothing selected).
    if (request.settings && !request.settings->variantNames.isEmpty() && request.meshes && request.meshes->size() == request.scene->mNumMeshes)
    {
        for (const QString& name : request.settings->variantNames)
            options.variantNames.push_back(name.toUtf8().toStdString());
        std::map<std::pair<QString, int>, unsigned> variantSlot; // (source file, variant material key) -> index in options.materials
        for (unsigned i = 0; i < request.scene->mNumMeshes; ++i)
        {
            const aiMesh* mesh = request.scene->mMeshes[i];
            const SceneMesh* source = (*request.meshes)[i];
            if (!mesh || !source || !source->hasVariants() || source->variantMappings().isEmpty() || mesh->mMaterialIndex >= materialCount)
                continue;
            const QString file = source->getSourceFile();
            const int defaultKey = source->getOriginalMaterialIndex();
            const QMap<int, Material>& variantMaterials = source->allVariantMaterials();
            for (const GltfVariantMapping& mapping : source->variantMappings())
            {
                int slot = -1;
                if (mapping.materialIndex == defaultKey)
                {
                    slot = static_cast<int>(mesh->mMaterialIndex);
                }
                else if (variantMaterials.contains(mapping.materialIndex))
                {
                    const std::pair<QString, int> id(file, mapping.materialIndex);
                    const auto known = variantSlot.find(id);
                    if (known != variantSlot.end())
                    {
                        slot = static_cast<int>(known->second);
                    }
                    else
                    {
                        const Material& variantMaterial = variantMaterials.value(mapping.materialIndex);
                        options.materials.push_back(describer.describe(variantMaterial, QStringLiteral("Variant material %1").arg(mapping.materialIndex)));
                        options.materialDescribed.push_back(true);
                        slot = static_cast<int>(options.materials.size()) - 1;
                        variantSlot[id] = static_cast<unsigned>(slot);
                    }
                }
                if (slot < 0)
                {
                    session.warn(QStringLiteral("mesh \"%1\": a material variant refers to material %2, which was not found; the mapping is left out")
                                     .arg(source->getName())
                                     .arg(mapping.materialIndex));
                    continue;
                }
                for (const int variant : mapping.variantIndices)
                    options.meshVariants.push_back({ i, variant, static_cast<unsigned>(slot) });
            }
        }
    }
    // Variant sets (step V4b): the sets of the file, and the meshes each variant hides or shows.
    if (request.settings && !request.settings->variantSets.isEmpty() && !options.variantNames.empty() && request.meshes
        && request.meshes->size() == request.scene->mNumMeshes)
    {
        const AssImpMeshExporter::ExportSettings& settings = *request.settings;
        for (const AssImpMeshExporter::ExportSettings::VariantSetChoice& choice : settings.variantSets)
        {
            if (choice.first < 0 || choice.count <= 0 || static_cast<size_t>(choice.first + choice.count) > options.variantNames.size())
                continue;
            // the viewer's flat list prefixes the variants of a file with several sets by the label of the set
            const std::string prefix = (choice.label + QStringLiteral(": ")).toUtf8().toStdString();
            if (settings.variantSets.size() > 1)
                for (int v = choice.first; v < choice.first + choice.count; ++v)
                    if (options.variantNames[v].rfind(prefix, 0) == 0)
                        options.variantNames[v].erase(0, prefix.size());
            options.variantSets.push_back({ choice.label.toUtf8().toStdString(), static_cast<size_t>(choice.first), static_cast<size_t>(choice.count),
                                            (choice.selected >= choice.first && choice.selected < choice.first + choice.count) ? choice.selected - choice.first : -1 });
        }
        std::map<int, unsigned> exportedMesh; // scene index of the variant file -> mesh of the exported scene
        for (unsigned i = 0; i < request.scene->mNumMeshes; ++i)
        {
            const SceneMesh* source = (*request.meshes)[i];
            if (source && source->getSourceFile() == settings.variantFile)
                exportedMesh[source->getSceneIndex()] = i;
        }
        auto addVisibility = [&](const QHash<int, QVector<int>>& table, bool visible) {
            for (auto it = table.cbegin(); it != table.cend(); ++it)
                for (const int sceneIndex : it.value())
                {
                    const auto mesh = exportedMesh.find(sceneIndex);
                    if (mesh != exportedMesh.end())
                        options.visibilityVariants.push_back({ mesh->second, it.key(), visible });
                }
        };
        addVisibility(settings.variantHiddenMeshes, false);
        addVisibility(settings.variantShownMeshes, true);
    }
    const QStringList unsupported = describer.unsupportedFeatures();
    if (!unsupported.isEmpty())
        session.warn(QStringLiteral("UsdPreviewSurface has no input for: %1").arg(unsupported.join(QStringLiteral("; "))));

    // The image files: PNG and JPEG as they are on disk, other sources encoded by the store.
    const std::vector<GltfTextureStore::Image>& images = store.images();
    if (!images.empty())
    {
        if (!QDir().mkpath(imageFolder))
            return ExportResult::fail(QStringLiteral("the folder for the texture images could not be created: %1").arg(imageFolder), session.warnings());
        QSet<QString> usedNames;
        for (size_t i = 0; i < images.size(); ++i)
        {
            const GltfTextureStore::Image& image = images[i];
            const QString mime = image.mimeType;
            const QString extension = mime == QLatin1String("image/jpeg") ? QStringLiteral("jpg") : QStringLiteral("png");
            QString stem = safeName(QFileInfo(image.filePath.isEmpty() ? image.fileName : image.filePath).completeBaseName());
            QString name = stem + QLatin1Char('.') + extension;
            for (int n = 2; usedNames.contains(name.toLower()); ++n)
                name = stem + QLatin1Char('_') + QString::number(n) + QLatin1Char('.') + extension;
            usedNames.insert(name.toLower());

            const QString target = imageFolder + QLatin1Char('/') + name;
            bool written = false;
            if (!image.filePath.isEmpty())
            {
                QFile::remove(target);
                written = QFile::copy(image.filePath, target);
            }
            else
            {
                QFile file(target);
                written = file.open(QIODevice::WriteOnly) && file.write(image.bytes) == image.bytes.size();
            }
            if (!written)
                return ExportResult::fail(QStringLiteral("the texture image %1 could not be written").arg(target), session.warnings());
            options.imageAssetPaths.push_back((imageAssetPrefix + name).toUtf8().toStdString());
        }
    }

    session.phase("2 images");
    const UsdExport::Result result = UsdExport::write(request.scene, options);
    session.phase(package ? "3 usdz" : (binary ? "3 usdc" : "3 usda"));
    for (const std::string& w : result.warnings)
        session.warn(QString::fromStdString(w));
    if (!result.success)
        return ExportResult::fail(QString::fromStdString(result.message), session.warnings());
    return ExportResult::ok(session.warnings());
}
