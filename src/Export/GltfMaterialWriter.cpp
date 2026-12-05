#include "GltfMaterialWriter.h"

#include "ExportSession.h"
#include "GltfTextureStore.h"

#include <QFileInfo>
#include <QImage>
#include <QJsonArray>

#include <algorithm>
#include <cmath>

namespace
{
bool hasTexture(const Material::Texture& texture)
{
    return !texture.path.empty() || !texture.imageData.isNull();
}

bool isIdentityTransform(const Material::Texture& texture)
{
    return std::fabs(texture.scale.x - 1.0f) < 1e-6f && std::fabs(texture.scale.y - 1.0f) < 1e-6f
        && std::fabs(texture.offset.x) < 1e-6f && std::fabs(texture.offset.y) < 1e-6f
        && std::fabs(texture.rotation) < 1e-6f;
}

bool isDefaultPacking(const Material::ChannelPacking& p, int channel)
{
    return p.channel == channel && !p.invert && std::fabs(p.scale - 1.0f) < 1e-6f && std::fabs(p.bias) < 1e-6f;
}

QString packingKey(const Material::ChannelPacking& p)
{
    return QStringLiteral("%1,%2,%3,%4").arg(p.channel).arg(p.invert ? 1 : 0).arg(static_cast<double>(p.scale)).arg(static_cast<double>(p.bias));
}

// The decoded image of a texture (from its file, else its image data), as RGBA8888; null when it has neither.
QImage loadTextureImage(const Material::Texture& texture)
{
    QImage image;
    const QString path = QString::fromStdString(texture.path);
    if (!path.isEmpty() && QFileInfo(path).isFile())
        image = QImage(path);
    if (image.isNull())
        image = texture.imageData;
    if (image.isNull())
        return QImage();
    return image.convertToFormat(QImage::Format_RGBA8888);
}

// One channel of a pixel (0 = R, 1 = G, 2 = B, 3 = A) through the packing's invert / scale / bias, as 0..255.
int packedValue(QRgb pixel, const Material::ChannelPacking& packing)
{
    int component = 0;
    switch (packing.channel)
    {
    case 0: component = qRed(pixel); break;
    case 1: component = qGreen(pixel); break;
    case 2: component = qBlue(pixel); break;
    default: component = qAlpha(pixel); break;
    }
    float v = static_cast<float>(component) / 255.0f;
    v = v * packing.scale + packing.bias;
    if (packing.invert)
        v = 1.0f - v;
    v = std::min(1.0f, std::max(0.0f, v));
    return static_cast<int>(v * 255.0f + 0.5f);
}

// glTF's metallic-roughness texture: green = roughness, blue = metallic (red unused, kept at 255 as an untouched channel).
// A source that is missing leaves its channel at 255, which the material's factor then scales.
QImage packMetallicRoughness(const Material::Texture& metal, const Material::ChannelPacking& metalPacking,
                             const Material::Texture& rough, const Material::ChannelPacking& roughPacking)
{
    QImage metalImage = hasTexture(metal) ? loadTextureImage(metal) : QImage();
    QImage roughImage = hasTexture(rough) ? loadTextureImage(rough) : QImage();
    if (metalImage.isNull() && roughImage.isNull())
        return QImage();

    const QSize size = !metalImage.isNull() ? metalImage.size() : roughImage.size();
    if (!roughImage.isNull() && roughImage.size() != size)
        roughImage = roughImage.scaled(size, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);

    QImage out(size, QImage::Format_RGBA8888);
    for (int y = 0; y < size.height(); ++y)
    {
        const QRgb* metalLine = metalImage.isNull() ? nullptr : reinterpret_cast<const QRgb*>(metalImage.constScanLine(y));
        const QRgb* roughLine = roughImage.isNull() ? nullptr : reinterpret_cast<const QRgb*>(roughImage.constScanLine(y));
        uchar* dst = out.scanLine(y);
        for (int x = 0; x < size.width(); ++x)
        {
            dst[x * 4 + 0] = 255;
            dst[x * 4 + 1] = roughLine ? static_cast<uchar>(packedValue(roughLine[x], roughPacking)) : 255;
            dst[x * 4 + 2] = metalLine ? static_cast<uchar>(packedValue(metalLine[x], metalPacking)) : 255;
            dst[x * 4 + 3] = 255;
        }
    }
    return out;
}

// glTF's occlusion texture reads the red channel: a texture that keeps occlusion in another channel is rewritten to red.
QImage packOcclusion(const Material::Texture& texture, const Material::ChannelPacking& packing)
{
    const QImage image = loadTextureImage(texture);
    if (image.isNull())
        return QImage();
    QImage out(image.size(), QImage::Format_RGBA8888);
    for (int y = 0; y < image.height(); ++y)
    {
        const QRgb* src = reinterpret_cast<const QRgb*>(image.constScanLine(y));
        uchar* dst = out.scanLine(y);
        for (int x = 0; x < image.width(); ++x)
        {
            dst[x * 4 + 0] = static_cast<uchar>(packedValue(src[x], packing));
            dst[x * 4 + 1] = 255;
            dst[x * 4 + 2] = 255;
            dst[x * 4 + 3] = 255;
        }
    }
    return out;
}

QJsonArray vec3Array(const QVector3D& v)
{
    return QJsonArray{ static_cast<double>(v.x()), static_cast<double>(v.y()), static_cast<double>(v.z()) };
}
}

