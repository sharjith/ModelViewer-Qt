#include "GltfWriter.h"

#include "ExportSession.h"
#include "GltfBinaryBuffer.h"
#include "GltfMaterialWriter.h"
#include "GltfAnimationData.h"
#include "GltfCameraData.h"
#include "GltfTextureStore.h"
#include "GltfVariantData.h"
#include "PunctualLights.h"
#include "SceneMesh.h"

#include <assimp/scene.h>

#include <glm/glm.hpp>
#include <glm/gtc/constants.hpp>
#include <glm/gtc/quaternion.hpp>

#include <QByteArray>
#include <QDebug>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QSet>
#include <QUrl>
#include <QtEndian>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <functional>
#include <limits>
#include <map>
#include <unordered_map>
#include <utility>
#include <vector>

#include <config.h>

namespace
{
constexpr int kArrayBuffer = 34962;        // bufferView target: vertex attributes
constexpr int kElementArrayBuffer = 34963; // bufferView target: indices
constexpr int kComponentFloat = 5126;
constexpr int kComponentUShort = 5123;
constexpr int kComponentUInt = 5125;
constexpr unsigned int kMaxUvChannels = 4;

QJsonValue num(double value) { return QJsonValue(value); }

bool nearlyEqual(float a, float b)
{
    return std::fabs(a - b) <= 1e-5f * std::max(1.0f, std::max(std::fabs(a), std::fabs(b)));
}

bool matricesClose(const aiMatrix4x4& a, const aiMatrix4x4& b)
{
    const ai_real* pa = &a.a1;
    const ai_real* pb = &b.a1;
    for (int i = 0; i < 16; ++i)
        if (!nearlyEqual(static_cast<float>(pa[i]), static_cast<float>(pb[i])))
            return false;
    return true;
}

bool isWhiteOpaque(const aiColor4D& c)
{
    return std::fabs(c.r - 1.0f) < 1e-6f && std::fabs(c.g - 1.0f) < 1e-6f
        && std::fabs(c.b - 1.0f) < 1e-6f && std::fabs(c.a - 1.0f) < 1e-6f;
}

QString toQString(const aiString& s)
{
    return QString::fromUtf8(s.C_Str(), static_cast<int>(s.length));
}

// Assimp names a glTF node that has no name "nodes[N]" (N = its index in that file). That is a placeholder, not a name, and
// it must not be written: the importer reads "nodes[N]" as "glTF node number N" (name-based primitive-mode fallback), which is
// a different node in the new file, so re-importing the export would pair meshes with the wrong primitives.
bool isGeneratedNodeName(const QString& name)
{
    static const QRegularExpression pattern(QStringLiteral("^nodes\\[\\d+\\]$"));
    return pattern.match(name).hasMatch();
}

// The local transform of a node as glTF translation / rotation / scale; as a matrix when it cannot be split into those exactly
// (shear). Identity writes nothing, and default-valued parts are left out.
void writeNodeTransform(const aiMatrix4x4& m, QJsonObject& node)
{
    if (m.IsIdentity())
        return;

    aiVector3D scaling, position;
    aiQuaternion rotation;
    m.Decompose(scaling, rotation, position);
    const aiMatrix4x4 recomposed(scaling, rotation, position);

    const bool finite = std::isfinite(scaling.x) && std::isfinite(scaling.y) && std::isfinite(scaling.z)
        && std::isfinite(position.x) && std::isfinite(position.y) && std::isfinite(position.z)
        && std::isfinite(rotation.x) && std::isfinite(rotation.y) && std::isfinite(rotation.z) && std::isfinite(rotation.w);

    if (finite && matricesClose(m, recomposed))
    {
        if (position.x != 0.0f || position.y != 0.0f || position.z != 0.0f)
            node.insert(QStringLiteral("translation"), QJsonArray{ num(position.x), num(position.y), num(position.z) });
        if (rotation.x != 0.0f || rotation.y != 0.0f || rotation.z != 0.0f || rotation.w != 1.0f)
            node.insert(QStringLiteral("rotation"), QJsonArray{ num(rotation.x), num(rotation.y), num(rotation.z), num(rotation.w) });
        if (scaling.x != 1.0f || scaling.y != 1.0f || scaling.z != 1.0f)
            node.insert(QStringLiteral("scale"), QJsonArray{ num(scaling.x), num(scaling.y), num(scaling.z) });
        return;
    }

    // glTF matrices are column-major; aiMatrix4x4 is row-major.
    node.insert(QStringLiteral("matrix"), QJsonArray{
        num(m.a1), num(m.b1), num(m.c1), num(m.d1),
        num(m.a2), num(m.b2), num(m.c2), num(m.d2),
        num(m.a3), num(m.b3), num(m.c3), num(m.d3),
        num(m.a4), num(m.b4), num(m.c4), num(m.d4) });
}

// The transform of a node after it has been scaled uniformly by s in the space it is placed in (S * M): translation and
// orientation scale together, which is what changing the unit of everything below the node requires.
aiMatrix4x4 scaledPlacement(const aiMatrix4x4& m, double s)
{
    const float f = static_cast<float>(s);
    aiMatrix4x4 out = m;
    out.a1 *= f; out.a2 *= f; out.a3 *= f; out.a4 *= f;
    out.b1 *= f; out.b2 *= f; out.b3 *= f; out.b4 *= f;
    out.c1 *= f; out.c2 *= f; out.c3 *= f; out.c4 *= f;
    return out;
}

// Builds the JSON tables and the binary buffer of one glTF file from an aiScene.
class GltfBuilder
{
public:
    // sceneMeshes: the SceneMesh of every aiMesh (same order), which the materials are read from; may be null (no materials).
    // metresPerSceneUnit: per child of the scene's root node, 0 = unit unknown (see ExportRequest).
    // settings: the lights, cameras and material variants of the scene (may be null: none are written).
    GltfBuilder(const aiScene* scene, const std::vector<SceneMesh*>* sceneMeshes, const std::vector<double>* metresPerSceneUnit,
                const AssImpMeshExporter::ExportSettings* settings, ExportSession& session)
        : _scene(scene), _sceneMeshes(sceneMeshes), _metresPerSceneUnit(metresPerSceneUnit), _settings(settings), _session(session),
          _textures(session), _materialWriter(_textures, session, _extensionsUsed)
    {
    }

    // The rotation that turns the scene's up axis into glTF's Y: written as one node above all the roots (nodes, lights, cameras).
    void setWorldTransform(const aiMatrix4x4& transform) { _worldTransform = transform; }

    // Creates every node / mesh / accessor / material; afterwards the JSON object and the binary buffer are ready.
    void build();

    // Writes the images: into the binary buffer (GLB) or as files next to the .gltf. Call after build(), before json().
    // Returns false (and sets `error`) when a file cannot be written.
    bool finishImages(bool glb, const QString& outputPath, QString* error);

    // The glTF JSON object; `binaryUri` is the .bin file name for .gltf output, empty for GLB.
    QJsonObject json(const QString& binaryUri) const;

    const GltfBinaryBuffer& binary() const { return _bin; }
    std::size_t meshCount() const { return _meshes.size(); }
    std::size_t nodeCount() const { return _nodes.size(); }
    std::size_t skippedMeshCount() const { return _skippedMeshes; }

private:
    struct CachedPrimitive
    {
        bool valid = false;
        QJsonObject json;
    };

    int addBufferView(std::size_t byteOffset, std::size_t byteLength, int target);
    int addAccessor(int bufferView, int componentType, std::size_t count, const char* type,
                    const std::vector<double>* minValues, const std::vector<double>* maxValues);
    int addFloatAttribute(const std::vector<float>& values, std::size_t count, int components, const char* type, bool withBounds);
    // The glTF material index for an aiMesh (-1: none) and the texture-coordinate sets its textures read.
    int materialFor(unsigned int meshIndex, unsigned int* uvMask);
    // The material of a mesh that has KHR_materials_variants: its own (default) material, the variant materials, and the mappings of
    // variants to them. False when the mesh has no variants or variants are not exported (use materialFor()).
    bool variantMaterialsFor(unsigned int meshIndex, int* materialIndex, unsigned int* uvMask, bool* needsTangents, QJsonArray* mappings);
    void addLights();
    void addCameras();
    void wrapRootsInWorldTransform();
    double unitScaleForExtras() const;
    void collectNodeNames(const aiNode* node);
    // Animation data (an accessor without a buffer view target: it is not vertex data).
    int addAnimationAccessor(const std::vector<float>& values, std::size_t count, const char* type, bool withBounds);
    void finishSkins();
    void addAnimations();
    void addPointerAnimations();
    bool primitiveFor(unsigned int meshIndex, QJsonObject& out);
    int meshFor(const aiNode* node);
    int addNode(const aiNode* node, double scale = 1.0);

