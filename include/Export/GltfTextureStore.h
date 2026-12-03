#pragma once

#include <QByteArray>
#include <QHash>
#include <QImage>
#include <QJsonArray>
#include <QJsonObject>
#include <QString>

#include <functional>
#include <vector>

#include "Material.h"

class ExportSession;

// The images, samplers and textures of one glTF file. A material asks for a texture and gets a glTF texture index; the same
// image file (and the same sampler) is only ever written once, however many materials and slots use it.
//
// Image bytes: a PNG or JPEG file is written exactly as it is on disk (no decoding, no re-encoding), so an imported texture
// goes back out at its original size. Anything else (WebP, TGA, a texture that only exists as a decoded QImage) is encoded:
// PNG when it has transparency, JPEG (quality 92) when it does not. KTX2 / Basis images are not written.
class GltfTextureStore
{
public:
    explicit GltfTextureStore(ExportSession& session) : _session(session) {}

    // The glTF texture index for a material texture (image + sampler); -1 when it has no usable image.
    int textureFor(const Material::Texture& texture);

    // A texture whose image is built from other images (channels packed together). `key` identifies the result, so the
    // same combination is built once; `sampling` supplies the wrap and filter modes.
    int packedTexture(const QString& key, const Material::Texture& sampling, const std::function<QImage()>& build);

    struct Image
    {
        QString filePath;   // an existing file whose bytes are written unchanged ...
        QByteArray bytes;   // ... or the encoded bytes (when filePath is empty)
        QString mimeType;   // image/png or image/jpeg
        QString fileName;   // a suggested file name (for .gltf output)
    };
    const std::vector<Image>& images() const { return _images; }
    const QJsonArray& samplers() const { return _samplers; }
    const QJsonArray& textures() const { return _textures; }

private:
    int imageForFile(const QString& path);
    int imageForImage(const QString& key, const QImage& image, const QString& nameHint);
    int imageForBytes(const QString& key, const QByteArray& bytes, bool jpeg, const QString& nameHint);
    int samplerFor(const Material::Texture& texture);
    int textureForImage(int image, const Material::Texture& sampling);

    ExportSession& _session;
    std::vector<Image> _images;
    QJsonArray _samplers;
    QJsonArray _textures;
    QHash<QString, int> _imageByKey;     // file path or packed-image key -> image index
    QHash<QString, int> _samplerByKey;
    QHash<QString, int> _textureByKey;   // "image/sampler" -> texture index
};
