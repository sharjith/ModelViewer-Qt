#include "GltfTextureStore.h"

#include "ExportSession.h"

#include <QBuffer>
#include "EmbeddedImageBytes.h"
#include <QFile>
#include <QFileInfo>

namespace
{
// glTF sampler values are the OpenGL enums.
constexpr unsigned int kRepeat = 10497;
constexpr unsigned int kClampToEdge = 33071;
constexpr unsigned int kMirroredRepeat = 33648;
constexpr unsigned int kNearest = 9728;
constexpr unsigned int kLinear = 9729;
constexpr unsigned int kLinearMipmapLinear = 9987;

unsigned int wrapMode(unsigned int glWrap)
{
    if (glWrap == kMirroredRepeat)
        return kMirroredRepeat;
    if (glWrap == kRepeat)
        return kRepeat;
    return kClampToEdge; // clamp-to-border and the rest have no glTF equivalent
}

QString lower(const QString& s) { return s.toLower(); }
}

int GltfTextureStore::imageForFile(const QString& path)
{
    const QString key = QStringLiteral("file:") + path;
    const auto known = _imageByKey.constFind(key);
    if (known != _imageByKey.constEnd())
        return known.value();

    int index = -1;
    const QFileInfo info(path);
    const QString extension = lower(info.suffix());
    if (info.isFile() && (extension == QLatin1String("png") || extension == QLatin1String("jpg") || extension == QLatin1String("jpeg")))
    {
        Image image;
        image.filePath = path;
        image.mimeType = extension == QLatin1String("png") ? QStringLiteral("image/png") : QStringLiteral("image/jpeg");
        image.fileName = info.fileName();
        _images.push_back(image);
        index = static_cast<int>(_images.size()) - 1;
    }
    else if (info.isFile() && (extension == QLatin1String("ktx2") || extension == QLatin1String("basis")))
    {
        _session.warn(QStringLiteral("texture %1 is a KTX2 / Basis image and was not written").arg(info.fileName()));
    }
    else if (info.isFile())
    {
        // Another format (WebP, TGA, BMP, TIFF ...): decode it and write a PNG or a JPEG.
        const QImage decoded(path);
        if (decoded.isNull())
            _session.warn(QStringLiteral("texture %1 could not be read and was not written").arg(info.fileName()));
        else
            index = imageForImage(key, decoded, info.completeBaseName());
    }
    else
    {
        _session.warn(QStringLiteral("texture file %1 does not exist and was not written").arg(path));
    }
    _imageByKey.insert(key, index);
    return index;
}

int GltfTextureStore::imageForImage(const QString& key, const QImage& image, const QString& nameHint)
{
    const auto known = _imageByKey.constFind(key);
    if (known != _imageByKey.constEnd())
        return known.value();

    Image out;
    const bool alpha = image.hasAlphaChannel();
    QBuffer buffer(&out.bytes);
    buffer.open(QIODevice::WriteOnly);
    const bool saved = alpha ? image.save(&buffer, "PNG") : image.save(&buffer, "JPEG", 92);
    buffer.close();
    int index = -1;
    if (!saved || out.bytes.isEmpty())
    {
        _session.warn(QStringLiteral("texture %1 could not be encoded and was not written").arg(nameHint));
    }
    else
    {
        out.mimeType = alpha ? QStringLiteral("image/png") : QStringLiteral("image/jpeg");
        out.fileName = (nameHint.isEmpty() ? QStringLiteral("image") : nameHint) + (alpha ? QStringLiteral(".png") : QStringLiteral(".jpg"));
        _images.push_back(out);
        index = static_cast<int>(_images.size()) - 1;
    }
    _imageByKey.insert(key, index);
    return index;
}

// An embedded image whose original PNG / JPEG bytes were kept at import: written as it is.
int GltfTextureStore::imageForBytes(const QString& key, const QByteArray& bytes, bool jpeg, const QString& nameHint)
{
    const auto known = _imageByKey.constFind(key);
    if (known != _imageByKey.constEnd())
        return known.value();
    Image out;
    out.bytes = bytes;
    out.mimeType = jpeg ? QStringLiteral("image/jpeg") : QStringLiteral("image/png");
    out.fileName = (nameHint.isEmpty() ? QStringLiteral("image") : nameHint) + (jpeg ? QStringLiteral(".jpg") : QStringLiteral(".png"));
    _images.push_back(out);
    const int index = static_cast<int>(_images.size()) - 1;
    _imageByKey.insert(key, index);
    return index;
}