    const aiScene* _scene;
    const std::vector<SceneMesh*>* _sceneMeshes;
    const std::vector<double>* _metresPerSceneUnit;
    const AssImpMeshExporter::ExportSettings* _settings;
    ExportSession& _session;
    GltfBinaryBuffer _bin;
    GltfTextureStore _textures;
    QSet<QString> _extensionsUsed;
    GltfMaterialWriter _materialWriter;
    QJsonArray _materialsJson;
    QJsonArray _imagesJson;
    std::unordered_map<unsigned int, int> _materialByIndex;        // aiMesh::mMaterialIndex -> glTF material (-1: none)
    std::unordered_map<unsigned int, unsigned int> _uvMaskByMaterial;
    std::unordered_map<unsigned int, bool> _tangentsByMaterial;     // aiMesh::mMaterialIndex -> the material reads a tangent space
    std::map<std::pair<QString, int>, int> _variantMaterialByKey;   // (source file, variant material key) -> glTF material
    std::map<int, unsigned int> _uvMaskByGltfMaterial;              // glTF material -> texture-coordinate sets its textures read
    std::map<int, bool> _tangentsByGltfMaterial;                    // glTF material -> it reads a tangent space
    QHash<QString, int> _nodeIndexByAiName;                         // aiNode name -> first glTF node of that name
    QJsonArray _lightsJson;                                         // KHR_lights_punctual definitions
    QJsonArray _camerasJson;
    bool _variantsWritten = false;
    QSet<QString> _allAiNodeNames;                                  // every node name of the scene (a joint must be one of them)
    QHash<int, unsigned int> _skinMeshByNode;                       // glTF node -> the aiMesh whose bones its skin is made of
    std::map<QStringList, int> _skinByJoints;                       // joint names -> glTF skin
    std::unordered_map<unsigned int, std::vector<float>> _morphWeightsByMesh;  // aiMesh -> default weights of its morph targets
    QJsonArray _skinsJson;
    QJsonArray _animationsJson;
    QJsonArray _bufferViews;
    QJsonArray _accessors;
    std::vector<QJsonObject> _meshes;
    std::vector<QJsonObject> _nodes;
    std::vector<int> _sceneRoots;
    aiMatrix4x4 _worldTransform;
    std::unordered_map<unsigned int, CachedPrimitive> _primitiveCache;
    std::map<std::vector<unsigned int>, int> _meshCache;
    std::vector<float> _scratch;
    std::size_t _skippedMeshes = 0;
};

int GltfBuilder::addBufferView(std::size_t byteOffset, std::size_t byteLength, int target)
{
    QJsonObject view;
    view.insert(QStringLiteral("buffer"), num(0));
    view.insert(QStringLiteral("byteOffset"), num(static_cast<double>(byteOffset)));
    view.insert(QStringLiteral("byteLength"), num(static_cast<double>(byteLength)));
    if (target != 0) // image data has no target
        view.insert(QStringLiteral("target"), num(target));
    _bufferViews.append(view);
    return _bufferViews.size() - 1;
}

int GltfBuilder::materialFor(unsigned int meshIndex, unsigned int* uvMask)
{
    *uvMask = 0;
    const aiMesh* mesh = _scene->mMeshes[meshIndex];
    if (!_sceneMeshes || _sceneMeshes->size() != _scene->mNumMeshes || mesh->mMaterialIndex >= _scene->mNumMaterials)
        return -1;

    const unsigned int key = mesh->mMaterialIndex;
    const auto known = _materialByIndex.find(key);
    if (known != _materialByIndex.end())
    {
        *uvMask = _uvMaskByMaterial[key];
        return known->second;
    }

    // The scene builder shares one aiMaterial between meshes with the same material: the first mesh that uses it is the source.
    const SceneMesh* source = (*_sceneMeshes)[meshIndex];
    if (!source)
    {
        _materialByIndex[key] = -1;
        return -1;
    }
    const Material material = source->getMaterial();
    _uvMaskByMaterial[key] = GltfMaterialWriter::usedUvChannels(material);
    _tangentsByMaterial[key] = GltfMaterialWriter::needsTangents(material);
    *uvMask = _uvMaskByMaterial[key];

    QString fallbackName;
    if (_scene->mMaterials[key])
    {
        aiString aiName;
        if (_scene->mMaterials[key]->Get(AI_MATKEY_NAME, aiName) == aiReturn_SUCCESS)
            fallbackName = toQString(aiName);
    }
    _materialsJson.append(_materialWriter.build(material, fallbackName));
    const int index = _materialsJson.size() - 1;
    _materialByIndex[key] = index;
    return index;
}

bool GltfBuilder::variantMaterialsFor(unsigned int meshIndex, int* materialIndex, unsigned int* uvMask, bool* needsTangents, QJsonArray* mappings)
{
    if (!_settings || _settings->variantNames.isEmpty() || !_sceneMeshes || _sceneMeshes->size() != _scene->mNumMeshes)
        return false;
    const SceneMesh* source = (*_sceneMeshes)[meshIndex];
    if (!source || !source->hasVariants() || source->variantMappings().isEmpty())
        return false;

    const QString file = source->getSourceFile();
    const int defaultKey = source->getOriginalMaterialIndex();
    // The mesh's runtime material follows the variant that is selected in the viewer; the file's own default material is the one the
    // primitive keeps, so a variant selection in the viewer is not baked into the export.
    const Material defaultMaterial = source->materialForVariant(-1) ? *source->materialForVariant(-1) : source->getMaterial();

    *uvMask = 0;
    *needsTangents = false;
    const auto glTFMaterial = [&](int key, const Material& material) -> int {
        const std::pair<QString, int> id(file, key);
        const auto known = _variantMaterialByKey.find(id);
        if (known != _variantMaterialByKey.end())
            return known->second;
        _materialsJson.append(_materialWriter.build(material, QString()));
        const int index = _materialsJson.size() - 1;
        _variantMaterialByKey[id] = index;
        _uvMaskByGltfMaterial[index] = GltfMaterialWriter::usedUvChannels(material);
        _tangentsByGltfMaterial[index] = GltfMaterialWriter::needsTangents(material);
        return index;
    };

    *materialIndex = glTFMaterial(defaultKey, defaultMaterial);
    *uvMask |= _uvMaskByGltfMaterial[*materialIndex];
    *needsTangents = *needsTangents || _tangentsByGltfMaterial[*materialIndex];

    const QMap<int, Material>& variantMaterials = source->allVariantMaterials();
    for (const GltfVariantMapping& mapping : source->variantMappings())
    {
        int index = -1;
        if (mapping.materialIndex == defaultKey)
            index = *materialIndex;
        else if (variantMaterials.contains(mapping.materialIndex))
            index = glTFMaterial(mapping.materialIndex, variantMaterials.value(mapping.materialIndex));
        if (index < 0)
        {
            _session.warn(QStringLiteral("mesh \"%1\": a material variant refers to material %2, which was not found; the mapping is left out")
                .arg(source->getName()).arg(mapping.materialIndex));
            continue;
        }
        *uvMask |= _uvMaskByGltfMaterial[index];
        *needsTangents = *needsTangents || _tangentsByGltfMaterial[index];

        QJsonArray variants;
        for (const int variant : mapping.variantIndices)
            variants.append(variant);
        QJsonObject entry;
        entry.insert(QStringLiteral("material"), index);
        entry.insert(QStringLiteral("variants"), variants);
        mappings->append(entry);
    }
    return true;
}

// Lights and cameras are written in the unit of the first exported file that has a known one (the scene hands them over without
// saying which file they belong to), or unscaled when none has.
double GltfBuilder::unitScaleForExtras() const
{
    if (_metresPerSceneUnit)
        for (const double scale : *_metresPerSceneUnit)
            if (scale > 0.0)
                return scale;
    return 1.0;
}

void GltfBuilder::addLights()
{
    if (!_settings || _settings->lights.empty())
        return;
    const double unit = unitScaleForExtras();

    for (std::size_t i = 0; i < _settings->lights.size(); ++i)
    {
        const GPULight& light = _settings->lights[i];
        QString type;
        const LightType lightType = static_cast<LightType>(light.type);
        if (lightType == LightType::Directional) type = QStringLiteral("directional");
        else if (lightType == LightType::Point) type = QStringLiteral("point");
        else if (lightType == LightType::Spot) type = QStringLiteral("spot");
        else
        {
            _session.warn(QStringLiteral("light %1 has an unknown type (%2) and was left out").arg(i).arg(light.type));
            continue;
        }

        const QString name = (static_cast<qsizetype>(i) < _settings->lightNames.size() && !_settings->lightNames[static_cast<qsizetype>(i)].isEmpty())
            ? _settings->lightNames[static_cast<qsizetype>(i)] : QStringLiteral("light_%1").arg(i);

        QJsonObject definition;
        definition.insert(QStringLiteral("type"), type);
        definition.insert(QStringLiteral("name"), name);
        definition.insert(QStringLiteral("intensity"), static_cast<double>(light.intensity));
        if (std::fabs(light.color.x - 1.0f) > 0.001f || std::fabs(light.color.y - 1.0f) > 0.001f || std::fabs(light.color.z - 1.0f) > 0.001f)
            definition.insert(QStringLiteral("color"), QJsonArray{ static_cast<double>(light.color.x), static_cast<double>(light.color.y), static_cast<double>(light.color.z) });
        if (lightType != LightType::Directional && light.range > 0.0f)
            definition.insert(QStringLiteral("range"), static_cast<double>(light.range) * unit);
        if (lightType == LightType::Spot)
        {
            QJsonObject spot;
            spot.insert(QStringLiteral("innerConeAngle"), static_cast<double>(std::acos(glm::clamp(light.innerConeCos, -1.0f, 1.0f))));
            spot.insert(QStringLiteral("outerConeAngle"), static_cast<double>(std::acos(glm::clamp(light.outerConeCos, -1.0f, 1.0f))));
            definition.insert(QStringLiteral("spot"), spot);
        }
        const int lightIndex = _lightsJson.size();
        _lightsJson.append(definition);

        // A light lives on a node: the position is the translation and the direction the rotation away from glTF's -Z.
        QJsonObject node;
        node.insert(QStringLiteral("name"), name);
        node.insert(QStringLiteral("translation"), QJsonArray{ static_cast<double>(light.position.x) * unit, static_cast<double>(light.position.y) * unit,
                                                                 static_cast<double>(light.position.z) * unit });
        const glm::vec3 defaultDirection(0.0f, 0.0f, -1.0f);
        const glm::vec3 direction = glm::normalize(light.direction);
        const float dot = glm::dot(defaultDirection, direction);
        glm::quat rotation;
        if (dot >= 1.0f - 1e-6f)
            rotation = glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
        else if (dot <= -1.0f + 1e-6f)
            rotation = glm::angleAxis(glm::pi<float>(), glm::vec3(1.0f, 0.0f, 0.0f));
        else
            rotation = glm::angleAxis(std::acos(dot), glm::normalize(glm::cross(defaultDirection, direction)));
        if (rotation.x != 0.0f || rotation.y != 0.0f || rotation.z != 0.0f || rotation.w != 1.0f)
            node.insert(QStringLiteral("rotation"), QJsonArray{ static_cast<double>(rotation.x), static_cast<double>(rotation.y),
                                                                  static_cast<double>(rotation.z), static_cast<double>(rotation.w) });
        QJsonObject reference;
        reference.insert(QStringLiteral("light"), lightIndex);
        QJsonObject extensions;
        extensions.insert(QStringLiteral("KHR_lights_punctual"), reference);
        node.insert(QStringLiteral("extensions"), extensions);

        _nodes.push_back(node);
        _sceneRoots.push_back(static_cast<int>(_nodes.size()) - 1);
    }
    if (!_lightsJson.isEmpty())
        _extensionsUsed.insert(QStringLiteral("KHR_lights_punctual"));
}

void GltfBuilder::addCameras()
{
    if (!_settings || _settings->cameras.isEmpty())
        return;
    const double unit = unitScaleForExtras();

    for (const GltfCameraEntry& camera : _settings->cameras)
    {
        const QString name = camera.name.isEmpty() ? camera.nodeName : camera.name;
        QJsonObject definition;
        if (!name.isEmpty())
            definition.insert(QStringLiteral("name"), name);
        if (camera.type == GltfCameraType::Perspective)
        {
            definition.insert(QStringLiteral("type"), QStringLiteral("perspective"));
            QJsonObject perspective;
            perspective.insert(QStringLiteral("yfov"), static_cast<double>(camera.fovYRadians));
            perspective.insert(QStringLiteral("znear"), static_cast<double>(camera.zNear) * unit);
            if (camera.zFar > 0.0f && camera.zFar < 1e38f)
                perspective.insert(QStringLiteral("zfar"), static_cast<double>(camera.zFar) * unit);
            definition.insert(QStringLiteral("perspective"), perspective); // the aspect ratio is left out: the viewer takes it from its window
        }
        else
        {
            definition.insert(QStringLiteral("type"), QStringLiteral("orthographic"));
            QJsonObject orthographic;
            orthographic.insert(QStringLiteral("xmag"), static_cast<double>(camera.xMag) * unit);
            orthographic.insert(QStringLiteral("ymag"), static_cast<double>(camera.yMag) * unit);
            orthographic.insert(QStringLiteral("znear"), static_cast<double>(camera.zNear) * unit);
            orthographic.insert(QStringLiteral("zfar"), static_cast<double>(camera.zFar) * unit);
            definition.insert(QStringLiteral("orthographic"), orthographic);
        }

        // A camera captured from the viewport has no node of its own: it gets a new root node from its pose. An imported camera is
        // wired to the node that hosted it.
        int hostNode = -1;
        if (!camera.needsNewNode)
        {
            const QString target = camera.nodeName.isEmpty() ? camera.name : camera.nodeName;
            const auto found = _nodeIndexByAiName.constFind(target);
            if (found != _nodeIndexByAiName.constEnd() && !_nodes[static_cast<std::size_t>(found.value())].contains(QStringLiteral("camera")))
                hostNode = found.value();
            else if (found == _nodeIndexByAiName.constEnd())
            {
                _session.warn(QStringLiteral("camera \"%1\": its node \"%2\" is not in the exported hierarchy; the camera was left out").arg(name, target));
                continue;
            }
        }

        const int cameraIndex = _camerasJson.size();
        _camerasJson.append(definition);

        if (hostNode >= 0)
        {
            _nodes[static_cast<std::size_t>(hostNode)].insert(QStringLiteral("camera"), cameraIndex);
            continue;
        }

        const glm::vec3 direction = glm::normalize(glm::vec3(camera.worldDirection.x(), camera.worldDirection.y(), camera.worldDirection.z()));
        glm::vec3 up(camera.worldUp.x(), camera.worldUp.y(), camera.worldUp.z());
        const glm::vec3 right = glm::normalize(glm::cross(direction, up));
        up = glm::normalize(glm::cross(right, direction));
        const glm::quat rotation = glm::quat_cast(glm::mat3(right, up, -direction)); // a glTF camera looks down -Z with +Y up

        QJsonObject node;
        if (!name.isEmpty())
            node.insert(QStringLiteral("name"), name);
        node.insert(QStringLiteral("camera"), cameraIndex);
        node.insert(QStringLiteral("translation"), QJsonArray{ static_cast<double>(camera.worldPosition.x()) * unit,
                                                                 static_cast<double>(camera.worldPosition.y()) * unit,
                                                                 static_cast<double>(camera.worldPosition.z()) * unit });
        node.insert(QStringLiteral("rotation"), QJsonArray{ static_cast<double>(rotation.x), static_cast<double>(rotation.y),
                                                              static_cast<double>(rotation.z), static_cast<double>(rotation.w) });
        _nodes.push_back(node);
        _sceneRoots.push_back(static_cast<int>(_nodes.size()) - 1);
    }
}

void GltfBuilder::collectNodeNames(const aiNode* node)
{
    if (!node)
        return;
    const QString name = toQString(node->mName);
    if (!name.isEmpty())
        _allAiNodeNames.insert(name);
    for (unsigned int i = 0; i < node->mNumChildren; ++i)
        collectNodeNames(node->mChildren[i]);
}

int GltfBuilder::addAnimationAccessor(const std::vector<float>& values, std::size_t count, const char* type, bool withBounds)
{
    const std::size_t bytes = values.size() * sizeof(float);
    const int view = addBufferView(_bin.append(values.data(), bytes), bytes, 0); // no target: not vertex data
    if (!withBounds || count == 0)
        return addAccessor(view, kComponentFloat, count, type, nullptr, nullptr);
    const std::size_t components = values.size() / count;
    std::vector<double> lo(components, std::numeric_limits<double>::infinity());
    std::vector<double> hi(components, -std::numeric_limits<double>::infinity());
    for (std::size_t i = 0; i < count; ++i)
        for (std::size_t c = 0; c < components; ++c)
        {
            lo[c] = std::min(lo[c], static_cast<double>(values[i * components + c]));
            hi[c] = std::max(hi[c], static_cast<double>(values[i * components + c]));
        }
    return addAccessor(view, kComponentFloat, count, type, &lo, &hi);
}

// Skins: one per distinct joint list. The joints are glTF nodes (found by the bone's name), the inverse bind matrices are written
// column-major. A joint's parent chain and the mesh node stay under the same file node, so a unit scale put on that node cancels out
// of the skinning and needs no change here.
void GltfBuilder::finishSkins()
{
    for (auto it = _skinMeshByNode.constBegin(); it != _skinMeshByNode.constEnd(); ++it)
    {
        const aiMesh* mesh = _scene->mMeshes[it.value()];
        QStringList names;
        for (unsigned int b = 0; b < mesh->mNumBones; ++b)
            names.append(toQString(mesh->mBones[b]->mName));

        int skinIndex = -1;
        const auto known = _skinByJoints.find(names);
        if (known != _skinByJoints.end())
            skinIndex = known->second;
        else
        {
            QJsonArray joints;
            std::vector<float> inverseBind;
            inverseBind.reserve(names.size() * 16);
            for (unsigned int b = 0; b < mesh->mNumBones; ++b)
            {
                joints.append(_nodeIndexByAiName.value(names[static_cast<int>(b)], 0));
                const aiMatrix4x4& m = mesh->mBones[b]->mOffsetMatrix;
                const float column[16] = { m.a1, m.b1, m.c1, m.d1, m.a2, m.b2, m.c2, m.d2, m.a3, m.b3, m.c3, m.d3, m.a4, m.b4, m.c4, m.d4 };
                inverseBind.insert(inverseBind.end(), column, column + 16);
            }
            QJsonObject skin;
            skin.insert(QStringLiteral("joints"), joints);
            skin.insert(QStringLiteral("inverseBindMatrices"), num(addAnimationAccessor(inverseBind, names.size(), "MAT4", false)));
            _skinsJson.append(skin);
            skinIndex = _skinsJson.size() - 1;
            _skinByJoints[names] = skinIndex;
        }
        _nodes[static_cast<std::size_t>(it.key())].insert(QStringLiteral("skin"), skinIndex);
    }
}

// Animations from the scene's aiAnimation list: node translation / rotation / scale channels and morph weights, all LINEAR (the
// viewer interpolates linearly and keeps no other mode). The scene builder fills a channel type a node does not animate with one key
// at time 0 holding the node's own value; such a key is not an animation and is not written.
void GltfBuilder::addAnimations()
{
    const auto base = [&](int node, const char* key, std::array<float, 4> fallback) {
        std::array<float, 4> out = fallback;
        const QJsonArray values = _nodes[static_cast<std::size_t>(node)].value(QString::fromLatin1(key)).toArray();
        for (int i = 0; i < values.size() && i < 4; ++i)
            out[static_cast<std::size_t>(i)] = static_cast<float>(values[i].toDouble());
        return out;
    };

    for (unsigned int ai = 0; ai < _scene->mNumAnimations; ++ai)
    {
        const aiAnimation* animation = _scene->mAnimations[ai];
        if (!animation)
            continue;
        const double ticksPerSecond = animation->mTicksPerSecond > 0.0 ? animation->mTicksPerSecond : 25.0;
        QJsonArray samplers;
        QJsonArray channels;

        const auto addChannel = [&](int node, const char* path, const std::vector<float>& times, const std::vector<float>& values, const char* type) {
            QJsonObject sampler;
            sampler.insert(QStringLiteral("input"), num(addAnimationAccessor(times, times.size(), "SCALAR", true)));
            sampler.insert(QStringLiteral("output"), num(addAnimationAccessor(values, std::string(type) == "SCALAR" ? values.size() : times.size(), type, false)));
            samplers.append(sampler);
            QJsonObject target;
            target.insert(QStringLiteral("node"), num(node));
            target.insert(QStringLiteral("path"), QString::fromLatin1(path));
            QJsonObject channel;
            channel.insert(QStringLiteral("sampler"), num(samplers.size() - 1));
            channel.insert(QStringLiteral("target"), target);
            channels.append(channel);
        };

        for (unsigned int ci = 0; ci < animation->mNumChannels; ++ci)
        {
            const aiNodeAnim* channel = animation->mChannels[ci];
            if (!channel)
                continue;
            const QString name = toQString(channel->mNodeName);
            const auto found = _nodeIndexByAiName.constFind(name);
            if (found == _nodeIndexByAiName.constEnd())
            {
                _session.warn(QStringLiteral("animation \"%1\": its node \"%2\" is not in the exported hierarchy; the channel was left out")
                    .arg(toQString(animation->mName), name));
                continue;
            }
            const int node = found.value();
            if (_nodes[static_cast<std::size_t>(node)].contains(QStringLiteral("matrix")))
            {
                _session.warn(QStringLiteral("animation \"%1\": node \"%2\" has a matrix (skew), which cannot be animated; the channel was left out")
                    .arg(toQString(animation->mName), name));
                continue;
            }

            // The scene builder gives a node that animates only some of translation / rotation / scale a one-key channel for each of the
            // others (the Assimp writer needed them). Next to a channel with several keys such a channel is filler, whatever value it
            // holds; a node whose channels all have one key is a static pose and is written as it is.
            const bool realAnimation = std::max({ channel->mNumPositionKeys, channel->mNumRotationKeys, channel->mNumScalingKeys }) > 1;

            // Times strictly increasing, from ticks to seconds.
            const auto secondsOf = [&](double ticks) { return static_cast<float>(ticks / ticksPerSecond); };
            const auto closeTo = [](float a, float b) { return std::fabs(a - b) < 1e-5f; };

            if (channel->mNumPositionKeys > 0)
            {
                std::vector<float> times, values;
                for (unsigned int k = 0; k < channel->mNumPositionKeys; ++k)
                {
                    const float t = secondsOf(channel->mPositionKeys[k].mTime);
                    if (!times.empty() && t <= times.back())
                        continue;
                    times.push_back(t);
                    values.push_back(channel->mPositionKeys[k].mValue.x);
                    values.push_back(channel->mPositionKeys[k].mValue.y);
                    values.push_back(channel->mPositionKeys[k].mValue.z);
                }
                const auto b = base(node, "translation", { 0.0f, 0.0f, 0.0f, 0.0f });
                const bool placeholder = times.size() == 1 && (realAnimation || (times[0] == 0.0f && closeTo(values[0], b[0]) && closeTo(values[1], b[1]) && closeTo(values[2], b[2])));
                if (!times.empty() && !placeholder)
                    addChannel(node, "translation", times, values, "VEC3");
            }
            if (channel->mNumRotationKeys > 0)
            {
                std::vector<float> times, values;
                for (unsigned int k = 0; k < channel->mNumRotationKeys; ++k)
                {
                    const float t = secondsOf(channel->mRotationKeys[k].mTime);
                    if (!times.empty() && t <= times.back())
                        continue;
                    aiQuaternion q = channel->mRotationKeys[k].mValue; // (w, x, y, z)
                    q.Normalize();
                    times.push_back(t);
                    values.push_back(q.x);
                    values.push_back(q.y);
                    values.push_back(q.z);
                    values.push_back(q.w);
                }
                const auto b = base(node, "rotation", { 0.0f, 0.0f, 0.0f, 1.0f });
                const bool placeholder = times.size() == 1 && (realAnimation || (times[0] == 0.0f && closeTo(values[0], b[0]) && closeTo(values[1], b[1]) && closeTo(values[2], b[2]) && closeTo(values[3], b[3])));
                if (!times.empty() && !placeholder)
                    addChannel(node, "rotation", times, values, "VEC4");
            }
            if (channel->mNumScalingKeys > 0)
            {
                std::vector<float> times, values;
                for (unsigned int k = 0; k < channel->mNumScalingKeys; ++k)
                {
                    const float t = secondsOf(channel->mScalingKeys[k].mTime);
                    if (!times.empty() && t <= times.back())
                        continue;
                    times.push_back(t);
                    values.push_back(channel->mScalingKeys[k].mValue.x);
                    values.push_back(channel->mScalingKeys[k].mValue.y);
                    values.push_back(channel->mScalingKeys[k].mValue.z);
                }
                const auto b = base(node, "scale", { 1.0f, 1.0f, 1.0f, 0.0f });
                const bool placeholder = times.size() == 1 && (realAnimation || (times[0] == 0.0f && closeTo(values[0], b[0]) && closeTo(values[1], b[1]) && closeTo(values[2], b[2])));
                if (!times.empty() && !placeholder)
                    addChannel(node, "scale", times, values, "VEC3");
            }
        }

        // Morph target weights: one output value per target and key.
        for (unsigned int mi = 0; mi < animation->mNumMorphMeshChannels; ++mi)
        {
            const aiMeshMorphAnim* channel = animation->mMorphMeshChannels[mi];
            if (!channel || channel->mNumKeys == 0 || !channel->mKeys)
                continue;
            const QString name = toQString(channel->mName);
            const auto found = _nodeIndexByAiName.constFind(name);
            if (found == _nodeIndexByAiName.constEnd())
            {
                _session.warn(QStringLiteral("animation \"%1\": the morph target node \"%2\" is not in the exported hierarchy; the channel was left out")
                    .arg(toQString(animation->mName), name));
                continue;
            }
            const unsigned int targets = channel->mKeys[0].mNumValuesAndWeights;
            std::vector<float> times, values;
            for (unsigned int k = 0; k < channel->mNumKeys; ++k)
            {
                const aiMeshMorphKey& key = channel->mKeys[k];
                const float t = static_cast<float>(key.mTime / ticksPerSecond);
                if ((!times.empty() && t <= times.back()) || key.mNumValuesAndWeights != targets)
                    continue;
                times.push_back(t);
                for (unsigned int w = 0; w < targets; ++w)
                    values.push_back(static_cast<float>(key.mWeights[w]));
            }
            if (times.empty() || targets == 0)
                continue;

            std::vector<int> carriers;
            const std::function<void(int)> collect = [&](int node) {
                const QJsonObject& object = _nodes[static_cast<std::size_t>(node)];
                if (object.contains(QStringLiteral("mesh")))
                {
                    const int meshIndex = object.value(QStringLiteral("mesh")).toInt(-1);
                    if (meshIndex >= 0 && static_cast<std::size_t>(meshIndex) < _meshes.size())
                    {
                        const QJsonArray primitives = _meshes[static_cast<std::size_t>(meshIndex)].value(QStringLiteral("primitives")).toArray();
                        if (!primitives.isEmpty() && primitives[0].toObject().value(QStringLiteral("targets")).toArray().size() == static_cast<int>(targets))
                            carriers.push_back(node);
                    }
                    return;
                }
                for (const QJsonValue& child : object.value(QStringLiteral("children")).toArray())
                    collect(child.toInt());
            };
            collect(found.value());
            if (carriers.empty())
            {
                _session.warn(QStringLiteral("animation \"%1\": no mesh with %2 morph targets under node \"%3\"; the weights channel was left out")
                    .arg(toQString(animation->mName)).arg(targets).arg(name));
                continue;
            }
            for (const int carrier : carriers)
                addChannel(carrier, "weights", times, values, "SCALAR");
        }

        if (channels.isEmpty())
            continue;
        QJsonObject out;
        const QString name = toQString(animation->mName);
        if (!name.isEmpty())
            out.insert(QStringLiteral("name"), name);
        out.insert(QStringLiteral("samplers"), samplers);
        out.insert(QStringLiteral("channels"), channels);
        _animationsJson.append(out);
    }
}

namespace
{
// The path, inside a glTF material, of the texture info a texture-transform pointer animation targets.
QString textureSlotPath(GltfAnimationTextureTarget target)
{
    switch (target)
    {
    case GltfAnimationTextureTarget::Albedo: return QStringLiteral("pbrMetallicRoughness/baseColorTexture");
    case GltfAnimationTextureTarget::MetallicRoughness: return QStringLiteral("pbrMetallicRoughness/metallicRoughnessTexture");
    case GltfAnimationTextureTarget::Normal: return QStringLiteral("normalTexture");
    case GltfAnimationTextureTarget::Occlusion: return QStringLiteral("occlusionTexture");
    case GltfAnimationTextureTarget::Emissive: return QStringLiteral("emissiveTexture");
    case GltfAnimationTextureTarget::Transmission: return QStringLiteral("extensions/KHR_materials_transmission/transmissionTexture");
    case GltfAnimationTextureTarget::Thickness: return QStringLiteral("extensions/KHR_materials_volume/thicknessTexture");
    case GltfAnimationTextureTarget::SheenColor: return QStringLiteral("extensions/KHR_materials_sheen/sheenColorTexture");
    case GltfAnimationTextureTarget::SheenRoughness: return QStringLiteral("extensions/KHR_materials_sheen/sheenRoughnessTexture");
    case GltfAnimationTextureTarget::Clearcoat: return QStringLiteral("extensions/KHR_materials_clearcoat/clearcoatTexture");
    case GltfAnimationTextureTarget::ClearcoatRoughness: return QStringLiteral("extensions/KHR_materials_clearcoat/clearcoatRoughnessTexture");
    case GltfAnimationTextureTarget::ClearcoatNormal: return QStringLiteral("extensions/KHR_materials_clearcoat/clearcoatNormalTexture");
    case GltfAnimationTextureTarget::Iridescence: return QStringLiteral("extensions/KHR_materials_iridescence/iridescenceTexture");
    case GltfAnimationTextureTarget::IridescenceThickness: return QStringLiteral("extensions/KHR_materials_iridescence/iridescenceThicknessTexture");
    case GltfAnimationTextureTarget::SpecularFactor: return QStringLiteral("extensions/KHR_materials_specular/specularTexture");
    case GltfAnimationTextureTarget::SpecularColor: return QStringLiteral("extensions/KHR_materials_specular/specularColorTexture");
    case GltfAnimationTextureTarget::Anisotropy: return QStringLiteral("extensions/KHR_materials_anisotropy/anisotropyTexture");
    case GltfAnimationTextureTarget::DiffuseTransmission: return QStringLiteral("extensions/KHR_materials_diffuse_transmission/diffuseTransmissionTexture");
    case GltfAnimationTextureTarget::DiffuseTransmissionColor: return QStringLiteral("extensions/KHR_materials_diffuse_transmission/diffuseTransmissionColorTexture");
    case GltfAnimationTextureTarget::Diffuse: return QStringLiteral("extensions/KHR_materials_pbrSpecularGlossiness/diffuseTexture");
    case GltfAnimationTextureTarget::SpecularGlossiness: return QStringLiteral("extensions/KHR_materials_pbrSpecularGlossiness/specularGlossinessTexture");
    default: return QString();
    }
}

// Makes sure the texture info at `path` (segments of the material object) carries a KHR_texture_transform object, which an animation of
// its offset, scale or rotation needs to exist. Returns false when the material has no texture there.
bool ensureTextureTransform(QJsonObject& object, const QStringList& path, int depth)
{
    if (depth == path.size())
    {
        if (!object.contains(QStringLiteral("index")))
            return false;
        QJsonObject extensions = object.value(QStringLiteral("extensions")).toObject();
        if (!extensions.contains(QStringLiteral("KHR_texture_transform")))
            extensions.insert(QStringLiteral("KHR_texture_transform"), QJsonObject());
        object.insert(QStringLiteral("extensions"), extensions);
        return true;
    }
    const QString key = path[depth];
    if (!object.contains(key))
        return false;
    QJsonObject child = object.value(key).toObject();
    if (!ensureTextureTransform(child, path, depth + 1))
        return false;
    object.insert(key, child);
    return true;
}
}

// KHR_animation_pointer channels (texture transform of a material's texture, a base colour) and KHR_node_visibility, from the animation
// data of the loaded files. A pointer channel belongs to a clip: it joins the animation of that name written before, or becomes one.
void GltfBuilder::addPointerAnimations()
{
    if (!_settings || _settings->animationDataList.isEmpty())
        return;

    for (const GltfAnimationData& data : _settings->animationDataList)
    {
        // Default visibility of the nodes the file hides (and of every node a visibility animation switches).
        QSet<QString> animatedNodes;
        for (const GltfAnimationClip& clip : data.clips)
            for (const GltfAnimationChannel& channel : clip.channels)
                if (channel.targetPath == GltfAnimationTargetPath::Pointer && channel.pointerProperty == GltfAnimationPointerProperty::Visibility)
                    animatedNodes.insert(channel.targetNodeName);
        for (const GltfAnimationNodeVisibilityState& state : data.nodeVisibilityStates)
        {
            if (state.defaultVisible && !animatedNodes.contains(state.nodeName))
                continue;
            const auto found = _nodeIndexByAiName.constFind(state.nodeName);
            if (found == _nodeIndexByAiName.constEnd())
                continue;
            QJsonObject& node = _nodes[static_cast<std::size_t>(found.value())];
            QJsonObject extensions = node.value(QStringLiteral("extensions")).toObject();
            extensions.insert(QStringLiteral("KHR_node_visibility"), QJsonObject{ { QStringLiteral("visible"), state.defaultVisible } });
            node.insert(QStringLiteral("extensions"), extensions);
            _extensionsUsed.insert(QStringLiteral("KHR_node_visibility"));
        }

        for (const GltfAnimationClip& clip : data.clips)
        {
            if (!clip.hasPointerAnimations)
                continue;

            int animationIndex = -1;
            for (int i = 0; i < _animationsJson.size(); ++i)
                if (_animationsJson[i].toObject().value(QStringLiteral("name")).toString() == clip.name)
                    animationIndex = i;
            QJsonObject animation;
            if (animationIndex >= 0)
                animation = _animationsJson[animationIndex].toObject();
            else if (!clip.name.isEmpty())
                animation.insert(QStringLiteral("name"), clip.name);
            QJsonArray samplers = animation.value(QStringLiteral("samplers")).toArray();
            QJsonArray channels = animation.value(QStringLiteral("channels")).toArray();
            const int channelsBefore = channels.size();

            for (const GltfAnimationChannel& channel : clip.channels)
            {
                if (channel.targetPath != GltfAnimationTargetPath::Pointer)
                    continue;

                QString pointer;
                std::vector<float> times, values;
                const char* type = "SCALAR";
                bool step = false;
                bool booleans = false;

                const auto materialPointer = [&](const QString& tail, const QString& slot) -> bool {
                    const auto material = _materialByIndex.find(static_cast<unsigned int>(channel.targetMaterialIndex));
                    if (channel.targetMaterialIndex < 0 || material == _materialByIndex.end() || material->second < 0)
                    {
                        _session.warn(QStringLiteral("animation \"%1\": the material of a pointer channel is not in the file; the channel was left out").arg(clip.name));
                        return false;
                    }
                    QJsonObject materialJson = _materialsJson[material->second].toObject();
                    if (!slot.isEmpty())
                    {
                        if (!ensureTextureTransform(materialJson, slot.split(QLatin1Char('/')), 0))
                        {
                            _session.warn(QStringLiteral("animation \"%1\": material %2 has no texture at \"%3\"; the channel was left out").arg(clip.name).arg(material->second).arg(slot));
                            return false;
                        }
                        _extensionsUsed.insert(QStringLiteral("KHR_texture_transform"));
                    }
                    else
                    {
                        QJsonObject pbr = materialJson.value(QStringLiteral("pbrMetallicRoughness")).toObject();
                        if (!pbr.contains(QStringLiteral("baseColorFactor")))
                            pbr.insert(QStringLiteral("baseColorFactor"), QJsonArray{ 1.0, 1.0, 1.0, 1.0 });
                        materialJson.insert(QStringLiteral("pbrMetallicRoughness"), pbr);
                    }
                    _materialsJson[material->second] = materialJson;
                    pointer = QStringLiteral("/materials/%1/%2%3").arg(material->second).arg(slot.isEmpty() ? QString() : slot + QStringLiteral("/")).arg(tail);
                    return true;
                };

                switch (channel.pointerProperty)
                {
                case GltfAnimationPointerProperty::Visibility:
                {
                    const auto found = _nodeIndexByAiName.constFind(channel.targetNodeName);
                    if (found == _nodeIndexByAiName.constEnd())
                    {
                        _session.warn(QStringLiteral("animation \"%1\": the node \"%2\" of a visibility channel is not in the file; the channel was left out").arg(clip.name, channel.targetNodeName));
                        continue;
                    }
                    pointer = QStringLiteral("/nodes/%1/extensions/KHR_node_visibility/visible").arg(found.value());
                    for (const GltfAnimationBoolKey& key : channel.boolKeys)
                    {
                        times.push_back(static_cast<float>(key.timeSeconds));
                        values.push_back(key.value ? 1.0f : 0.0f);
                    }
                    step = true;
                    booleans = true;
                    break;
                }
                case GltfAnimationPointerProperty::Offset:
                case GltfAnimationPointerProperty::Scale:
                {
                    const QString slot = textureSlotPath(channel.textureTarget);
                    if (slot.isEmpty() || !materialPointer(QStringLiteral("extensions/KHR_texture_transform/%1").arg(
                            channel.pointerProperty == GltfAnimationPointerProperty::Offset ? QStringLiteral("offset") : QStringLiteral("scale")), slot))
                        continue;
                    for (const GltfAnimationVec2Key& key : channel.vec2Keys)
                    {
                        times.push_back(static_cast<float>(key.timeSeconds));
                        values.push_back(key.value.x());
                        values.push_back(key.value.y());
                    }
                    type = "VEC2";
                    break;
                }
                case GltfAnimationPointerProperty::Rotation:
                {
                    const QString slot = textureSlotPath(channel.textureTarget);
                    if (slot.isEmpty() || !materialPointer(QStringLiteral("extensions/KHR_texture_transform/rotation"), slot))
                        continue;
                    for (const GltfAnimationFloatKey& key : channel.floatKeys)
                    {
                        times.push_back(static_cast<float>(key.timeSeconds));
                        values.push_back(key.value);
                    }
                    break;
                }
                case GltfAnimationPointerProperty::BaseColorFactor:
                {
                    if (!materialPointer(QStringLiteral("baseColorFactor"), QString()))
                        continue;
                    pointer = pointer.replace(QStringLiteral("/baseColorFactor"), QStringLiteral("/pbrMetallicRoughness/baseColorFactor"));
                    for (const GltfAnimationVec4Key& key : channel.vec4Keys)
                    {
                        times.push_back(static_cast<float>(key.timeSeconds));
                        values.push_back(key.value.x());
                        values.push_back(key.value.y());
                        values.push_back(key.value.z());
                        values.push_back(key.value.w());
                    }
                    type = "VEC4";
                    break;
                }
                default:
                    continue;
                }
                if (times.empty() || pointer.isEmpty())
                    continue;

                QJsonObject sampler;
                sampler.insert(QStringLiteral("input"), num(addAnimationAccessor(times, times.size(), "SCALAR", true)));
                if (booleans)
                {
                    // KHR_animation_pointer stores a boolean as an unsigned byte.
                    std::vector<std::uint8_t> bytes;
                    for (const float v : values)
                        bytes.push_back(v != 0.0f ? 1 : 0);
                    const int view = addBufferView(_bin.append(bytes.data(), bytes.size()), bytes.size(), 0);
                    sampler.insert(QStringLiteral("output"), num(addAccessor(view, 5121, bytes.size(), "SCALAR", nullptr, nullptr)));
                }
                else
                {
                    sampler.insert(QStringLiteral("output"), num(addAnimationAccessor(values, times.size(), type, false)));
                }
                if (step)
                    sampler.insert(QStringLiteral("interpolation"), QStringLiteral("STEP"));
                samplers.append(sampler);

                QJsonObject target;
                target.insert(QStringLiteral("path"), QStringLiteral("pointer"));
                target.insert(QStringLiteral("extensions"), QJsonObject{ { QStringLiteral("KHR_animation_pointer"), QJsonObject{ { QStringLiteral("pointer"), pointer } } } });
                QJsonObject out;
                out.insert(QStringLiteral("sampler"), num(samplers.size() - 1));
                out.insert(QStringLiteral("target"), target);
                channels.append(out);
                _extensionsUsed.insert(QStringLiteral("KHR_animation_pointer"));
            }

            if (channels.size() == channelsBefore)
                continue;
            animation.insert(QStringLiteral("samplers"), samplers);
            animation.insert(QStringLiteral("channels"), channels);
            if (animationIndex >= 0)
                _animationsJson[animationIndex] = animation;
            else
                _animationsJson.append(animation);
        }
    }
}

bool GltfBuilder::finishImages(bool glb, const QString& outputPath, QString* error)
{
    const std::vector<GltfTextureStore::Image>& images = _textures.images();
    if (images.empty())
        return true;

    const QFileInfo outputInfo(outputPath);
    const QString folderName = outputInfo.completeBaseName() + QStringLiteral("_textures");
    QSet<QString> usedNames;

    for (const GltfTextureStore::Image& image : images)
    {
        QJsonObject json;
        if (glb)
        {
            QByteArray bytes = image.bytes;
            if (!image.filePath.isEmpty())
            {
                QFile file(image.filePath);
                if (!file.open(QIODevice::ReadOnly))
                {
                    *error = QStringLiteral("cannot read the texture %1").arg(image.filePath);
                    return false;
                }
                bytes = file.readAll();
            }
            const std::size_t offset = _bin.append(bytes.constData(), static_cast<std::size_t>(bytes.size()));
            json.insert(QStringLiteral("bufferView"), num(addBufferView(offset, static_cast<std::size_t>(bytes.size()), 0)));
        }
        else
        {
            QDir dir = outputInfo.absoluteDir();
            if (!dir.mkpath(folderName))
            {
                *error = QStringLiteral("cannot create the folder %1").arg(dir.filePath(folderName));
                return false;
            }
            // A file name once only: the second texture with the same name gets a number.
            QString fileName = image.fileName.isEmpty() ? QStringLiteral("image.png") : image.fileName;
            const QFileInfo nameInfo(fileName);
            for (int n = 2; usedNames.contains(fileName.toLower()); ++n)
                fileName = QStringLiteral("%1_%2.%3").arg(nameInfo.completeBaseName()).arg(n).arg(nameInfo.suffix());
            usedNames.insert(fileName.toLower());

            const QString target = dir.filePath(folderName + QLatin1Char('/') + fileName);
            QFile::remove(target);
            bool good = false;
            if (!image.filePath.isEmpty())
            {
                good = QFile::copy(image.filePath, target);
            }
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
            const QString uri = QString::fromLatin1(QUrl::toPercentEncoding(folderName)) + QLatin1Char('/')
                + QString::fromLatin1(QUrl::toPercentEncoding(fileName));
            json.insert(QStringLiteral("uri"), uri);
        }
        json.insert(QStringLiteral("mimeType"), image.mimeType);
        _imagesJson.append(json);
    }
    return true;
}

int GltfBuilder::addAccessor(int bufferView, int componentType, std::size_t count, const char* type,
                             const std::vector<double>* minValues, const std::vector<double>* maxValues)
{
    QJsonObject accessor;
    accessor.insert(QStringLiteral("bufferView"), num(bufferView));
    accessor.insert(QStringLiteral("componentType"), num(componentType));
    accessor.insert(QStringLiteral("count"), num(static_cast<double>(count)));
    accessor.insert(QStringLiteral("type"), QString::fromLatin1(type));
    if (minValues && maxValues)
    {
        QJsonArray lo, hi;
        for (double v : *minValues)
            lo.append(num(v));
        for (double v : *maxValues)
            hi.append(num(v));
        accessor.insert(QStringLiteral("min"), lo);
        accessor.insert(QStringLiteral("max"), hi);
    }
    _accessors.append(accessor);
    return _accessors.size() - 1;
}

// `values` holds count * components floats. Bounds (min / max per component, exact) are written for the accessor when asked
// (glTF requires them for POSITION).
int GltfBuilder::addFloatAttribute(const std::vector<float>& values, std::size_t count, int components, const char* type, bool withBounds)
{
    const std::size_t bytes = count * static_cast<std::size_t>(components) * sizeof(float);
    const std::size_t offset = _bin.append(values.data(), bytes);
    const int view = addBufferView(offset, bytes, kArrayBuffer);

    if (!withBounds)
        return addAccessor(view, kComponentFloat, count, type, nullptr, nullptr);

    std::vector<double> lo(static_cast<std::size_t>(components), std::numeric_limits<double>::infinity());
    std::vector<double> hi(static_cast<std::size_t>(components), -std::numeric_limits<double>::infinity());
    for (std::size_t i = 0; i < count; ++i)
    {
        for (int c = 0; c < components; ++c)
        {
            const double v = values[i * static_cast<std::size_t>(components) + static_cast<std::size_t>(c)];
            lo[static_cast<std::size_t>(c)] = std::min(lo[static_cast<std::size_t>(c)], v);
            hi[static_cast<std::size_t>(c)] = std::max(hi[static_cast<std::size_t>(c)], v);
        }
    }
    return addAccessor(view, kComponentFloat, count, type, &lo, &hi);
}

// One glTF primitive for one aiMesh; cached, so a mesh used by several nodes is written once.
bool GltfBuilder::primitiveFor(unsigned int meshIndex, QJsonObject& out)
{
    const auto cached = _primitiveCache.find(meshIndex);
    if (cached != _primitiveCache.end())
    {
        if (!cached->second.valid)
            return false;
        out = cached->second.json;
        return true;
    }

    CachedPrimitive& entry = _primitiveCache[meshIndex];
    if (meshIndex >= _scene->mNumMeshes || !_scene->mMeshes[meshIndex])
    {
        _session.warn(QStringLiteral("a node refers to mesh %1, which does not exist").arg(meshIndex));
        ++_skippedMeshes;
        return false;
    }
    const aiMesh* mesh = _scene->mMeshes[meshIndex];
    const QString meshName = toQString(mesh->mName);
    if (mesh->mNumVertices == 0 || !mesh->mVertices)
    {
        _session.warn(QStringLiteral("mesh \"%1\" has no vertices and was left out").arg(meshName));
        ++_skippedMeshes;
        return false;
    }

    // One primitive type per glTF primitive: triangles first, then lines, then points.
    unsigned int perPrimitive = 0;
    int mode = 4;
    if (mesh->mPrimitiveTypes & aiPrimitiveType_TRIANGLE) { perPrimitive = 3; mode = 4; }
    else if (mesh->mPrimitiveTypes & aiPrimitiveType_LINE) { perPrimitive = 2; mode = 1; }
    else if (mesh->mPrimitiveTypes & aiPrimitiveType_POINT) { perPrimitive = 1; mode = 0; }
    else
    {
        _session.warn(QStringLiteral("mesh \"%1\" has no triangles, lines or points and was left out").arg(meshName));
        ++_skippedMeshes;
        return false;
    }

    std::vector<std::uint32_t> indices;
    indices.reserve(static_cast<std::size_t>(mesh->mNumFaces) * perPrimitive);
    std::uint32_t maxIndex = 0;
    for (unsigned int f = 0; f < mesh->mNumFaces; ++f)
    {
        const aiFace& face = mesh->mFaces[f];
        if (face.mNumIndices != perPrimitive)
            continue;
        for (unsigned int k = 0; k < perPrimitive; ++k)
        {
            indices.push_back(face.mIndices[k]);
            maxIndex = std::max<std::uint32_t>(maxIndex, face.mIndices[k]);
        }
    }
    if (indices.empty() || maxIndex >= mesh->mNumVertices)
    {
        _session.warn(QStringLiteral("mesh \"%1\" has no usable faces (or an index outside its vertices) and was left out").arg(meshName));
        ++_skippedMeshes;
        return false;
    }

    const std::size_t n = mesh->mNumVertices;
    QJsonObject attributes;

    // POSITION
    _scratch.resize(n * 3);
    for (std::size_t i = 0; i < n; ++i)
    {
        _scratch[i * 3 + 0] = mesh->mVertices[i].x;
        _scratch[i * 3 + 1] = mesh->mVertices[i].y;
        _scratch[i * 3 + 2] = mesh->mVertices[i].z;
    }
    attributes.insert(QStringLiteral("POSITION"), num(addFloatAttribute(_scratch, n, 3, "VEC3", true)));

    // NORMAL: only for triangles, and only when the mesh has real normals. Points and lines have none (the scene builder
    // fills them with zeros, which glTF validators reject as non-unit normals).
    bool hasNormals = false;
    if (mode == 4 && mesh->mNormals)
    {
        for (std::size_t i = 0; i < n && !hasNormals; ++i)
            hasNormals = mesh->mNormals[i].x != 0.0f || mesh->mNormals[i].y != 0.0f || mesh->mNormals[i].z != 0.0f;
    }
    if (hasNormals)
    {
        for (std::size_t i = 0; i < n; ++i)
        {
            _scratch[i * 3 + 0] = mesh->mNormals[i].x;
            _scratch[i * 3 + 1] = mesh->mNormals[i].y;
            _scratch[i * 3 + 2] = mesh->mNormals[i].z;
        }
        attributes.insert(QStringLiteral("NORMAL"), num(addFloatAttribute(_scratch, n, 3, "VEC3", false)));
    }

    // The material first: it says which texture-coordinate sets are really read.
    unsigned int uvMask = 0;
    QJsonArray variantMappings;
    bool variantTangents = false;
    int materialIndex = -1;
    const bool hasVariantMaterials = variantMaterialsFor(meshIndex, &materialIndex, &uvMask, &variantTangents, &variantMappings);
    if (!hasVariantMaterials)
        materialIndex = materialFor(meshIndex, &uvMask);

    // TANGENT (VEC4: tangent and handedness) for a primitive whose material reads a tangent space. The tangents are the ones the viewer
    // holds (the file's own, or the ones it computed). The scene keeps V flipped like the V of TEXCOORD, so its bitangent already
    // points the way glTF's does and the handedness is the sign of (normal x tangent) . bitangent.
    if (hasNormals && mesh->mTangents && mesh->mBitangents && materialIndex >= 0)
    {
        const auto wanted = _tangentsByMaterial.find(mesh->mMaterialIndex);
        if (variantTangents || (!hasVariantMaterials && wanted != _tangentsByMaterial.end() && wanted->second))
        {
            bool anyTangent = false;
            std::vector<float> tangents(n * 4);
            for (std::size_t i = 0; i < n; ++i)
            {
                const aiVector3D& t = mesh->mTangents[i];
                const aiVector3D& nrm = mesh->mNormals[i];
                const aiVector3D& b = mesh->mBitangents[i];
                anyTangent = anyTangent || t.x != 0.0f || t.y != 0.0f || t.z != 0.0f;
                tangents[i * 4 + 0] = t.x;
                tangents[i * 4 + 1] = t.y;
                tangents[i * 4 + 2] = t.z;
                tangents[i * 4 + 3] = ((nrm ^ t) * b) < 0.0f ? -1.0f : 1.0f;
            }
            if (anyTangent)
                attributes.insert(QStringLiteral("TANGENT"), num(addFloatAttribute(tangents, n, 4, "VEC4", false)));
        }
    }

    // TEXCOORD_n. The scene keeps V with the origin at the bottom (OpenGL style, V' = 1 - V of the file); glTF's origin is the
    // top-left, so V is flipped back on the way out (the Assimp writer this replaces did the same). The scene builder always
    // provides TEXCOORD_0, all zeros for a mesh without texture coordinates: a set is only written when it holds data or a
    // texture of the material reads it.
    _scratch.resize(n * 2);
    for (unsigned int ch = 0; ch < kMaxUvChannels && ch < AI_MAX_NUMBER_OF_TEXTURECOORDS; ++ch)
    {
        if (!mesh->mTextureCoords[ch])
            continue;
        bool anyNonZero = false;
        for (std::size_t i = 0; i < n; ++i)
        {
            const float u = mesh->mTextureCoords[ch][i].x;
            const float v = mesh->mTextureCoords[ch][i].y;
            anyNonZero = anyNonZero || u != 0.0f || v != 0.0f;
            _scratch[i * 2 + 0] = u;
            _scratch[i * 2 + 1] = 1.0f - v;
        }
        if (!anyNonZero && !(uvMask & (1u << ch)))
            continue;
        attributes.insert(QStringLiteral("TEXCOORD_%1").arg(ch), num(addFloatAttribute(_scratch, n, 2, "VEC2", false)));
    }

    // COLOR_0 only when the mesh really has vertex colours: the scene builder fills every mesh with white by default, and a
    // white COLOR_0 only adds data to the file and to the viewer's shading.
    if (mesh->mColors[0])
    {
        bool anyColour = false;
        for (std::size_t i = 0; i < n && !anyColour; ++i)
            anyColour = !isWhiteOpaque(mesh->mColors[0][i]);
        if (anyColour)
        {
            _scratch.resize(n * 4);
            for (std::size_t i = 0; i < n; ++i)
            {
                _scratch[i * 4 + 0] = mesh->mColors[0][i].r;
                _scratch[i * 4 + 1] = mesh->mColors[0][i].g;
                _scratch[i * 4 + 2] = mesh->mColors[0][i].b;
                _scratch[i * 4 + 3] = mesh->mColors[0][i].a;
            }
            attributes.insert(QStringLiteral("COLOR_0"), num(addFloatAttribute(_scratch, n, 4, "VEC4", false)));
        }
    }

    // Skinning: JOINTS_0 (indices into the skin's joint list, which is the order of the mesh's bones) and WEIGHTS_0, at most four
    // influences per vertex, as the viewer holds them. Only when every bone names a node of the scene.
    if (mode == 4 && mesh->mNumBones > 0 && mesh->mBones && mesh->mNumBones <= 65535u)
    {
        bool resolvable = true;
        for (unsigned int b = 0; b < mesh->mNumBones && resolvable; ++b)
            resolvable = mesh->mBones[b] && _allAiNodeNames.contains(toQString(mesh->mBones[b]->mName));
        if (resolvable)
        {
            struct Influence { std::array<std::uint16_t, 4> joint{}; std::array<float, 4> weight{}; int count = 0; };
            std::vector<Influence> influences(n);
            for (unsigned int b = 0; b < mesh->mNumBones; ++b)
            {
                const aiBone* bone = mesh->mBones[b];
                for (unsigned int w = 0; w < bone->mNumWeights; ++w)
                {
                    const unsigned int vertex = bone->mWeights[w].mVertexId;
                    const float weight = bone->mWeights[w].mWeight;
                    if (vertex >= n || weight <= 0.0f)
                        continue;
                    Influence& inf = influences[vertex];
                    if (inf.count < 4)
                    {
                        inf.joint[static_cast<std::size_t>(inf.count)] = static_cast<std::uint16_t>(b);
                        inf.weight[static_cast<std::size_t>(inf.count)] = weight;
                        ++inf.count;
                    }
                    else
                    {
                        std::size_t smallest = 0;
                        for (std::size_t k = 1; k < 4; ++k)
                            if (inf.weight[k] < inf.weight[smallest])
                                smallest = k;
                        if (weight > inf.weight[smallest])
                        {
                            inf.joint[smallest] = static_cast<std::uint16_t>(b);
                            inf.weight[smallest] = weight;
                        }
                    }
                }
            }
            std::vector<std::uint16_t> joints(n * 4, 0);
            std::vector<float> weights(n * 4, 0.0f);
            for (std::size_t i = 0; i < n; ++i)
            {
                const Influence& inf = influences[i];
                float sum = 0.0f;
                for (int k = 0; k < inf.count; ++k)
                    sum += inf.weight[static_cast<std::size_t>(k)];
                if (sum <= 0.0f)
                {
                    weights[i * 4] = 1.0f; // no influence at all: follow the first joint
                    continue;
                }
                for (int k = 0; k < inf.count; ++k)
                {
                    joints[i * 4 + static_cast<std::size_t>(k)] = inf.joint[static_cast<std::size_t>(k)];
                    weights[i * 4 + static_cast<std::size_t>(k)] = inf.weight[static_cast<std::size_t>(k)] / sum; // the weights add up to 1
                }
            }
            const std::size_t jointBytes = joints.size() * sizeof(std::uint16_t);
            const int jointView = addBufferView(_bin.append(joints.data(), jointBytes), jointBytes, kArrayBuffer);
            attributes.insert(QStringLiteral("JOINTS_0"), num(addAccessor(jointView, kComponentUShort, n, "VEC4", nullptr, nullptr)));
            attributes.insert(QStringLiteral("WEIGHTS_0"), num(addFloatAttribute(weights, n, 4, "VEC4", false)));
        }
    }

    // Morph targets: the scene holds each target as absolute positions / normals, glTF as deltas from the base.
    QJsonArray morphTargets;
    if (mode == 4 && mesh->mNumAnimMeshes > 0 && mesh->mAnimMeshes)
    {
        std::vector<float> defaultWeights;
        for (unsigned int k = 0; k < mesh->mNumAnimMeshes; ++k)
        {
            const aiAnimMesh* target = mesh->mAnimMeshes[k];
            QJsonObject targetAttributes;
            if (target && target->mNumVertices == n && target->mVertices)
            {
                _scratch.resize(n * 3);
                for (std::size_t i = 0; i < n; ++i)
                {
                    _scratch[i * 3 + 0] = target->mVertices[i].x - mesh->mVertices[i].x;
                    _scratch[i * 3 + 1] = target->mVertices[i].y - mesh->mVertices[i].y;
                    _scratch[i * 3 + 2] = target->mVertices[i].z - mesh->mVertices[i].z;
                }
                targetAttributes.insert(QStringLiteral("POSITION"), num(addFloatAttribute(_scratch, n, 3, "VEC3", true)));
                if (target->mNormals && hasNormals)
                {
                    for (std::size_t i = 0; i < n; ++i)
                    {
                        _scratch[i * 3 + 0] = target->mNormals[i].x - mesh->mNormals[i].x;
                        _scratch[i * 3 + 1] = target->mNormals[i].y - mesh->mNormals[i].y;
                        _scratch[i * 3 + 2] = target->mNormals[i].z - mesh->mNormals[i].z;
                    }
                    targetAttributes.insert(QStringLiteral("NORMAL"), num(addFloatAttribute(_scratch, n, 3, "VEC3", false)));
                }
            }
            morphTargets.append(targetAttributes); // a target the scene could not provide stays an empty one, so the weights still line up
            defaultWeights.push_back(target ? target->mWeight : 0.0f);
        }
        _morphWeightsByMesh[meshIndex] = defaultWeights;
    }

    // Indices: 16-bit when every index fits (a 16-bit index may not be 65535: that value is the restart marker).
    int indexAccessor = 0;
    if (n <= 65535u)
    {
        std::vector<std::uint16_t> narrow(indices.size());
        for (std::size_t i = 0; i < indices.size(); ++i)
            narrow[i] = static_cast<std::uint16_t>(indices[i]);
        const std::size_t bytes = narrow.size() * sizeof(std::uint16_t);
        const int view = addBufferView(_bin.append(narrow.data(), bytes), bytes, kElementArrayBuffer);
        indexAccessor = addAccessor(view, kComponentUShort, indices.size(), "SCALAR", nullptr, nullptr);
    }
    else
    {
        const std::size_t bytes = indices.size() * sizeof(std::uint32_t);
        const int view = addBufferView(_bin.append(indices.data(), bytes), bytes, kElementArrayBuffer);
        indexAccessor = addAccessor(view, kComponentUInt, indices.size(), "SCALAR", nullptr, nullptr);
    }

    QJsonObject primitive;
    primitive.insert(QStringLiteral("attributes"), attributes);
    primitive.insert(QStringLiteral("indices"), num(indexAccessor));
    if (mode != 4)
        primitive.insert(QStringLiteral("mode"), num(mode));
    if (!morphTargets.isEmpty())
        primitive.insert(QStringLiteral("targets"), morphTargets);
    if (materialIndex >= 0)
        primitive.insert(QStringLiteral("material"), num(materialIndex));
    if (!variantMappings.isEmpty())
    {
        QJsonObject variantExtension;
        variantExtension.insert(QStringLiteral("mappings"), variantMappings);
        QJsonObject extensions;
        extensions.insert(QStringLiteral("KHR_materials_variants"), variantExtension);
        primitive.insert(QStringLiteral("extensions"), extensions);
        _extensionsUsed.insert(QStringLiteral("KHR_materials_variants"));
        _variantsWritten = true;
    }

    entry.valid = true;
    entry.json = primitive;
    out = primitive;
    return true;
}

// The glTF mesh for a node's aiMesh list (one primitive per aiMesh); nodes with the same list share one glTF mesh.
// Returns -1 when the node has no usable mesh.
int GltfBuilder::meshFor(const aiNode* node)
{
    if (node->mNumMeshes == 0)
        return -1;

    const std::vector<unsigned int> key(node->mMeshes, node->mMeshes + node->mNumMeshes);
    const auto cached = _meshCache.find(key);
    if (cached != _meshCache.end())
        return cached->second;

    QJsonArray primitives;
    QString name;
    for (unsigned int meshIndex : key)
    {
        QJsonObject primitive;
        if (!primitiveFor(meshIndex, primitive))
            continue;
        primitives.append(primitive);
        if (name.isEmpty() && meshIndex < _scene->mNumMeshes && _scene->mMeshes[meshIndex])
            name = toQString(_scene->mMeshes[meshIndex]->mName);
    }
    if (primitives.isEmpty())
    {
        _meshCache[key] = -1;
        return -1;
    }

    QJsonObject mesh;
    if (name.isEmpty())
        name = toQString(node->mName);
    if (!name.isEmpty() && !isGeneratedNodeName(name))
        mesh.insert(QStringLiteral("name"), name);
    mesh.insert(QStringLiteral("primitives"), primitives);
    for (unsigned int meshIndex : key)
    {
        const auto weights = _morphWeightsByMesh.find(meshIndex);
        if (weights == _morphWeightsByMesh.end() || weights->second.empty())
            continue;
        const bool anyWeight = std::any_of(weights->second.begin(), weights->second.end(), [](float w) { return w != 0.0f; });
        if (anyWeight)
        {
            QJsonArray defaults;
            for (const float w : weights->second)
                defaults.append(static_cast<double>(w));
            mesh.insert(QStringLiteral("weights"), defaults);
        }
        break;
    }
    _meshes.push_back(mesh);
    const int index = static_cast<int>(_meshes.size()) - 1;
    _meshCache[key] = index;
    return index;
}

int GltfBuilder::addNode(const aiNode* node, double scale)
{
    const int index = static_cast<int>(_nodes.size());
    _nodes.emplace_back(); // reserve the slot first: the children come after their parent

    QJsonObject object;
    const QString nodeName = toQString(node->mName);
    if (!nodeName.isEmpty() && !_nodeIndexByAiName.contains(nodeName))
        _nodeIndexByAiName.insert(nodeName, index); // cameras find their hosting node by this name, generated names included
    if (!nodeName.isEmpty() && !isGeneratedNodeName(nodeName))
        object.insert(QStringLiteral("name"), nodeName);
    writeNodeTransform(scale == 1.0 ? node->mTransformation : scaledPlacement(node->mTransformation, scale), object);

    const int meshIndex = meshFor(node);
    if (meshIndex >= 0)
    {
        object.insert(QStringLiteral("mesh"), num(meshIndex));
        for (unsigned int i = 0; i < node->mNumMeshes; ++i)
        {
            const unsigned int aiMeshIndex = node->mMeshes[i];
            if (aiMeshIndex < _scene->mNumMeshes && _scene->mMeshes[aiMeshIndex] && _scene->mMeshes[aiMeshIndex]->mNumBones > 0)
            {
                bool resolvable = true;
                const aiMesh* skinned = _scene->mMeshes[aiMeshIndex];
                for (unsigned int b = 0; b < skinned->mNumBones && resolvable; ++b)
                    resolvable = skinned->mBones[b] && _allAiNodeNames.contains(toQString(skinned->mBones[b]->mName));
                if (resolvable)
                {
                    _skinMeshByNode.insert(index, aiMeshIndex);
                    break;
                }
            }
        }
    }

    QJsonArray children;
    for (unsigned int i = 0; i < node->mNumChildren; ++i)
        if (node->mChildren[i])
            children.append(num(addNode(node->mChildren[i])));
    if (!children.isEmpty())
        object.insert(QStringLiteral("children"), children);

    _nodes[static_cast<std::size_t>(index)] = object;
    return index;
}

void GltfBuilder::build()
{
    // Rough size of the buffer, so it is allocated once (positions, normals, UVs, indices).
    std::size_t estimate = 0;
    for (unsigned int i = 0; i < _scene->mNumMeshes; ++i)
    {
        const aiMesh* m = _scene->mMeshes[i];
        if (m)
            estimate += static_cast<std::size_t>(m->mNumVertices) * 32u + static_cast<std::size_t>(m->mNumFaces) * 12u;
    }
    _bin.reserve(estimate);

    const aiNode* root = _scene->mRootNode;
    if (!root)
        return;
    collectNodeNames(root);

    // The scene's synthetic root only exists because an aiScene needs one: its children become the glTF scene's nodes. A root
    // that carries a transform or meshes is a real node and is kept.
    if (root->mNumMeshes == 0 && root->mTransformation.IsIdentity())
    {
        // glTF is metres: each exported file is scaled by its own known unit, and a file whose unit is unknown is written
        // unchanged (guessing a unit would rescale a model that is already in metres).
        int unknownUnitFiles = 0;
        for (unsigned int i = 0; i < root->mNumChildren; ++i)
        {
            if (!root->mChildren[i])
                continue;
            const double metres = (_metresPerSceneUnit && i < _metresPerSceneUnit->size()) ? (*_metresPerSceneUnit)[i] : 0.0;
            if (metres <= 0.0)
                ++unknownUnitFiles;
            _sceneRoots.push_back(addNode(root->mChildren[i], metres > 0.0 ? metres : 1.0));
        }
        if (unknownUnitFiles > 0 && _metresPerSceneUnit && !_metresPerSceneUnit->empty())
            _session.warn(QStringLiteral("%1 file(s) have no known length unit (set it with Import Units...): written as they are, "
                                         "which is correct only if their numbers are already metres").arg(unknownUnitFiles));
    }
    else
    {
        _sceneRoots.push_back(addNode(root));
    }

    finishSkins();
    addAnimations();
    addPointerAnimations();
    addLights();
    addCameras();
    wrapRootsInWorldTransform();
}

void GltfBuilder::wrapRootsInWorldTransform()
{
    if (_worldTransform.IsIdentity() || _sceneRoots.empty())
        return;
    aiVector3D scaling, position;
    aiQuaternion rotation;
    _worldTransform.Decompose(scaling, rotation, position);
    QJsonObject node;
    node.insert(QStringLiteral("name"), QStringLiteral("up_axis_conversion"));
    node.insert(QStringLiteral("rotation"), QJsonArray{ static_cast<double>(rotation.x), static_cast<double>(rotation.y),
                                                          static_cast<double>(rotation.z), static_cast<double>(rotation.w) });
    QJsonArray children;
    for (const int root : _sceneRoots)
        children.append(root);
    node.insert(QStringLiteral("children"), children);
    _nodes.push_back(node);
    _sceneRoots.assign(1, static_cast<int>(_nodes.size()) - 1);
}

QJsonObject GltfBuilder::json(const QString& binaryUri) const
{
    QJsonObject root;

    QJsonObject asset;
    asset.insert(QStringLiteral("version"), QStringLiteral("2.0"));
    asset.insert(QStringLiteral("generator"), QStringLiteral("ModelViewer-Qt %1").arg(QStringLiteral(APP_VERSION_STRING)));
    root.insert(QStringLiteral("asset"), asset);

    QJsonArray roots;
    for (int index : _sceneRoots)
        roots.append(num(index));
    QJsonObject sceneObject;
    if (!roots.isEmpty())
        sceneObject.insert(QStringLiteral("nodes"), roots);
    root.insert(QStringLiteral("scene"), num(0));
    root.insert(QStringLiteral("scenes"), QJsonArray{ sceneObject });

    if (!_nodes.empty())
    {
        QJsonArray nodes;
        for (const QJsonObject& node : _nodes)
            nodes.append(node);
        root.insert(QStringLiteral("nodes"), nodes);
    }
    if (!_meshes.empty())
    {
        QJsonArray meshes;
        for (const QJsonObject& mesh : _meshes)
            meshes.append(mesh);
        root.insert(QStringLiteral("meshes"), meshes);
    }
    if (!_camerasJson.isEmpty())
        root.insert(QStringLiteral("cameras"), _camerasJson);
    if (!_skinsJson.isEmpty())
        root.insert(QStringLiteral("skins"), _skinsJson);
    if (!_animationsJson.isEmpty())
        root.insert(QStringLiteral("animations"), _animationsJson);
    if (!_materialsJson.isEmpty())
        root.insert(QStringLiteral("materials"), _materialsJson);
    if (!_textures.textures().isEmpty())
        root.insert(QStringLiteral("textures"), _textures.textures());
    if (!_imagesJson.isEmpty())
        root.insert(QStringLiteral("images"), _imagesJson);
    if (!_textures.samplers().isEmpty())
        root.insert(QStringLiteral("samplers"), _textures.samplers());
    if (!_accessors.isEmpty())
        root.insert(QStringLiteral("accessors"), _accessors);
    if (!_bufferViews.isEmpty())
        root.insert(QStringLiteral("bufferViews"), _bufferViews);

    {
        QJsonObject rootExtensions;
        if (!_lightsJson.isEmpty())
            rootExtensions.insert(QStringLiteral("KHR_lights_punctual"), QJsonObject{ { QStringLiteral("lights"), _lightsJson } });
        if (_variantsWritten && _settings)
        {
            QJsonArray variants;
            for (const QString& name : _settings->variantNames)
                variants.append(QJsonObject{ { QStringLiteral("name"), name } });
            rootExtensions.insert(QStringLiteral("KHR_materials_variants"), QJsonObject{ { QStringLiteral("variants"), variants } });
        }
        if (!rootExtensions.isEmpty())
            root.insert(QStringLiteral("extensions"), rootExtensions);
    }

    if (!_extensionsUsed.isEmpty())
    {
        QStringList names = _extensionsUsed.values();
        names.sort();
        QJsonArray used;
        for (const QString& name : names)
            used.append(name);
        root.insert(QStringLiteral("extensionsUsed"), used);
    }

    if (_bin.size() > 0)
    {
        QJsonObject buffer;
        buffer.insert(QStringLiteral("byteLength"), num(static_cast<double>(_bin.size())));
        if (!binaryUri.isEmpty())
            buffer.insert(QStringLiteral("uri"), binaryUri);
        root.insert(QStringLiteral("buffers"), QJsonArray{ buffer });
    }
    return root;
}

void putU32(QByteArray& out, std::uint32_t value)
{
    const std::uint32_t le = qToLittleEndian<std::uint32_t>(value);
    out.append(reinterpret_cast<const char*>(&le), 4);
}

} // namespace