QJsonObject GltfMaterialWriter::textureInfo(int textureIndex, const Material::Texture& texture)
{
    QJsonObject info;
    info.insert(QStringLiteral("index"), textureIndex);
    if (texture.texCoordIndex != 0)
        info.insert(QStringLiteral("texCoord"), texture.texCoordIndex);

    if (!isIdentityTransform(texture))
    {
        QJsonObject transform;
        if (std::fabs(texture.offset.x) >= 1e-6f || std::fabs(texture.offset.y) >= 1e-6f)
            transform.insert(QStringLiteral("offset"), QJsonArray{ static_cast<double>(texture.offset.x), static_cast<double>(texture.offset.y) });
        if (std::fabs(texture.rotation) >= 1e-6f)
            transform.insert(QStringLiteral("rotation"), static_cast<double>(texture.rotation));
        if (std::fabs(texture.scale.x - 1.0f) >= 1e-6f || std::fabs(texture.scale.y - 1.0f) >= 1e-6f)
            transform.insert(QStringLiteral("scale"), QJsonArray{ static_cast<double>(texture.scale.x), static_cast<double>(texture.scale.y) });
        QJsonObject extensions;
        extensions.insert(QStringLiteral("KHR_texture_transform"), transform);
        info.insert(QStringLiteral("extensions"), extensions);
        _extensionsUsed.insert(QStringLiteral("KHR_texture_transform"));
    }
    return info;
}

int GltfMaterialWriter::metallicRoughnessTexture(const Material& material, const Material::Texture** sampling)
{
    const Material::Texture& metal = material.texture(Material::TextureType::Metallic);
    const Material::Texture& rough = material.texture(Material::TextureType::Roughness);
    const bool hasMetal = hasTexture(metal);
    const bool hasRough = hasTexture(rough);
    if (!hasMetal && !hasRough)
        return -1;

    const Material::ChannelPacking metalPacking = material.packingFor(QStringLiteral("metallic"));
    const Material::ChannelPacking roughPacking = material.packingFor(QStringLiteral("roughness"));

    // The common case (an imported glTF): one image holds both, metallic in blue and roughness in green. It is written as it is.
    if (hasMetal && hasRough && !metal.path.empty() && metal.path == rough.path
        && isDefaultPacking(metalPacking, 2) && isDefaultPacking(roughPacking, 1))
    {
        *sampling = &metal;
        return _textures.textureFor(metal);
    }

    // Separate images (or other channels): pack them into one.
    *sampling = hasMetal ? &metal : &rough;
    const QString key = QStringLiteral("mr|%1|%2|%3|%4")
        .arg(hasMetal ? QString::fromStdString(metal.path) : QString(), packingKey(metalPacking))
        .arg(hasRough ? QString::fromStdString(rough.path) : QString(), packingKey(roughPacking));
    return _textures.packedTexture(key, **sampling, [&]() {
        return packMetallicRoughness(metal, metalPacking, rough, roughPacking);
    });
}