int GltfTextureStore::samplerFor(const Material::Texture& texture)
{
    const unsigned int wrapS = wrapMode(texture.wrapS);
    const unsigned int wrapT = wrapMode(texture.wrapT);
    const unsigned int mag = (texture.magFilter == kNearest) ? kNearest : kLinear;
    unsigned int min = texture.minFilter;
    if (min < 9728 || min > 9987)
        min = kLinearMipmapLinear;

    // The all-default sampler is left out (a texture without a sampler uses repeat and the viewer's default filtering).
    if (wrapS == kRepeat && wrapT == kRepeat && mag == kLinear && min == kLinearMipmapLinear)
        return -1;

    const QString key = QStringLiteral("%1/%2/%3/%4").arg(wrapS).arg(wrapT).arg(mag).arg(min);
    const auto known = _samplerByKey.constFind(key);
    if (known != _samplerByKey.constEnd())
        return known.value();

    QJsonObject sampler;
    sampler.insert(QStringLiteral("magFilter"), static_cast<int>(mag));
    sampler.insert(QStringLiteral("minFilter"), static_cast<int>(min));
    sampler.insert(QStringLiteral("wrapS"), static_cast<int>(wrapS));
    sampler.insert(QStringLiteral("wrapT"), static_cast<int>(wrapT));
    _samplers.append(sampler);
    const int index = _samplers.size() - 1;
    _samplerByKey.insert(key, index);
    return index;
}

int GltfTextureStore::textureForImage(int image, const Material::Texture& sampling)
{
    if (image < 0)
        return -1;
    const int sampler = samplerFor(sampling);
    const QString key = QStringLiteral("%1/%2").arg(image).arg(sampler);
    const auto known = _textureByKey.constFind(key);
    if (known != _textureByKey.constEnd())
        return known.value();

    QJsonObject texture;
    texture.insert(QStringLiteral("source"), image);
    if (sampler >= 0)
        texture.insert(QStringLiteral("sampler"), sampler);
    _textures.append(texture);
    const int index = _textures.size() - 1;
    _textureByKey.insert(key, index);
    return index;
}

int GltfTextureStore::textureFor(const Material::Texture& texture)
{
    if (texture.path.empty() && texture.imageData.isNull())
        return -1;

    int image = -1;
    EmbeddedImageBytes::Entry embeddedBytes;
    const QString path = QString::fromStdString(texture.path);
    if (!path.isEmpty() && QFileInfo(path).isFile())
        image = imageForFile(path);
    else if (EmbeddedImageBytes::find(path, &embeddedBytes))
        image = imageForBytes(QStringLiteral("embedded:") + path, embeddedBytes.bytes, embeddedBytes.jpeg, path.section(QLatin1Char('/'), -1).left(12));
    else if (!texture.imageData.isNull())
        image = imageForImage(QStringLiteral("data:") + path + QStringLiteral("#%1").arg(texture.id), texture.imageData,
                              QFileInfo(path).completeBaseName());
    else
        _session.warn(QStringLiteral("texture %1 has no file and no image data and was not written").arg(path));

    return textureForImage(image, texture);
}

int GltfTextureStore::packedTexture(const QString& key, const Material::Texture& sampling, const std::function<QImage()>& build)
{
    const QString imageKey = QStringLiteral("packed:") + key;
    int image = -1;
    const auto known = _imageByKey.constFind(imageKey);
    if (known != _imageByKey.constEnd())
    {
        image = known.value();
    }
    else
    {
        const QImage packed = build();
        if (packed.isNull())
        {
            _session.warn(QStringLiteral("a packed texture (%1) could not be built and was not written").arg(key));
            _imageByKey.insert(imageKey, -1);
        }
        else
        {
            // Packed channels must stay exact: always PNG, never JPEG.
            Image out;
            QBuffer buffer(&out.bytes);
            buffer.open(QIODevice::WriteOnly);
            const bool saved = packed.save(&buffer, "PNG");
            buffer.close();
            if (saved && !out.bytes.isEmpty())
            {
                out.mimeType = QStringLiteral("image/png");
                out.fileName = QStringLiteral("packed_%1.png").arg(_images.size());
                _images.push_back(out);
                image = static_cast<int>(_images.size()) - 1;
            }
            _imageByKey.insert(imageKey, image);
        }
    }
    return textureForImage(image, sampling);
}
