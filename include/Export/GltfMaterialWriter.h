#pragma once

#include <QJsonObject>
#include <QSet>
#include <QString>

#include "Material.h"

class ExportSession;
class GltfTextureStore;

// Turns a Material into a glTF material (core PBR; extensions follow in stage 2c of research/export/EXPORTERS_PLAN.md).
//
// Everything is read from the Material directly, so nothing has to be guessed from a written file. A material value that
// equals the glTF default is left out, and an extension is only ever written (and listed in extensionsUsed) when it is used.
class GltfMaterialWriter
{
public:
    GltfMaterialWriter(GltfTextureStore& textures, ExportSession& session, QSet<QString>& extensionsUsed)
        : _textures(textures), _session(session), _extensionsUsed(extensionsUsed)
    {
    }

    QJsonObject build(const Material& material, const QString& fallbackName);

    // The texture-coordinate sets the material's written textures read, as a bit mask (bit n = TEXCOORD_n).
    static unsigned int usedUvChannels(const Material& material);

private:
    QJsonObject textureInfo(int textureIndex, const Material::Texture& texture);
    int metallicRoughnessTexture(const Material& material, const Material::Texture** sampling);
    int occlusionTexture(const Material& material, const Material::Texture** sampling);

    GltfTextureStore& _textures;
    ExportSession& _session;
    QSet<QString>& _extensionsUsed;
};