int GltfMaterialWriter::occlusionTexture(const Material& material, const Material::Texture** sampling)
{
    const Material::Texture& occlusion = material.texture(Material::TextureType::AmbientOcclusion);
    if (!hasTexture(occlusion))
        return -1;
    *sampling = &occlusion;

    const Material::ChannelPacking packing = material.packingFor(QStringLiteral("ao"));
    if (isDefaultPacking(packing, 0))
        return _textures.textureFor(occlusion); // already red: written as it is (often the same image as metallic-roughness)

    const QString key = QStringLiteral("ao|%1|%2").arg(QString::fromStdString(occlusion.path), packingKey(packing));
    return _textures.packedTexture(key, occlusion, [&]() { return packOcclusion(occlusion, packing); });
}

unsigned int GltfMaterialWriter::usedUvChannels(const Material& material)
{
    unsigned int mask = 0;
    const auto add = [&](const Material::Texture& texture) {
        if (hasTexture(texture) && texture.texCoordIndex >= 0 && texture.texCoordIndex < 32)
            mask |= (1u << static_cast<unsigned int>(texture.texCoordIndex));
    };
    add(material.texture(Material::TextureType::Albedo));
    add(material.texture(Material::TextureType::Metallic));
    add(material.texture(Material::TextureType::Roughness));
    add(material.texture(Material::TextureType::Normal));
    add(material.texture(Material::TextureType::AmbientOcclusion));
    add(material.texture(Material::TextureType::Emissive));
    for (const Material::TextureType type : {
             Material::TextureType::Transmission, Material::TextureType::SheenColor, Material::TextureType::SheenRoughness,
             Material::TextureType::ClearcoatColor, Material::TextureType::ClearcoatRoughness, Material::TextureType::ClearcoatNormal,
             Material::TextureType::Iridescence, Material::TextureType::IridescenceThickness, Material::TextureType::SpecularFactor,
             Material::TextureType::SpecularColor, Material::TextureType::Anisotropy, Material::TextureType::DiffuseTransmission,
             Material::TextureType::DiffuseTransmissionColor, Material::TextureType::Thickness, Material::TextureType::Diffuse,
             Material::TextureType::SpecularGlossiness })
        add(material.texture(type));
    return mask;
}

bool GltfMaterialWriter::needsTangents(const Material& material)
{
    return hasTexture(material.texture(Material::TextureType::Normal))
        || hasTexture(material.texture(Material::TextureType::ClearcoatNormal))
        || hasTexture(material.texture(Material::TextureType::Anisotropy))
        || material.anisotropyStrength() != 0.0f;
}

