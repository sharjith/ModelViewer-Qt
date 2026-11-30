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
    return mask;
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

    // Unlit
    if (material.isUnlit() || material.shadingModel() == Material::ShadingModel::Unlit)
    {
        QJsonObject extensions;
        extensions.insert(QStringLiteral("KHR_materials_unlit"), QJsonObject());
        out.insert(QStringLiteral("extensions"), extensions);
        _extensionsUsed.insert(QStringLiteral("KHR_materials_unlit"));
    }

    // An opacity texture has no glTF slot of its own (it belongs in the base colour's alpha): not written yet.
    if (hasTexture(material.texture(Material::TextureType::Opacity)))
        _session.warn(QStringLiteral("material \"%1\" has an opacity texture, which is not written yet").arg(name));

    return out;
}
