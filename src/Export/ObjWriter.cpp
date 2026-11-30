#include "ObjWriter.h"

#include "ExportSession.h"
#include "GltfTextureStore.h"
#include "Material.h"
#include "ObjColourBaking.h"
#include "SceneMesh.h"

#include <assimp/material.h>
#include <assimp/scene.h>

#include <QByteArray>
#include <QDebug>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonObject>
#include <QMap>
#include <QRegularExpression>
#include <QSet>
#include <QStringList>

#include <array>
#include <charconv>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <map>
#include <unordered_map>
#include <vector>

#include <config.h>

namespace
{
constexpr int kFlushBytes = 8 * 1024 * 1024;

QString toQString(const aiString& s)
{
    return QString::fromUtf8(s.C_Str(), static_cast<qsizetype>(s.length));
}

// A name on one line without control characters.
QString oneLine(QString name)
{
    for (QChar& c : name)
        if (c.unicode() < 32)
            c = QLatin1Char(' ');
    return name.trimmed();
}

void appendFloat(QByteArray& out, float value)
{
    if (!std::isfinite(value))
        value = 0.0f;
    char buffer[40];
    const auto result = std::to_chars(buffer, buffer + sizeof(buffer), value); // the shortest text that reads back as the same float
    out.append(buffer, static_cast<qsizetype>(result.ptr - buffer));
}

void appendInt(QByteArray& out, std::uint32_t value)
{
    char buffer[16];
    const auto result = std::to_chars(buffer, buffer + sizeof(buffer), value);
    out.append(buffer, static_cast<qsizetype>(result.ptr - buffer));
}

QString floatText(float value)
{
    QByteArray bytes;
    appendFloat(bytes, value);
    return QString::fromLatin1(bytes);
}

std::uint32_t bitsOf(float f)
{
    std::uint32_t u;
    std::memcpy(&u, &f, sizeof(u));
    return u;
}

// Equal float values of up to seven components, for the "write each value once per mesh" tables.
struct ValueKey
{
    std::array<std::uint32_t, 7> v{};
    bool operator==(const ValueKey& o) const { return v == o.v; }
};
struct ValueKeyHash
{
    std::size_t operator()(const ValueKey& k) const
    {
        std::uint64_t h = 1469598103934665603ull;
        for (const std::uint32_t x : k.v)
        {
            h ^= x;
            h *= 1099511628211ull;
        }
        return static_cast<std::size_t>(h);
    }
};

bool isWhiteOpaque(const aiColor4D& c)
{
    return std::fabs(c.r - 1.0f) < 1e-4f && std::fabs(c.g - 1.0f) < 1e-4f && std::fabs(c.b - 1.0f) < 1e-4f && std::fabs(c.a - 1.0f) < 1e-4f;
}

// One OBJ + MTL export.
class ObjRun
{
public:
    ObjRun(const ExportRequest& request, ExportSession& session, bool withMtl)
        : _request(request), _scene(request.scene), _session(session), _withMtl(withMtl), _textures(session)
    {
        const QFileInfo info(request.outputPath);
        _stem = info.completeBaseName();
        _dir = info.absoluteDir();
        _textureFolder = _stem + QStringLiteral("_textures");
    }

    ExportResult execute();

private:
    struct Instance
    {
        const aiMesh* mesh;
        aiMatrix4x4 world;
    };

    void collect(const aiNode* node, const aiMatrix4x4& parent, std::vector<Instance>& out) const;
    void writeInstance(const Instance& instance);
    void flush(bool force);
    QString materialNameFor(unsigned int index);
    QString buildMaterial(unsigned int index, const QString& name);
    QString texturePath(const Material::Texture& texture);
    bool writeTextureFiles(QString* error);

    const ExportRequest& _request;
    const aiScene* _scene;
    ExportSession& _session;
    bool _withMtl;
    QString _stem;
    QDir _dir;
    QString _textureFolder;

    QFile _obj;
    QByteArray _chunk;
    std::uint32_t _vCount = 0, _vtCount = 0, _vnCount = 0;
    std::size_t _meshesWritten = 0;