QJsonObject GltfMaterialWriter::extensionsFor(const Material& material, const QString& name)
{
    QJsonObject extensions;
    const auto use = [&](const char* extension, const QJsonObject& body) {
        extensions.insert(QString::fromLatin1(extension), body);
        _extensionsUsed.insert(QString::fromLatin1(extension));
    };
    const auto number = [](double v) { return v; };
    const auto isOne = [](float v) { return std::fabs(v - 1.0f) < 1e-6f; };
    const auto isZero = [](float v) { return std::fabs(v) < 1e-6f; };
    const auto isWhite = [&](const QVector3D& v) { return isOne(v.x()) && isOne(v.y()) && isOne(v.z()); };
    const auto isBlack = [&](const QVector3D& v) { return isZero(v.x()) && isZero(v.y()) && isZero(v.z()); };

    // Writes the texture of `type` under `key` and says whether there was one. normalScale > 0 adds the "scale" of a normal texture.
    const auto texture = [&](QJsonObject& body, const char* key, Material::TextureType type, float normalScale = -1.0f) -> bool {
        const Material::Texture& t = material.texture(type);
        if (!hasTexture(t))
            return false;
        const int index = _textures.textureFor(t);
        if (index < 0)
            return false;
        QJsonObject info = textureInfo(index, t);
        if (normalScale >= 0.0f && !isOne(normalScale))
            info.insert(QStringLiteral("scale"), number(normalScale));
        body.insert(QString::fromLatin1(key), info);
        return true;
    };

    // Unlit
    if (material.isUnlit() || material.shadingModel() == Material::ShadingModel::Unlit)
        use("KHR_materials_unlit", QJsonObject());

    // Emissive strength
    if (!isOne(material.emissiveStrength()))
    {
        QJsonObject body;
        body.insert(QStringLiteral("emissiveStrength"), number(material.emissiveStrength()));
        use("KHR_materials_emissive_strength", body);
    }

    // Index of refraction (glTF default 1.5)
    if (material.ior() > 0.0f && std::fabs(material.ior() - 1.5f) > 1e-6f)
    {
        QJsonObject body;
        body.insert(QStringLiteral("ior"), number(material.ior()));
        use("KHR_materials_ior", body);
    }

    // Specular (not beside pbrSpecularGlossiness: the viewer converts such a material to metal-roughness and keeps its specular
    // colour in the specular colour factor, which is not a KHR_materials_specular of the file, and the two must not be combined)
    if (!material.getUseSpecularGlossiness())
    {
        QJsonObject body;
        if (!isOne(material.specularFactor()))
            body.insert(QStringLiteral("specularFactor"), number(material.specularFactor()));
        if (!isWhite(material.specularColorFactor()))
            body.insert(QStringLiteral("specularColorFactor"), vec3Array(material.specularColorFactor()));
        texture(body, "specularTexture", Material::TextureType::SpecularFactor);
        texture(body, "specularColorTexture", Material::TextureType::SpecularColor);
        if (!body.isEmpty())
            use("KHR_materials_specular", body);
    }

    // Clearcoat (a texture multiplies the factor, so a zero factor would hide it: written as 1)
    {
        QJsonObject body;
        const bool hasTex = texture(body, "clearcoatTexture", Material::TextureType::ClearcoatColor);
        const bool hasRoughTex = texture(body, "clearcoatRoughnessTexture", Material::TextureType::ClearcoatRoughness);
        const bool hasNormalTex = texture(body, "clearcoatNormalTexture", Material::TextureType::ClearcoatNormal, material.clearcoatNormalScale());
        float factor = material.clearcoat();
        if (hasTex && isZero(factor))
            factor = 1.0f;
        if (!isZero(factor))
            body.insert(QStringLiteral("clearcoatFactor"), number(factor));
        if (!isZero(material.clearcoatRoughness()))
            body.insert(QStringLiteral("clearcoatRoughnessFactor"), number(material.clearcoatRoughness()));
        if (!isZero(factor) || hasTex || hasRoughTex || hasNormalTex)
            use("KHR_materials_clearcoat", body);
    }

    // Sheen
    {
        QJsonObject body;
        const bool hasColorTex = texture(body, "sheenColorTexture", Material::TextureType::SheenColor);
        const bool hasRoughTex = texture(body, "sheenRoughnessTexture", Material::TextureType::SheenRoughness);
        QVector3D color = material.sheenColor();
        if (hasColorTex && isBlack(color))
            color = QVector3D(1.0f, 1.0f, 1.0f);
        if (!isBlack(color))
            body.insert(QStringLiteral("sheenColorFactor"), vec3Array(color));
        if (!isZero(material.sheenRoughness()))
            body.insert(QStringLiteral("sheenRoughnessFactor"), number(material.sheenRoughness()));
        if (!isBlack(color) || hasColorTex || hasRoughTex)
            use("KHR_materials_sheen", body);
    }

    // Transmission
    {
        QJsonObject body;
        const bool hasTex = texture(body, "transmissionTexture", Material::TextureType::Transmission);
        float factor = material.transmission();
        if (hasTex && isZero(factor))
            factor = 1.0f;
        if (!isZero(factor))
            body.insert(QStringLiteral("transmissionFactor"), number(factor));
        if (!isZero(factor) || hasTex)
            use("KHR_materials_transmission", body);
    }

    // Volume (an infinite attenuation distance is the glTF default and is not written)
    {
        QJsonObject body;
        const bool hasTex = texture(body, "thicknessTexture", Material::TextureType::Thickness);
        float thickness = material.thicknessFactor();
        if (hasTex && isZero(thickness))
            thickness = 1.0f;
        if (!isZero(thickness))
            body.insert(QStringLiteral("thicknessFactor"), number(thickness));
        const float distance = material.attenuationDistance();
        const bool finiteDistance = std::isfinite(distance) && distance > 0.0f;
        if (finiteDistance)
            body.insert(QStringLiteral("attenuationDistance"), number(distance));
        if (!isWhite(material.attenuationColor()))
            body.insert(QStringLiteral("attenuationColor"), vec3Array(material.attenuationColor()));
        if (!isZero(thickness) || hasTex || finiteDistance || body.contains(QStringLiteral("attenuationColor")))
            use("KHR_materials_volume", body);
    }

    // Volume scatter (multiscattering colour)
    if (material.hasVolumeScattering())
    {
        QJsonObject body;
        body.insert(QStringLiteral("multiscatterColorFactor"), vec3Array(material.multiScatterColor()));
        if (material.scatterThin() && !isZero(material.scatterStrength() - 1.0f))
            body.insert(QStringLiteral("scatterStrengthFactor"), number(material.scatterStrength()));
        if (material.scatterThin() && !isZero(material.scatterAnisotropy()))
            body.insert(QStringLiteral("scatterAnisotropy"), number(material.scatterAnisotropy()));
        use("KHR_materials_scatter", body); // the ratified name; the importer still reads the older KHR_materials_volume_scatter
    }

    // Iridescence
    {
        QJsonObject body;
        const bool hasTex = texture(body, "iridescenceTexture", Material::TextureType::Iridescence);
        const bool hasThicknessTex = texture(body, "iridescenceThicknessTexture", Material::TextureType::IridescenceThickness);
        float factor = material.iridescenceFactor();
        if (hasTex && isZero(factor))
            factor = 1.0f;
        if (!isZero(factor))
            body.insert(QStringLiteral("iridescenceFactor"), number(factor));
        if (std::fabs(material.iridescenceIor() - 1.3f) > 1e-6f)
            body.insert(QStringLiteral("iridescenceIor"), number(material.iridescenceIor()));
        if (std::fabs(material.iridescenceThicknessMin() - 100.0f) > 1e-3f)
            body.insert(QStringLiteral("iridescenceThicknessMinimum"), number(material.iridescenceThicknessMin()));
        if (std::fabs(material.iridescenceThicknessMax() - 400.0f) > 1e-3f)
            body.insert(QStringLiteral("iridescenceThicknessMaximum"), number(material.iridescenceThicknessMax()));
        if (!isZero(factor) || hasTex || hasThicknessTex)
            use("KHR_materials_iridescence", body);
    }

    // Anisotropy
    {
        QJsonObject body;
        const bool hasTex = texture(body, "anisotropyTexture", Material::TextureType::Anisotropy);
        float strength = material.anisotropyStrength();
        if (hasTex && isZero(strength))
            strength = 1.0f;
        if (!isZero(strength))
            body.insert(QStringLiteral("anisotropyStrength"), number(strength));
        if (!isZero(material.anisotropyRotation()))
            body.insert(QStringLiteral("anisotropyRotation"), number(material.anisotropyRotation()));
        if (!isZero(strength) || hasTex)
            use("KHR_materials_anisotropy", body);
    }

    // Diffuse transmission
    {
        QJsonObject body;
        const bool hasTex = texture(body, "diffuseTransmissionTexture", Material::TextureType::DiffuseTransmission);
        const bool hasColorTex = texture(body, "diffuseTransmissionColorTexture", Material::TextureType::DiffuseTransmissionColor);
        float factor = material.diffuseTransmissionFactor();
        if (hasTex && isZero(factor))
            factor = 1.0f;
        if (!isZero(factor))
            body.insert(QStringLiteral("diffuseTransmissionFactor"), number(factor));
        if (!isWhite(material.diffuseTransmissionColorFactor()))
            body.insert(QStringLiteral("diffuseTransmissionColorFactor"), vec3Array(material.diffuseTransmissionColorFactor()));
        if (!isZero(factor) || hasTex || hasColorTex)
            use("KHR_materials_diffuse_transmission", body);
    }

    // Dispersion
    if (!isZero(material.dispersion()))
    {
        QJsonObject body;
        body.insert(QStringLiteral("dispersion"), number(material.dispersion()));
        use("KHR_materials_dispersion", body);
    }

    // The older specular-glossiness workflow
    if (material.getUseSpecularGlossiness())
    {
        QJsonObject body;
        const QVector3D diffuse = material.diffuseColor();
        body.insert(QStringLiteral("diffuseFactor"),
            QJsonArray{ number(diffuse.x()), number(diffuse.y()), number(diffuse.z()), number(material.opacity()) });
        body.insert(QStringLiteral("specularFactor"), vec3Array(material.specularColor()));
        body.insert(QStringLiteral("glossinessFactor"), number(material.glossinessFactor()));
        texture(body, "diffuseTexture", Material::TextureType::Diffuse);
        texture(body, "specularGlossinessTexture", Material::TextureType::SpecularGlossiness);
        use("KHR_materials_pbrSpecularGlossiness", body);
    }

    // An index-of-refraction map has no glTF slot.
    if (hasTexture(material.texture(Material::TextureType::IOR)))
        _session.warn(QStringLiteral("material \"%1\" has an index-of-refraction map, which glTF cannot express; not written").arg(name));

    return extensions;
}

