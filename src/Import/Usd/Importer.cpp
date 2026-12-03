// USD importer, steps U2 and U3: composed stage -> node tree, meshes (positions, normals, UVs, display colour), transforms, visibility,
// UsdPreviewSurface materials with embedded textures, GeomSubset material splitting.
// Shared instancing and animation follow in later steps (research/usd/USD_RESEARCH.md, 4.6).
// No Qt headers in this file (pxr and Qt keyword macros clash), see UsdRuntime.h.

#include "Usd/Importer.h"
#include "Usd/ColorSpace.h"
#include "Usd/MaterialXBake.h"
#include "Usd/UsdRuntime.h"

#include <assimp/GltfMaterial.h>
#include <assimp/material.h>
#include <assimp/metadata.h>
#include <assimp/texture.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <map>
#include <memory>
#include <set>
#include <stdexcept>
#include <unordered_map>
#include <unordered_set>

#if MV_HAVE_USD
#include <pxr/pxr.h>
#include <pxr/base/gf/matrix4d.h>
#include <pxr/base/gf/vec2f.h>
#include <pxr/base/gf/vec3d.h>
#include <pxr/base/gf/vec3f.h>
#include <pxr/base/gf/vec4f.h>
#include <pxr/base/tf/stringUtils.h>
#include <pxr/base/tf/token.h>
#include <pxr/base/vt/array.h>
#include <pxr/base/vt/value.h>
#include <pxr/usd/ar/asset.h>
#include <pxr/usd/ar/resolvedPath.h>
#include <pxr/usd/ar/resolver.h>
#include <pxr/usd/sdf/assetPath.h>
#include <pxr/usd/sdf/path.h>
#include <pxr/usd/sdf/valueTypeName.h>
#include <pxr/usd/usd/attribute.h>
#include <pxr/usd/usd/colorSpaceAPI.h>
#include <pxr/usd/usd/editContext.h>
#include <pxr/usd/usd/relationship.h>
#include <pxr/usd/usd/variantSets.h>
#include <pxr/usd/usd/prim.h>
#include <pxr/usd/usd/primFlags.h>
#include <pxr/usd/usd/primRange.h>
#include <pxr/usd/usd/stage.h>
#include <pxr/usd/usd/timeCode.h>
#include <pxr/usd/usdGeom/imageable.h>
#include <pxr/usd/usdGeom/mesh.h>
#include <pxr/usd/usdGeom/metrics.h>
#include <pxr/usd/usdGeom/primvar.h>
#include <pxr/base/gf/quatd.h>
#include <pxr/base/gf/quatf.h>
#include <pxr/base/gf/rotation.h>
#include <pxr/base/gf/transform.h>
#include <pxr/base/gf/vec3h.h>
#include <pxr/base/tf/span.h>
#include <pxr/usd/usdSkel/animQuery.h>
#include <pxr/usd/usdSkel/binding.h>
#include <pxr/usd/usdSkel/blendShape.h>
#include <pxr/usd/usdSkel/cache.h>
#include <pxr/usd/usdSkel/root.h>
#include <pxr/usd/usdSkel/skeleton.h>
#include <pxr/usd/usdSkel/skeletonQuery.h>
#include <pxr/usd/usdSkel/skinningQuery.h>
#include <pxr/usd/usdSkel/topology.h>
#include <pxr/usd/usdSkel/utils.h>
#include <pxr/usd/usdGeom/primvarsAPI.h>
#include <pxr/usd/usdGeom/subset.h>
#include <pxr/usd/usdGeom/tokens.h>
#include <pxr/usd/usdGeom/xformCache.h>
#include <pxr/usd/usdGeom/xformable.h>
#include <pxr/usd/usdShade/connectableAPI.h>
#include <pxr/usd/usdShade/input.h>
#include <pxr/usd/usdShade/material.h>
#include <pxr/usd/usdShade/materialBindingAPI.h>
#include <pxr/usd/usdShade/output.h>
#include <pxr/usd/usdShade/shader.h>
#include <pxr/usd/usdShade/tokens.h>
#include <pxr/usd/usdShade/utils.h>
#endif

namespace UsdImport
{
#if !MV_HAVE_USD

ImportResult Importer::read(const std::string&, const Options&)
{
    throw std::runtime_error("This build was made without OpenUSD, so USD files cannot be read.");
}

#else

PXR_NAMESPACE_USING_DIRECTIVE

namespace
{
[[noreturn]] void cancelledError()
{
    throw std::runtime_error("Model loading cancelled by user.");
}

// ---- A primvar-like attribute channel: values, optional indices, and how it maps onto the mesh -------------------------------------

enum Mode { Constant = 0, Uniform = 1, Vertex = 2, FaceVarying = 3 };

Mode modeOf(const TfToken& interpolation)
{
    if (interpolation == UsdGeomTokens->constant)
        return Constant;
    if (interpolation == UsdGeomTokens->uniform)
        return Uniform;
    if (interpolation == UsdGeomTokens->faceVarying)
        return FaceVarying;
    return Vertex; // vertex and varying both give one value per point on a mesh
}

template <class T>
struct Channel
{
    VtArray<T> values;
    VtIntArray indices;
    bool indexed = false;
    bool present = false;
    Mode mode = Vertex;

    // Number of elements the mesh must provide for the channel to be usable.
    size_t count() const { return indexed ? indices.size() : values.size(); }

    bool fits(size_t faces, size_t corners, size_t points) const
    {
        switch (mode)
        {
        case Constant: return count() >= 1;
        case Uniform: return count() >= faces;
        case Vertex: return count() >= points;
        default: return count() >= corners;
        }
    }

    // Index into values for one face corner, or -1 when the file gives none.
    int at(size_t face, size_t corner, int point) const
    {
        size_t k = 0;
        switch (mode)
        {
        case Constant: k = 0; break;
        case Uniform: k = face; break;
        case Vertex: k = static_cast<size_t>(point); break;
        default: k = corner; break;
        }
        if (indexed)
        {
            if (k >= indices.size())
                return -1;
            const int i = indices[k];
            return (i >= 0 && static_cast<size_t>(i) < values.size()) ? i : -1;
        }
        return k < values.size() ? static_cast<int>(k) : -1;
    }
};

template <class T>
bool loadPrimvar(const UsdGeomPrimvar& primvar, UsdTimeCode time, Channel<T>& channel)
{
    if (!primvar || !primvar.HasValue())
        return false;
    VtArray<T> values;
    if (!primvar.Get(&values, time) || values.empty())
        return false;
    channel.values = values;
    channel.indexed = primvar.GetIndices(&channel.indices, time);
    channel.mode = modeOf(primvar.GetInterpolation());
    channel.present = true;
    return true;
}

// ---- Welding key: a mesh vertex is a point plus the attribute values seen at that corner ----------------------------------------------

struct VertexData
{
    int point = 0;
    aiVector3D normal;
    aiVector3D uv;
    aiVector3D uv1; // the second UV set ("st1")
    aiColor4D color;
};

struct CornerKey
{
    uint32_t w[12];
    bool operator==(const CornerKey& other) const { return std::memcmp(w, other.w, sizeof(w)) == 0; }
};

struct CornerHash
{
    size_t operator()(const CornerKey& key) const
    {
        uint64_t h = 1469598103934665603ULL;
        for (uint32_t word : key.w)
        {
            h ^= word;
            h *= 1099511628211ULL;
        }
        return static_cast<size_t>(h);
    }
};

uint32_t bitsOf(float value)
{
    uint32_t bits = 0;
    std::memcpy(&bits, &value, sizeof(bits));
    return bits;
}

CornerKey keyOf(const VertexData& v)
{
    CornerKey key;
    key.w[0] = static_cast<uint32_t>(v.point);
    key.w[1] = bitsOf(v.normal.x);
    key.w[2] = bitsOf(v.normal.y);
    key.w[3] = bitsOf(v.normal.z);
    key.w[4] = bitsOf(v.uv.x);
    key.w[5] = bitsOf(v.uv.y);
    key.w[6] = bitsOf(v.color.r);
    key.w[7] = bitsOf(v.color.g);
    key.w[8] = bitsOf(v.color.b);
    key.w[9] = bitsOf(v.color.a);
    key.w[10] = bitsOf(v.uv1.x);
    key.w[11] = bitsOf(v.uv1.y);
    return key;
}

// ---- Polygon triangulation (ear clipping in the plane of the face) --------------------------------------------------------------------

// `p` are the corner positions of one face (n >= 3). Appends triangles as triples of local corner numbers.
void triangulatePolygon(const std::vector<GfVec3f>& p, std::vector<int>& out)
{
    const int n = static_cast<int>(p.size());
    if (n == 3)
    {
        out.insert(out.end(), { 0, 1, 2 });
        return;
    }
    // Newell normal picks the projection plane.
    double nx = 0, ny = 0, nz = 0;
    for (int i = 0; i < n; ++i)
    {
        const GfVec3f& a = p[i];
        const GfVec3f& b = p[(i + 1) % n];
        nx += (static_cast<double>(a[1]) - b[1]) * (static_cast<double>(a[2]) + b[2]);
        ny += (static_cast<double>(a[2]) - b[2]) * (static_cast<double>(a[0]) + b[0]);
        nz += (static_cast<double>(a[0]) - b[0]) * (static_cast<double>(a[1]) + b[1]);
    }
    const double ax = std::fabs(nx), ay = std::fabs(ny), az = std::fabs(nz);
    int u = 0, v = 1;
    double sign = nz >= 0 ? 1.0 : -1.0;
    if (ax >= ay && ax >= az)
    {
        u = 1; v = 2; sign = nx >= 0 ? 1.0 : -1.0;
    }
    else if (ay >= ax && ay >= az)
    {
        u = 2; v = 0; sign = ny >= 0 ? 1.0 : -1.0;
    }
    std::vector<std::array<double, 2>> q(n);
    for (int i = 0; i < n; ++i)
        q[i] = { static_cast<double>(p[i][u]), static_cast<double>(p[i][v]) };

    auto cross = [&](int a, int b, int c) {
        return ((q[b][0] - q[a][0]) * (q[c][1] - q[a][1]) - (q[b][1] - q[a][1]) * (q[c][0] - q[a][0])) * sign;
    };
    auto inside = [&](int a, int b, int c, int t) {
        const double d1 = cross(a, b, t), d2 = cross(b, c, t), d3 = cross(c, a, t);
        return d1 >= 0 && d2 >= 0 && d3 >= 0;
    };

    std::vector<int> ring(n);
    for (int i = 0; i < n; ++i)
        ring[i] = i;
    int guard = 0;
    while (ring.size() > 3 && guard++ < n * n)
    {
        bool clipped = false;
        const int m = static_cast<int>(ring.size());
        for (int i = 0; i < m; ++i)
        {
            const int a = ring[(i + m - 1) % m], b = ring[i], c = ring[(i + 1) % m];
            if (cross(a, b, c) <= 0)
                continue; // reflex or flat corner, not an ear
            bool empty = true;
            for (int j = 0; j < m && empty; ++j)
            {
                const int t = ring[j];
                if (t == a || t == b || t == c)
                    continue;
                if (inside(a, b, c, t))
                    empty = false;
            }
            if (!empty)
                continue;
            out.insert(out.end(), { a, b, c });
            ring.erase(ring.begin() + i);
            clipped = true;
            break;
        }
        if (!clipped)
        {
            // Degenerate or self-intersecting polygon: fan the rest so the face is not lost.
            for (size_t i = 1; i + 1 < ring.size(); ++i)
                out.insert(out.end(), { ring[0], ring[i], ring[i + 1] });
            return;
        }
    }
    if (ring.size() == 3)
        out.insert(out.end(), { ring[0], ring[1], ring[2] });
}

// ---- Import state ----------------------------------------------------------------------------------------------------------------------

struct Context
{
    const Options& options;
    ImportResult& result;
    UsdTimeCode time = UsdTimeCode::EarliestTime();

    std::vector<std::unique_ptr<aiMesh>> meshes;
    std::vector<std::unique_ptr<aiMaterial>> materials;
    std::map<std::array<int, 4>, unsigned> palette;

    // Materials and textures (step U3).
    std::vector<std::unique_ptr<aiTexture>> textures;
    std::map<std::string, int> textureByKey;     // resolved asset path -> index in `textures`
    std::map<SdfPath, int> materialByPath;       // USD material prim -> index in `materials` (-1: not convertible)
    std::set<int> vertexColourMaterials;         // materials whose base colour is the mesh's displayColor (a UsdPrimvarReader_float3): the mesh keeps its vertex colours
    UsdShadeMaterialBindingAPI::BindingsCache bindingsCache;
    UsdShadeMaterialBindingAPI::CollectionQueryCache collectionCache;
    size_t materialsConverted = 0, materialsUnsupported = 0, texturesEmbedded = 0, textureBytes = 0, texturesFailed = 0, splitMeshes = 0, texturesBaked = 0, texturesConverted = 0;
    std::set<std::string> materialNotes;         // distinct notes about things in materials that are not carried over (capped)

    // Material variant sets (step V1): the meshes made from a USD mesh prim, as (material of the group of faces, index in `meshes`).
    std::map<SdfPath, std::vector<std::pair<int, int>>> meshGroups;
    size_t variantSetsMaterial = 0, variantSetsOther = 0, variantsMaterial = 0;
    size_t variantSetsSubset = 0, variantsSubset = 0, subsetSkinnedSkipped = 0, subsetCapSkipped = 0, variantMeshesExtracted = 0, nestedVariantSets = 0;
    std::map<SdfPath, aiNode*> nodeByPath;              // prim -> the node built for it (variant parts are hung below the nearest one)
    std::vector<std::string> variantRejections; // why a set was not taken as a material set (first few)

    // Native instancing (step U4): a mesh inside an instanced prototype is converted once; every instance's node refers to the same aiMesh
    // entries (assimp allows several nodes to use one mesh). The viewer's loader still places each occurrence separately.
    std::map<SdfPath, std::vector<int>> meshesByPrototypePrim;
    size_t sharedMeshUses = 0, sharedTriangles = 0, instanceProxyMeshes = 0, prototypeCount = 0;
    bool shareInstances = std::getenv("MODELVIEWER_USD_NO_SHARING") == nullptr;

    void note(const std::string& text)
    {
        if (materialNotes.size() < 24)
            materialNotes.insert(text);
    }

    size_t primCount = 0;
    size_t triangles = 0;
    size_t invalidMeshes = 0, emptyMeshes = 0, subdividedMeshes = 0, normalsComputed = 0, collapsedTriangles = 0, holeFaces = 0;
    size_t proxyOrGuide = 0, resetXforms = 0, skinnedRoots = 0, droppedChannels = 0;

    // Skeletons and skinning (step U7b).
    UsdSkelCache skelCache;
    struct SkinTarget
    {
        SdfPath skeleton;
        UsdSkelSkinningQuery query;
    };
    std::map<SdfPath, SkinTarget> skinTargets;          // skinned mesh prim -> its skeleton and its skinning query
    std::map<std::string, std::string> jointNodeNames;  // skeleton path + "|" + joint token -> unique node name
    std::set<std::string> usedJointNames;
    size_t skeletonNodes = 0, jointNodeCount = 0, skinnedMeshes = 0, skinnedTooManyJoints = 0, skinnedCutPoints = 0;
    size_t skinnedUnweightedPoints = 0, skinnedFailed = 0, maxJointsPerMesh = 0, maxJointsRejected = 0;
    size_t skinnedSplitMeshes = 0, skinnedSplitParts = 0; // meshes cut into parts of at most 128 joints, and the parts they became
    size_t morphMeshes = 0, morphShapes = 0, morphInbetweens = 0, morphActiveShapes = 0, morphBroken = 0; // blend shapes (step B1)
    struct MorphMesh
    {
        SdfPath skeleton;
        std::vector<TfToken> names; // the mesh's blend shape names, in the order of its morph targets
    };
    std::map<SdfPath, MorphMesh> morphMeshByPath; // mesh prim -> the blend shapes it got as morph targets (step B2)
    size_t morphChannels = 0;                     // weight channels of the clips

    // Skeleton animation (step U7c).
    std::vector<std::unique_ptr<aiAnimation>> animations;
    std::set<SdfPath> boundSkeletons;      // skeletons some skinned mesh is bound to
    size_t unboundSkeletonClips = 0;       // animations of skeletons no mesh uses: not imported (they would play nothing)
    double timeCodesPerSecond = 24.0; // the stage's effective timeCodesPerSecond
    size_t clipsBuilt = 0, clipChannels = 0, clipFrames = 0, clipJointChannels = 0, movingPrims = 0;
    struct MovingNode
    {
        aiNode* node;
        UsdPrim prim;
    };
    struct SkeletonInfo
    {
        UsdPrim prim;
        std::vector<std::string> names;
        std::vector<GfMatrix4d> staticLocal;
    };
    std::vector<MovingNode> movingNodes;          // nodes of prims whose transform has time samples
    std::vector<SkeletonInfo> skeletons;          // skeletons some skinned mesh is bound to
    std::set<std::string> animationVariantSets;   // "<holder>|<set>" of variant sets lowered to clips
    double clipSeconds = 0.0;
    std::map<std::string, size_t> skippedTypes;

    Context(const Options& o, ImportResult& r) : options(o), result(r) {}

    void check() const
    {
        if (options.cancelled && options.cancelled())
            cancelledError();
    }

