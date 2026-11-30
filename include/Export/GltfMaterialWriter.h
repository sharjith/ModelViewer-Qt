#pragma once

#include <QJsonObject>
#include <QSet>
#include <QString>

#include "Material.h"

class ExportSession;
class GltfTextureStore;

// Turns a Material into a glTF material: core PBR (stage 2b) and the KHR_materials_* extensions (stage 2c of
// research/export/EXPORTERS_PLAN.md).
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

    // Whether the material reads a tangent space: a normal texture, a clearcoat normal texture or anisotropy. A primitive that
    // uses such a material is written with TANGENT (glTF viewers may otherwise generate their own, which is not portable, and for a
    // clearcoat normal texture or anisotropy without a base normal texture they cannot generate one at all).
    static bool needsTangents(const Material& material);

private:
    QJsonObject textureInfo(int textureIndex, const Material::Texture& texture);
    // The material's "extensions" object: KHR_materials_unlit and every KHR_materials_* extension that has a value or a texture
    // different from the glTF default. Empty when the material needs none.
    QJsonObject extensionsFor(const Material& material, const QString& name);
    int metallicRoughnessTexture(const Material& material, const Material::Texture** sampling);
    int occlusionTexture(const Material& material, const Material::Texture** sampling);

    GltfTextureStore& _textures;
    ExportSession& _session;
    QSet<QString>& _extensionsUsed;
};