QJsonObject GltfMaterialWriter::build(const Material& material, const QString& fallbackName)
{
    QJsonObject out;
    const QString name = material.name().isEmpty() ? fallbackName : material.name();
    if (!name.isEmpty())
        out.insert(QStringLiteral("name"), name);

    QJsonObject pbr;

    // Base colour: the factor is albedo colour + opacity; the texture (if any) is multiplied with it.
    const QVector3D albedo = material.albedoColor();
    const float opacity = material.opacity();
    if (albedo.x() != 1.0f || albedo.y() != 1.0f || albedo.z() != 1.0f || opacity != 1.0f)
        pbr.insert(QStringLiteral("baseColorFactor"),
            QJsonArray{ static_cast<double>(albedo.x()), static_cast<double>(albedo.y()), static_cast<double>(albedo.z()), static_cast<double>(opacity) });
    const Material::Texture& albedoTexture = material.texture(Material::TextureType::Albedo);
    if (hasTexture(albedoTexture))
    {
        const int index = _textures.textureFor(albedoTexture);
        if (index >= 0)
            pbr.insert(QStringLiteral("baseColorTexture"), textureInfo(index, albedoTexture));
    }

    // Metallic and roughness factors (glTF defaults are 1 and 1).
    if (material.metalness() != 1.0f)
        pbr.insert(QStringLiteral("metallicFactor"), static_cast<double>(material.metalness()));
    if (material.roughness() != 1.0f)
        pbr.insert(QStringLiteral("roughnessFactor"), static_cast<double>(material.roughness()));
    const Material::Texture* mrSampling = nullptr;
    const int mrIndex = metallicRoughnessTexture(material, &mrSampling);
    if (mrIndex >= 0 && mrSampling)
        pbr.insert(QStringLiteral("metallicRoughnessTexture"), textureInfo(mrIndex, *mrSampling));

    if (!pbr.isEmpty())
        out.insert(QStringLiteral("pbrMetallicRoughness"), pbr);

    // Normal map
    const Material::Texture& normalTexture = material.texture(Material::TextureType::Normal);
    if (hasTexture(normalTexture))
    {
        const int index = _textures.textureFor(normalTexture);
        if (index >= 0)
        {
            QJsonObject info = textureInfo(index, normalTexture);
            if (std::fabs(material.normalScale() - 1.0f) > 1e-6f)
                info.insert(QStringLiteral("scale"), static_cast<double>(material.normalScale()));
            out.insert(QStringLiteral("normalTexture"), info);
        }
    }

    // Occlusion
    const Material::Texture* aoSampling = nullptr;
    const int aoIndex = occlusionTexture(material, &aoSampling);
    if (aoIndex >= 0 && aoSampling)
    {
        QJsonObject info = textureInfo(aoIndex, *aoSampling);
        if (std::fabs(material.occlusionStrength() - 1.0f) > 1e-6f)
            info.insert(QStringLiteral("strength"), static_cast<double>(material.occlusionStrength()));
        out.insert(QStringLiteral("occlusionTexture"), info);
    }

    // Emissive: with a texture, a zero factor would hide it, so it is written as white.
    const Material::Texture& emissiveTexture = material.texture(Material::TextureType::Emissive);
    QVector3D emissive = material.emissive();
    bool emissiveWritten = false;
    if (hasTexture(emissiveTexture))
    {
        const int index = _textures.textureFor(emissiveTexture);
        if (index >= 0)
        {
            out.insert(QStringLiteral("emissiveTexture"), textureInfo(index, emissiveTexture));
            if (emissive.x() == 0.0f && emissive.y() == 0.0f && emissive.z() == 0.0f)
                emissive = QVector3D(1.0f, 1.0f, 1.0f);
            emissiveWritten = true;
        }
    }
    if (emissiveWritten || emissive.x() != 0.0f || emissive.y() != 0.0f || emissive.z() != 0.0f)
        out.insert(QStringLiteral("emissiveFactor"), vec3Array(emissive));

    // Alpha mode
    switch (material.blendMode())
    {
    case Material::BlendMode::Masked:
        out.insert(QStringLiteral("alphaMode"), QStringLiteral("MASK"));
        if (std::fabs(material.alphaThreshold() - 0.5f) > 1e-6f)
            out.insert(QStringLiteral("alphaCutoff"), static_cast<double>(material.alphaThreshold()));
        break;
    case Material::BlendMode::Alpha:
        out.insert(QStringLiteral("alphaMode"), QStringLiteral("BLEND"));
        break;
    case Material::BlendMode::Additive:
    case Material::BlendMode::Multiply:
        out.insert(QStringLiteral("alphaMode"), QStringLiteral("BLEND"));
        _session.warn(QStringLiteral("material \"%1\" uses an additive or multiply blend mode, which glTF cannot express; written as BLEND").arg(name));
        break;
    case Material::BlendMode::Opaque:
    default:
        break;
    }

    if (material.twoSided())
        out.insert(QStringLiteral("doubleSided"), true);

    // Unlit and the other KHR_materials_* extensions
    const QJsonObject extensions = extensionsFor(material, name);
    if (!extensions.isEmpty())
        out.insert(QStringLiteral("extensions"), extensions);

    // An opacity texture has no glTF slot of its own (it belongs in the base colour's alpha): not written yet.
    if (hasTexture(material.texture(Material::TextureType::Opacity)))
        _session.warn(QStringLiteral("material \"%1\" has an opacity texture, which is not written yet").arg(name));

    return out;
}