    // A flat PBR material of one colour (the file's display colour). Real UsdPreviewSurface materials arrive in step U3.
    unsigned colourMaterial(float r, float g, float b, float a)
    {
        auto byte = [](float v) { return static_cast<int>(std::lround(std::min(1.0f, std::max(0.0f, v)) * 255.0f)); };
        const std::array<int, 4> key = { byte(r), byte(g), byte(b), byte(a) };
        const auto found = palette.find(key);
        if (found != palette.end())
            return found->second;
        auto material = std::make_unique<aiMaterial>();
        char name[40];
        std::snprintf(name, sizeof(name), "usd_color_%02x%02x%02x", key[0], key[1], key[2]);
        const aiString materialName(name);
        const aiColor4D color(key[0] / 255.0f, key[1] / 255.0f, key[2] / 255.0f, key[3] / 255.0f);
        const aiColor3D ambient(0, 0, 0), specular(0.2f, 0.2f, 0.2f);
        const ai_real metallic = 0, roughness = 0.6f, shininess = 24, opacity = color.a;
        const int shading = aiShadingMode_PBR_BRDF;
        material->AddProperty(&materialName, AI_MATKEY_NAME);
        material->AddProperty(&color, 1, AI_MATKEY_BASE_COLOR);
        material->AddProperty(&color, 1, AI_MATKEY_COLOR_DIFFUSE);
        material->AddProperty(&ambient, 1, AI_MATKEY_COLOR_AMBIENT);
        material->AddProperty(&specular, 1, AI_MATKEY_COLOR_SPECULAR);
        material->AddProperty(&metallic, 1, AI_MATKEY_METALLIC_FACTOR);
        material->AddProperty(&roughness, 1, AI_MATKEY_ROUGHNESS_FACTOR);
        material->AddProperty(&shininess, 1, AI_MATKEY_SHININESS);
        material->AddProperty(&opacity, 1, AI_MATKEY_OPACITY);
        material->AddProperty(&shading, 1, AI_MATKEY_SHADING_MODEL);
        const unsigned index = static_cast<unsigned>(materials.size());
        palette[key] = index;
        materials.push_back(std::move(material));
        return index;
    }
};

// ---- Materials and textures (UsdPreviewSurface) -----------------------------------------------------------------------------------------

// What an input of a shader gives: a constant value, or the output of another node (a texture reader, mostly).
struct InputValue
{
    bool present = false;
    bool fromNode = false;
    UsdShadeShader node;
    TfToken outputName;
    VtValue value;
};

InputValue resolveInput(const UsdShadeShader& shader, const char* name, UsdTimeCode time);

// MaterialX graphs (Apple's tools write them next to or instead of a UsdPreviewSurface): pass-through nodes are followed and the normal
// decode (image * 2 - 1) leaves the image. Colour graphs are evaluated by MaterialXBake (see convertMaterial).
void seeThroughMaterialX(InputValue& r, UsdTimeCode time)
{
    for (int guard = 0; r.fromNode && guard < 8; ++guard)
    {
        TfToken id;
        r.node.GetShaderId(&id);
        const std::string text = id.GetString();
        const char* follow = nullptr;
        if (text.rfind("ND_dot_", 0) == 0)
            follow = "in";
        else if (text == "ND_subtract_vector3FA" || text == "ND_multiply_vector3FA")
            follow = "in1";
        else
            break;
        InputValue next = resolveInput(r.node, follow, time);
        if (!next.present)
            break;
        r = next;
    }
}

InputValue resolveInput(const UsdShadeShader& shader, const char* name, UsdTimeCode time)
{
    InputValue r;
    const UsdShadeInput input = shader.GetInput(TfToken(name));
    if (!input)
        return r;
    const UsdShadeAttributeVector producing = UsdShadeUtils::GetValueProducingAttributes(input);
    if (producing.empty())
        return r;
    const UsdAttribute& attribute = producing.front();
    const std::pair<TfToken, UsdShadeAttributeType> parts = UsdShadeUtils::GetBaseNameAndType(attribute.GetName());
    if (parts.second == UsdShadeAttributeType::Output)
    {
        r.node = UsdShadeShader(attribute.GetPrim());
        r.outputName = parts.first;
        r.fromNode = static_cast<bool>(r.node);
        r.present = r.fromNode;
    }
    else
        r.present = attribute.Get(&r.value, time) && !r.value.IsEmpty();
    seeThroughMaterialX(r, time);
    return r;
}

bool asFloat(const VtValue& v, float& out)
{
    if (v.IsHolding<float>())
        out = v.UncheckedGet<float>();
    else if (v.IsHolding<double>())
        out = static_cast<float>(v.UncheckedGet<double>());
    else if (v.IsHolding<int>())
        out = static_cast<float>(v.UncheckedGet<int>());
    else
        return false;
    return true;
}

bool asColor(const VtValue& v, aiColor3D& out)
{
    if (v.IsHolding<GfVec3f>())
    {
        const GfVec3f c = v.UncheckedGet<GfVec3f>();
        out = aiColor3D(c[0], c[1], c[2]);
        return true;
    }
    if (v.IsHolding<GfVec3d>())
    {
        const GfVec3d c = v.UncheckedGet<GfVec3d>();
        out = aiColor3D(static_cast<float>(c[0]), static_cast<float>(c[1]), static_cast<float>(c[2]));
        return true;
    }
    return false;
}

std::string shaderIdOf(const UsdShadeShader& shader)
{
    TfToken id;
    shader.GetShaderId(&id);
    return id.GetString();
}

// A UsdUVTexture node as the viewer's material model sees it.
struct TextureUse
{
    int image = -1;   // index in Context::textures
    int channel = -1; // 0..3 for the r, g, b, a output; -1 for rgb
    int wrapU = aiTextureMapMode_Wrap, wrapV = aiTextureMapMode_Wrap;
    bool hasTransform = false;
    aiUVTransform transform;
    int uvSet = 0;    // 0: the first UV set ("st"), 1: the second ("st1")
    bool colour = false; // the image is a colour (base colour, emissive): a declared colour space other than sRGB is converted
    float scale[4] = { 1, 1, 1, 1 };
    float bias[4] = { 0, 0, 0, 0 };
};

// The bytes of a texture file (from disk or from inside a .usdz) become an embedded, still compressed, assimp texture "*N".
int embedImage(Context& ctx, const SdfAssetPath& asset, const std::string& colourSpace = std::string())
{
    const std::string authored = asset.GetAssetPath();
    const std::string resolved = asset.GetResolvedPath();
    if (authored.find("<UDIM>") != std::string::npos)
    {
        ctx.note("texture sets with <UDIM> tiles are not imported");
        ++ctx.texturesFailed;
        return -1;
    }
    if (resolved.empty())
    {
        ctx.note("a texture file could not be found: " + authored);
        ++ctx.texturesFailed;
        return -1;
    }
    const UsdImport::ColorSpaceInfo space = UsdImport::classifyColorSpace(colourSpace);
    const bool convert = space.needsConversion();
    const std::string cacheKey = convert ? resolved + "#cs:" + colourSpace : resolved;
    const auto found = ctx.textureByKey.find(cacheKey);
    if (found != ctx.textureByKey.end())
        return found->second;

    constexpr size_t maxBytes = 64u * 1024u * 1024u; // the viewer's own limit for one embedded image
    const std::shared_ptr<ArAsset> data = ArGetResolver().OpenAsset(ArResolvedPath(resolved));
    const size_t size = data ? data->GetSize() : 0;
    if (!data || size == 0 || size > maxBytes)
    {
        ctx.note("a texture file could not be read or is larger than 64 MB: " + authored);
        ++ctx.texturesFailed;
        ctx.textureByKey[cacheKey] = -1;
        return -1;
    }
    const std::shared_ptr<const char> buffer = data->GetBuffer();
    if (!buffer)
    {
        ++ctx.texturesFailed;
        ctx.textureByKey[cacheKey] = -1;
        return -1;
    }

    std::string extension;
    {
        const size_t dot = authored.find_last_of('.');
        if (dot != std::string::npos)
            extension = authored.substr(dot + 1);
        for (char& c : extension)
            c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        if (extension == "jpeg")
            extension = "jpg";
        if (extension == "exr" || extension == "hdr" || extension == "tx" || extension == "tex" || extension == "dds")
            ctx.note("textures in the ." + extension + " format may not display");
    }
    // A colour image in a declared space other than sRGB Rec.709 (Display P3, a linear space) is converted once, here; the viewer reads
    // colour textures as sRGB. A failure keeps the original bytes and says so.
    std::vector<unsigned char> converted;
    const char* imageBytes = buffer.get();
    size_t imageSize = size;
    if (convert)
    {
        std::string convertedExtension, message;
        if (UsdImport::convertImageToSrgb(space, reinterpret_cast<const unsigned char*>(buffer.get()), size, extension, converted, convertedExtension, message))
        {
            imageBytes = reinterpret_cast<const char*>(converted.data());
            imageSize = converted.size();
            extension = convertedExtension;
            ++ctx.texturesConverted;
        }
        else
            ctx.note("a texture in the colour space \"" + colourSpace + "\" could not be converted to sRGB (" + message + "); it is shown unconverted: " + authored);
    }
    auto texture = std::make_unique<aiTexture>();
    texture->mWidth = static_cast<unsigned>(imageSize);
    texture->mHeight = 0;
    std::memset(texture->achFormatHint, 0, sizeof(texture->achFormatHint));
    std::memcpy(texture->achFormatHint, extension.c_str(), std::min(extension.size(), sizeof(texture->achFormatHint) - 1));
    const size_t texels = (imageSize + sizeof(aiTexel) - 1) / sizeof(aiTexel);
    texture->pcData = new aiTexel[texels]{};
    std::memcpy(texture->pcData, imageBytes, imageSize);
    {
        const size_t slash = authored.find_last_of("/\\");
        texture->mFilename = aiString(slash == std::string::npos ? authored : authored.substr(slash + 1));
    }
    const int index = static_cast<int>(ctx.textures.size());
    ctx.textures.push_back(std::move(texture));
    ctx.textureByKey[cacheKey] = index;
    ++ctx.texturesEmbedded;
    ctx.textureBytes += imageSize;
    return index;
}

// An image made by the importer itself (a baked MaterialX graph) becomes an embedded texture "*N" like the files do.
int embedBytes(Context& ctx, const std::string& key, const std::vector<unsigned char>& bytes, const std::string& extension, const std::string& fileName)
{
    auto texture = std::make_unique<aiTexture>();
    texture->mWidth = static_cast<unsigned>(bytes.size());
    texture->mHeight = 0;
    std::memset(texture->achFormatHint, 0, sizeof(texture->achFormatHint));
    std::memcpy(texture->achFormatHint, extension.c_str(), std::min(extension.size(), sizeof(texture->achFormatHint) - 1));
    const size_t texels = (bytes.size() + sizeof(aiTexel) - 1) / sizeof(aiTexel);
    texture->pcData = new aiTexel[texels]{};
    std::memcpy(texture->pcData, bytes.data(), bytes.size());
    texture->mFilename = aiString(fileName);
    const int index = static_cast<int>(ctx.textures.size());
    ctx.textures.push_back(std::move(texture));
    ctx.textureByKey[key] = index;
    ++ctx.texturesEmbedded;
    ctx.textureBytes += bytes.size();
    return index;
}

// A colour input fed by a MaterialX graph (hue shift, tint, mask, ...) is evaluated per pixel into one image (MaterialXBake). Returns the
// index of the embedded image, or -1 when the graph holds something the evaluator does not support (a note says what).
int bakeColorGraph(Context& ctx, const InputValue& input, const std::string& materialName)
{
    if (!input.fromNode || !UsdImport::MaterialXBake::isGraphNode(shaderIdOf(input.node)))
        return -1;
    const std::string key = "mtlx-bake:" + input.node.GetPath().GetString() + "." + input.outputName.GetString();
    const auto found = ctx.textureByKey.find(key);
    if (found != ctx.textureByKey.end())
        return found->second;
    UsdImport::MaterialXBake bake;
    UsdImport::MaterialXBake::Image image;
    std::string message;
    int index = -1;
    if (bake.bakeColor(input.node, input.outputName, ctx.time, image, message))
    {
        index = embedBytes(ctx, key, image.bytes, "jpg", materialName + "_mtlx_baked.jpg");
        ++ctx.texturesBaked;
    }
    else
    {
        ctx.note("material " + materialName + ": the MaterialX colour graph could not be evaluated (" + message + "); its base image is used");
        ctx.textureByKey[key] = -1;
    }
    return index;
}

int wrapOf(const UsdShadeShader& node, const char* name, UsdTimeCode time)
{
    const InputValue w = resolveInput(node, name, time);
    if (w.present && !w.fromNode && w.value.IsHolding<TfToken>())
    {
        const std::string mode = w.value.UncheckedGet<TfToken>().GetString();
        if (mode == "clamp" || mode == "black")
            return aiTextureMapMode_Clamp;
        if (mode == "mirror")
            return aiTextureMapMode_Mirror;
    }
    return aiTextureMapMode_Wrap;
}

int mtlxWrapOf(const UsdShadeShader& node, const char* name, UsdTimeCode time)
{
    const InputValue w = resolveInput(node, name, time);
    std::string mode;
    if (w.present && !w.fromNode)
    {
        if (w.value.IsHolding<TfToken>())
            mode = w.value.UncheckedGet<TfToken>().GetString();
        else if (w.value.IsHolding<std::string>())
            mode = w.value.UncheckedGet<std::string>();
    }
    if (mode == "clamp" || mode == "constant")
        return aiTextureMapMode_Clamp;
    if (mode == "mirror")
        return aiTextureMapMode_Mirror;
    return aiTextureMapMode_Wrap; // "periodic" (the default)
}

// The colour space a texture declares for its image (AOUSD Core Specification, Color): the colorSpace metadata of the file attribute, else the
// UsdUVTexture sourceColorSpace token, else a ColorSpaceAPI (colorSpace:name) on the shader's prim or the nearest ancestor that has one. Empty for
// "auto", "raw" and nothing authored.
std::string declaredColourSpace(const UsdShadeShader& node, UsdTimeCode t)
{
    if (const UsdShadeInput file = node.GetInput(TfToken("file")))
    {
        const TfToken authored = file.GetAttr().GetColorSpace();
        if (!authored.IsEmpty())
            return authored.GetString();
    }
    const InputValue source = resolveInput(node, "sourceColorSpace", t);
    if (source.present && !source.fromNode)
    {
        if (source.value.IsHolding<TfToken>())
            return source.value.UncheckedGet<TfToken>().GetString();
        if (source.value.IsHolding<std::string>())
            return source.value.UncheckedGet<std::string>();
    }
    if (!source.present || source.fromNode)
    {
        const TfToken inherited = UsdColorSpaceAPI::ComputeColorSpaceName(node.GetPrim());
        if (!inherited.IsEmpty())
            return inherited.GetString();
    }
    return std::string();
}

// A MaterialX image node (ND_image_color3, ND_image_float, ND_image_vector3, ...).
bool readMtlxImage(Context& ctx, const InputValue& input, TextureUse& use)
{
    const UsdTimeCode t = ctx.time;
    const InputValue file = resolveInput(input.node, "file", t);
    if (!file.present || file.fromNode || !file.value.IsHolding<SdfAssetPath>())
        return false;
    use.image = embedImage(ctx, file.value.UncheckedGet<SdfAssetPath>(), use.colour ? declaredColourSpace(input.node, t) : std::string());
    if (use.image < 0)
        return false;
    use.channel = -1;
    use.wrapU = mtlxWrapOf(input.node, "uaddressmode", t);
    use.wrapV = mtlxWrapOf(input.node, "vaddressmode", t);
    const InputValue st = resolveInput(input.node, "texcoord", t);
    if (st.fromNode)
    {
        const std::string stId = shaderIdOf(st.node);
        if (stId.rfind("ND_place2d", 0) == 0)
            ctx.note("a MaterialX texture coordinate transform (place2d) is not carried over");
    }
    return true;
}

bool readUsdTexture(Context& ctx, const InputValue& input, TextureUse& use);

// A texture input: a UsdUVTexture node, or the MaterialX equivalent (an image node, behind a ND_normalmap node for normal maps).
bool readTexture(Context& ctx, const InputValue& input, TextureUse& use)
{
    if (!input.fromNode)
        return false;
    InputValue source = input;
    std::string id = shaderIdOf(source.node);
    if (id == "ND_normalmap")
    {
        const InputValue inner = resolveInput(source.node, "in", ctx.time);
        if (!inner.fromNode)
            return false;
        source = inner;
        id = shaderIdOf(source.node);
    }
    if (id.rfind("ND_image_", 0) == 0)
        return readMtlxImage(ctx, source, use);
    return readUsdTexture(ctx, source, use);
}

bool readUsdTexture(Context& ctx, const InputValue& input, TextureUse& use)
{
    if (!input.fromNode)
        return false;
    const UsdTimeCode t = ctx.time;
    const std::string id = shaderIdOf(input.node);
    if (id != "UsdUVTexture")
    {
        ctx.note("shader nodes of type " + (id.empty() ? std::string("(unknown)") : id) + " are not supported; the input is ignored");
        return false;
    }
    const InputValue file = resolveInput(input.node, "file", t);
    if (!file.present || file.fromNode || !file.value.IsHolding<SdfAssetPath>())
        return false;
    use.image = embedImage(ctx, file.value.UncheckedGet<SdfAssetPath>(), use.colour ? declaredColourSpace(input.node, t) : std::string());
    if (use.image < 0)
        return false;

    const std::string out = input.outputName.GetString();
    use.channel = out == "r" ? 0 : out == "g" ? 1 : out == "b" ? 2 : out == "a" ? 3 : -1;
    use.wrapU = wrapOf(input.node, "wrapS", t);
    use.wrapV = wrapOf(input.node, "wrapT", t);
    {
        const InputValue scale = resolveInput(input.node, "scale", t);
        if (scale.present && !scale.fromNode && scale.value.IsHolding<GfVec4f>())
            for (int i = 0; i < 4; ++i)
                use.scale[i] = scale.value.UncheckedGet<GfVec4f>()[i];
        const InputValue bias = resolveInput(input.node, "bias", t);
        if (bias.present && !bias.fromNode && bias.value.IsHolding<GfVec4f>())
            for (int i = 0; i < 4; ++i)
                use.bias[i] = bias.value.UncheckedGet<GfVec4f>()[i];
    }

    // Texture coordinates: a primvar reader, optionally behind a UsdTransform2d.
    const InputValue st = resolveInput(input.node, "st", t);
    UsdShadeShader reader;
    if (st.fromNode)
    {
        if (shaderIdOf(st.node) == "UsdTransform2d")
        {
            float rotation = 0;
            GfVec2f scale(1.0f, 1.0f), translation(0.0f, 0.0f);
            const InputValue r = resolveInput(st.node, "rotation", t);
            if (r.present && !r.fromNode)
                asFloat(r.value, rotation);
            const InputValue s = resolveInput(st.node, "scale", t);
            if (s.present && !s.fromNode && s.value.IsHolding<GfVec2f>())
                scale = s.value.UncheckedGet<GfVec2f>();
            const InputValue tr = resolveInput(st.node, "translation", t);
            if (tr.present && !tr.fromNode && tr.value.IsHolding<GfVec2f>())
                translation = tr.value.UncheckedGet<GfVec2f>();
            // UsdTransform2d: scale, then rotation (degrees, counter-clockwise), then translation, with V up. The viewer applies the glTF
            // KHR_texture_transform to (u, 1 - v) in image space. The two agree when the rotation and scale carry over and the translation is
            // (x - sin(r) * scale.y, 1 - y - cos(r) * scale.y): the inverse of what the exporter writes.
            const float radians = rotation * 3.14159265358979f / 180.0f, sr = std::sin(radians), cr = std::cos(radians);
            use.hasTransform = true;
            use.transform.mScaling = aiVector2D(scale[0], scale[1]);
            use.transform.mRotation = radians;
            use.transform.mTranslation = aiVector2D(translation[0] - sr * scale[1], 1.0f - translation[1] - cr * scale[1]);
            const InputValue inner = resolveInput(st.node, "in", t);
            if (inner.fromNode)
                reader = inner.node;
        }
        else
            reader = st.node;
    }
    if (reader && shaderIdOf(reader) == "UsdPrimvarReader_float2")
    {
        const InputValue name = resolveInput(reader, "varname", t);
        std::string varname;
        if (name.present && !name.fromNode)
        {
            if (name.value.IsHolding<std::string>())
                varname = name.value.UncheckedGet<std::string>();
            else if (name.value.IsHolding<TfToken>())
                varname = name.value.UncheckedGet<TfToken>().GetString();
        }
        if (varname == "st1")
            use.uvSet = 1;
        else if (!varname.empty() && varname != "st")
            ctx.note("textures read the UV set \"" + varname + "\"; the first UV set of the mesh is used");
    }
    return true;
}

void addTexture(aiMaterial& material, aiTextureType type, const TextureUse& use, bool channelMatters)
{
    const aiString path("*" + std::to_string(use.image));
    material.AddProperty(&path, AI_MATKEY_TEXTURE(type, 0));
    const int uvIndex = use.uvSet, wrapU = use.wrapU, wrapV = use.wrapV, magFilter = 9729, minFilter = 9987;
    material.AddProperty(&uvIndex, 1, AI_MATKEY_UVWSRC(type, 0));
    material.AddProperty(&wrapU, 1, AI_MATKEY_MAPPINGMODE_U(type, 0));
    material.AddProperty(&wrapV, 1, AI_MATKEY_MAPPINGMODE_V(type, 0));
    material.AddProperty(&magFilter, 1, AI_MATKEY_GLTF_MAPPINGFILTER_MAG(type, 0));
    material.AddProperty(&minFilter, 1, AI_MATKEY_GLTF_MAPPINGFILTER_MIN(type, 0));
    if (use.hasTransform)
        material.AddProperty(&use.transform, 1, AI_MATKEY_UVTRANSFORM(type, 0));
    // The channel of a single-value texture (roughness from "g" of a packed image, opacity from "a", ...). The material loader applies it.
    if (channelMatters && use.channel >= 0)
    {
        const int channel = use.channel;
        material.AddProperty(&channel, 1, "$mat.usd.channel", static_cast<unsigned>(type), 0u);
    }
}

// Tangents for a mesh with a normal map (what aiProcess_CalcTangentSpace does for the formats Assimp reads; the USD importer does
// not go through Assimp's post-processing, and the ADS shader needs them to light a normal map). Degenerate triangles are skipped.
void computeTangents(aiMesh& mesh)
{
    if (!mesh.HasNormals() || !mesh.HasTextureCoords(0) || mesh.mTangents || mesh.mNumVertices == 0)
        return;
    std::vector<aiVector3D> tan(mesh.mNumVertices, aiVector3D(0, 0, 0)), bitan(mesh.mNumVertices, aiVector3D(0, 0, 0));
    for (unsigned f = 0; f < mesh.mNumFaces; ++f)
    {
        const aiFace& face = mesh.mFaces[f];
        if (face.mNumIndices != 3)
            continue;
        const unsigned a = face.mIndices[0], b = face.mIndices[1], c = face.mIndices[2];
        const aiVector3D e1 = mesh.mVertices[b] - mesh.mVertices[a], e2 = mesh.mVertices[c] - mesh.mVertices[a];
        const float s1 = mesh.mTextureCoords[0][b].x - mesh.mTextureCoords[0][a].x, t1 = mesh.mTextureCoords[0][b].y - mesh.mTextureCoords[0][a].y;
        const float s2 = mesh.mTextureCoords[0][c].x - mesh.mTextureCoords[0][a].x, t2 = mesh.mTextureCoords[0][c].y - mesh.mTextureCoords[0][a].y;
        const float det = s1 * t2 - s2 * t1;
        if (!std::isfinite(det) || std::fabs(det) < 1e-20f)
            continue;
        const aiVector3D t = (e1 * t2 - e2 * t1) / det, bt = (e2 * s1 - e1 * s2) / det;
        for (unsigned i : { a, b, c })
        {
            tan[i] += t;
            bitan[i] += bt;
        }
    }
    mesh.mTangents = new aiVector3D[mesh.mNumVertices];
    mesh.mBitangents = new aiVector3D[mesh.mNumVertices];
    for (unsigned i = 0; i < mesh.mNumVertices; ++i)
    {
        const aiVector3D n = mesh.mNormals[i];
        aiVector3D t = tan[i] - n * (n * tan[i]);
        if (t.SquareLength() < 1e-20f)
        {
            // No usable UV direction: any vector perpendicular to the normal.
            t = std::fabs(n.x) < 0.9f ? aiVector3D(1, 0, 0) ^ n : aiVector3D(0, 1, 0) ^ n;
        }
        t.NormalizeSafe();
        aiVector3D b = n ^ t;
        if (b * bitan[i] < 0.0f)
            b = -b; // mirrored UV chart: keep the handedness the texture was authored with
        b.NormalizeSafe();
        mesh.mTangents[i] = t;
        mesh.mBitangents[i] = b;
    }
}

// True when `input` is fed by a UsdPrimvarReader_float3 that reads the mesh's displayColor.
bool isDisplayColourReader(const InputValue& input, UsdTimeCode t)
{
    if (!input.fromNode || shaderIdOf(input.node) != "UsdPrimvarReader_float3")
        return false;
    const InputValue name = resolveInput(input.node, "varname", t);
    if (!name.present || name.fromNode)
        return false;
    if (name.value.IsHolding<TfToken>())
        return name.value.UncheckedGet<TfToken>() == TfToken("displayColor");
    if (name.value.IsHolding<std::string>())
        return name.value.UncheckedGet<std::string>() == "displayColor";
    return false;
}

// Returns the index in ctx.materials, or -1 when the material has no UsdPreviewSurface.
int convertMaterial(const UsdShadeMaterial& usdMaterial, Context& ctx)
{
    const UsdTimeCode t = ctx.time;
    const std::string materialName = usdMaterial.GetPrim().GetName().GetString();
    // A material may carry both a plain UsdPreviewSurface (the universal output) and a MaterialX graph (outputs:mtlx:surface); the default
    // lookup can pick the graph, whose inputs are nodes the importer cannot evaluate. The universal surface is tried first.
    UsdShadeShader surface = usdMaterial.ComputeSurfaceSource(std::vector<TfToken>{ UsdShadeTokens->universalRenderContext });
    if (!surface || shaderIdOf(surface) != "UsdPreviewSurface")
        surface = usdMaterial.ComputeSurfaceSource();
    if (!surface)
    {
        // Some files author the surface only on a render-context output (outputs:<context>:surface), or leave it
        // unconnected; try every surface output, then any UsdPreviewSurface shader below the material.
        for (const UsdShadeOutput& out : usdMaterial.GetOutputs(false))
        {
            const std::string outName = out.GetBaseName().GetString();
            if (outName.size() < 7 || outName.compare(outName.size() - 7, 7, "surface") != 0)
                continue;
            const TfToken context(outName.size() > 7 ? outName.substr(0, outName.size() - 8) : std::string());
            surface = usdMaterial.ComputeSurfaceSource(std::vector<TfToken>{ context });
            if (surface)
                break;
        }
    }
    if (!surface)
    {
        for (const UsdPrim& child : UsdPrimRange(usdMaterial.GetPrim()))
        {
            UsdShadeShader candidate(child);
            if (candidate && shaderIdOf(candidate) == "UsdPreviewSurface")
            {
                surface = candidate;
                ctx.note("material " + materialName + ": the surface output is not connected; the UsdPreviewSurface node " + child.GetName().GetString() + " is used");
                break;
            }
        }
    }
    if (!surface)
    {
        ctx.note("material " + materialName + " has no surface shader; the display colour is used");
        ++ctx.materialsUnsupported;
        return -1;
    }
    const std::string id = shaderIdOf(surface);
    // ND_UsdPreviewSurface_surfaceshader is MaterialX's UsdPreviewSurface; it has the same input names.
    // RealityKit's unlit surface (Apple's tools write it for flat-coloured parts such as eyes): carried as a rough, non-metallic material
    // of its "color" input; the viewer has no unlit mode.
    const bool unlit = (id == "ND_realitykit_unlit_surfaceshader");
    if (!unlit && id != "UsdPreviewSurface" && id != "ND_UsdPreviewSurface_surfaceshader")
    {
        ctx.note("surface shaders of type " + (id.empty() ? std::string("(unknown)") : id) + " are not supported (only UsdPreviewSurface); the display colour is used");
        ++ctx.materialsUnsupported;
        return -1;
    }

    auto material = std::make_unique<aiMaterial>();

    // Base colour.
    aiColor3D baseColor(0.18f, 0.18f, 0.18f);
    int baseColorImage = -1;
    bool vertexColour = false;
    {
        InputValue in = resolveInput(surface, unlit ? "color" : "diffuseColor", t);
        if (in.present && !in.fromNode)
            asColor(in.value, baseColor);
        else if (in.present && isDisplayColourReader(in, t))
        {
            // The base colour is the mesh's own display colour (how USD says "vertex colours"): white here, the mesh keeps its colours and the
            // viewer multiplies them in.
            baseColor = aiColor3D(1, 1, 1);
            vertexColour = true;
        }
        else if (in.present)
        {
            TextureUse use;
            use.colour = true;
            const int baked = bakeColorGraph(ctx, in, materialName);
            if (baked >= 0)
                use.image = baked;
            bool have = baked >= 0;
            if (!have)
            {
                // Not evaluable: a colour mix falls back to the image it starts from (the base colour without the grading).
                if (in.fromNode && shaderIdOf(in.node) == "ND_mix_color3")
                {
                    const InputValue base = resolveInput(in.node, "bg", t);
                    if (base.present)
                        in = base;
                }
                have = readTexture(ctx, in, use);
            }
            if (have)
            {
                const bool noBias = use.bias[0] == 0 && use.bias[1] == 0 && use.bias[2] == 0;
                baseColor = noBias ? aiColor3D(std::min(1.0f, use.scale[0]), std::min(1.0f, use.scale[1]), std::min(1.0f, use.scale[2]))
                                   : aiColor3D(1, 1, 1);
                baseColorImage = use.image;
                addTexture(*material, aiTextureType_BASE_COLOR, use, false);
                addTexture(*material, aiTextureType_DIFFUSE, use, false);
            }
        }
    }

    // Opacity.
    float opacity = 1.0f, threshold = 0.0f;
    bool opacityTextured = false;
    {
        const InputValue in = resolveInput(surface, "opacity", t);
        if (in.present && !in.fromNode)
            asFloat(in.value, opacity);
        else if (in.present)
        {
            TextureUse use;
            if (readTexture(ctx, in, use))
            {
                opacityTextured = true;
                // Opacity read from the alpha of the base colour image (what glTF and our own export write): the base colour texture
                // already carries it, as in a glTF material, so no separate opacity map (the ADS shader reads such a map from red only).
                if (!(use.image == baseColorImage && use.channel == 3))
                    addTexture(*material, aiTextureType_OPACITY, use, true);
            }
        }
        const InputValue th = resolveInput(surface, "opacityThreshold", t);
        if (th.present && !th.fromNode)
            asFloat(th.value, threshold);
    }

    // Emission.
    aiColor3D emissive(0, 0, 0);
    {
        const InputValue in = resolveInput(surface, "emissiveColor", t);
        if (in.present && !in.fromNode)
            asColor(in.value, emissive);
        else if (in.present)
        {
            TextureUse use;
            use.colour = true;
            if (readTexture(ctx, in, use))
            {
                emissive = aiColor3D(std::min(1.0f, use.scale[0]), std::min(1.0f, use.scale[1]), std::min(1.0f, use.scale[2]));
                addTexture(*material, aiTextureType_EMISSIVE, use, false);
            }
        }
    }

    // Metallic and roughness (single-value inputs, each its own texture).
    float metallic = 0.0f, roughness = unlit ? 1.0f : 0.5f;
    if (!unlit)
    {
        const InputValue in = resolveInput(surface, "metallic", t);
        if (in.present && !in.fromNode)
            asFloat(in.value, metallic);
        else if (in.present)
        {
            TextureUse use;
            if (readTexture(ctx, in, use))
            {
                metallic = 1.0f;
                addTexture(*material, aiTextureType_METALNESS, use, true);
            }
        }
    }
    {
        const InputValue in = resolveInput(surface, "roughness", t);
        if (in.present && !in.fromNode)
            asFloat(in.value, roughness);
        else if (in.present)
        {
            TextureUse use;
            if (readTexture(ctx, in, use))
            {
                roughness = 1.0f;
                addTexture(*material, aiTextureType_DIFFUSE_ROUGHNESS, use, true);
            }
        }
    }

    // Normal map (tangent space) and occlusion.
    {
        const InputValue in = resolveInput(surface, "normal", t);
        if (in.present && in.fromNode)
        {
            TextureUse use;
            if (readTexture(ctx, in, use))
                addTexture(*material, aiTextureType_NORMALS, use, false);
        }
    }
    {
        const InputValue in = resolveInput(surface, "occlusion", t);
        if (in.present && in.fromNode)
        {
            TextureUse use;
            if (readTexture(ctx, in, use))
                addTexture(*material, aiTextureType_LIGHTMAP, use, true);
        }
    }

    // Constants the viewer can carry; the rest is noted.
    float ior = 1.5f, clearcoat = 0.0f, clearcoatRoughness = 0.01f;
    {
        const InputValue in = resolveInput(surface, "ior", t);
        if (in.present && !in.fromNode)
            asFloat(in.value, ior);
        const InputValue cc = resolveInput(surface, "clearcoat", t);
        if (cc.present && !cc.fromNode)
            asFloat(cc.value, clearcoat);
        const InputValue cr = resolveInput(surface, "clearcoatRoughness", t);
        if (cr.present && !cr.fromNode)
            asFloat(cr.value, clearcoatRoughness);
        const InputValue sw = resolveInput(surface, "useSpecularWorkflow", t);
        if (sw.present && !sw.fromNode && sw.value.IsHolding<int>() && sw.value.UncheckedGet<int>() != 0)
            ctx.note("the specular workflow (specularColor) is not carried over; the metallic workflow is used");
        if (resolveInput(surface, "displacement", t).present)
            ctx.note("displacement is not carried over");
    }

    const aiString name(materialName);
    const aiColor4D color(baseColor.r, baseColor.g, baseColor.b, 1.0f);
    const aiColor3D ambient(0, 0, 0), specular(0.2f, 0.2f, 0.2f);
    const ai_real shininess = 24;
    const ai_real opacityValue = opacityTextured ? 1.0f : opacity;
    const int shading = aiShadingMode_PBR_BRDF;
    material->AddProperty(&name, AI_MATKEY_NAME);
    material->AddProperty(&color, 1, AI_MATKEY_BASE_COLOR);
    material->AddProperty(&color, 1, AI_MATKEY_COLOR_DIFFUSE);
    material->AddProperty(&ambient, 1, AI_MATKEY_COLOR_AMBIENT);
    material->AddProperty(&specular, 1, AI_MATKEY_COLOR_SPECULAR);
    material->AddProperty(&emissive, 1, AI_MATKEY_COLOR_EMISSIVE);
    material->AddProperty(&metallic, 1, AI_MATKEY_METALLIC_FACTOR);
    material->AddProperty(&roughness, 1, AI_MATKEY_ROUGHNESS_FACTOR);
    material->AddProperty(&shininess, 1, AI_MATKEY_SHININESS);
    material->AddProperty(&opacityValue, 1, AI_MATKEY_OPACITY);
    material->AddProperty(&shading, 1, AI_MATKEY_SHADING_MODEL);
    if (std::fabs(ior - 1.5f) > 1e-4f)
        material->AddProperty(&ior, 1, AI_MATKEY_REFRACTI);
    if (clearcoat > 0.0f)
    {
        material->AddProperty(&clearcoat, 1, AI_MATKEY_CLEARCOAT_FACTOR);
        material->AddProperty(&clearcoatRoughness, 1, AI_MATKEY_CLEARCOAT_ROUGHNESS_FACTOR);
    }
    if (opacityTextured || opacity < 1.0f)
    {
        const bool masked = threshold > 0.0f;
        const aiString mode(masked ? "MASK" : "BLEND");
        material->AddProperty(&mode, "$mat.gltf.alphaMode", 0, 0);
        if (masked)
            material->AddProperty(&threshold, 1, "$mat.gltf.alphaCutoff", 0, 0);
    }

    const int index = static_cast<int>(ctx.materials.size());
    ctx.materials.push_back(std::move(material));
    if (vertexColour)
        ctx.vertexColourMaterials.insert(index);
    ++ctx.materialsConverted;
    return index;
}

// The material bound to a prim (a mesh or a GeomSubset), converted once per USD material. -1: none, or not convertible.
int materialFor(const UsdPrim& prim, Context& ctx)
{
    const UsdShadeMaterial bound = UsdShadeMaterialBindingAPI(prim).ComputeBoundMaterial(&ctx.bindingsCache, &ctx.collectionCache);
    if (!bound)
        return -1;
    const SdfPath path = bound.GetPath();
    const auto found = ctx.materialByPath.find(path);
    if (found != ctx.materialByPath.end())
        return found->second;
    const int index = convertMaterial(bound, ctx);
    ctx.materialByPath[path] = index;
    return index;
}

// The material of a mesh as the importer reads it: the bound material, and per face the material of a GeomSubset that overrides it
// (faceMaterial stays empty when no subset does). Used by the mesh conversion and by the material variant sets (step V1).
void faceMaterialsOf(const UsdGeomMesh& usdMesh, size_t nFaces, Context& ctx, int& boundMaterial, std::vector<int>& faceMaterial, bool& subsetMaterials)
{
    boundMaterial = materialFor(usdMesh.GetPrim(), ctx);
    faceMaterial.clear();
    subsetMaterials = false;
    for (const UsdGeomSubset& subset : UsdGeomSubset::GetGeomSubsets(usdMesh, UsdGeomTokens->face, UsdShadeTokens->materialBind))
    {
        const int m = materialFor(subset.GetPrim(), ctx);
        if (m < 0 || m == boundMaterial)
            continue;
        VtIntArray faces;
        if (!subset.GetIndicesAttr().Get(&faces, ctx.time))
            continue;
        if (faceMaterial.empty())
            faceMaterial.assign(nFaces, -1);
        for (int f : faces)
            if (f >= 0 && static_cast<size_t>(f) < nFaces && faceMaterial[static_cast<size_t>(f)] < 0)
            {
                faceMaterial[static_cast<size_t>(f)] = m;
                subsetMaterials = true;
            }
    }
}

// ---- Mesh conversion ------------------------------------------------------------------------------------------------------------------

aiMatrix4x4 toAssimp(const GfMatrix4d& m);

// ---- Skeletons and skinning (step U7b) --------------------------------------------------------------------------------------------------
//
// A USD skeleton becomes a node (the Skeleton prim) with one child node per joint, in the joint hierarchy, placed at the bind pose. A skinned
// mesh gets aiBones that name those nodes, so the viewer's skinning, animation panel and glTF export work as for a glTF file. Skinning of a
// point in USD (row vectors, skeleton space): p * geomBindTransform * inverse(bindTransform) * jointTransform. The viewer computes
// jointWorld * offsetMatrix * p; with the joint nodes at the skeleton's transform times the joint transform, the offset matrix of a joint is
// geomBindTransform * inverse(bindTransform) (written for column vectors by toAssimp). At the bind pose every joint then gives the authored points.

constexpr size_t MaxJointsPerMesh = 128; // jointMatrices[128] in the viewer's vertex shaders (step U7d lifts it)

// Unique node names for the joints of one skeleton: "<skeleton prim>:<joint leaf>", or the whole joint path when two joints share a leaf. A colon
// cannot occur in a prim name, so a joint node never collides with a prim node (the viewer finds joints by node name).
std::vector<std::string> jointNodeNamesOf(Context& ctx, const UsdPrim& skeletonPrim, const VtTokenArray& joints)
{
    std::vector<std::string> names(joints.size());
    const std::string skeletonKey = skeletonPrim.GetPath().GetString() + "|";
    if (!joints.empty() && ctx.jointNodeNames.count(skeletonKey + joints[0].GetString()))
    {
        for (size_t i = 0; i < joints.size(); ++i)
            names[i] = ctx.jointNodeNames[skeletonKey + joints[i].GetString()];
        return names;
    }
    const auto leafOf = [](const std::string& path) {
        const size_t slash = path.find_last_of('/');
        return slash == std::string::npos ? path : path.substr(slash + 1);
    };
    std::map<std::string, int> leafCount;
    for (const TfToken& joint : joints)
        ++leafCount[leafOf(joint.GetString())];
    for (size_t i = 0; i < joints.size(); ++i)
    {
        const std::string path = joints[i].GetString();
        const std::string leaf = leafOf(path);
        const std::string base = skeletonPrim.GetName().GetString() + ":" + (leafCount[leaf] == 1 ? leaf : path);
        std::string name = base;
        int number = 2;
        while (!ctx.usedJointNames.insert(name).second)
            name = base + "#" + std::to_string(number++);
        ctx.jointNodeNames[skeletonKey + path] = name;
        names[i] = name;
    }
    return names;
}

// The material the display colour stands in with when no material is bound: the constant colour (the default grey without any). -1 when the
// colour is not constant: it is then the mesh's vertex colours, which a variant cannot change.
int constantColourMaterial(const UsdGeomMesh& mesh, Context& ctx)
{
    const UsdGeomPrimvarsAPI primvars(mesh.GetPrim());
    float r = 0.7f, g = 0.7f, b = 0.7f, a = 1.0f;
    const UsdGeomPrimvar colour = primvars.FindPrimvarWithInheritance(TfToken("displayColor"));
    if (colour && colour.HasValue())
    {
        if (colour.GetInterpolation() != UsdGeomTokens->constant)
            return -1;
        VtValue value;
        if (colour.ComputeFlattened(&value, ctx.time) && value.IsHolding<VtVec3fArray>() && !value.UncheckedGet<VtVec3fArray>().empty())
        {
            const GfVec3f c = value.UncheckedGet<VtVec3fArray>()[0];
            r = c[0];
            g = c[1];
            b = c[2];
        }
    }
    const UsdGeomPrimvar opacity = primvars.FindPrimvarWithInheritance(TfToken("displayOpacity"));
    if (opacity && opacity.HasValue())
    {
        if (opacity.GetInterpolation() != UsdGeomTokens->constant)
            return -1;
        VtValue value;
        if (opacity.ComputeFlattened(&value, ctx.time) && value.IsHolding<VtFloatArray>() && !value.UncheckedGet<VtFloatArray>().empty())
            a = value.UncheckedGet<VtFloatArray>()[0];
    }
    return static_cast<int>(ctx.colourMaterial(r, g, b, a));
}

// The influences of one skinned prim, per point (the 4 largest) and per joint of the primitive's own joint order.
struct SkinPoints
{
    bool valid = false;
    std::vector<std::array<int, 4>> joint;   // per point: index into jointName, -1 for none
    std::vector<std::array<float, 4>> weight;
    std::vector<std::string> jointName;      // node name of each joint of the primitive's joint order
    std::vector<aiMatrix4x4> offset;         // aiBone offset matrix of each of those joints
};

SkinPoints prepareSkin(const UsdGeomMesh& usdMesh, size_t pointCount, Context& ctx)
{
    SkinPoints skin;
    const auto target = ctx.skinTargets.find(usdMesh.GetPath());
    if (target == ctx.skinTargets.end())
        return skin;
    const UsdSkelSkinningQuery& query = target->second.query;
    const UsdPrim skeletonPrim = usdMesh.GetPrim().GetStage()->GetPrimAtPath(target->second.skeleton);
    const UsdSkelSkeletonQuery skeletonQuery = ctx.skelCache.GetSkelQuery(UsdSkelSkeleton(skeletonPrim));
    if (!skeletonQuery)
    {
        ++ctx.skinnedFailed;
        return skin;
    }
    const VtTokenArray skeletonJoints = skeletonQuery.GetJointOrder();
    VtTokenArray order;
    if (!query.GetJointOrder(&order))
        order = skeletonJoints; // no joint list of its own: the indices refer to the skeleton's joints
    VtArray<GfMatrix4d> bind;
    VtIntArray indices;
    VtFloatArray weights;
    if (!skeletonQuery.GetJointWorldBindTransforms(&bind) || bind.size() != skeletonJoints.size()
        || !query.ComputeVaryingJointInfluences(pointCount, &indices, &weights, ctx.time))
    {
        ++ctx.skinnedFailed;
        return skin;
    }
    const size_t perPoint = pointCount ? indices.size() / pointCount : 0;
    if (perPoint == 0 || indices.size() != perPoint * pointCount || weights.size() != indices.size())
    {
        ++ctx.skinnedFailed;
        return skin;
    }

    const std::vector<std::string> nodeNames = jointNodeNamesOf(ctx, skeletonPrim, skeletonJoints);
    std::map<TfToken, size_t> skeletonIndex;
    for (size_t i = 0; i < skeletonJoints.size(); ++i)
        skeletonIndex[skeletonJoints[i]] = i;
    const GfMatrix4d geomBind = query.GetGeomBindTransform(ctx.time);
    skin.jointName.resize(order.size());
    skin.offset.resize(order.size());
    std::vector<char> known(order.size(), 0);
    for (size_t k = 0; k < order.size(); ++k)
    {
        const auto found = skeletonIndex.find(order[k]);
        if (found == skeletonIndex.end())
            continue;
        known[k] = 1;
        skin.jointName[k] = nodeNames[found->second];
        skin.offset[k] = toAssimp(geomBind * bind[found->second].GetInverse());
    }

    skin.joint.assign(pointCount, std::array<int, 4>{ -1, -1, -1, -1 });
    skin.weight.assign(pointCount, std::array<float, 4>{ 0, 0, 0, 0 });
    std::vector<std::pair<float, int>> candidates;
    for (size_t p = 0; p < pointCount; ++p)
    {
        candidates.clear();
        for (size_t s = 0; s < perPoint; ++s)
        {
            const int k = indices[p * perPoint + s];
            const float w = weights[p * perPoint + s];
            if (w > 0.0f && k >= 0 && static_cast<size_t>(k) < order.size() && known[static_cast<size_t>(k)])
                candidates.emplace_back(w, k);
        }
        std::stable_sort(candidates.begin(), candidates.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
        if (candidates.size() > 4)
        {
            ++ctx.skinnedCutPoints; // the viewer's vertex format holds 4 influences (step U7d lifts it)
            candidates.resize(4);
        }
        float total = 0.0f;
        for (const auto& c : candidates)
            total += c.first;
        if (total <= 0.0f)
            continue;
        for (size_t s = 0; s < candidates.size(); ++s)
        {
            skin.joint[p][s] = candidates[s].second;
            skin.weight[p][s] = candidates[s].first / total;
        }
    }
    skin.valid = true;
    return skin;
}

// Adds the aiBones of a mesh made from a skinned prim; pointOf(i) is the USD point of mesh vertex i.
template <class PointOf>
void attachBones(aiMesh& mesh, size_t vertexCount, const SkinPoints& skin, PointOf pointOf, Context& ctx)
{
    std::map<int, size_t> boneOf; // joint of the primitive's order -> bone number
    std::vector<int> joints;
    for (size_t i = 0; i < vertexCount; ++i)
        for (const int k : skin.joint[pointOf(i)])
            if (k >= 0 && boneOf.emplace(k, joints.size()).second)
                joints.push_back(k);
    if (joints.empty())
        return;
    if (joints.size() > MaxJointsPerMesh)
    {
        ++ctx.skinnedTooManyJoints;
        ctx.maxJointsRejected = std::max(ctx.maxJointsRejected, joints.size());
        return; // shown unskinned until the viewer takes more joints
    }
    std::vector<std::vector<aiVertexWeight>> perBone(joints.size());
    for (size_t i = 0; i < vertexCount; ++i)
    {
        const size_t p = pointOf(i);
        bool any = false;
        for (size_t s = 0; s < 4; ++s)
            if (skin.joint[p][s] >= 0)
            {
                perBone[boneOf[skin.joint[p][s]]].emplace_back(static_cast<unsigned>(i), skin.weight[p][s]);
                any = true;
            }
        if (!any)
        {
            perBone[0].emplace_back(static_cast<unsigned>(i), 1.0f); // a point without influences must not collapse to the origin
            ++ctx.skinnedUnweightedPoints;
        }
    }
    mesh.mNumBones = static_cast<unsigned>(joints.size());
    mesh.mBones = new aiBone*[joints.size()]{};
    for (size_t b = 0; b < joints.size(); ++b)
    {
        auto* bone = new aiBone;
        bone->mName = aiString(skin.jointName[static_cast<size_t>(joints[b])]);
        bone->mOffsetMatrix = skin.offset[static_cast<size_t>(joints[b])];
        bone->mNumWeights = static_cast<unsigned>(perBone[b].size());
        bone->mWeights = new aiVertexWeight[perBone[b].size()];
        std::copy(perBone[b].begin(), perBone[b].end(), bone->mWeights);
        mesh.mBones[b] = bone;
    }
    ++ctx.skinnedMeshes;
    ctx.maxJointsPerMesh = std::max(ctx.maxJointsPerMesh, joints.size());
}

// ---- Blend shapes (step B1) -------------------------------------------------------------------------------------------------------------
//
// The blend shapes of a skinned mesh (UsdSkelBindingAPI skel:blendShapes / skel:blendShapeTargets) become the viewer's morph targets: one
// aiAnimMesh per shape holding the offsets of every vertex (the viewer's loader takes them as position deltas). The default weight of a
// shape is the weight the skeleton's animation gives it at the earliest time (a face pose that never changes is one weights sample).
// In-between shapes are not carried (the weight then moves the point linearly to the full shape).
struct MorphPoints
{
    struct Target
    {
        std::string name;
        std::vector<unsigned> index;   // the points the shape moves; empty: offsets run over all points
        VtVec3fArray offsets, normalOffsets;
        float weight = 0.0f;
    };
    bool valid = false;
    std::vector<Target> targets;
};

MorphPoints prepareMorph(const UsdGeomMesh& usdMesh, size_t pointCount, Context& ctx)
{
    MorphPoints morph;
    const auto skin = ctx.skinTargets.find(usdMesh.GetPath());
    if (skin == ctx.skinTargets.end() || !skin->second.query.HasBlendShapes())
        return morph;
    const UsdSkelSkinningQuery& query = skin->second.query;
    VtTokenArray names;
    SdfPathVector targetPaths;
    if (!query.GetBlendShapeOrder(&names) || !query.GetBlendShapeTargetsRel().GetForwardedTargets(&targetPaths) || names.empty()
        || names.size() != targetPaths.size())
    {
        ++ctx.morphBroken;
        return morph;
    }

    // Default weights: the skeleton animation's weights at the first time, taken over by blend shape name.
    std::vector<float> weights(names.size(), 0.0f);
    const UsdStageWeakPtr stage = usdMesh.GetPrim().GetStage();
    const UsdSkelSkeletonQuery skeletonQuery = ctx.skelCache.GetSkelQuery(UsdSkelSkeleton(stage->GetPrimAtPath(skin->second.skeleton)));
    if (skeletonQuery)
    {
        const UsdSkelAnimQuery anim = skeletonQuery.GetAnimQuery();
        VtFloatArray animWeights;
        if (anim && anim.ComputeBlendShapeWeights(&animWeights, ctx.time))
        {
            const VtTokenArray animOrder = anim.GetBlendShapeOrder();
            std::map<TfToken, size_t> animIndex;
            for (size_t i = 0; i < animOrder.size(); ++i)
                animIndex[animOrder[i]] = i;
            for (size_t i = 0; i < names.size(); ++i)
            {
                const auto found = animIndex.find(names[i]);
                if (found != animIndex.end() && found->second < animWeights.size())
                    weights[i] = animWeights[found->second];
            }
        }
    }

    morph.targets.resize(names.size());
    for (size_t i = 0; i < names.size(); ++i)
    {
        MorphPoints::Target& target = morph.targets[i];
        target.name = names[i].GetString();
        target.weight = weights[i];
        const UsdSkelBlendShape shape(stage->GetPrimAtPath(targetPaths[i]));
        if (!shape)
            continue; // a name without a shape prim: a target that moves nothing keeps the weights aligned
        VtVec3fArray offsets, normalOffsets;
        VtUIntArray indices;
        shape.GetOffsetsAttr().Get(&offsets, ctx.time);
        shape.GetNormalOffsetsAttr().Get(&normalOffsets, ctx.time);
        if (!shape.GetPointIndicesAttr().Get(&indices, ctx.time))
        {
            // Older files author pointIndices as int[]; read whatever array type is there.
            VtValue value;
            if (shape.GetPointIndicesAttr().Get(&value, ctx.time))
            {
                if (value.IsHolding<VtIntArray>())
                    for (int v : value.UncheckedGet<VtIntArray>())
                        indices.push_back(static_cast<unsigned>(v));
            }
        }
        const bool sparse = !indices.empty();
        if ((sparse && indices.size() != offsets.size()) || (!sparse && !offsets.empty() && offsets.size() != pointCount))
        {
            ++ctx.morphBroken;
            continue;
        }
        target.offsets = std::move(offsets);
        if (normalOffsets.size() == target.offsets.size())
            target.normalOffsets = std::move(normalOffsets);
        target.index.assign(indices.begin(), indices.end());
        ctx.morphInbetweens += shape.GetInbetweens().size();
        if (std::fabs(target.weight) > 1e-4f)
            ++ctx.morphActiveShapes;
    }
    morph.valid = true;
    ctx.morphMeshByPath[usdMesh.GetPath()] = Context::MorphMesh{ skin->second.skeleton, std::vector<TfToken>(names.begin(), names.end()) };
    ++ctx.morphMeshes;
    ctx.morphShapes += names.size();
    return morph;
}

// Adds the aiAnimMeshes of a mesh made from a mesh prim with blend shapes; pointOf(i) is the USD point of mesh vertex i.
template <class PointOf>
void attachMorph(aiMesh& mesh, size_t vertexCount, size_t pointCount, const MorphPoints& morph, PointOf pointOf)
{
    const size_t count = morph.targets.size();
    mesh.mNumAnimMeshes = static_cast<unsigned>(count);
    mesh.mAnimMeshes = new aiAnimMesh*[count]{};
    std::vector<int> slot(pointCount, -1); // point -> position in the shape's (sparse) offsets
    for (size_t t = 0; t < count; ++t)
    {
        const MorphPoints::Target& target = morph.targets[t];
        auto* anim = new aiAnimMesh;
        anim->mName = aiString(target.name);
        anim->mWeight = target.weight;
        anim->mNumVertices = static_cast<unsigned>(vertexCount);
        anim->mVertices = new aiVector3D[vertexCount]{};
        const bool normals = !target.normalOffsets.empty();
        if (normals)
            anim->mNormals = new aiVector3D[vertexCount]{};
        if (!target.offsets.empty())
        {
            if (target.index.empty())
                for (size_t p = 0; p < pointCount; ++p)
                    slot[p] = static_cast<int>(p);
            else
                for (size_t k = 0; k < target.index.size(); ++k)
                    if (target.index[k] < pointCount)
                        slot[target.index[k]] = static_cast<int>(k);
            for (size_t i = 0; i < vertexCount; ++i)
            {
                const int k = slot[pointOf(i)];
                if (k < 0)
                    continue;
                const GfVec3f& d = target.offsets[static_cast<size_t>(k)];
                anim->mVertices[i] = aiVector3D(d[0], d[1], d[2]);
                if (normals)
                {
                    const GfVec3f& n = target.normalOffsets[static_cast<size_t>(k)];
                    anim->mNormals[i] = aiVector3D(n[0], n[1], n[2]);
                }
            }
            if (target.index.empty())
                std::fill(slot.begin(), slot.end(), -1);
            else
                for (const unsigned point : target.index)
                    if (point < pointCount)
                        slot[point] = -1;
        }
        mesh.mAnimMeshes[t] = anim;
    }
}

// Cuts the triangles of one mesh into parts that each use at most MaxJointsPerMesh joints (greedy, first fit from the most recent part, so
// neighbouring triangles tend to stay together). A mesh within the limit stays whole. `tris` are the corner indices into `vertices`.
std::vector<std::vector<unsigned>> partitionByJoints(const std::vector<unsigned>& selected, const std::vector<unsigned>& tris,
                                                     const std::vector<VertexData>& vertices, const SkinPoints& skin)
{
    const size_t jointCount = skin.jointName.size();
    std::vector<int> triJoints;
    auto jointsOfTriangle = [&](unsigned tri) {
        triJoints.clear();
        for (unsigned k = 0; k < 3; ++k)
            for (const int j : skin.joint[static_cast<size_t>(vertices[tris[tri * 3 + k]].point)])
                if (j >= 0 && std::find(triJoints.begin(), triJoints.end(), j) == triJoints.end())
                    triJoints.push_back(j);
    };
    {
        std::vector<char> seen(jointCount, 0);
        size_t distinct = 0;
        for (const unsigned tri : selected)
        {
            jointsOfTriangle(tri);
            for (const int j : triJoints)
                if (!seen[static_cast<size_t>(j)])
                {
                    seen[static_cast<size_t>(j)] = 1;
                    ++distinct;
                }
        }
        if (distinct <= MaxJointsPerMesh)
            return { selected };
    }
    struct Part
    {
        std::vector<char> has;
        size_t count = 0;
        std::vector<unsigned> triangles;
    };
    std::vector<Part> parts;
    for (const unsigned tri : selected)
    {
        jointsOfTriangle(tri);
        Part* target = nullptr;
        for (size_t i = parts.size(); i-- > 0 && !target;)
        {
            size_t added = 0;
            for (const int j : triJoints)
                if (!parts[i].has[static_cast<size_t>(j)])
                    ++added;
            if (parts[i].count + added <= MaxJointsPerMesh)
                target = &parts[i];
        }
        if (!target)
        {
            parts.emplace_back();
            parts.back().has.assign(jointCount, 0);
            target = &parts.back();
        }
        for (const int j : triJoints)
            if (!target->has[static_cast<size_t>(j)])
            {
                target->has[static_cast<size_t>(j)] = 1;
                ++target->count;
            }
        target->triangles.push_back(tri);
    }
    std::vector<std::vector<unsigned>> result;
    for (Part& part : parts)
        result.push_back(std::move(part.triangles));
    return result;
}

// The indices in ctx.meshes of the meshes made from the prim: one per material (GeomSubsets), none when it holds nothing usable.
std::vector<int> convertMesh(const UsdGeomMesh& usdMesh, const std::string& name, Context& ctx, bool allowSkin = true)
{
    const UsdTimeCode t = ctx.time;
    VtVec3fArray points;
    if (!usdMesh.GetPointsAttr().Get(&points, t) || points.empty())
    {
        ++ctx.emptyMeshes;
        return {};
    }
    VtIntArray counts, indices;
    usdMesh.GetFaceVertexCountsAttr().Get(&counts, t);
    usdMesh.GetFaceVertexIndicesAttr().Get(&indices, t);
    const size_t np = points.size(), nFaces = counts.size(), nCorners = indices.size();
    SkinPoints skin;
    MorphPoints morph;
    if (allowSkin)
    {
        skin = prepareSkin(usdMesh, np, ctx);
        morph = prepareMorph(usdMesh, np, ctx);
    }
    if (nFaces == 0 || nCorners == 0)
    {
        ++ctx.emptyMeshes;
        return {};
    }
    {
        long long total = 0;
        for (int c : counts)
            total += c;
        bool valid = total == static_cast<long long>(nCorners);
        for (size_t i = 0; valid && i < nCorners; ++i)
            valid = indices[i] >= 0 && static_cast<size_t>(indices[i]) < np;
        if (!valid)
        {
            ++ctx.invalidMeshes;
            return {};
        }
    }

    std::unordered_set<int> holes;
    {
        VtIntArray holeIndices;
        if (usdMesh.GetHoleIndicesAttr().Get(&holeIndices, t))
            holes.insert(holeIndices.begin(), holeIndices.end());
    }
    bool leftHanded = false;
    {
        TfToken orientation;
        if (usdMesh.GetOrientationAttr().Get(&orientation, t))
            leftHanded = orientation == UsdGeomTokens->leftHanded;
    }
    {
        TfToken scheme;
        if (usdMesh.GetSubdivisionSchemeAttr().Get(&scheme, t) && scheme != UsdGeomTokens->none)
            ++ctx.subdividedMeshes;
    }

    // Materials: the mesh's bound material and the materials of its GeomSubsets.
    int boundMaterial = -1;
    std::vector<int> faceMaterial; // per face; -1: the mesh-level material
    bool subsetMaterials = false;
    faceMaterialsOf(usdMesh, nFaces, ctx, boundMaterial, faceMaterial, subsetMaterials);
    const bool hasMaterial = boundMaterial >= 0 || subsetMaterials;

    // Channels: normals, first UV set, display colour and opacity.
    const UsdGeomPrimvarsAPI primvars(usdMesh.GetPrim());
    Channel<GfVec3f> normals;
    {
        VtVec3fArray authored;
        if (usdMesh.GetNormalsAttr().Get(&authored, t) && !authored.empty())
        {
            normals.values = authored;
            normals.mode = modeOf(usdMesh.GetNormalsInterpolation());
            normals.present = true;
        }
        else
            loadPrimvar(primvars.FindPrimvarWithInheritance(TfToken("normals")), t, normals);
    }
    Channel<GfVec2f> uvs;
    {
        UsdGeomPrimvar uvPrimvar = primvars.FindPrimvarWithInheritance(TfToken("st"));
        if (!uvPrimvar || !uvPrimvar.HasValue())
        {
            uvPrimvar = UsdGeomPrimvar();
            for (const UsdGeomPrimvar& candidate : primvars.FindPrimvarsWithInheritance())
                if (candidate.GetTypeName() == SdfValueTypeNames->TexCoord2fArray && candidate.HasValue())
                {
                    uvPrimvar = candidate;
                    break;
                }
        }
        loadPrimvar(uvPrimvar, t, uvs);
    }
    Channel<GfVec2f> uvs1; // the second UV set, primvar "st1"
    {
        const UsdGeomPrimvar second = primvars.FindPrimvarWithInheritance(TfToken("st1"));
        if (second && second.HasValue() && second.GetTypeName() == SdfValueTypeNames->TexCoord2fArray)
            loadPrimvar(second, t, uvs1);
    }
    Channel<GfVec3f> colours;
    loadPrimvar(primvars.FindPrimvarWithInheritance(TfToken("displayColor")), t, colours);
    Channel<float> opacities;
    loadPrimvar(primvars.FindPrimvarWithInheritance(TfToken("displayOpacity")), t, opacities);

    // A bound material wins over the display colour (which only stands in for a missing material), except a material that takes its base colour
    // from the display colour: the mesh then keeps its vertex colours.
    const bool coloursFromMesh = boundMaterial >= 0 && !subsetMaterials && ctx.vertexColourMaterials.count(boundMaterial);
    if (hasMaterial && !coloursFromMesh)
    {
        colours.present = false;
        opacities.present = false;
    }

    // Count faces that take part (after holes) for the "fits" checks, which use the element counts of the whole mesh.
    auto drop = [&](auto& channel) {
        if (channel.present && !channel.fits(nFaces, nCorners, np))
        {
            channel.present = false;
            ++ctx.droppedChannels;
        }
    };
    drop(normals);
    drop(uvs);
    drop(uvs1);
    drop(colours);
    drop(opacities);

    const bool needsCorners = (normals.present && (normals.mode == Uniform || normals.mode == FaceVarying))
        || (uvs.present && (uvs.mode == Uniform || uvs.mode == FaceVarying))
        || (uvs1.present && (uvs1.mode == Uniform || uvs1.mode == FaceVarying))
        || (colours.present && (colours.mode == Uniform || colours.mode == FaceVarying))
        || (opacities.present && (opacities.mode == Uniform || opacities.mode == FaceVarying));
    // A constant display colour is no vertex colour, except for a material that takes its base colour from it (then every vertex carries it).
    const bool colourOnVertices = colours.present && (colours.mode != Constant || coloursFromMesh);
    const bool vertexColours = colourOnVertices || (opacities.present && opacities.mode != Constant);

    std::vector<VertexData> vertices;
    auto make = [&](size_t face, size_t corner, int point) {
        VertexData v;
        v.point = point;
        v.normal = aiVector3D(0, 0, 0);
        v.uv = aiVector3D(0, 0, 0);
        v.uv1 = aiVector3D(0, 0, 0);
        v.color = aiColor4D(1, 1, 1, 1);
        if (normals.present)
        {
            const int i = normals.at(face, corner, point);
            if (i >= 0)
                v.normal = aiVector3D(normals.values[i][0], normals.values[i][1], normals.values[i][2]);
        }
        if (uvs.present)
        {
            const int i = uvs.at(face, corner, point);
            if (i >= 0)
                v.uv = aiVector3D(uvs.values[i][0], uvs.values[i][1], 0);
        }
        if (uvs1.present)
        {
            const int i = uvs1.at(face, corner, point);
            if (i >= 0)
                v.uv1 = aiVector3D(uvs1.values[i][0], uvs1.values[i][1], 0);
        }
        if (vertexColours)
        {
            if (colourOnVertices)
            {
                const int i = colours.at(face, corner, point);
                if (i >= 0)
                    v.color = aiColor4D(colours.values[i][0], colours.values[i][1], colours.values[i][2], 1);
            }
            if (opacities.present && opacities.mode != Constant)
            {
                const int i = opacities.at(face, corner, point);
                if (i >= 0)
                    v.color.a = opacities.values[i];
            }
        }
        return v;
    };

    std::vector<int> cornerVertex(nCorners, -1);
    if (!needsCorners)
    {
        // Every attribute is per point (or constant): one mesh vertex per point.
        vertices.reserve(np);
        for (size_t p = 0; p < np; ++p)
            vertices.push_back(make(0, 0, static_cast<int>(p)));
        for (size_t c = 0; c < nCorners; ++c)
            cornerVertex[c] = indices[c];
    }
    else
    {
        std::unordered_map<CornerKey, int, CornerHash> welded;
        welded.reserve(nCorners / 2);
        size_t corner = 0;
        for (size_t f = 0; f < nFaces; ++f)
        {
            const size_t n = static_cast<size_t>(std::max(0, counts[f]));
            if (n >= 3 && holes.find(static_cast<int>(f)) == holes.end())
                for (size_t k = 0; k < n; ++k)
                {
                    const VertexData v = make(f, corner + k, indices[corner + k]);
                    const CornerKey key = keyOf(v);
                    const auto found = welded.find(key);
                    if (found != welded.end())
                        cornerVertex[corner + k] = found->second;
                    else
                    {
                        const int index = static_cast<int>(vertices.size());
                        welded.emplace(key, index);
                        vertices.push_back(v);
                        cornerVertex[corner + k] = index;
                    }
                }
            corner += n;
        }
    }

    // Triangles.
    std::vector<unsigned> tris;
    std::vector<unsigned> triFace; // the USD face each triangle comes from
    tris.reserve(nCorners); // about one triangle's three indices per corner of a triangle mesh
    {
        std::vector<GfVec3f> polygon;
        std::vector<int> local;
        size_t corner = 0;
        for (size_t f = 0; f < nFaces; ++f)
        {
            const size_t n = static_cast<size_t>(std::max(0, counts[f]));
            const bool hole = holes.find(static_cast<int>(f)) != holes.end();
            if (hole && n >= 3)
                ++ctx.holeFaces;
            if (n >= 3 && !hole)
            {
                local.clear();
                if (n == 3)
                    local = { 0, 1, 2 };
                else
                {
                    polygon.resize(n);
                    for (size_t k = 0; k < n; ++k)
                        polygon[k] = points[indices[corner + k]];
                    triangulatePolygon(polygon, local);
                }
                for (size_t i = 0; i + 2 < local.size(); i += 3)
                {
                    int a = cornerVertex[corner + local[i]], b = cornerVertex[corner + local[i + 1]], c = cornerVertex[corner + local[i + 2]];
                    if (a < 0 || b < 0 || c < 0)
                        continue;
                    if (a == b || b == c || a == c)
                    {
                        ++ctx.collapsedTriangles;
                        continue;
                    }
                    if (leftHanded)
                        std::swap(b, c);
                    tris.push_back(static_cast<unsigned>(a));
                    tris.push_back(static_cast<unsigned>(b));
                    tris.push_back(static_cast<unsigned>(c));
                    triFace.push_back(static_cast<unsigned>(f));
                }
            }
            corner += n;
        }
    }
    if (tris.empty())
    {
        ++ctx.emptyMeshes;
        return {};
    }

    // Normals the file does not give (or gives as zero) are the smooth normals of the points' triangles.
    {
        bool missing = !normals.present;
        if (!missing)
            for (const VertexData& v : vertices)
                if (v.normal.SquareLength() < 1e-20f)
                {
                    missing = true;
                    break;
                }
        if (missing)
        {
            std::vector<aiVector3D> accumulated(np, aiVector3D(0, 0, 0));
            for (size_t i = 0; i < tris.size(); i += 3)
            {
                const GfVec3f& pa = points[static_cast<size_t>(vertices[tris[i]].point)];
                const GfVec3f& pb = points[static_cast<size_t>(vertices[tris[i + 1]].point)];
                const GfVec3f& pc = points[static_cast<size_t>(vertices[tris[i + 2]].point)];
                const aiVector3D e1(pb[0] - pa[0], pb[1] - pa[1], pb[2] - pa[2]);
                const aiVector3D e2(pc[0] - pa[0], pc[1] - pa[1], pc[2] - pa[2]);
                const aiVector3D face = e1 ^ e2; // area-weighted
                for (int k = 0; k < 3; ++k)
                    accumulated[static_cast<size_t>(vertices[tris[i + k]].point)] += face;
            }
            for (VertexData& v : vertices)
            {
                if (normals.present && v.normal.SquareLength() >= 1e-20f)
                    continue;
                aiVector3D n = accumulated[static_cast<size_t>(v.point)];
                if (n.SquareLength() > 0)
                    n.Normalize();
                v.normal = n;
            }
            if (!normals.present)
                ++ctx.normalsComputed; // counted as "normals computed"
        }
    }

    // One mesh per material: the triangles are grouped by the material of their face.
    std::map<int, std::vector<unsigned>> materialGroups; // material index (-1: the display-colour material) -> triangle numbers
    for (size_t i = 0; i < triFace.size(); ++i)
    {
        int m = boundMaterial;
        if (!faceMaterial.empty() && faceMaterial[triFace[i]] >= 0)
            m = faceMaterial[triFace[i]];
        materialGroups[m].push_back(static_cast<unsigned>(i));
    }
    const bool splitByMaterial = materialGroups.size() > 1;
    // A skinned group that uses more joints than the viewer's palette holds is cut into parts of at most MaxJointsPerMesh joints each
    // (every part keeps its material and gets its own bones). A part is a mesh of its own.
    std::vector<std::pair<int, std::vector<unsigned>>> groups;
    for (auto& entry : materialGroups)
    {
        if (skin.valid)
        {
            std::vector<std::vector<unsigned>> pieces = partitionByJoints(entry.second, tris, vertices, skin);
            if (pieces.size() > 1)
            {
                ++ctx.skinnedSplitMeshes;
                ctx.skinnedSplitParts += pieces.size();
            }
            for (auto& piece : pieces)
                groups.emplace_back(entry.first, std::move(piece));
        }
        else
            groups.emplace_back(entry.first, std::move(entry.second));
    }
    const bool whole = groups.size() == 1;
    if (splitByMaterial)
        ++ctx.splitMeshes;

    // The display colour stands in where no material is bound: the constant colour, or white under vertex colours.
    auto fallbackMaterial = [&]() -> unsigned {
        float r = 0.7f, g = 0.7f, b = 0.7f, a = 1.0f;
        if (vertexColours)
            r = g = b = 1.0f;
        if (colours.present && colours.mode == Constant)
        {
            const int i = colours.at(0, 0, 0);
            if (i >= 0)
            {
                r = colours.values[i][0];
                g = colours.values[i][1];
                b = colours.values[i][2];
            }
        }
        if (opacities.present && opacities.mode == Constant)
        {
            const int i = opacities.at(0, 0, 0);
            if (i >= 0)
                a = opacities.values[i];
        }
        return ctx.colourMaterial(r, g, b, a);
    };

    std::vector<int> result;
    std::vector<int> remap;
    size_t part = 0;
    for (const auto& group : groups)
    {
        const std::vector<unsigned>& selected = group.second;
        std::vector<unsigned> used; // the vertices this mesh keeps, as indices into `vertices`
        if (!whole)
        {
            remap.assign(vertices.size(), -1);
            for (unsigned tri : selected)
                for (unsigned k = 0; k < 3; ++k)
                {
                    const unsigned old = tris[tri * 3 + k];
                    if (remap[old] < 0)
                    {
                        remap[old] = static_cast<int>(used.size());
                        used.push_back(old);
                    }
                }
        }
        const size_t vertexCount = whole ? vertices.size() : used.size();
        auto vertexAt = [&](size_t i) -> const VertexData& { return whole ? vertices[i] : vertices[used[i]]; };

        auto mesh = std::make_unique<aiMesh>();
        mesh->mName = aiString(whole ? name : name + "_" + std::to_string(part));
        mesh->mPrimitiveTypes = aiPrimitiveType_TRIANGLE;
        mesh->mNumVertices = static_cast<unsigned>(vertexCount);
        mesh->mVertices = new aiVector3D[vertexCount];
        mesh->mNormals = new aiVector3D[vertexCount];
        for (size_t i = 0; i < vertexCount; ++i)
        {
            const VertexData& v = vertexAt(i);
            const GfVec3f& p = points[static_cast<size_t>(v.point)];
            mesh->mVertices[i] = aiVector3D(p[0], p[1], p[2]);
            mesh->mNormals[i] = v.normal;
        }
        if (uvs.present)
        {
            mesh->mTextureCoords[0] = new aiVector3D[vertexCount];
            mesh->mNumUVComponents[0] = 2;
            for (size_t i = 0; i < vertexCount; ++i)
                mesh->mTextureCoords[0][i] = vertexAt(i).uv;
        }
        if (uvs.present && uvs1.present) // a second set is only meaningful next to the first
        {
            mesh->mTextureCoords[1] = new aiVector3D[vertexCount];
            mesh->mNumUVComponents[1] = 2;
            for (size_t i = 0; i < vertexCount; ++i)
                mesh->mTextureCoords[1][i] = vertexAt(i).uv1;
        }
        if (vertexColours)
        {
            mesh->mColors[0] = new aiColor4D[vertexCount];
            for (size_t i = 0; i < vertexCount; ++i)
                mesh->mColors[0][i] = vertexAt(i).color;
        }
        if (skin.valid)
            attachBones(*mesh, vertexCount, skin, [&](size_t i) { return static_cast<size_t>(vertexAt(i).point); }, ctx);
        if (morph.valid)
            attachMorph(*mesh, vertexCount, np, morph, [&](size_t i) { return static_cast<size_t>(vertexAt(i).point); });
        mesh->mNumFaces = static_cast<unsigned>(selected.size());
        mesh->mFaces = new aiFace[mesh->mNumFaces];
        for (size_t i = 0; i < selected.size(); ++i)
        {
            unsigned idx[3];
            for (unsigned k = 0; k < 3; ++k)
            {
                const unsigned old = tris[selected[i] * 3 + k];
                idx[k] = whole ? old : static_cast<unsigned>(remap[old]);
            }
            mesh->mFaces[i].mNumIndices = 3;
            mesh->mFaces[i].mIndices = new unsigned[3]{ idx[0], idx[1], idx[2] };
        }
        ctx.triangles += mesh->mNumFaces;
        mesh->mMaterialIndex = group.first >= 0 ? static_cast<unsigned>(group.first) : fallbackMaterial();

        ctx.meshes.push_back(std::move(mesh));
        result.push_back(static_cast<int>(ctx.meshes.size() - 1));
        ctx.meshGroups[usdMesh.GetPath()].emplace_back(group.first, static_cast<int>(ctx.meshes.size() - 1));
        ++part;
    }
    return result;
}

// ---- Scene graph ------------------------------------------------------------------------------------------------------------------------

aiMatrix4x4 toAssimp(const GfMatrix4d& m)
{
    // USD stores row vectors (translation in the last row); assimp uses column vectors.
    aiMatrix4x4 result;
    for (int row = 0; row < 4; ++row)
        for (int col = 0; col < 4; ++col)
            result[row][col] = static_cast<ai_real>(m[col][row]);
    return result;
}

bool isSkippedType(const std::string& type)
{
    static const std::unordered_set<std::string> skipped = {
        "Material", "Shader", "NodeGraph", "Camera", "DistantLight", "DomeLight", "SphereLight", "RectLight", "DiskLight",
        "CylinderLight", "GeometryLight", "PortalLight", "SkelAnimation", "BlendShape", "RenderSettings", "RenderProduct",
        "RenderVar", "GeomSubset", "PhysicsScene"
    };
    return skipped.count(type) != 0;
}

void setMetadata(aiNode& node, const UsdPrim& prim)
{
    node.mMetaData = aiMetadata::Alloc(2);
    node.mMetaData->Set(0, "UsdPrimPath", aiString(prim.GetPath().GetString()));
    node.mMetaData->Set(1, "UsdPrimType", aiString(prim.GetTypeName().GetString()));
}

// ---- Animation (steps U7c and U7e) ------------------------------------------------------------------------------------------------------
//
// Animation becomes aiAnimations, so the viewer's animation panel plays it like a glTF clip. The library does the value work (AOUSD Core
// Specification, value resolution): splines, clips, time offsets and sparse animations are resolved when a value is asked for at a time.
//  - A skeleton bound to a skinned mesh: its SkelAnimation gives one channel per joint that ever leaves its imported (bind pose) local
//    transform (ComputeJointLocalTransforms: joints the animation does not name keep their rest transform). When a variant set decides which
//    SkelAnimation drives the skeleton (the Animation set of the seahorse), every variant becomes a clip, the file's own selection first.
//  - A prim whose transform has time samples (what DCC exports write for moving objects): one channel on its node. These channels are added to
//    every clip, so the objects move together with the skeleton; a file with only moving objects gets one clip of them.
// Keys are written in the stage's time codes with ticksPerSecond = the stage's effective timeCodesPerSecond, so the viewer's seconds are the
// file's seconds. All clips start at the earliest authored sample of the file (their time 0). Animated visibility is not imported.

using ChannelList = std::vector<std::unique_ptr<aiNodeAnim>>;

// Fills the three key arrays of a channel (all of the same count).
void setChannelKeys(aiNodeAnim& channel, const std::vector<aiVectorKey>& position, const std::vector<aiQuatKey>& rotation, const std::vector<aiVectorKey>& scaling)
{
    channel.mNumPositionKeys = static_cast<unsigned>(position.size());
    channel.mPositionKeys = new aiVectorKey[position.size()];
    std::copy(position.begin(), position.end(), channel.mPositionKeys);
    channel.mNumRotationKeys = static_cast<unsigned>(rotation.size());
    channel.mRotationKeys = new aiQuatKey[rotation.size()];
    std::copy(rotation.begin(), rotation.end(), channel.mRotationKeys);
    channel.mNumScalingKeys = static_cast<unsigned>(scaling.size());
    channel.mScalingKeys = new aiVectorKey[scaling.size()];
    std::copy(scaling.begin(), scaling.end(), channel.mScalingKeys);
}

// The joint channels of the animation bound to `query` (absolute times). Returns false when there is nothing to play.
bool skelChannels(const UsdSkelSkeletonQuery& query, const std::vector<std::string>& names, const std::vector<GfMatrix4d>& staticLocal, Context& ctx,
                  ChannelList& out, double& firstTime, double& lastTime, size_t& frames)
{
    const UsdSkelAnimQuery anim = query.GetAnimQuery();
    if (!anim)
        return false;
    std::vector<double> times;
    if (!anim.GetJointTransformTimeSamples(&times) || times.size() < 2)
        return false; // a pose without time samples: nothing to play
    constexpr size_t MaxSamples = 100000;
    const size_t n = names.size();
    frames = times.size();
    if (frames > MaxSamples || n == 0)
    {
        ctx.note("a skeleton animation with more than 100000 time samples is not imported");
        return false;
    }

    std::vector<GfVec3f> restT(n), T(n);
    std::vector<GfQuatf> restR(n), R(n);
    std::vector<GfVec3h> restS(n), S(n);
    if (!UsdSkelDecomposeTransforms(TfSpan<const GfMatrix4d>(staticLocal.data(), n), TfSpan<GfVec3f>(restT.data(), n),
                                    TfSpan<GfQuatf>(restR.data(), n), TfSpan<GfVec3h>(restS.data(), n)))
        return false;

    std::vector<std::vector<aiVectorKey>> positionKeys(n), scalingKeys(n);
    std::vector<std::vector<aiQuatKey>> rotationKeys(n);
    std::vector<char> changed(n, 0);
    VtArray<GfMatrix4d> xforms;
    for (size_t f = 0; f < frames; ++f)
    {
        if (!query.ComputeJointLocalTransforms(&xforms, UsdTimeCode(times[f]), false) || xforms.size() != n)
            return false;
        if (!UsdSkelDecomposeTransforms(TfSpan<const GfMatrix4d>(xforms.cdata(), n), TfSpan<GfVec3f>(T.data(), n), TfSpan<GfQuatf>(R.data(), n),
                                        TfSpan<GfVec3h>(S.data(), n)))
            return false;
        for (size_t i = 0; i < n; ++i)
        {
            GfQuatf q = R[i];
            const float length = static_cast<float>(q.GetLength());
            if (length > 0.0f)
                q = GfQuatf(q.GetReal() / length, q.GetImaginary() / length);
            if (f > 0)
            {
                const aiQuaternion& previous = rotationKeys[i].back().mValue;
                const float dot = previous.w * q.GetReal() + previous.x * q.GetImaginary()[0] + previous.y * q.GetImaginary()[1]
                    + previous.z * q.GetImaginary()[2];
                if (dot < 0.0f)
                    q = GfQuatf(-q.GetReal(), -q.GetImaginary()); // the shorter way round between consecutive keys
            }
            const GfVec3f scale(static_cast<float>(S[i][0]), static_cast<float>(S[i][1]), static_cast<float>(S[i][2]));
            const GfVec3f restScale(static_cast<float>(restS[i][0]), static_cast<float>(restS[i][1]), static_cast<float>(restS[i][2]));
            positionKeys[i].emplace_back(times[f], aiVector3D(T[i][0], T[i][1], T[i][2]));
            rotationKeys[i].emplace_back(times[f], aiQuaternion(q.GetReal(), q.GetImaginary()[0], q.GetImaginary()[1], q.GetImaginary()[2]));
            scalingKeys[i].emplace_back(times[f], aiVector3D(scale[0], scale[1], scale[2]));
            const float rotationDot = std::fabs(q.GetReal() * restR[i].GetReal() + q.GetImaginary()[0] * restR[i].GetImaginary()[0]
                                                + q.GetImaginary()[1] * restR[i].GetImaginary()[1] + q.GetImaginary()[2] * restR[i].GetImaginary()[2]);
            if ((T[i] - restT[i]).GetLength() > 1e-5f || (scale - restScale).GetLength() > 1e-5f || rotationDot < 1.0f - 1e-7f)
                changed[i] = 1;
        }
    }
    bool any = false;
    for (size_t i = 0; i < n; ++i)
        if (changed[i])
        {
            auto channel = std::make_unique<aiNodeAnim>();
            channel->mNodeName = aiString(names[i]);
            setChannelKeys(*channel, positionKeys[i], rotationKeys[i], scalingKeys[i]);
            out.push_back(std::move(channel));
            any = true;
        }
    firstTime = times.front();
    lastTime = times.back();
    return any;
}

using MorphChannelList = std::vector<std::unique_ptr<aiMeshMorphAnim>>;

// The blend shape weight channels of the animation bound to `query` (absolute times): one per mesh bound to the skeleton whose weights
// change. A channel holds every weight of the mesh's morph targets at each sample (weights the animation does not name stay 0), and is named
// by the mesh's node (uniquify makes that name one the viewer can find). Returns false when no weight changes.
bool morphWeightChannels(const UsdSkelSkeletonQuery& query, const SdfPath& skeleton, Context& ctx, const std::function<void(aiNode&)>& uniquify,
                         MorphChannelList& out, double& firstTime, double& lastTime)
{
    const UsdSkelAnimQuery anim = query.GetAnimQuery();
    if (!anim)
        return false;
    std::vector<double> times;
    if (!anim.GetBlendShapeWeightTimeSamples(&times) || times.size() < 2)
        return false; // weights that never change are the morph targets' default weights
    constexpr size_t MaxSamples = 100000;
    if (times.size() > MaxSamples)
    {
        ctx.note("blend shape weights with more than 100000 time samples are not imported");
        return false;
    }
    const VtTokenArray order = anim.GetBlendShapeOrder();
    std::map<TfToken, size_t> animIndex;
    for (size_t i = 0; i < order.size(); ++i)
        animIndex[order[i]] = i;
    std::vector<VtFloatArray> frames(times.size());
    for (size_t f = 0; f < times.size(); ++f)
        if (!anim.ComputeBlendShapeWeights(&frames[f], UsdTimeCode(times[f])))
            frames[f].clear();

    bool any = false;
    for (const auto& entry : ctx.morphMeshByPath)
    {
        if (entry.second.skeleton != skeleton)
            continue;
        const auto node = ctx.nodeByPath.find(entry.first);
        if (node == ctx.nodeByPath.end())
            continue; // a mesh built for a variant: its node is not part of the file's own tree
        const std::vector<TfToken>& names = entry.second.names;
        const size_t n = names.size();
        std::vector<long> source(n, -1);
        for (size_t i = 0; i < n; ++i)
        {
            const auto found = animIndex.find(names[i]);
            if (found != animIndex.end())
                source[i] = static_cast<long>(found->second);
        }
        std::vector<float> values(times.size() * n, 0.0f);
        bool changes = false;
        for (size_t f = 0; f < times.size(); ++f)
            for (size_t i = 0; i < n; ++i)
            {
                if (source[i] < 0 || static_cast<size_t>(source[i]) >= frames[f].size())
                    continue;
                const float value = frames[f][static_cast<size_t>(source[i])];
                values[f * n + i] = value;
                if (f > 0 && std::fabs(value - values[i]) > 1e-6f)
                    changes = true;
            }
        if (!changes)
            continue;
        uniquify(*node->second);
        auto channel = std::make_unique<aiMeshMorphAnim>();
        channel->mName = node->second->mName;
        channel->mNumKeys = static_cast<unsigned>(times.size());
        channel->mKeys = new aiMeshMorphKey[times.size()];
        for (size_t f = 0; f < times.size(); ++f)
        {
            aiMeshMorphKey& key = channel->mKeys[f];
            key.mTime = times[f];
            key.mNumValuesAndWeights = static_cast<unsigned>(n);
            key.mValues = new unsigned[n];
            key.mWeights = new double[n];
            for (size_t i = 0; i < n; ++i)
            {
                key.mValues[i] = static_cast<unsigned>(i);
                key.mWeights[i] = values[f * n + i];
            }
        }
        out.push_back(std::move(channel));
        any = true;
    }
    firstTime = times.front();
    lastTime = times.back();
    return any;
}

// The channel of a prim whose transform has time samples (absolute times).
std::unique_ptr<aiNodeAnim> primChannel(const aiNode& node, const UsdGeomXformable& xformable, const std::vector<double>& times)
{
    std::vector<aiVectorKey> position, scaling;
    std::vector<aiQuatKey> rotation;
    for (const double time : times)
    {
        GfMatrix4d local(1.0);
        bool resets = false;
        if (!xformable.GetLocalTransformation(&local, &resets, UsdTimeCode(time)))
            continue;
        // translate * rotate * scale: the translation is the last row, the scale the length of each basis row, the rotation what remains.
        // (GfTransform would factor a non-uniform scale under a rotation into a scale orientation, which a node's TRS keys cannot hold.)
        const GfVec3d t(local[3][0], local[3][1], local[3][2]);
        GfVec3d s(GfVec3d(local[0][0], local[0][1], local[0][2]).GetLength(), GfVec3d(local[1][0], local[1][1], local[1][2]).GetLength(),
                  GfVec3d(local[2][0], local[2][1], local[2][2]).GetLength());
        if (local.GetDeterminant3() < 0.0)
            s[0] = -s[0]; // a mirror: carried by the sign of one scale
        GfMatrix4d rotationOnly(1.0);
        for (int row = 0; row < 3; ++row)
            for (int col = 0; col < 3; ++col)
                rotationOnly[row][col] = s[row] != 0.0 ? local[row][col] / s[row] : (row == col ? 1.0 : 0.0);
        const GfQuatd q = rotationOnly.ExtractRotationQuat();
        aiQuaternion rotationValue(static_cast<float>(q.GetReal()), static_cast<float>(q.GetImaginary()[0]), static_cast<float>(q.GetImaginary()[1]),
                                   static_cast<float>(q.GetImaginary()[2]));
        if (!rotation.empty())
        {
            const aiQuaternion& previous = rotation.back().mValue;
            if (previous.w * rotationValue.w + previous.x * rotationValue.x + previous.y * rotationValue.y + previous.z * rotationValue.z < 0.0f)
                rotationValue = aiQuaternion(-rotationValue.w, -rotationValue.x, -rotationValue.y, -rotationValue.z);
        }
        position.emplace_back(time, aiVector3D(static_cast<float>(t[0]), static_cast<float>(t[1]), static_cast<float>(t[2])));
        rotation.emplace_back(time, rotationValue);
        scaling.emplace_back(time, aiVector3D(static_cast<float>(s[0]), static_cast<float>(s[1]), static_cast<float>(s[2])));
    }
    if (position.size() < 2)
        return nullptr;
    auto channel = std::make_unique<aiNodeAnim>();
    channel->mNodeName = node.mName;
    setChannelKeys(*channel, position, rotation, scaling);
    return channel;
}

// Calls callback(variantName, skeletonQuery) for each animation state of a skeleton: one call per variant when a variant set (on the
// skeleton or an ancestor) decides which SkelAnimation drives it, the file's own selection first; otherwise one call with an empty name.
// The query is only valid inside the callback (the variant selection is put back afterwards).
template <class Callback>
void forEachAnimationState(const UsdPrim& skeletonPrim, Context& ctx, Callback callback)
{
    const UsdStageRefPtr stage = skeletonPrim.GetStage();
    for (UsdPrim holder = skeletonPrim; holder && !holder.IsPseudoRoot(); holder = holder.GetParent())
    {
        if (!holder.HasVariantSets())
            continue;
        UsdVariantSets variantSets = holder.GetVariantSets();
        for (const std::string& setName : variantSets.GetNames())
        {
            UsdVariantSet set = variantSets.GetVariantSet(setName);
            const std::vector<std::string> names = set.GetVariantNames();
            if (names.size() < 2)
                continue;
            const std::string original = set.GetVariantSelection();
            const UsdEditContext editContext(stage, stage->GetSessionLayer());
            auto restore = [&] {
                if (original.empty())
                    set.ClearVariantSelection();
                else
                    set.SetVariantSelection(original);
            };
            std::set<SdfPath> animations;
            for (const std::string& name : names)
            {
                set.SetVariantSelection(name);
                UsdSkelCache cache;
                const UsdSkelSkeletonQuery query = cache.GetSkelQuery(UsdSkelSkeleton(skeletonPrim));
                if (query && query.GetAnimQuery())
                    animations.insert(query.GetAnimQuery().GetPrim().GetPath());
            }
            if (animations.size() < 2)
            {
                restore();
                continue; // the set does not choose between animations
            }
            ctx.animationVariantSets.insert(holder.GetName().GetString() + "|" + setName);
            std::vector<std::string> order = names;
            std::stable_partition(order.begin(), order.end(), [&](const std::string& name) { return name == original; });
            for (const std::string& name : order)
            {
                set.SetVariantSelection(name);
                UsdSkelCache cache;
                callback(name, cache.GetSkelQuery(UsdSkelSkeleton(skeletonPrim)));
            }
            restore();
            return;
        }
    }
    UsdSkelCache cache;
    callback(std::string(), cache.GetSkelQuery(UsdSkelSkeleton(skeletonPrim)));
}

// After the node tree is built: the clips of all skeletons and moving prims. `root` is the scene's root node (names of moving prims'
// nodes are made unique first, because the viewer finds a node by its name).
void buildClips(aiNode* root, Context& ctx)
{
    // names of the moving prims' nodes
    std::map<std::string, int> census;
    std::function<void(const aiNode*)> count = [&](const aiNode* node) {
        ++census[node->mName.C_Str()];
        for (unsigned i = 0; i < node->mNumChildren; ++i)
            count(node->mChildren[i]);
    };
    count(root);
    struct Moving
    {
        aiNode* node;
        UsdPrim prim;
        std::vector<double> times;
    };
    std::vector<Moving> moving;
    int renamed = 0;
    const std::function<void(aiNode&)> uniquify = [&](aiNode& node) {
        if (census[node.mName.C_Str()] > 1)
        {
            --census[node.mName.C_Str()];
            node.mName = aiString(std::string(node.mName.C_Str()) + "#" + std::to_string(++renamed));
            census[node.mName.C_Str()] = 1;
        }
    };
    for (const Context::MovingNode& m : ctx.movingNodes)
    {
        const UsdGeomXformable xformable(m.prim);
        std::vector<double> times;
        if (!xformable || !xformable.GetTimeSamples(&times) || times.size() < 2)
            continue;
        uniquify(*m.node);
        moving.push_back({ m.node, m.prim, std::move(times) });
    }

    struct Pending
    {
        std::string name;
        ChannelList channels;
        MorphChannelList morphs;
        double first = 0, last = 0;
    };
    std::vector<Pending> pending;
    for (const Context::SkeletonInfo& skeleton : ctx.skeletons)
        forEachAnimationState(skeleton.prim, ctx, [&](const std::string& variantName, const UsdSkelSkeletonQuery& query) {
            Pending clip;
            size_t frames = 0;
            const bool joints = skelChannels(query, skeleton.names, skeleton.staticLocal, ctx, clip.channels, clip.first, clip.last, frames);
            double morphFirst = 0, morphLast = 0;
            const bool weights = morphWeightChannels(query, skeleton.prim.GetPath(), ctx, uniquify, clip.morphs, morphFirst, morphLast);
            if (!joints && !weights)
                return;
            if (!joints)
            {
                clip.first = morphFirst;
                clip.last = morphLast;
            }
            else if (weights)
            {
                clip.first = std::min(clip.first, morphFirst);
                clip.last = std::max(clip.last, morphLast);
            }
            ctx.morphChannels += clip.morphs.size();
            clip.name = !variantName.empty() ? variantName : query.GetAnimQuery().GetPrim().GetName().GetString();
            ctx.clipJointChannels += clip.channels.size();
            ctx.clipFrames += frames;
            pending.push_back(std::move(clip));
        });
    if (pending.empty() && !moving.empty())
    {
        Pending only;
        only.name = "Animation";
        only.first = only.last = moving.front().times.front();
        pending.push_back(std::move(only));
    }
    if (pending.empty())
        return;

    // the moving prims' channels join every clip; everything starts at the earliest sample
    double origin = pending.front().first;
    for (const Pending& clip : pending)
        origin = std::min(origin, clip.first);
    for (const Moving& m : moving)
        origin = std::min(origin, m.times.front());
    for (Pending& clip : pending)
    {
        for (const Moving& m : moving)
            if (auto channel = primChannel(*m.node, UsdGeomXformable(m.prim), m.times))
            {
                clip.last = std::max(clip.last, m.times.back());
                clip.channels.push_back(std::move(channel));
            }
        auto animation = std::make_unique<aiAnimation>();
        animation->mName = aiString(clip.name);
        animation->mTicksPerSecond = ctx.timeCodesPerSecond;
        animation->mDuration = clip.last - origin;
        animation->mNumChannels = static_cast<unsigned>(clip.channels.size());
        animation->mChannels = new aiNodeAnim*[clip.channels.size()]{};
        for (size_t c = 0; c < clip.channels.size(); ++c)
        {
            aiNodeAnim* channel = clip.channels[c].release();
            for (unsigned k = 0; k < channel->mNumPositionKeys; ++k)
                channel->mPositionKeys[k].mTime -= origin;
            for (unsigned k = 0; k < channel->mNumRotationKeys; ++k)
                channel->mRotationKeys[k].mTime -= origin;
            for (unsigned k = 0; k < channel->mNumScalingKeys; ++k)
                channel->mScalingKeys[k].mTime -= origin;
            animation->mChannels[c] = channel;
        }
        animation->mNumMorphMeshChannels = static_cast<unsigned>(clip.morphs.size());
        if (!clip.morphs.empty())
            animation->mMorphMeshChannels = new aiMeshMorphAnim*[clip.morphs.size()]{};
        for (size_t c = 0; c < clip.morphs.size(); ++c)
        {
            aiMeshMorphAnim* channel = clip.morphs[c].release();
            for (unsigned k = 0; k < channel->mNumKeys; ++k)
                channel->mKeys[k].mTime -= origin;
            animation->mMorphMeshChannels[c] = channel;
        }
        ++ctx.clipsBuilt;
        ctx.clipChannels += animation->mNumChannels;
        ctx.clipSeconds = std::max(ctx.clipSeconds, animation->mDuration / ctx.timeCodesPerSecond);
        ctx.animations.push_back(std::move(animation));
    }
    ctx.movingPrims = moving.size();
}

// The joint nodes of a Skeleton prim: one node per joint in the joint hierarchy, placed at the bind pose (so the viewer's skinning gives the
// authored points until an animation moves them). Returns the root joints.
std::vector<std::unique_ptr<aiNode>> buildJointNodes(const UsdPrim& prim, Context& ctx)
{
    std::vector<std::unique_ptr<aiNode>> roots;
    const UsdSkelSkeletonQuery query = ctx.skelCache.GetSkelQuery(UsdSkelSkeleton(prim));
    if (!query)
        return roots;
    const VtTokenArray joints = query.GetJointOrder();
    VtArray<GfMatrix4d> bind;
    if (joints.empty() || !query.GetJointWorldBindTransforms(&bind) || bind.size() != joints.size())
    {
        ++ctx.skinnedFailed;
        return roots;
    }
    const std::vector<std::string> names = jointNodeNamesOf(ctx, prim, joints);
    const UsdSkelTopology& topology = query.GetTopology();
    const size_t count = joints.size();
    std::vector<std::unique_ptr<aiNode>> nodes(count);
    std::vector<std::vector<size_t>> kids(count);
    std::vector<GfMatrix4d> staticLocal(count);
    std::vector<size_t> rootIndex;
    for (size_t i = 0; i < count; ++i)
    {
        const int parent = topology.GetParent(i);
        nodes[i] = std::make_unique<aiNode>(names[i]);
        const bool hasParent = parent >= 0 && static_cast<size_t>(parent) < i; // the joints are ordered parent before child
        staticLocal[i] = hasParent ? bind[i] * bind[static_cast<size_t>(parent)].GetInverse() : bind[i];
        nodes[i]->mTransformation = toAssimp(staticLocal[i]);
        if (hasParent)
            kids[static_cast<size_t>(parent)].push_back(i);
        else
            rootIndex.push_back(i);
    }
    for (size_t i = count; i-- > 0;) // children have the higher index, so each is complete before it is handed to its parent
    {
        if (kids[i].empty())
            continue;
        nodes[i]->mNumChildren = static_cast<unsigned>(kids[i].size());
        nodes[i]->mChildren = new aiNode*[kids[i].size()]{};
        for (size_t c = 0; c < kids[i].size(); ++c)
        {
            nodes[kids[i][c]]->mParent = nodes[i].get();
            nodes[i]->mChildren[c] = nodes[kids[i][c]].release();
        }
    }
    for (const size_t i : rootIndex)
        roots.push_back(std::move(nodes[i]));
    ++ctx.skeletonNodes;
    ctx.jointNodeCount += count;
    if (ctx.boundSkeletons.count(prim.GetPath()))
        ctx.skeletons.push_back({ prim, names, staticLocal });
    else if (query.GetAnimQuery())
        ++ctx.unboundSkeletonClips;
    return roots;
}

// A SkelRoot: the skeleton bindings below it say which meshes are skinned by which skeleton.
void registerSkelRoot(const UsdPrim& prim, Context& ctx)
{
    const UsdSkelRoot root(prim);
    const auto predicate = UsdTraverseInstanceProxies(UsdPrimDefaultPredicate);
    std::vector<UsdSkelBinding> bindings;
    if (!ctx.skelCache.Populate(root, predicate) || !ctx.skelCache.ComputeSkelBindings(root, &bindings, predicate))
        return;
    for (const UsdSkelBinding& binding : bindings)
    {
        ctx.boundSkeletons.insert(binding.GetSkeleton().GetPath());
        for (const UsdSkelSkinningQuery& target : binding.GetSkinningTargets())
            ctx.skinTargets[target.GetPrim().GetPath()] = Context::SkinTarget{ binding.GetSkeleton().GetPath(), target };
    }
}

std::unique_ptr<aiNode> buildNode(const UsdPrim& prim, Context& ctx, bool parentVisible, int depth)
{
    ctx.check();
    ++ctx.primCount;
    if (ctx.options.progress && (ctx.primCount & 63u) == 0)
        ctx.options.progress(static_cast<int>(950.0 * static_cast<double>(ctx.primCount) / (static_cast<double>(ctx.primCount) + 5000.0)));

    const std::string type = prim.GetTypeName().GetString();
    if (isSkippedType(type))
    {
        ++ctx.skippedTypes[type];
        return nullptr;
    }
    if (depth > 512)
    {
        ++ctx.skippedTypes["(nesting deeper than 512)"];
        return nullptr;
    }
    bool visible = parentVisible;
    const UsdGeomImageable imageable(prim);
    if (imageable)
    {
        const TfToken purpose = imageable.ComputePurpose();
        // A skeleton is nearly always a guide (it is a drawing aid); its joints are still what the skinned meshes follow.
        if ((purpose == UsdGeomTokens->guide || purpose == UsdGeomTokens->proxy) && type != "Skeleton")
        {
            ++ctx.proxyOrGuide;
            return nullptr;
        }
        visible = imageable.ComputeVisibility(ctx.time) != UsdGeomTokens->invisible;
    }
    if (type == "SkelRoot")
    {
        ++ctx.skinnedRoots;
        registerSkelRoot(prim, ctx);
    }

    auto node = std::make_unique<aiNode>(prim.GetName().GetString());
    setMetadata(*node, prim);
    const UsdGeomXformable xformable(prim);
    if (xformable)
    {
        GfMatrix4d local(1.0);
        bool resets = false;
        if (xformable.GetLocalTransformation(&local, &resets, ctx.time))
            node->mTransformation = toAssimp(local);
        if (resets)
            ++ctx.resetXforms;
    }

    std::vector<unsigned> attached;
    if (const UsdGeomMesh usdMesh = UsdGeomMesh(prim))
    {
        std::vector<int> indices;
        const bool inInstance = prim.IsInstanceProxy() || prim.IsInPrototype();
        if (inInstance)
            ++ctx.instanceProxyMeshes;
        const bool shareable = ctx.shareInstances && inInstance;
        SdfPath prototypePath;
        bool reused = false;
        if (shareable)
        {
            prototypePath = prim.GetPrimInPrototype().GetPath();
            const auto found = ctx.meshesByPrototypePrim.find(prototypePath);
            if (found != ctx.meshesByPrototypePrim.end())
            {
                indices = found->second;
                reused = true;
                for (const int index : indices)
                {
                    ++ctx.sharedMeshUses;
                    ctx.sharedTriangles += ctx.meshes[static_cast<size_t>(index)]->mNumFaces;
                }
            }
        }
        if (!reused)
        {
            indices = convertMesh(usdMesh, prim.GetName().GetString(), ctx, !shareable); // a mesh shared between instances keeps one set of bones: it is not skinned
            if (shareable && !prototypePath.IsEmpty())
                ctx.meshesByPrototypePrim[prototypePath] = indices;
        }
        for (const int index : indices)
            attached.push_back(static_cast<unsigned>(index));
    }
    else if (type == "Points" || type == "BasisCurves" || type == "NurbsCurves" || type == "NurbsPatch" || type == "HermiteCurves"
             || type == "Cube" || type == "Sphere" || type == "Cylinder" || type == "Cone" || type == "Capsule" || type == "Plane"
             || type == "PointInstancer" || type == "Volume")
        ++ctx.skippedTypes[type];

    std::vector<std::unique_ptr<aiNode>> children;
    if (type == "Skeleton")
        for (auto& joint : buildJointNodes(prim, ctx))
            children.push_back(std::move(joint));
    for (const UsdPrim& child : prim.GetFilteredChildren(UsdTraverseInstanceProxies(UsdPrimDefaultPredicate)))
        if (auto built = buildNode(child, ctx, visible, depth + 1))
            children.push_back(std::move(built));

    if (attached.empty() && children.empty())
        return nullptr; // Scope, Xform or other prim that leads to nothing that can be shown

    if (!attached.empty())
    {
        node->mNumMeshes = static_cast<unsigned>(attached.size());
        node->mMeshes = new unsigned[attached.size()];
        std::copy(attached.begin(), attached.end(), node->mMeshes);
    }
    if (!children.empty())
    {
        node->mNumChildren = static_cast<unsigned>(children.size());
        node->mChildren = new aiNode*[children.size()]{};
        for (size_t i = 0; i < children.size(); ++i)
        {
            children[i]->mParent = node.get();
            node->mChildren[i] = children[i].release();
        }
    }
    ctx.nodeByPath[prim.GetPath()] = node.get();
    if (!visible)
        ctx.result.hiddenNodes.insert(node.get());
    if (xformable && xformable.TransformMightBeTimeVarying())
        ctx.movingNodes.push_back({ node.get(), prim });
    return node;
}

// ---- Material variant sets (step V1) ----------------------------------------------------------------------------------------------------
//
// A variant set whose variants change nothing but the material bindings below its prim becomes entries of the viewer's variant list (the
// same structure KHR_materials_variants and the JT level variants use): per mesh, which material each variant binds. Everything else a variant
// set can change (geometry, placement, other data) is not imported yet (V2); the default selection is shown. The survey that classified the
// sets of the sample files is research/usd (usd_spike variants).

std::uint64_t fnv(const void* data, size_t size, std::uint64_t seed = 1469598103934665603ull)
{
    const unsigned char* bytes = static_cast<const unsigned char*>(data);
    std::uint64_t hash = seed;
    for (size_t i = 0; i < size; ++i)
    {
        hash ^= bytes[i];
        hash *= 1099511628211ull;
    }
    return hash;
}

std::uint64_t fnvText(const std::string& text, std::uint64_t seed = 1469598103934665603ull)
{
    return fnv(text.data(), text.size(), seed);
}

// Every authored attribute's name and connections; the values too when asked for, and always for transform ops and visibility.
std::uint64_t hashAttributes(const UsdPrim& prim, bool allValues, UsdTimeCode time)
{
    std::uint64_t hash = 1469598103934665603ull;
    for (const UsdAttribute& attribute : prim.GetAuthoredAttributes())
    {
        const std::string name = attribute.GetName().GetString();
        // The display colour and opacity are compared on their own (PrimSignature::colour): a variant that only recolours is a material variant.
        if (name.rfind("primvars:displayColor", 0) == 0 || name.rfind("primvars:displayOpacity", 0) == 0)
            continue;
        hash = fnvText(name, hash);
        SdfPathVector connections;
        attribute.GetConnections(&connections);
        for (const SdfPath& connection : connections)
            hash = fnvText(connection.GetString(), hash);
        if (!allValues && name.rfind("xformOp", 0) != 0 && name != "visibility")
            continue;
        VtValue value;
        if (attribute.Get(&value, time))
            hash = fnvText(TfStringify(value), hash);
    }
    return hash;
}

// What a variant could change about one prim, as hashes.
struct PrimSignature
{
    std::string type;
    std::uint64_t geometry = 0;        // a mesh's points, face counts and indices
    std::uint64_t other = 0;           // all other attributes (a mesh: only names, transform ops and visibility) and relationships except material bindings
    std::string material;              // the bound material's path
    std::uint64_t materialContent = 0; // every authored value below the bound material
    std::uint64_t colour = 0;          // a mesh: its display colour and opacity (inherited ones included), as the stand-in material takes them
};

using SignatureMap = std::map<std::string, PrimSignature>;

SignatureMap signaturesBelow(const UsdPrim& root, Context& ctx)
{
    SignatureMap signatures;
    std::map<std::string, std::uint64_t> materialContent;
    for (const UsdPrim& prim : UsdPrimRange(root))
    {
        PrimSignature sig;
        sig.type = prim.GetTypeName().GetString();
        const bool isMesh = prim.IsA<UsdGeomMesh>();
        if (isMesh)
        {
            const UsdGeomMesh mesh(prim);
            VtVec3fArray points;
            VtIntArray counts, indices;
            mesh.GetPointsAttr().Get(&points, ctx.time);
            mesh.GetFaceVertexCountsAttr().Get(&counts, ctx.time);
            mesh.GetFaceVertexIndicesAttr().Get(&indices, ctx.time);
            std::uint64_t hash = fnv(points.data(), points.size() * sizeof(GfVec3f));
            hash = fnv(counts.data(), counts.size() * sizeof(int), hash);
            sig.geometry = fnv(indices.data(), indices.size() * sizeof(int), hash);
        }
        sig.other = hashAttributes(prim, !isMesh, ctx.time);
        if (isMesh)
        {
            const UsdGeomPrimvarsAPI primvars(prim);
            std::uint64_t hash = 1469598103934665603ull;
            for (const char* name : { "displayColor", "displayOpacity" })
            {
                const UsdGeomPrimvar primvar = primvars.FindPrimvarWithInheritance(TfToken(name));
                VtValue value;
                if (primvar && primvar.ComputeFlattened(&value, ctx.time))
                    hash = fnvText(TfStringify(value) + std::string(primvar.GetInterpolation().GetString()), hash);
            }
            sig.colour = hash;
        }
        for (const UsdRelationship& relationship : prim.GetAuthoredRelationships())
        {
            if (relationship.GetName().GetString().rfind("material:binding", 0) == 0)
                continue;
            SdfPathVector targets;
            relationship.GetTargets(&targets);
            sig.other = fnvText(relationship.GetName().GetString(), sig.other);
            for (const SdfPath& target : targets)
                sig.other = fnvText(target.GetString(), sig.other);
        }
        if (isMesh || prim.HasAPI<UsdShadeMaterialBindingAPI>())
        {
            const UsdShadeMaterial material = UsdShadeMaterialBindingAPI(prim).ComputeBoundMaterial(&ctx.bindingsCache, &ctx.collectionCache);
            if (material)
            {
                sig.material = material.GetPath().GetString();
                auto cached = materialContent.find(sig.material);
                if (cached == materialContent.end())
                {
                    std::uint64_t hash = 1469598103934665603ull;
                    for (const UsdPrim& p : UsdPrimRange(material.GetPrim()))
                        hash = hashAttributes(p, true, ctx.time) ^ (hash * 1099511628211ull);
                    cached = materialContent.emplace(sig.material, hash).first;
                }
                sig.materialContent = cached->second;
            }
        }
        signatures[prim.GetPath().GetString()] = std::move(sig);
    }
    return signatures;
}

// True when the two states differ in material bindings and in nothing else.
bool onlyBindingsDiffer(const SignatureMap& base, const SignatureMap& variant, bool& anyBinding)
{
    if (base.size() != variant.size())
        return false;
    for (const auto& entry : variant)
    {
        const auto found = base.find(entry.first);
        if (found == base.end())
            return false;
        const PrimSignature& a = found->second;
        const PrimSignature& b = entry.second;
        if (a.type != b.type || a.geometry != b.geometry || a.other != b.other)
            return false;
        if (a.material != b.material)
            anyBinding = true;
        else if (a.materialContent != b.materialContent)
            return false;
        else if (a.material.empty() && a.colour != b.colour)
            anyBinding = true; // no material bound: the display colour stands in as one, and the variant changes it
    }
    return true;
}

struct MaterialVariantSet
{
    std::string holder, setName;
    std::vector<std::string> variantNames;
    int selected = -1;                                                        // the variant the file selects
    std::map<unsigned, std::map<unsigned, std::vector<int>>> materialsByMesh; // aiMesh -> material -> indices into variantNames
};

// Subset variant sets (step V2a): sets whose variants show a different subset of the meshes (levels of detail, parts that come and go).
struct MeshVisibility
{
    std::set<SdfPath> allPrims, present, visible;
    std::map<SdfPath, std::uint64_t> geometry; // of the visible meshes
    std::map<SdfPath, GfMatrix4d> world;       // their local-to-world transforms
};

MeshVisibility meshVisibilityBelow(const UsdPrim& holder, Context& ctx)
{
    MeshVisibility state;
    UsdGeomXformCache xformCache(ctx.time);
    for (const UsdPrim& prim : UsdPrimRange(holder))
    {
        state.allPrims.insert(prim.GetPath());
        if (!prim.IsA<UsdGeomMesh>())
            continue;
        state.present.insert(prim.GetPath());
        const UsdGeomImageable imageable(prim);
        const TfToken purpose = imageable.ComputePurpose();
        if (purpose == UsdGeomTokens->guide || purpose == UsdGeomTokens->proxy)
            continue;
        if (imageable.ComputeVisibility(ctx.time) == UsdGeomTokens->invisible)
            continue;
        state.visible.insert(prim.GetPath());
        const UsdGeomMesh mesh(prim);
        VtVec3fArray points;
        VtIntArray counts, indices;
        mesh.GetPointsAttr().Get(&points, ctx.time);
        mesh.GetFaceVertexCountsAttr().Get(&counts, ctx.time);
        mesh.GetFaceVertexIndicesAttr().Get(&indices, ctx.time);
        std::uint64_t hash = fnv(points.data(), points.size() * sizeof(GfVec3f));
        hash = fnv(counts.data(), counts.size() * sizeof(int), hash);
        state.geometry[prim.GetPath()] = fnv(indices.data(), indices.size() * sizeof(int), hash);
        state.world[prim.GetPath()] = xformCache.GetLocalToWorldTransform(prim);
    }
    return state;
}

struct SubsetVariantSet
{
    std::string holder, setName;
    std::vector<std::string> variantNames;
    int selected = -1;                                // the variant the file selects
    std::vector<std::vector<unsigned>> hidden, shown; // per variant: scene meshes hidden / shown compared with the file's selection
};

void appendMeshes(const Context& ctx, const SdfPath& path, std::vector<unsigned>& into)
{
    const auto groups = ctx.meshGroups.find(path);
    if (groups == ctx.meshGroups.end())
        return;
    for (const auto& group : groups->second)
        into.push_back(static_cast<unsigned>(group.second));
}

void addHidden(aiNode* node, Context& ctx)
{
    ctx.result.hiddenNodes.insert(node);
    for (unsigned i = 0; i < node->mNumChildren; ++i)
        addHidden(node->mChildren[i], ctx);
}

// Builds the subtree of `prim` as the stage composes it now (a variant is chosen) and hangs it below the node of the nearest ancestor that has
// one. The nodes start hidden; the meshes made are returned (indices of the scene's meshes). A skinned mesh is built against the skeleton the
// scene already has (its joint nodes carry the same names); a part that brings a skeleton of its own is not built here.
std::vector<unsigned> extractVariantSubtree(const UsdPrim& prim, const SdfPath& holderPath, aiNode* root, Context& ctx)
{
    for (const UsdPrim& below : UsdPrimRange(prim))
        if (below.GetTypeName().GetString() == "Skeleton")
        {
            ++ctx.subsetSkinnedSkipped;
            return {};
        }
    // The skinning queries made for the file's own selection belong to the stage as it was composed then; take them again for the variant that
    // is chosen now (the nearest SkelRoot at or above the part says which meshes follow which skeleton).
    UsdPrim skelRoot = prim;
    while (skelRoot && !skelRoot.IsPseudoRoot() && skelRoot.GetTypeName() != TfToken("SkelRoot"))
        skelRoot = skelRoot.GetParent();
    if (skelRoot && !skelRoot.IsPseudoRoot())
    {
        ctx.skelCache.Clear();
        for (auto it = ctx.skinTargets.begin(); it != ctx.skinTargets.end();)
            it = it->first.HasPrefix(skelRoot.GetPath()) ? ctx.skinTargets.erase(it) : std::next(it);
        registerSkelRoot(skelRoot, ctx);
    }
    for (const UsdPrim& below : UsdPrimRange(prim))
    {
        const auto target = ctx.skinTargets.find(below.GetPath());
        if (target == ctx.skinTargets.end())
            continue;
        if (!ctx.boundSkeletons.count(target->second.skeleton) || !ctx.nodeByPath.count(target->second.skeleton))
        {
            ++ctx.subsetSkinnedSkipped; // its skeleton is not one the scene has joint nodes for
            return {};
        }
    }
    // The nearest ancestor above the variant set's prim that has a node: the holder's own placement may depend on the variant, so the part is
    // placed relative to something the variant does not move.
    UsdPrim ancestor = prim.GetParent();
    aiNode* parentNode = nullptr;
    while (ancestor && !ancestor.IsPseudoRoot() && ancestor.GetPath().HasPrefix(holderPath))
        ancestor = ancestor.GetParent();
    while (ancestor && !ancestor.IsPseudoRoot())
    {
        const auto found = ctx.nodeByPath.find(ancestor.GetPath());
        if (found != ctx.nodeByPath.end())
        {
            parentNode = found->second;
            break;
        }
        ancestor = ancestor.GetParent();
    }
    if (!parentNode)
        parentNode = root;

    const size_t meshesBefore = ctx.meshes.size();
    // The groups of the base meshes are not to be mixed with the ones made here.
    std::vector<std::pair<SdfPath, size_t>> groupSizes;
    for (const UsdPrim& below : UsdPrimRange(prim))
        if (below.IsA<UsdGeomMesh>())
        {
            const auto it = ctx.meshGroups.find(below.GetPath());
            groupSizes.emplace_back(below.GetPath(), it == ctx.meshGroups.end() ? 0 : it->second.size());
        }
    std::unique_ptr<aiNode> built = buildNode(prim, ctx, true, 0);
    for (const auto& entry : groupSizes)
    {
        const auto it = ctx.meshGroups.find(entry.first);
        if (it == ctx.meshGroups.end())
            continue;
        it->second.resize(entry.second);
        if (it->second.empty())
            ctx.meshGroups.erase(it);
    }
    if (!built)
        return {};

    // The placement relative to that ancestor, as the stage composes it with the variant chosen.
    UsdGeomXformCache cache(ctx.time);
    const GfMatrix4d world = cache.GetLocalToWorldTransform(prim);
    const GfMatrix4d ancestorWorld = (ancestor && !ancestor.IsPseudoRoot() && parentNode != root) ? cache.GetLocalToWorldTransform(ancestor) : GfMatrix4d(1.0);
    built->mTransformation = toAssimp(world * ancestorWorld.GetInverse());
    addHidden(built.get(), ctx);
    aiNode* raw = built.release();
    parentNode->addChildren(1, &raw);

    std::vector<unsigned> made;
    for (size_t i = meshesBefore; i < ctx.meshes.size(); ++i)
        made.push_back(static_cast<unsigned>(i));
    return made;
}

// True (and `out` filled) when some variant of the set hides, shows, adds or replaces converted meshes. Meshes that exist only in a variant
// and meshes whose geometry differs are built while the variant is chosen (hidden until it is); skinned ones and ones over the cap are counted.
bool analyseSubsetSet(const UsdStageRefPtr& stage, const SdfPath& holderPath, const std::string& setName, Context& ctx, SubsetVariantSet& out, aiNode* root)
{
    UsdPrim holder = stage->GetPrimAtPath(holderPath);
    if (!holder)
        return false;
    UsdVariantSet set = holder.GetVariantSets().GetVariantSet(setName);
    const std::string original = set.GetVariantSelection();
    const std::vector<std::string> names = set.GetVariantNames();
    if (names.size() < 2)
        return false;
    const MeshVisibility base = meshVisibilityBelow(holder, ctx);
    out.holder = holder.GetName().GetString();
    out.setName = setName;
    out.variantNames = names;
    out.selected = static_cast<int>(std::find(names.begin(), names.end(), original) - names.begin());
    if (out.selected >= static_cast<int>(names.size()))
        out.selected = -1;
    out.hidden.assign(names.size(), {});
    out.shown.assign(names.size(), {});
    bool any = false;
    for (size_t v = 0; v < names.size(); ++v)
    {
        if (names[v] == original)
            continue; // the file's own selection is the base: no difference
        ctx.check();
        set.SetVariantSelection(names[v]);
        holder = stage->GetPrimAtPath(holderPath);
        if (!holder)
            break;
        const MeshVisibility state = meshVisibilityBelow(holder, ctx);
        for (const SdfPath& path : base.visible)
            if (!state.visible.count(path))
                appendMeshes(ctx, path, out.hidden[v]);
        for (const SdfPath& path : state.visible)
            if (!base.visible.count(path))
                appendMeshes(ctx, path, out.shown[v]);
        // Parts that exist only in this variant, and meshes whose geometry differs from the base: built from the stage while it is chosen.
        std::vector<SdfPath> replaced, newRoots;
        for (const auto& entry : state.geometry)
        {
            const auto before = base.geometry.find(entry.first);
            if (before == base.geometry.end() || !ctx.meshGroups.count(entry.first))
                continue;
            // other geometry, or the same geometry somewhere else (a variant that only moves a part): built again where the variant puts it
            if (before->second != entry.second || !GfIsClose(base.world.at(entry.first), state.world.at(entry.first), 1e-6))
                replaced.push_back(entry.first);
        }
        for (const UsdPrim& prim : UsdPrimRange(holder))
        {
            const SdfPath& path = prim.GetPath();
            if (base.allPrims.count(path))
                continue;
            bool covered = false;
            for (const SdfPath& known : newRoots)
                covered = covered || path.HasPrefix(known);
            if (!covered)
                newRoots.push_back(path);
            if (prim.HasVariantSets())
                ++ctx.nestedVariantSets; // a set that exists only inside this variant
        }
        const auto extract = [&](const SdfPath& path) {
            const UsdPrim prim = stage->GetPrimAtPath(path);
            if (!prim)
                return std::vector<unsigned>();
            if (ctx.variantMeshesExtracted >= ctx.options.maxVariantMeshes)
            {
                ++ctx.subsetCapSkipped;
                return std::vector<unsigned>();
            }
            std::vector<unsigned> made = extractVariantSubtree(prim, holderPath, root, ctx);
            ctx.variantMeshesExtracted += made.size();
            return made;
        };
        for (const SdfPath& path : newRoots)
        {
            const std::vector<unsigned> made = extract(path);
            out.shown[v].insert(out.shown[v].end(), made.begin(), made.end());
        }
        for (const SdfPath& path : replaced)
        {
            const std::vector<unsigned> made = extract(path);
            if (made.empty())
                continue;
            appendMeshes(ctx, path, out.hidden[v]); // the base mesh gives way to the variant's
            out.shown[v].insert(out.shown[v].end(), made.begin(), made.end());
        }
        if (!out.hidden[v].empty() || !out.shown[v].empty())
            any = true;
    }
    holder = stage->GetPrimAtPath(holderPath);
    if (holder)
    {
        UsdVariantSet again = holder.GetVariantSets().GetVariantSet(setName);
        if (original.empty())
            again.ClearVariantSelection();
        else
            again.SetVariantSelection(original);
    }
    ctx.bindingsCache.clear();
    ctx.collectionCache.clear();
    return any;
}

void collectMaterialVariants(const UsdStageRefPtr& stage, Context& ctx, aiNode* root)
{
    std::vector<SdfPath> holders; // paths, not handles: switching a selection can recompose (and expire) prims below it
    for (const UsdPrim& prim : stage->Traverse())
        if (prim.HasVariantSets())
            holders.push_back(prim.GetPath());
    if (holders.empty())
        return;

    std::vector<MaterialVariantSet> accepted;
    std::vector<SubsetVariantSet> subsets;
    const UsdEditContext editContext(stage, stage->GetSessionLayer()); // selections are switched in the session layer and put back
    for (const SdfPath& holderPath : holders)
    {
        ctx.check();
        UsdPrim holder = stage->GetPrimAtPath(holderPath);
        if (!holder)
            continue;
        const std::vector<std::string> setNames = holder.GetVariantSets().GetNames();
        for (const std::string& setName : setNames)
        {
            // Everything is taken again for each set: trying the variants of the previous set recomposed the stage, and the handles
            // taken before (prims, meshes) are expired by then.
            holder = stage->GetPrimAtPath(holderPath);
            if (!holder)
                break;
            // The converted meshes below the prim; a set that holds none (on a material, a skeleton) is of no interest.
            std::vector<UsdGeomMesh> meshes;
            for (const UsdPrim& prim : UsdPrimRange(holder))
                if (prim.IsA<UsdGeomMesh>() && ctx.meshGroups.count(prim.GetPath()))
                    meshes.emplace_back(prim);
            if (meshes.empty())
                continue;
            UsdVariantSet set = holder.GetVariantSets().GetVariantSet(setName);
            const std::string original = set.GetVariantSelection();
            const std::vector<std::string> names = set.GetVariantNames();
            auto restore = [&] {
                if (original.empty())
                    set.ClearVariantSelection();
                else
                    set.SetVariantSelection(original);
                ctx.bindingsCache.clear();
                ctx.collectionCache.clear();
            };

            // The default state: per mesh the material of every face.
            struct MeshState { UsdGeomMesh mesh; SdfPath path; size_t faces = 0; std::vector<int> perFace; };
            std::vector<MeshState> states;
            bool ok = true;
            for (const UsdGeomMesh& mesh : meshes)
            {
                MeshState state{ mesh, mesh.GetPath() };
                VtIntArray counts;
                mesh.GetFaceVertexCountsAttr().Get(&counts, ctx.time);
                state.faces = counts.size();
                int bound = -1;
                std::vector<int> faceMaterial;
                bool subsetMaterials = false;
                faceMaterialsOf(mesh, state.faces, ctx, bound, faceMaterial, subsetMaterials);
                state.perFace.assign(state.faces, bound);
                for (size_t f = 0; f < faceMaterial.size(); ++f)
                    if (faceMaterial[f] >= 0)
                        state.perFace[f] = faceMaterial[f];
                states.push_back(std::move(state));
            }
            const SignatureMap base = signaturesBelow(holder, ctx);

            MaterialVariantSet found;
            found.holder = holder.GetName().GetString();
            found.setName = setName;
            found.variantNames = names;
            found.selected = static_cast<int>(std::find(names.begin(), names.end(), original) - names.begin());
            if (found.selected >= static_cast<int>(names.size()))
                found.selected = -1;
            bool anyBinding = false;
            std::string why;
            for (size_t v = 0; ok && v < names.size(); ++v)
            {
                set.SetVariantSelection(names[v]);
                ctx.bindingsCache.clear();
                ctx.collectionCache.clear();
                if (!onlyBindingsDiffer(base, signaturesBelow(holder, ctx), anyBinding))
                {
                    ok = false;
                    why = "variant '" + names[v] + "' changes more than material bindings";
                    break;
                }
                for (const MeshState& state : states)
                {
                    // A variant may remove the prim (it then expires; the handle taken under the file's own selection must not be used).
                    const UsdGeomMesh current(stage->GetPrimAtPath(state.path));
                    if (!current)
                    {
                        ok = false;
                        why = "variant '" + names[v] + "' removes mesh '" + state.path.GetName() + "'";
                        break;
                    }
                    const auto& groups = ctx.meshGroups[state.path];
                    int bound = -1;
                    std::vector<int> faceMaterial;
                    bool subsetMaterials = false;
                    faceMaterialsOf(current, state.faces, ctx, bound, faceMaterial, subsetMaterials);
                    for (const auto& group : groups)
                    {
                        int chosen = -2;
                        if (names[v] == original)
                            chosen = static_cast<int>(ctx.meshes[static_cast<size_t>(group.second)]->mMaterialIndex);
                        else
                            for (size_t f = 0; ok && f < state.faces; ++f)
                            {
                                if (state.perFace[f] != group.first)
                                    continue;
                                int m = (!faceMaterial.empty() && faceMaterial[f] >= 0) ? faceMaterial[f] : bound;
                                if (m < 0)
                                    m = constantColourMaterial(current, ctx); // no material: the display colour stands in
                                if (chosen == -2)
                                    chosen = m;
                                else if (chosen != m)
                                {
                                    ok = false; // the variant splits one group of faces: the mesh would have to be cut differently
                                    why = "variant '" + names[v] + "' splits the faces of mesh '" + state.path.GetName() + "' into different materials";
                                }
                            }
                        if (!ok || chosen < 0)
                        {
                            ok = false; // no material under this variant (the display colour would stand in): not carried yet
                            if (why.empty())
                                why = "variant '" + names[v] + "' leaves mesh '" + state.path.GetName() + "' without a converted material";
                            break;
                        }
                        found.materialsByMesh[static_cast<unsigned>(group.second)][static_cast<unsigned>(chosen)].push_back(static_cast<int>(v));
                    }
                    if (!ok)
                        break;
                }
            }
            restore();
            if (ok && anyBinding)
                accepted.push_back(std::move(found));
            else if (SubsetVariantSet subset; analyseSubsetSet(stage, holderPath, setName, ctx, subset, root))
                subsets.push_back(std::move(subset));
            else
            {
                ++ctx.variantSetsOther;
                if (ctx.variantRejections.size() < 5)
                    ctx.variantRejections.push_back("set '" + setName + "' on '" + holder.GetName().GetString() + "': " + (why.empty() ? std::string("no variant changes a material binding") : why));
            }
        }
    }

    // Name the variants (with their set when the file has more than one such set) and drop meshes the set does not change.
    const bool several = accepted.size() + subsets.size() > 1;
    for (const MaterialVariantSet& set : accepted)
    {
        const int base = static_cast<int>(ctx.result.variantNames.size());
        ctx.result.variantSets.push_back({ set.holder + " (" + set.setName + ")", base, static_cast<int>(set.variantNames.size()), set.selected });
        for (const std::string& name : set.variantNames)
            ctx.result.variantNames.push_back(several ? set.holder + " (" + set.setName + "): " + name : name);
        for (const auto& mesh : set.materialsByMesh)
        {
            if (mesh.second.size() < 2)
                continue; // every variant binds the same material to it
            for (const auto& material : mesh.second)
                for (const int v : material.second)
                    ctx.result.variantMaterialsByMesh[mesh.first][material.first].push_back(base + v);
        }
        ++ctx.variantSetsMaterial;
        ctx.variantsMaterial += set.variantNames.size();
    }
    for (const SubsetVariantSet& set : subsets)
    {
        const int base = static_cast<int>(ctx.result.variantNames.size());
        ctx.result.variantSets.push_back({ set.holder + " (" + set.setName + ")", base, static_cast<int>(set.variantNames.size()), set.selected });
        for (size_t v = 0; v < set.variantNames.size(); ++v)
        {
            ctx.result.variantNames.push_back(several ? set.holder + " (" + set.setName + "): " + set.variantNames[v] : set.variantNames[v]);
            if (!set.hidden[v].empty())
                ctx.result.variantHiddenMeshes[base + static_cast<int>(v)] = set.hidden[v];
            if (!set.shown[v].empty())
                ctx.result.variantShownMeshes[base + static_cast<int>(v)] = set.shown[v];
        }
        ++ctx.variantSetsSubset;
        ctx.variantsSubset += set.variantNames.size();
    }
}

} // namespace

ImportResult Importer::read(const std::string& utf8Path, const Options& options)
{
    if (!UsdRuntime::available())
        throw std::runtime_error("OpenUSD is not available: " + UsdRuntime::unavailableReason());

    ImportResult result;
    Context ctx(options, result);
    ctx.check();

    UsdStageRefPtr stage = UsdStage::Open(utf8Path, UsdStage::LoadAll);
    if (!stage)
        throw std::runtime_error("OpenUSD could not open the file as a USD stage.");
    ctx.timeCodesPerSecond = stage->GetTimeCodesPerSecond();

    const TfToken upAxis = UsdGeomGetStageUpAxis(stage);
    result.upAxis = (upAxis == UsdGeomTokens->z) ? 'Z' : 'Y';
    result.unitAuthored = stage->HasAuthoredMetadata(UsdGeomTokens->metersPerUnit);
    result.metersPerUnit = UsdGeomGetStageMetersPerUnit(stage);
    if (!(result.metersPerUnit > 0.0))
    {
        result.metersPerUnit = 0.01;
        result.unitAuthored = false;
    }

    ctx.prototypeCount = stage->GetPrototypes().size();
    result.scene = std::make_unique<aiScene>();
    auto root = std::make_unique<aiNode>();
    {
        // The file name without folder and extension, cut on the UTF-8 text itself (no code-page conversion).
        std::string rootName = utf8Path;
        const size_t slash = rootName.find_last_of("/\\");
        if (slash != std::string::npos)
            rootName.erase(0, slash + 1);
        const size_t dot = rootName.find_last_of('.');
        if (dot != std::string::npos && dot > 0)
            rootName.erase(dot);
        if (rootName.empty())
            rootName = "USD";
        root->mName = aiString(rootName);
    }
    std::vector<std::unique_ptr<aiNode>> top;
    for (const UsdPrim& child : stage->GetPseudoRoot().GetFilteredChildren(UsdTraverseInstanceProxies(UsdPrimDefaultPredicate)))
        if (auto built = buildNode(child, ctx, true, 0))
            top.push_back(std::move(built));
    if (!top.empty())
    {
        root->mNumChildren = static_cast<unsigned>(top.size());
        root->mChildren = new aiNode*[top.size()]{};
        for (size_t i = 0; i < top.size(); ++i)
        {
            top[i]->mParent = root.get();
            root->mChildren[i] = top[i].release();
        }
    }

    if (ctx.meshes.empty())
    {
        std::string why = "The USD file holds no mesh geometry that can be shown.";
        if (!ctx.skippedTypes.empty())
        {
            why += " Not imported yet:";
            for (const auto& entry : ctx.skippedTypes)
                why += " " + entry.first + " (" + std::to_string(entry.second) + ")";
            why += ".";
        }
        throw std::runtime_error(why);
    }

    ctx.check();
    collectMaterialVariants(stage, ctx, root.get()); // may add materials and meshes: before they are handed to the scene
    buildClips(root.get(), ctx);
    ctx.bindingsCache.clear();
    ctx.collectionCache.clear();

    // A unit that is none of the viewer's (mm, cm, m, in, ft) is carried by a scale on the root node, declaring metres.
    // The caller maps metersPerUnit; nothing is scaled here for the supported ones.
    result.scene->mRootNode = root.release();
    result.scene->mNumMeshes = static_cast<unsigned>(ctx.meshes.size());
    result.scene->mMeshes = new aiMesh*[ctx.meshes.size()]{};
    for (size_t i = 0; i < ctx.meshes.size(); ++i)
        result.scene->mMeshes[i] = ctx.meshes[i].release();
    if (!ctx.animations.empty())
    {
        result.scene->mNumAnimations = static_cast<unsigned>(ctx.animations.size());
        result.scene->mAnimations = new aiAnimation*[ctx.animations.size()]{};
        for (size_t i = 0; i < ctx.animations.size(); ++i)
            result.scene->mAnimations[i] = ctx.animations[i].release();
    }
    result.scene->mNumMaterials = static_cast<unsigned>(ctx.materials.size());
    result.scene->mMaterials = new aiMaterial*[ctx.materials.size()]{};
    for (size_t i = 0; i < ctx.materials.size(); ++i)
        result.scene->mMaterials[i] = ctx.materials[i].release();
    for (unsigned i = 0; i < result.scene->mNumMeshes; ++i)
    {
        aiMesh* mesh = result.scene->mMeshes[i];
        if (mesh->mMaterialIndex < result.scene->mNumMaterials
            && result.scene->mMaterials[mesh->mMaterialIndex]->GetTextureCount(aiTextureType_NORMALS) > 0)
            computeTangents(*mesh);
    }
    if (!ctx.textures.empty())
    {
        result.scene->mNumTextures = static_cast<unsigned>(ctx.textures.size());
        result.scene->mTextures = new aiTexture*[ctx.textures.size()]{};
        for (size_t i = 0; i < ctx.textures.size(); ++i)
            result.scene->mTextures[i] = ctx.textures[i].release();
    }
    result.scene->mMetaData = aiMetadata::Alloc(1);
    result.scene->mMetaData->Set(0, "UpAxis", aiString(std::string(1, result.upAxis)));

    // Report.
    auto& w = result.warnings;
    w.push_back("USD: " + std::to_string(result.scene->mNumMeshes) + " meshes, " + std::to_string(ctx.triangles) + " triangles, "
                + std::to_string(ctx.primCount) + " prims read; up axis " + result.upAxis + ", metersPerUnit "
                + std::to_string(result.metersPerUnit) + (result.unitAuthored ? "." : " (not authored, the USD default)."));
    if (ctx.prototypeCount || ctx.instanceProxyMeshes)
        w.push_back("USD instancing: " + std::to_string(ctx.prototypeCount) + " prototypes in the stage, " + std::to_string(ctx.instanceProxyMeshes)
                    + " meshes inside instances" + (ctx.shareInstances ? "." : " (sharing switched off)."));
    if (ctx.variantSetsMaterial)
        w.push_back("USD variants: " + std::to_string(ctx.variantSetsMaterial) + " variant sets that only change material bindings are in the variant list ("
                    + std::to_string(ctx.variantsMaterial) + " variants; choose one at a time).");
    if (ctx.variantSetsSubset)
    {
        w.push_back("USD variants: " + std::to_string(ctx.variantSetsSubset) + " variant sets that show a different subset of the meshes (levels of detail, parts that come and go) are in the variant list ("
                    + std::to_string(ctx.variantsSubset) + " variants; each set is chosen on its own).");
        if (ctx.variantMeshesExtracted)
            w.push_back("USD variants: " + std::to_string(ctx.variantMeshesExtracted) + " meshes that exist only in a variant, replace a mesh of the file's own selection or put it somewhere else, were built from the variants (limit " + std::to_string(ctx.options.maxVariantMeshes) + "); they stay hidden until the variant is chosen.");
        if (ctx.subsetSkinnedSkipped)
            w.push_back("USD note: " + std::to_string(ctx.subsetSkinnedSkipped) + " skinned parts that a variant adds or replaces bring a skeleton of their own; they are not carried yet.");
        if (ctx.nestedVariantSets)
            w.push_back("USD note: " + std::to_string(ctx.nestedVariantSets) + " variant sets exist only inside variants of other sets (counted once per variant); they are not carried yet.");
        if (ctx.subsetCapSkipped)
            w.push_back("USD note: " + std::to_string(ctx.subsetCapSkipped) + " variant parts were left out because the file already built " + std::to_string(ctx.options.maxVariantMeshes) + " variant meshes (the limit).");
    }
    for (const std::string& reason : ctx.variantRejections)
    {
        bool animationSet = false; // a set that became clips is no rejection to report
        for (const std::string& key : ctx.animationVariantSets)
        {
            const size_t bar = key.find('|');
            if (reason.rfind("set '" + key.substr(bar + 1) + "' on '" + key.substr(0, bar) + "'", 0) == 0)
                animationSet = true;
        }
        if (!animationSet)
            w.push_back("USD note: variant not taken as a material set: " + reason + ".");
    }
    if (ctx.variantSetsOther > ctx.animationVariantSets.size())
        w.push_back("USD note: " + std::to_string(ctx.variantSetsOther - ctx.animationVariantSets.size()) + " variant sets change geometry, placement or other data, not only materials; the file's own selection is shown.");
    if (ctx.sharedMeshUses)
        w.push_back("USD instancing: " + std::to_string(ctx.sharedMeshUses) + " mesh uses in native instances share already converted meshes ("
                    + std::to_string(ctx.sharedTriangles) + " triangles not converted again).");
    if (ctx.subdividedMeshes)
        w.push_back("USD tally: " + std::to_string(ctx.subdividedMeshes) + " meshes have a subdivision scheme; they are shown as their control cage.");
    if (ctx.normalsComputed)
        w.push_back("USD tally: " + std::to_string(ctx.normalsComputed) + " meshes carry no normals; smooth normals were computed.");
    if (ctx.proxyOrGuide)
        w.push_back("USD tally: " + std::to_string(ctx.proxyOrGuide) + " prims with the proxy or guide purpose were not imported (the render purpose is shown).");
    if (ctx.holeFaces)
        w.push_back("USD tally: " + std::to_string(ctx.holeFaces) + " faces are marked as holes and were left out.");
    if (ctx.collapsedTriangles)
        w.push_back("USD tally: " + std::to_string(ctx.collapsedTriangles) + " collapsed triangles were skipped.");
    if (ctx.invalidMeshes)
        w.push_back("USD warning: " + std::to_string(ctx.invalidMeshes) + " meshes have inconsistent face or index data and were skipped.");
    if (ctx.emptyMeshes)
        w.push_back("USD warning: " + std::to_string(ctx.emptyMeshes) + " meshes have no usable faces and were skipped.");
    if (ctx.droppedChannels)
        w.push_back("USD warning: " + std::to_string(ctx.droppedChannels) + " normal, UV or colour arrays did not match their mesh and were ignored.");
    if (ctx.resetXforms)
        w.push_back("USD warning: " + std::to_string(ctx.resetXforms) + " prims reset their parent's transform stack; that is not applied yet.");
    if (ctx.skeletonNodes)
        w.push_back("USD skeletons: " + std::to_string(ctx.skeletonNodes) + " skeletons with " + std::to_string(ctx.jointNodeCount) + " joints imported as nodes; "
            + std::to_string(ctx.skinnedMeshes) + " skinned meshes are bound to them (most joints in one mesh: " + std::to_string(ctx.maxJointsPerMesh)
            + (ctx.clipsBuilt ? ")." : "). They are shown in their authored pose."));
    if (ctx.morphMeshes)
    {
        std::string line = "USD blend shapes: " + std::to_string(ctx.morphShapes) + " shapes on " + std::to_string(ctx.morphMeshes) + " meshes imported as morph targets ("
            + std::to_string(ctx.morphActiveShapes) + " with a non-zero weight at the first time)";
        if (ctx.morphInbetweens)
            line += "; " + std::to_string(ctx.morphInbetweens) + " in-between shapes are not carried (their weights move the points linearly)";
        w.push_back(line + ".");
    }
    if (ctx.morphBroken)
        w.push_back("USD warning: " + std::to_string(ctx.morphBroken) + " blend shapes could not be read (inconsistent point counts or names); they move nothing.");
    if (ctx.clipsBuilt)
    {
        std::string line = "USD animation: " + std::to_string(ctx.clipsBuilt) + " clips imported (" + std::to_string(ctx.clipJointChannels) + " joint channels, "
            + std::to_string(ctx.clipFrames) + " skeleton time samples";
        if (ctx.morphChannels)
            line += ", " + std::to_string(ctx.morphChannels) + " blend shape weight channels";
        if (ctx.movingPrims)
            line += ", " + std::to_string(ctx.movingPrims) + " moving prims in every clip";
        line += "; longest " + std::to_string(ctx.clipSeconds) + " s at " + std::to_string(ctx.timeCodesPerSecond)
            + " time codes per second); a clip starts at the earliest authored sample.";
        w.push_back(line);
        if (!ctx.animationVariantSets.empty())
            w.push_back("USD note: " + std::to_string(ctx.animationVariantSets.size()) + " variant sets choose the skeleton animation; each variant is a clip (the file's own selection first).");
    }
    else if (ctx.skinnedRoots && ctx.skeletonNodes == 0)
        w.push_back("USD warning: " + std::to_string(ctx.skinnedRoots) + " skeleton roots without a readable skeleton; skinned meshes are shown in their authored points.");
    if (ctx.unboundSkeletonClips)
        w.push_back("USD note: " + std::to_string(ctx.unboundSkeletonClips) + " skeleton animations belong to skeletons no mesh is bound to; they are not imported (they would move nothing).");
    if (ctx.skinnedSplitMeshes)
        w.push_back("USD note: " + std::to_string(ctx.skinnedSplitMeshes) + " skinned meshes use more than 128 joints; each is cut into parts of at most 128 joints ("
            + std::to_string(ctx.skinnedSplitParts) + " parts in all), because the viewer's skinning palette holds 128.");
    if (ctx.skinnedTooManyJoints)
        w.push_back("USD warning: " + std::to_string(ctx.skinnedTooManyJoints) + " skinned meshes could not be cut into parts of at most 128 joints (up to "
            + std::to_string(ctx.maxJointsRejected) + "); they are shown without skinning.");
    if (ctx.skinnedCutPoints)
        w.push_back("USD note: " + std::to_string(ctx.skinnedCutPoints) + " points have more than 4 joint influences; the 4 largest are kept.");
    if (ctx.skinnedUnweightedPoints)
        w.push_back("USD note: " + std::to_string(ctx.skinnedUnweightedPoints) + " skinned points have no joint influence; they follow the first joint of their mesh.");
    if (ctx.skinnedFailed)
        w.push_back("USD warning: " + std::to_string(ctx.skinnedFailed) + " skinned meshes or skeletons could not be read; they are shown without skinning.");
    for (const auto& entry : ctx.skippedTypes)
    {
        size_t count = entry.second;
        if (entry.first == "SkelAnimation")
            count = count > ctx.clipsBuilt ? count - ctx.clipsBuilt : 0; // the ones bound to a skeleton became clips
        if (entry.first == "BlendShape")
            count = count > ctx.morphShapes ? count - ctx.morphShapes : 0; // the ones some skinned mesh uses became morph targets
        if (count)
            w.push_back("USD note: " + std::to_string(count) + " prims of type " + entry.first + " are not imported yet.");
    }
    {
        std::string line = "USD materials: " + std::to_string(ctx.materialsConverted) + " UsdPreviewSurface materials converted, "
            + std::to_string(ctx.texturesEmbedded) + " texture files embedded (" + std::to_string(ctx.textureBytes / 1024) + " KB)";
        if (ctx.splitMeshes)
            line += ", " + std::to_string(ctx.splitMeshes) + " meshes split by GeomSubset material";
        if (ctx.texturesBaked)
            line += ", " + std::to_string(ctx.texturesBaked) + " MaterialX colour graphs evaluated into images";
        if (ctx.texturesConverted)
            line += ", " + std::to_string(ctx.texturesConverted) + " textures converted from their declared colour space to sRGB";
        w.push_back(line + ".");
        if (ctx.materialsUnsupported)
            w.push_back("USD warning: " + std::to_string(ctx.materialsUnsupported) + " materials have no supported surface shader; the display colour is used for them.");
        if (ctx.texturesFailed)
            w.push_back("USD warning: " + std::to_string(ctx.texturesFailed) + " texture references could not be loaded.");
        for (const std::string& n : ctx.materialNotes)
            w.push_back("USD materials note: " + n + ".");
    }
    if (options.progress)
        options.progress(1000);
    return result;
}

#endif // MV_HAVE_USD
}