ExportResult GltfWriter::write(const ExportRequest& request) const
{
    const bool glb = (request.formatId == QLatin1String("glb2"));
    if (!glb && request.formatId != QLatin1String("gltf2"))
        return ExportResult::fail(QStringLiteral("GltfWriter does not write the format \"%1\"").arg(request.formatId));
    if (!request.scene || !request.scene->mRootNode)
        return ExportResult::fail(QStringLiteral("there is no scene to export"));

    ExportSession session(glb ? QStringLiteral("glb") : QStringLiteral("gltf"));

    GltfBuilder builder(request.scene, request.meshes, &request.metresPerSceneUnit, request.settings, session);
    builder.setWorldTransform(request.worldTransform);
    builder.build();
    session.phase("1 nodes, meshes, accessors, materials");

    if (builder.meshCount() == 0)
        return ExportResult::fail(QStringLiteral("the scene has no mesh that can be written"), session.warnings());

    QString imageError;
    if (!builder.finishImages(glb, request.outputPath, &imageError))
        return ExportResult::fail(imageError, session.warnings());
    session.phase("1b images");

    const QFileInfo outputInfo(request.outputPath);
    const QString binaryName = outputInfo.completeBaseName() + QStringLiteral(".bin");
    const QString binaryUri = glb ? QString() : QString::fromLatin1(QUrl::toPercentEncoding(binaryName));

    const QByteArray jsonText = QJsonDocument(builder.json(binaryUri)).toJson(QJsonDocument::Compact);
    session.phase("2 json");

    const GltfBinaryBuffer& bin = builder.binary();

    if (glb)
    {
        const std::uint64_t jsonPadded = (static_cast<std::uint64_t>(jsonText.size()) + 3u) & ~static_cast<std::uint64_t>(3u);
        const std::uint64_t binPadded = (static_cast<std::uint64_t>(bin.size()) + 3u) & ~static_cast<std::uint64_t>(3u);
        const std::uint64_t total = 12u + 8u + jsonPadded + (binPadded > 0 ? 8u + binPadded : 0u);
        if (total > 0xFFFFFFFFull)
            return ExportResult::fail(QStringLiteral("the scene is too large for one .glb file (4 GB limit); export it as .gltf instead"),
                                      session.warnings());

        QFile file(request.outputPath);
        if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate))
            return ExportResult::fail(QStringLiteral("cannot write %1: %2").arg(request.outputPath, file.errorString()), session.warnings());

        QByteArray head;
        putU32(head, 0x46546C67u); // "glTF"
        putU32(head, 2u);
        putU32(head, static_cast<std::uint32_t>(total));
        putU32(head, static_cast<std::uint32_t>(jsonPadded));
        putU32(head, 0x4E4F534Au); // "JSON"
        bool good = file.write(head) == head.size();

        QByteArray jsonChunk = jsonText;
        jsonChunk.append(QByteArray(static_cast<int>(jsonPadded) - jsonText.size(), ' '));
        good = good && file.write(jsonChunk) == jsonChunk.size();

        if (good && binPadded > 0)
        {
            QByteArray binHead;
            putU32(binHead, static_cast<std::uint32_t>(binPadded));
            putU32(binHead, 0x004E4942u); // "BIN\0"
            good = file.write(binHead) == binHead.size();
            good = good && file.write(reinterpret_cast<const char*>(bin.data()), static_cast<qint64>(bin.size())) == static_cast<qint64>(bin.size());
            const int pad = static_cast<int>(binPadded - bin.size());
            if (good && pad > 0)
                good = file.write(QByteArray(pad, '\0')) == pad;
        }
        file.close();
        if (!good)
        {
            QFile::remove(request.outputPath);
            return ExportResult::fail(QStringLiteral("writing %1 failed (disk full?)").arg(request.outputPath), session.warnings());
        }
    }
    else
    {
        const QString binaryPath = outputInfo.absoluteDir().filePath(binaryName);
        QFile binFile(binaryPath);
        bool good = binFile.open(QIODevice::WriteOnly | QIODevice::Truncate);
        if (good && bin.size() > 0)
            good = binFile.write(reinterpret_cast<const char*>(bin.data()), static_cast<qint64>(bin.size())) == static_cast<qint64>(bin.size());
        binFile.close();
        QFile jsonFile(request.outputPath);
        good = good && jsonFile.open(QIODevice::WriteOnly | QIODevice::Truncate);
        good = good && jsonFile.write(jsonText) == jsonText.size();
        jsonFile.close();
        if (!good)
        {
            QFile::remove(binaryPath);
            QFile::remove(request.outputPath);
            return ExportResult::fail(QStringLiteral("writing %1 failed").arg(request.outputPath), session.warnings());
        }
    }
    session.phase("3 write file");

    qDebug().noquote() << QStringLiteral("[Export] %1: %2 nodes, %3 meshes, %4 bytes of binary data, %5 skipped mesh(es)")
        .arg(request.outputPath).arg(builder.nodeCount()).arg(builder.meshCount()).arg(bin.size()).arg(builder.skippedMeshCount());
    return ExportResult::ok(session.warnings());
}