    QMap<QString, Material> _materialByName;       // the viewer's material of an exported material name
    std::unordered_map<unsigned int, QString> _mtlNameByIndex;
    QSet<QString> _usedMtlNames;
    QStringList _mtlBlocks;

    GltfTextureStore _textures;
    std::map<int, QString> _imageFileName;         // image index -> file name in the textures folder
    QSet<QString> _usedImageNames;
};

void ObjRun::collect(const aiNode* node, const aiMatrix4x4& parent, std::vector<Instance>& out) const
{
    if (!node)
        return;
    const aiMatrix4x4 world = parent * node->mTransformation;
    for (unsigned int i = 0; i < node->mNumMeshes; ++i)
        if (node->mMeshes[i] < _scene->mNumMeshes)
            out.push_back({ _scene->mMeshes[node->mMeshes[i]], world });
    for (unsigned int i = 0; i < node->mNumChildren; ++i)
        collect(node->mChildren[i], world, out);
}

void ObjRun::flush(bool force)
{
    if (!_chunk.isEmpty() && (force || _chunk.size() >= kFlushBytes))
    {
        _obj.write(_chunk);
        _chunk.clear();
    }
}

QString ObjRun::texturePath(const Material::Texture& texture)
{
    if (texture.path.empty() && texture.imageData.isNull())
        return QString();
    const int textureIndex = _textures.textureFor(texture);
    if (textureIndex < 0)
        return QString();
    const int image = _textures.textures()[textureIndex].toObject().value(QStringLiteral("source")).toInt(-1);
    if (image < 0 || static_cast<std::size_t>(image) >= _textures.images().size())
        return QString();

    auto known = _imageFileName.find(image);
    if (known == _imageFileName.end())
    {
        // A file name once only in the folder: the second image with the same name gets a number.
        QString fileName = _textures.images()[static_cast<std::size_t>(image)].fileName;
        if (fileName.isEmpty())
            fileName = QStringLiteral("image_%1.png").arg(image);
        const QFileInfo nameInfo(fileName);
        for (int n = 2; _usedImageNames.contains(fileName.toLower()); ++n)
            fileName = QStringLiteral("%1_%2.%3").arg(nameInfo.completeBaseName()).arg(n).arg(nameInfo.suffix());
        _usedImageNames.insert(fileName.toLower());
        known = _imageFileName.emplace(image, fileName).first;
    }
    return _textureFolder + QLatin1Char('/') + known->second;
}

// The MTL block of one material of the scene: the classic values come from the scene's aiMaterial (so a colour copy made from vertex
// colours keeps its colour), the textures and the PBR lines from the viewer's own material of that name.
QString ObjRun::buildMaterial(unsigned int index, const QString& name)
{
    QStringList lines;
    lines << QStringLiteral("newmtl %1").arg(name);

    const aiMaterial* ai = index < _scene->mNumMaterials ? _scene->mMaterials[index] : nullptr;
    QString originalName;
    if (ai)
    {
        aiString aiName;
        if (ai->Get(AI_MATKEY_NAME, aiName) == aiReturn_SUCCESS)
            originalName = toQString(aiName).trimmed();
    }

    const auto colour = [&](const char* key, unsigned int type, unsigned int idx, const char* mtlKey) {
        aiColor3D c;
        if (ai && ai->Get(key, type, idx, c) == aiReturn_SUCCESS)
            lines << QStringLiteral("%1 %2 %3 %4").arg(QLatin1String(mtlKey), floatText(c.r), floatText(c.g), floatText(c.b));
    };
    colour(AI_MATKEY_COLOR_DIFFUSE, "Kd");
    colour(AI_MATKEY_COLOR_AMBIENT, "Ka");
    colour(AI_MATKEY_COLOR_SPECULAR, "Ks");
    colour(AI_MATKEY_COLOR_EMISSIVE, "Ke");

    float shininess = 0.0f;
    if (ai && ai->Get(AI_MATKEY_SHININESS, shininess) == aiReturn_SUCCESS)
        lines << QStringLiteral("Ns %1").arg(floatText(shininess));
    float opacity = 1.0f;
    if (ai)
        ai->Get(AI_MATKEY_OPACITY, opacity);
    lines << QStringLiteral("d %1").arg(floatText(opacity));
    float ior = 0.0f;
    if (ai && ai->Get(AI_MATKEY_REFRACTI, ior) == aiReturn_SUCCESS)
        lines << QStringLiteral("Ni %1").arg(floatText(ior));
    int shading = 0;
    int illum = 1;
    if (ai && ai->Get(AI_MATKEY_SHADING_MODEL, shading) == aiReturn_SUCCESS && (shading == aiShadingMode_Phong || shading == aiShadingMode_Blinn))
        illum = 2;
    lines << QStringLiteral("illum %1").arg(illum);

    // The viewer's material of this name; a colour copy from vertex colours carries a suffix after the name of the original.
    const Material* material = nullptr;
    if (!originalName.isEmpty())
    {
        auto it = _materialByName.constFind(originalName);
        if (it == _materialByName.constEnd())
        {
            QString stripped = originalName;
            stripped.remove(QRegularExpression(QStringLiteral("(_m[0-9]+)?(_vc[0-9A-Fa-f]{8})?$")));
            it = _materialByName.constFind(stripped);
        }
        if (it != _materialByName.constEnd())
            material = &it.value();
    }

    if (material)
    {
        const QString albedo = texturePath(material->texture(material->getUseSpecularGlossiness() ? Material::TextureType::Diffuse : Material::TextureType::Albedo));
        if (!albedo.isEmpty())
            lines << QStringLiteral("map_Kd %1").arg(albedo);
        const QString normal = texturePath(material->texture(Material::TextureType::Normal));
        if (!normal.isEmpty())
        {
            lines << QStringLiteral("bump %1").arg(normal);
            lines << QStringLiteral("map_bump %1").arg(normal);
        }
        const QString opacityMap = texturePath(material->texture(Material::TextureType::Opacity));
        if (!opacityMap.isEmpty())
            lines << QStringLiteral("map_d %1").arg(opacityMap);

        lines << QStringLiteral("");
        lines << QStringLiteral("# PBR extensions (Pm/Pr/map_Pm/map_Pr/map_Ke/norm)");
        lines << QStringLiteral("Pm %1").arg(material->metalness(), 0, 'f', 4);
        lines << QStringLiteral("Pr %1").arg(material->roughness(), 0, 'f', 4);
        const QString metallic = texturePath(material->texture(Material::TextureType::Metallic));
        if (!metallic.isEmpty())
            lines << QStringLiteral("map_Pm %1").arg(metallic);
        const QString roughness = texturePath(material->texture(Material::TextureType::Roughness));
        if (!roughness.isEmpty())
            lines << QStringLiteral("map_Pr %1").arg(roughness);
        const QString emissive = texturePath(material->texture(Material::TextureType::Emissive));
        if (!emissive.isEmpty())
            lines << QStringLiteral("map_Ke %1").arg(emissive);
        if (!normal.isEmpty())
            lines << QStringLiteral("norm %1").arg(normal);
    }
    lines << QStringLiteral("");
    return lines.join(QLatin1Char('\n'));
}

QString ObjRun::materialNameFor(unsigned int index)
{
    const auto known = _mtlNameByIndex.find(index);
    if (known != _mtlNameByIndex.end())
        return known->second;

    QString base;
    if (index < _scene->mNumMaterials && _scene->mMaterials[index])
    {
        aiString aiName;
        if (_scene->mMaterials[index]->Get(AI_MATKEY_NAME, aiName) == aiReturn_SUCCESS)
            base = oneLine(toQString(aiName));
    }
    base.replace(QRegularExpression(QStringLiteral("\\s+")), QStringLiteral("_")); // a space ends the name in many readers
    if (base.isEmpty())
        base = QStringLiteral("material");

    QString name = base;
    for (int n = 2; _usedMtlNames.contains(name.toLower()); ++n)
        name = QStringLiteral("%1_%2").arg(base).arg(n);
    _usedMtlNames.insert(name.toLower());
    _mtlNameByIndex[index] = name;
    _mtlBlocks << buildMaterial(index, name);
    return name;
}

void ObjRun::writeInstance(const Instance& instance)
{
    const aiMesh* mesh = instance.mesh;
    if (!mesh || mesh->mNumVertices == 0 || !mesh->mVertices || mesh->mNumFaces == 0)
        return;
    const std::size_t n = mesh->mNumVertices;

    const bool identity = instance.world.IsIdentity();
    aiMatrix3x3 normalMatrix(instance.world);
    const bool mirrored = !identity && normalMatrix.Determinant() < 0.0f;
    if (!identity)
    {
        normalMatrix.Inverse();
        normalMatrix.Transpose();
    }

    bool hasNormals = false;
    if (mesh->mNormals)
        for (std::size_t i = 0; i < n && !hasNormals; ++i)
            hasNormals = mesh->mNormals[i].x != 0.0f || mesh->mNormals[i].y != 0.0f || mesh->mNormals[i].z != 0.0f;
    bool hasUv = false;
    if (mesh->mTextureCoords[0])
        for (std::size_t i = 0; i < n && !hasUv; ++i)
            hasUv = mesh->mTextureCoords[0][i].x != 0.0f || mesh->mTextureCoords[0][i].y != 0.0f;
    bool hasColour = false;
    if (mesh->mColors[0])
        for (std::size_t i = 0; i < n && !hasColour; ++i)
            hasColour = !isWhiteOpaque(mesh->mColors[0][i]);

    // Each distinct position / texture coordinate / normal of the mesh once; the faces refer to them by global number.
    std::vector<std::int64_t> positionOf(n, -1), uvOf(n, -1), normalOf(n, -1);
    std::unordered_map<ValueKey, std::uint32_t, ValueKeyHash> positions, uvs, normals;
    QByteArray vText, vtText, vnText;
    vText.reserve(static_cast<qsizetype>(n) * 30);

    const auto positionIndex = [&](std::uint32_t vertex) -> std::uint32_t {
        if (positionOf[vertex] >= 0)
            return static_cast<std::uint32_t>(positionOf[vertex]);
        aiVector3D p = mesh->mVertices[vertex];
        if (!identity)
            p = instance.world * p;
        ValueKey key;
        key.v[0] = bitsOf(p.x);
        key.v[1] = bitsOf(p.y);
        key.v[2] = bitsOf(p.z);
        if (hasColour)
        {
            const aiColor4D& c = mesh->mColors[0][vertex];
            key.v[3] = bitsOf(c.r);
            key.v[4] = bitsOf(c.g);
            key.v[5] = bitsOf(c.b);
        }
        const auto found = positions.find(key);
        std::uint32_t index;
        if (found != positions.end())
            index = found->second;
        else
        {
            index = ++_vCount;
            positions.emplace(key, index);
            vText.append("v ");
            appendFloat(vText, p.x);
            vText.append(' ');
            appendFloat(vText, p.y);
            vText.append(' ');
            appendFloat(vText, p.z);
            if (hasColour)
            {
                const aiColor4D& c = mesh->mColors[0][vertex];
                vText.append(' ');
                appendFloat(vText, c.r);
                vText.append(' ');
                appendFloat(vText, c.g);
                vText.append(' ');
                appendFloat(vText, c.b);
            }
            vText.append('\n');
        }
        positionOf[vertex] = index;
        return index;
    };
    const auto uvIndex = [&](std::uint32_t vertex) -> std::uint32_t {
        if (uvOf[vertex] >= 0)
            return static_cast<std::uint32_t>(uvOf[vertex]);
        const aiVector3D& uv = mesh->mTextureCoords[0][vertex];
        ValueKey key;
        key.v[0] = bitsOf(uv.x);
        key.v[1] = bitsOf(uv.y);
        const auto found = uvs.find(key);
        std::uint32_t index;
        if (found != uvs.end())
            index = found->second;
        else
        {
            index = ++_vtCount;
            uvs.emplace(key, index);
            vtText.append("vt ");
            appendFloat(vtText, uv.x);
            vtText.append(' ');
            appendFloat(vtText, uv.y);
            vtText.append('\n');
        }
        uvOf[vertex] = index;
        return index;
    };
    const auto normalIndex = [&](std::uint32_t vertex) -> std::uint32_t {
        if (normalOf[vertex] >= 0)
            return static_cast<std::uint32_t>(normalOf[vertex]);
        aiVector3D nrm = mesh->mNormals[vertex];
        if (!identity)
        {
            nrm = normalMatrix * nrm;
            nrm.NormalizeSafe();
        }
        ValueKey key;
        key.v[0] = bitsOf(nrm.x);
        key.v[1] = bitsOf(nrm.y);
        key.v[2] = bitsOf(nrm.z);
        const auto found = normals.find(key);
        std::uint32_t index;
        if (found != normals.end())
            index = found->second;
        else
        {
            index = ++_vnCount;
            normals.emplace(key, index);
            vnText.append("vn ");
            appendFloat(vnText, nrm.x);
            vnText.append(' ');
            appendFloat(vnText, nrm.y);
            vnText.append(' ');
            appendFloat(vnText, nrm.z);
            vnText.append('\n');
        }
        normalOf[vertex] = index;
        return index;
    };

    // The faces are written first into a buffer of their own (writing them registers the values they use), then the values, then the group.
    QByteArray faceText;
    faceText.reserve(static_cast<qsizetype>(mesh->mNumFaces) * 40);
    for (unsigned int f = 0; f < mesh->mNumFaces; ++f)
    {
        const aiFace& face = mesh->mFaces[f];
        if (face.mNumIndices == 0)
            continue;
        const char* keyword = face.mNumIndices == 1 ? "p" : (face.mNumIndices == 2 ? "l" : "f");
        faceText.append(keyword);
        for (unsigned int k = 0; k < face.mNumIndices; ++k)
        {
            // A mirrored placement reverses the winding so that the faces keep facing outwards.
            const unsigned int corner = (mirrored && face.mNumIndices >= 3) ? face.mNumIndices - 1 - k : k;
            const std::uint32_t vertex = face.mIndices[corner];
            if (vertex >= n)
                continue;
            faceText.append(' ');
            appendInt(faceText, positionIndex(vertex));
            const bool withUv = hasUv && face.mNumIndices >= 3;
            const bool withNormal = hasNormals && face.mNumIndices >= 3;
            if (withUv || withNormal)
            {
                faceText.append('/');
                if (withUv)
                    appendInt(faceText, uvIndex(vertex));
                if (withNormal)
                {
                    faceText.append('/');
                    appendInt(faceText, normalIndex(vertex));
                }
            }
        }
        faceText.append('\n');
    }
    if (faceText.isEmpty())
        return;

    _chunk.append(vText);
    _chunk.append(vtText);
    _chunk.append(vnText);
    _chunk.append("g ");
    _chunk.append(oneLine(toQString(mesh->mName)).toUtf8());
    _chunk.append('\n');
    if (_withMtl)
    {
        _chunk.append("usemtl ");
        _chunk.append(materialNameFor(mesh->mMaterialIndex).toUtf8());
        _chunk.append('\n');
    }
    _chunk.append(faceText);
    _chunk.append('\n');
    ++_meshesWritten;
    flush(false);
}

bool ObjRun::writeTextureFiles(QString* error)
{
    if (_imageFileName.empty())
        return true;
    if (!_dir.mkpath(_textureFolder))
    {
        *error = QStringLiteral("cannot create the folder %1").arg(_dir.filePath(_textureFolder));
        return false;
    }
    for (const auto& entry : _imageFileName)
    {
        const GltfTextureStore::Image& image = _textures.images()[static_cast<std::size_t>(entry.first)];
        const QString target = _dir.filePath(_textureFolder + QLatin1Char('/') + entry.second);
        QFile::remove(target);
        bool good = false;
        if (!image.filePath.isEmpty())
            good = QFile::copy(image.filePath, target);
        else
        {
            QFile out(target);
            good = out.open(QIODevice::WriteOnly) && out.write(image.bytes) == image.bytes.size();
            out.close();
        }
        if (!good)
        {
            *error = QStringLiteral("cannot write the texture %1").arg(target);
            return false;
        }
    }
    return true;
}

ExportResult ObjRun::execute()
{
    if (_withMtl)
    {
        // OBJ readers ignore a colour written beside the position: colours in the vertices become coloured copies of the material.
        // The scene is the copy built for this export, which the caller deletes afterwards.
        const ObjColourBaking::Result baked = ObjColourBaking::bake(const_cast<aiScene*>(_scene));
        if (baked.meshesChanged > 0)
            qDebug().noquote() << QStringLiteral("[Export] obj: vertex colours became materials: %1 meshes recoloured or split, %2 added, %3 materials created")
                .arg(baked.meshesChanged).arg(baked.meshesAdded).arg(baked.materialsCreated);
        _session.phase("1 vertex colour baking");

        for (SceneMesh* mesh : *_request.meshes)
        {
            if (!mesh)
                continue;
            const Material material = mesh->getMaterial();
            const QString name = material.name().trimmed().isEmpty() ? mesh->getName() : material.name().trimmed();
            _materialByName.insert(name, material);
        }
    }

    _obj.setFileName(_request.outputPath);
    if (!_obj.open(QIODevice::WriteOnly | QIODevice::Truncate))
        return ExportResult::fail(QStringLiteral("cannot write %1: %2").arg(_request.outputPath, _obj.errorString()), _session.warnings());

    _chunk.append(QByteArray("# Wavefront OBJ written by ModelViewer-Qt ") + QByteArray(APP_VERSION_STRING) + "\n");
    if (_withMtl)
        _chunk.append(QStringLiteral("mtllib %1.mtl\n").arg(_stem).toUtf8());
    _chunk.append('\n');

    std::vector<Instance> instances;
    collect(_scene->mRootNode, _request.worldTransform, instances);
    for (const Instance& instance : instances)
        writeInstance(instance);
    flush(true);
    _obj.close();
    _session.phase("2 obj");

    if (_meshesWritten == 0)
        return ExportResult::fail(QStringLiteral("the scene has no mesh that can be written"), _session.warnings());

    if (_withMtl)
    {
        QFile mtl(_dir.filePath(_stem + QStringLiteral(".mtl")));
        if (!mtl.open(QIODevice::WriteOnly | QIODevice::Truncate))
            return ExportResult::fail(QStringLiteral("cannot write %1: %2").arg(mtl.fileName(), mtl.errorString()), _session.warnings());
        mtl.write(QByteArray("# Material library written by ModelViewer-Qt ") + QByteArray(APP_VERSION_STRING) + "\n\n");
        mtl.write(_mtlBlocks.join(QLatin1Char('\n')).toUtf8());
        mtl.close();

        QString error;
        if (!writeTextureFiles(&error))
            return ExportResult::fail(error, _session.warnings());
        _session.phase("3 mtl and textures");
    }
    return ExportResult::ok(_session.warnings());
}
}

ExportResult ObjWriter::write(const ExportRequest& request) const
{
    if (request.formatId != QLatin1String("obj") && request.formatId != QLatin1String("objnomtl"))
        return ExportResult::fail(QStringLiteral("ObjWriter does not write the format \"%1\"").arg(request.formatId));
    if (!request.scene || !request.scene->mRootNode)
        return ExportResult::fail(QStringLiteral("there is no scene to export"));
    if (!request.meshes)
        return ExportResult::fail(QStringLiteral("the exporter was not given the scene's meshes"));

    ExportSession session(QStringLiteral("obj"));
    ObjRun run(request, session, request.formatId == QLatin1String("obj"));
    return run.execute();
}
