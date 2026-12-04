// USD export core, step U5: aiScene -> UsdStage -> .usda / .usdc. See UsdStageWriter.h.
// No Qt headers in this file (pxr and Qt keyword macros clash), see UsdRuntime.h.

#include "UsdStageWriter.h"

#include <filesystem>
#include <system_error>
#include <assimp/material.h>
#include <assimp/mesh.h>
#include <assimp/scene.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <functional>
#include <map>
#include <set>
#include <stdexcept>
#include <string>
#include <unordered_set>
#include <vector>

#if MV_HAVE_USD
#include <pxr/pxr.h>
#include <pxr/base/gf/matrix4d.h>
#include <pxr/base/gf/range3f.h>
#include <pxr/base/gf/vec2f.h>
#include <pxr/base/gf/vec3f.h>
#include <pxr/base/gf/vec4f.h>
#include <pxr/base/tf/stringUtils.h>
#include <pxr/base/tf/token.h>
#include <pxr/base/gf/quatf.h>
#include <pxr/base/gf/vec3h.h>
#include <pxr/base/vt/array.h>
#include <pxr/base/vt/types.h>
#include <pxr/usd/sdf/assetPath.h>
#include <pxr/usd/sdf/layer.h>
#include <pxr/usd/sdf/path.h>
#include <pxr/usd/sdf/valueTypeName.h>
#include <pxr/usd/usd/editContext.h>
#include <pxr/usd/usd/prim.h>
#include <pxr/usd/usd/stage.h>
#include <pxr/usd/usd/variantSets.h>
#include <pxr/usd/usdGeom/imageable.h>
#include <pxr/usd/usdGeom/mesh.h>
#include <pxr/usd/usdGeom/metrics.h>
#include <pxr/usd/usdGeom/pointBased.h>
#include <pxr/usd/usdGeom/scope.h>
#include <pxr/usd/usdGeom/primvarsAPI.h>
#include <pxr/usd/usdGeom/tokens.h>
#include <pxr/usd/usdGeom/xform.h>
#include <pxr/usd/usdGeom/xformOp.h>
#include <pxr/usd/usdGeom/xformable.h>
#include <pxr/usd/usdSkel/animation.h>
#include <pxr/usd/usdSkel/bindingAPI.h>
#include <pxr/usd/usdSkel/blendShape.h>
#include <pxr/usd/usdSkel/root.h>
#include <pxr/usd/usdSkel/skeleton.h>
#include <pxr/usd/usdShade/material.h>
#include <pxr/usd/usdShade/materialBindingAPI.h>
#include <pxr/usd/usdShade/shader.h>
#include <pxr/usd/usdUtils/usdzPackage.h>

PXR_NAMESPACE_USING_DIRECTIVE
#endif

#if !MV_HAVE_USD
namespace UsdExport
{
Result write(const aiScene*, const Options&)
{
    Result r;
    r.message = "this build has no OpenUSD";
    return r;
}
}
#else

namespace UsdExport
{
namespace
{
struct Run
{
    const aiScene* scene;
    const Options& options;
    UsdStageRefPtr stage;
    Result result;
    size_t linesAndPointsSkipped = 0, facesSkipped = 0, nonFiniteValues = 0;
    std::set<std::string> notes;
    SdfPath looksPath;                       // the Scope that holds the materials
    std::vector<SdfPath> materialPaths;      // per scene material: its Material prim once written (empty: not yet)
    std::map<unsigned, SdfPath> vertexColourPaths; // per scene material: its copy whose base colour reads the mesh's displayColor (for meshes with vertex colours)
    std::unordered_set<std::string> materialNames;
    // Step U7f: what the node walk records for the skeleton and animation pass.
    std::set<const aiNode*> jointNodes, skelRootNodes;
    std::map<const aiNode*, SdfPath> nodePath;
    std::map<unsigned, SdfPath> meshPath;
    std::map<std::string, const aiNode*> nodeByName; // nodes whose name is unique (the viewer finds joints and animated nodes by name)
    size_t droppedUnderJoints = 0;
    std::set<const aiMesh*> variantMeshes;   // meshes with material variants (bound inside the variants)

    Run(const aiScene* s, const Options& o) : scene(s), options(o) {}

    void note(const std::string& text)
    {
        if (notes.size() < 16)
            notes.insert(text);
    }
};

GfMatrix4d toUsd(const aiMatrix4x4& m)
{
    // assimp uses column vectors (translation in a4 b4 c4), USD row vectors (translation in the last row): the transpose.
    return GfMatrix4d(m.a1, m.b1, m.c1, m.d1, m.a2, m.b2, m.c2, m.d2, m.a3, m.b3, m.c3, m.d3, m.a4, m.b4, m.c4, m.d4);
}

// A valid USD prim name, unique among the names already used under one parent.
std::string primName(const std::string& wanted, const std::string& fallback, std::unordered_set<std::string>& used)
{
    std::string name = TfMakeValidIdentifier(wanted.empty() ? fallback : wanted);
    if (name.empty() || name[0] == '_')
        name = fallback + name;
    std::string candidate = name;
    for (int i = 2; used.count(candidate) != 0; ++i)
        candidate = name + "_" + std::to_string(i);
    used.insert(candidate);
    return candidate;
}

float finite(float v, size_t& counter)
{
    if (std::isfinite(v))
        return v;
    ++counter;
    return 0.0f;
}

// The material's flat colour (diffuse, else base colour; the order the 3MF writer uses, since the viewer's materials keep the real colour in
// diffuse, e.g. STEP colours) and opacity; false when the material says nothing.
bool flatMaterialColour(const aiMaterial* material, GfVec3f& colour, float& opacity)
{
    if (!material)
        return false;
    aiColor4D c4;
    aiColor3D c3;
    bool found = false;
    if (material->Get(AI_MATKEY_COLOR_DIFFUSE, c3) == AI_SUCCESS)
    {
        colour = GfVec3f(c3.r, c3.g, c3.b);
        found = true;
    }
    else if (material->Get(AI_MATKEY_BASE_COLOR, c4) == AI_SUCCESS)
    {
        colour = GfVec3f(c4.r, c4.g, c4.b);
        opacity = c4.a;
        found = true;
    }
    ai_real o = 1;
    if (material->Get(AI_MATKEY_OPACITY, o) == AI_SUCCESS)
        opacity = std::min(opacity, static_cast<float>(o));
    return found;
}

// ---- Materials (step U6) ----------------------------------------------------------------------------------------------------------------

struct MaterialContext
{
    SdfPath path;
    UsdShadeOutput st[2];    // the primvar readers' results ("st", "st1"), created with the first texture that uses the set
    bool hasSt[2] = { false, false };
};

bool validImage(const Run& run, const TextureRef& t)
{
    return t.image >= 0 && static_cast<size_t>(t.image) < run.options.imageAssetPaths.size();
}

const char* wrapToken(char w)
{
    return w == 'c' ? "clamp" : (w == 'm' ? "mirror" : "repeat");
}

bool isIdentityUv(const TextureRef& t)
{
    return std::fabs(t.uvScale[0] - 1.0f) < 1e-6f && std::fabs(t.uvScale[1] - 1.0f) < 1e-6f && std::fabs(t.uvTranslation[0]) < 1e-6f
        && std::fabs(t.uvTranslation[1]) < 1e-6f && std::fabs(t.uvRotationDegrees) < 1e-6f;
}

// A UsdUVTexture node for the texture; the output is the channel it feeds (or the rgb triple).
UsdShadeOutput textureOutput(Run& run, MaterialContext& ctx, const std::string& nodeName, const TextureRef& t)
{
    const int set = t.uvSet == 1 ? 1 : 0;
    if (!ctx.hasSt[set])
    {
        UsdShadeShader reader = UsdShadeShader::Define(run.stage, ctx.path.AppendChild(TfToken(set ? "st1Reader" : "stReader")));
        reader.CreateIdAttr(VtValue(TfToken("UsdPrimvarReader_float2")));
        reader.CreateInput(TfToken("varname"), SdfValueTypeNames->String).Set(std::string(set ? "st1" : "st"));
        ctx.st[set] = reader.CreateOutput(TfToken("result"), SdfValueTypeNames->Float2);
        ctx.hasSt[set] = true;
    }
    UsdShadeOutput st = ctx.st[set];
    if (!isIdentityUv(t))
    {
        UsdShadeShader transform = UsdShadeShader::Define(run.stage, ctx.path.AppendChild(TfToken(nodeName + "_uv")));
        transform.CreateIdAttr(VtValue(TfToken("UsdTransform2d")));
        transform.CreateInput(TfToken("in"), SdfValueTypeNames->Float2).ConnectToSource(ctx.st[set]);
        transform.CreateInput(TfToken("scale"), SdfValueTypeNames->Float2).Set(GfVec2f(t.uvScale[0], t.uvScale[1]));
        transform.CreateInput(TfToken("rotation"), SdfValueTypeNames->Float).Set(t.uvRotationDegrees);
        transform.CreateInput(TfToken("translation"), SdfValueTypeNames->Float2).Set(GfVec2f(t.uvTranslation[0], t.uvTranslation[1]));
        st = transform.CreateOutput(TfToken("result"), SdfValueTypeNames->Float2);
    }

    UsdShadeShader tex = UsdShadeShader::Define(run.stage, ctx.path.AppendChild(TfToken(nodeName)));
    tex.CreateIdAttr(VtValue(TfToken("UsdUVTexture")));
    tex.CreateInput(TfToken("file"), SdfValueTypeNames->Asset).Set(SdfAssetPath(run.options.imageAssetPaths[static_cast<size_t>(t.image)]));
    tex.CreateInput(TfToken("st"), SdfValueTypeNames->Float2).ConnectToSource(st);
    tex.CreateInput(TfToken("wrapS"), SdfValueTypeNames->Token).Set(TfToken(wrapToken(t.wrapS)));
    tex.CreateInput(TfToken("wrapT"), SdfValueTypeNames->Token).Set(TfToken(wrapToken(t.wrapT)));
    tex.CreateInput(TfToken("sourceColorSpace"), SdfValueTypeNames->Token).Set(TfToken(t.srgb ? "sRGB" : "raw"));
    bool defaultScaleBias = true;
    for (int i = 0; i < 4; ++i)
        defaultScaleBias = defaultScaleBias && std::fabs(t.scale[i] - 1.0f) < 1e-6f && std::fabs(t.bias[i]) < 1e-6f;
    if (!defaultScaleBias)
    {
        tex.CreateInput(TfToken("scale"), SdfValueTypeNames->Float4).Set(GfVec4f(t.scale[0], t.scale[1], t.scale[2], t.scale[3]));
        tex.CreateInput(TfToken("bias"), SdfValueTypeNames->Float4).Set(GfVec4f(t.bias[0], t.bias[1], t.bias[2], t.bias[3]));
    }
    if (t.channel)
        return tex.CreateOutput(TfToken(std::string(1, t.channel)), SdfValueTypeNames->Float);
    return tex.CreateOutput(TfToken("rgb"), SdfValueTypeNames->Float3);
}

// The Material prim of scene material `index` (written on first use); an empty path when the material was not described.
// With `vertexColours`, the material is the copy whose base colour is the mesh's displayColor (a UsdPrimvarReader_float3): USD's way to say that
// the vertex colours colour the surface (a bound material otherwise wins over displayColor). Only for a material with a white, untextured
// base colour, where the viewer's product of vertex colour and base colour is the vertex colour itself.
bool takesVertexColours(const Run& run, unsigned index)
{
    const Options& o = run.options;
    if (index >= o.materials.size() || index >= o.materialDescribed.size() || !o.materialDescribed[index])
        return false;
    const Material& m = o.materials[index];
    return !validImage(run, m.diffuseTexture) && m.diffuse[0] > 0.999f && m.diffuse[1] > 0.999f && m.diffuse[2] > 0.999f;
}

SdfPath materialFor(Run& run, unsigned index, bool vertexColours = false)
{
    const Options& o = run.options;
    if (index >= o.materials.size() || index >= o.materialDescribed.size() || !o.materialDescribed[index] || index >= run.materialPaths.size())
        return SdfPath();
    vertexColours = vertexColours && takesVertexColours(run, index);
    if (vertexColours)
    {
        const auto made = run.vertexColourPaths.find(index);
        if (made != run.vertexColourPaths.end())
            return made->second;
    }
    else if (!run.materialPaths[index].IsEmpty())
        return run.materialPaths[index];
    const Material& m = o.materials[index];

    if (run.looksPath.IsEmpty())
        return SdfPath();
    UsdGeomScope::Define(run.stage, run.looksPath);
    MaterialContext ctx;
    ctx.path = run.looksPath.AppendChild(TfToken(primName(vertexColours ? m.name + "_vertexcolour" : m.name, "Material", run.materialNames)));
    UsdShadeMaterial material = UsdShadeMaterial::Define(run.stage, ctx.path);
    UsdShadeShader pbr = UsdShadeShader::Define(run.stage, ctx.path.AppendChild(TfToken("PreviewSurface")));
    pbr.CreateIdAttr(VtValue(TfToken("UsdPreviewSurface")));

    // A colour input: the texture when there is one, else the constant.
    const auto colourInput = [&](const char* name, const TextureRef& t, const float* c, bool writeConstant) {
        UsdShadeInput in = pbr.CreateInput(TfToken(name), SdfValueTypeNames->Color3f);
        if (validImage(run, t))
            in.ConnectToSource(textureOutput(run, ctx, std::string(name) + "Tex", t));
        else if (writeConstant)
            in.Set(GfVec3f(c[0], c[1], c[2]));
    };
    // A scalar input: the texture when there is one, else the constant (left out when it equals the UsdPreviewSurface default).
    const auto scalarInput = [&](const char* name, const TextureRef& t, float value, float usdDefault) {
        if (validImage(run, t))
            pbr.CreateInput(TfToken(name), SdfValueTypeNames->Float).ConnectToSource(textureOutput(run, ctx, std::string(name) + "Tex", t));
        else if (std::fabs(value - usdDefault) > 1e-6f)
            pbr.CreateInput(TfToken(name), SdfValueTypeNames->Float).Set(value);
    };

    if (vertexColours)
    {
        UsdShadeShader reader = UsdShadeShader::Define(run.stage, ctx.path.AppendChild(TfToken("displayColor")));
        reader.CreateIdAttr(VtValue(TfToken("UsdPrimvarReader_float3")));
        reader.CreateInput(TfToken("varname"), SdfValueTypeNames->String).Set(std::string("displayColor"));
        reader.CreateInput(TfToken("fallback"), SdfValueTypeNames->Float3).Set(GfVec3f(m.diffuse[0], m.diffuse[1], m.diffuse[2]));
        pbr.CreateInput(TfToken("diffuseColor"), SdfValueTypeNames->Color3f)
            .ConnectToSource(reader.CreateOutput(TfToken("result"), SdfValueTypeNames->Float3));
    }
    else
        colourInput("diffuseColor", m.diffuseTexture, m.diffuse, true);
    scalarInput("opacity", m.opacityTexture, m.opacity, 1.0f);
    if (m.opacityThreshold > 0.0f)
        pbr.CreateInput(TfToken("opacityThreshold"), SdfValueTypeNames->Float).Set(m.opacityThreshold);
    scalarInput("metallic", m.metallicTexture, m.metallic, 0.0f);
    scalarInput("roughness", m.roughnessTexture, m.roughness, 0.5f);
    if (validImage(run, m.occlusionTexture))
        pbr.CreateInput(TfToken("occlusion"), SdfValueTypeNames->Float).ConnectToSource(textureOutput(run, ctx, "occlusionTex", m.occlusionTexture));
    if (validImage(run, m.normalTexture))
        pbr.CreateInput(TfToken("normal"), SdfValueTypeNames->Normal3f).ConnectToSource(textureOutput(run, ctx, "normalTex", m.normalTexture));
    colourInput("emissiveColor", m.emissiveTexture, m.emissive, m.emissive[0] != 0.0f || m.emissive[1] != 0.0f || m.emissive[2] != 0.0f);
    if (m.clearcoat > 0.0f || validImage(run, m.clearcoatTexture))
    {
        if (validImage(run, m.clearcoatTexture))
            pbr.CreateInput(TfToken("clearcoat"), SdfValueTypeNames->Float).ConnectToSource(textureOutput(run, ctx, "clearcoatTex", m.clearcoatTexture));
        else
            pbr.CreateInput(TfToken("clearcoat"), SdfValueTypeNames->Float).Set(m.clearcoat);
        if (validImage(run, m.clearcoatRoughnessTexture))
            pbr.CreateInput(TfToken("clearcoatRoughness"), SdfValueTypeNames->Float)
                .ConnectToSource(textureOutput(run, ctx, "clearcoatRoughnessTex", m.clearcoatRoughnessTexture));
        else
            pbr.CreateInput(TfToken("clearcoatRoughness"), SdfValueTypeNames->Float).Set(m.clearcoatRoughness);
    }
    if (std::fabs(m.ior - 1.5f) > 1e-6f && m.ior > 0.0f)
        pbr.CreateInput(TfToken("ior"), SdfValueTypeNames->Float).Set(m.ior);

    material.CreateSurfaceOutput().ConnectToSource(pbr.CreateOutput(TfToken("surface"), SdfValueTypeNames->Token));
    if (vertexColours)
        run.vertexColourPaths[index] = ctx.path;
    else
        run.materialPaths[index] = ctx.path;
    ++run.result.materials;
    return ctx.path;
}

void writeMesh(Run& run, const aiMesh* mesh, const SdfPath& path)
{
    UsdGeomMesh usdMesh = UsdGeomMesh::Define(run.stage, path);

    // Faces: triangles and polygons; lines and points (faces of fewer than three corners) are left out.
    VtIntArray counts, indices;
    counts.reserve(mesh->mNumFaces);
    indices.reserve(static_cast<size_t>(mesh->mNumFaces) * 3);
    size_t triangles = 0;
    for (unsigned f = 0; f < mesh->mNumFaces; ++f)
    {
        const aiFace& face = mesh->mFaces[f];
        if (face.mNumIndices < 3)
        {
            ++run.facesSkipped;
            continue;
        }
        bool valid = true;
        for (unsigned k = 0; k < face.mNumIndices; ++k)
            valid = valid && face.mIndices[k] < mesh->mNumVertices;
        if (!valid)
        {
            ++run.facesSkipped;
            continue;
        }
        counts.push_back(static_cast<int>(face.mNumIndices));
        for (unsigned k = 0; k < face.mNumIndices; ++k)
            indices.push_back(static_cast<int>(face.mIndices[k]));
        triangles += face.mNumIndices - 2;
    }
    run.result.triangles += triangles;

    VtVec3fArray points;
    points.reserve(mesh->mNumVertices);
    for (unsigned v = 0; v < mesh->mNumVertices; ++v)
        points.push_back(GfVec3f(finite(mesh->mVertices[v].x, run.nonFiniteValues), finite(mesh->mVertices[v].y, run.nonFiniteValues),
                                 finite(mesh->mVertices[v].z, run.nonFiniteValues)));
    usdMesh.CreatePointsAttr().Set(points);
    usdMesh.CreateFaceVertexCountsAttr().Set(counts);
    usdMesh.CreateFaceVertexIndicesAttr().Set(indices);
    usdMesh.CreateSubdivisionSchemeAttr().Set(UsdGeomTokens->none);
    {
        VtVec3fArray extent;
        if (UsdGeomPointBased::ComputeExtent(points, &extent))
            usdMesh.CreateExtentAttr().Set(extent);
    }

    // Normals, one per vertex (the export scene already splits vertices at hard edges, as the other writers rely on).
    if (mesh->HasNormals())
    {
        VtVec3fArray normals;
        normals.reserve(mesh->mNumVertices);
        for (unsigned v = 0; v < mesh->mNumVertices; ++v)
            normals.push_back(GfVec3f(finite(mesh->mNormals[v].x, run.nonFiniteValues), finite(mesh->mNormals[v].y, run.nonFiniteValues),
                                      finite(mesh->mNormals[v].z, run.nonFiniteValues)));
        usdMesh.CreateNormalsAttr().Set(normals);
        usdMesh.SetNormalsInterpolation(UsdGeomTokens->vertex);
    }

    // First UV set. The scene keeps V in the OpenGL / OBJ convention (origin bottom left), which is also USD's.
    if (mesh->HasTextureCoords(0))
    {
        VtVec2fArray st;
        st.reserve(mesh->mNumVertices);
        for (unsigned v = 0; v < mesh->mNumVertices; ++v)
            st.push_back(GfVec2f(finite(mesh->mTextureCoords[0][v].x, run.nonFiniteValues), finite(mesh->mTextureCoords[0][v].y, run.nonFiniteValues)));
        UsdGeomPrimvarsAPI(usdMesh.GetPrim()).CreatePrimvar(TfToken("st"), SdfValueTypeNames->TexCoord2fArray, UsdGeomTokens->vertex).Set(st);
        // Second UV set as "st1" (textures that name it read it).
        if (mesh->HasTextureCoords(1))
        {
            VtVec2fArray st1;
            st1.reserve(mesh->mNumVertices);
            for (unsigned v = 0; v < mesh->mNumVertices; ++v)
                st1.push_back(GfVec2f(finite(mesh->mTextureCoords[1][v].x, run.nonFiniteValues), finite(mesh->mTextureCoords[1][v].y, run.nonFiniteValues)));
            UsdGeomPrimvarsAPI(usdMesh.GetPrim()).CreatePrimvar(TfToken("st1"), SdfValueTypeNames->TexCoord2fArray, UsdGeomTokens->vertex).Set(st1);
        }
        if (mesh->GetNumUVChannels() > 2)
            run.note("only the first two texture coordinate sets are written");
    }

    // Colours: the vertex colours when the mesh has them, else the material's flat colour as one constant value.
    const aiMaterial* material = (mesh->mMaterialIndex < run.scene->mNumMaterials) ? run.scene->mMaterials[mesh->mMaterialIndex] : nullptr;
    // Vertex colours that are all opaque white carry nothing (CAD imports fill them in) and would hide the material's colour, as in the glTF and
    // 3MF writers.
    bool realVertexColours = false;
    if (mesh->HasVertexColors(0))
    {
        for (unsigned v = 0; v < mesh->mNumVertices && !realVertexColours; ++v)
        {
            const aiColor4D& c = mesh->mColors[0][v];
            realVertexColours = std::fabs(c.r - 1.0f) > 1e-4f || std::fabs(c.g - 1.0f) > 1e-4f || std::fabs(c.b - 1.0f) > 1e-4f || std::fabs(c.a - 1.0f) > 1e-4f;
        }
    }
    if (realVertexColours)
    {
        VtVec3fArray colours;
        VtFloatArray opacities;
        colours.reserve(mesh->mNumVertices);
        opacities.reserve(mesh->mNumVertices);
        bool translucent = false;
        for (unsigned v = 0; v < mesh->mNumVertices; ++v)
        {
            const aiColor4D& c = mesh->mColors[0][v];
            colours.push_back(GfVec3f(finite(c.r, run.nonFiniteValues), finite(c.g, run.nonFiniteValues), finite(c.b, run.nonFiniteValues)));
            const float a = finite(c.a, run.nonFiniteValues);
            opacities.push_back(a);
            translucent = translucent || a < 0.999f;
        }
        usdMesh.CreateDisplayColorPrimvar(UsdGeomTokens->vertex).Set(colours);
        if (translucent)
            usdMesh.CreateDisplayOpacityPrimvar(UsdGeomTokens->vertex).Set(opacities);
        if (mesh->GetNumColorChannels() > 1)
            run.note("only the first vertex colour set is written");
    }
    else
    {
        GfVec3f colour(0.8f, 0.8f, 0.8f);
        float opacity = 1.0f;
        if (flatMaterialColour(material, colour, opacity))
        {
            usdMesh.CreateDisplayColorPrimvar(UsdGeomTokens->constant).Set(VtVec3fArray(1, colour));
            if (opacity < 0.999f)
                usdMesh.CreateDisplayOpacityPrimvar(UsdGeomTokens->constant).Set(VtFloatArray(1, opacity));
        }
    }
    bool doubleSided = false;
    const SdfPath materialPath = materialFor(run, mesh->mMaterialIndex, realVertexColours);
    if (!materialPath.IsEmpty())
    {
        // A mesh whose material changes with a variant gets its bindings inside the variants only: an opinion on the prim itself would be
        // stronger than every variant's.
        if (!run.variantMeshes.count(mesh))
            UsdShadeMaterialBindingAPI::Apply(usdMesh.GetPrim()).Bind(UsdShadeMaterial(run.stage->GetPrimAtPath(materialPath)));
        doubleSided = run.options.materials[mesh->mMaterialIndex].doubleSided;
    }
    usdMesh.CreateDoubleSidedAttr().Set(doubleSided);
    ++run.result.meshes;
}

// ---- Skeletons, skinning and animation (step U7f) ---------------------------------------------------------------------------------------
//
// The viewer's export scene carries skins as aiBones (offset matrix = inverse bind, per mesh) and clips as aiAnimations (TRS keys per node,
// keyed by node name); the nodes of the joints are ordinary nodes. They become UsdSkel: the meshes that share joints are one skeleton; its
// joints (the bone nodes and the nodes between them) are left out of the Xform tree and written as the joints of a Skeleton prim under the
// node that is their common ancestor; the nearest ancestor of that node and the skinned meshes becomes the SkelRoot.
//
// Arithmetic (AOUSD / OpenUSD, row vectors): a skinned point is p * geomBindTransform * inverse(bindTransform) * jointTransform, in skeleton
// space. The viewer computes jointWorld * offsetMatrix * p (column vectors). With the Skeleton prim at the world of its parent node and the
// joint transforms taken relative to that node, the two agree when offsetMatrix = inverse(bind) * geomBind. Preferred: bindTransforms are the
// joints' rest-pose transforms and geomBindTransform of a mesh is bind * offset (the same for all its joints when the scene is consistent);
// otherwise bind = inverse(offset) of the first mesh that uses the joint, with the geomBindTransform that makes the others agree.

struct SkeletonPlan
{
    const aiNode* parent = nullptr;          // the Skeleton prim goes under this node; skeleton space is its world space
    std::vector<const aiNode*> joints;       // parent before child
    std::vector<int> jointParent;            // index in joints, -1 for a root joint
    std::vector<std::string> jointPath;      // the joint's path token ("Hips/Spine/Neck")
    std::vector<aiMatrix4x4> bind;           // skeleton-space bind transform (column vectors)
    std::vector<aiMatrix4x4> rest;           // local rest transform (the node's own)
    std::vector<unsigned> meshes;            // scene meshes skinned by it
    std::map<const aiNode*, size_t> indexOf; // joint node -> index in joints
    std::map<unsigned, aiMatrix4x4> geomBind;// per mesh (column vectors)
    std::map<unsigned, std::vector<std::string>> blendNames; // per mesh with blend shapes: their names in target order (step B4)
    std::map<unsigned, std::vector<float>> blendDefaults;    // and their default weights
    SdfPath path;                            // the Skeleton prim, once written
    bool synthetic = false;                  // a one-joint skeleton made only to carry the blend shapes of a mesh that has none (joints is empty)
};

struct SkinningPlan
{
    std::vector<SkeletonPlan> skeletons;
    std::set<const aiNode*> jointNodes;
    std::set<const aiNode*> skelRootNodes;
    size_t unresolvedBones = 0, inconsistentMeshes = 0, droppedUnderJoints = 0, meshesUnderJoints = 0;
};

bool nearlyEqual(const aiMatrix4x4& a, const aiMatrix4x4& b)
{
    float scale = 1.0f;
    for (int r = 0; r < 4; ++r)
        for (int c = 0; c < 4; ++c)
            scale = std::max(scale, std::fabs(a[r][c]));
    for (int r = 0; r < 4; ++r)
        for (int c = 0; c < 4; ++c)
            if (std::fabs(a[r][c] - b[r][c]) > 1e-3f * scale)
                return false;
    return true;
}

void collectTree(const aiNode* node, const aiNode* parent, std::map<const aiNode*, const aiNode*>& parentOf, std::map<std::string, std::vector<const aiNode*>>& byName)
{
    parentOf[node] = parent;
    byName[node->mName.C_Str()].push_back(node);
    for (unsigned i = 0; i < node->mNumChildren; ++i)
        if (node->mChildren[i])
            collectTree(node->mChildren[i], node, parentOf, byName);
}

std::vector<const aiNode*> pathFromRoot(const aiNode* node, const std::map<const aiNode*, const aiNode*>& parentOf)
{
    std::vector<const aiNode*> path;
    for (const aiNode* n = node; n; n = parentOf.at(n))
        path.push_back(n);
    std::reverse(path.begin(), path.end());
    return path;
}

const aiNode* commonAncestor(const std::vector<const aiNode*>& nodes, const std::map<const aiNode*, const aiNode*>& parentOf)
{
    std::vector<const aiNode*> common = pathFromRoot(nodes.front(), parentOf);
    for (const aiNode* node : nodes)
    {
        const std::vector<const aiNode*> path = pathFromRoot(node, parentOf);
        size_t keep = 0;
        while (keep < common.size() && keep < path.size() && common[keep] == path[keep])
            ++keep;
        common.resize(keep);
    }
    return common.empty() ? nullptr : common.back();
}

bool isAncestorOrSelf(const aiNode* ancestor, const aiNode* node, const std::map<const aiNode*, const aiNode*>& parentOf)
{
    for (const aiNode* n = node; n; n = parentOf.at(n))
        if (n == ancestor)
            return true;
    return false;
}

SkinningPlan planSkinning(Run& run)
{
    SkinningPlan plan;
    const aiScene* scene = run.scene;
    std::map<const aiNode*, const aiNode*> parentOf;
    std::map<std::string, std::vector<const aiNode*>> byName;
    collectTree(scene->mRootNode, nullptr, parentOf, byName);
    for (const auto& entry : byName)
        if (entry.second.size() == 1)
            run.nodeByName[entry.first] = entry.second.front();
    std::map<const aiNode*, std::vector<unsigned>> meshNodes; // node -> meshes it holds
    for (const auto& entry : parentOf)
        for (unsigned i = 0; i < entry.first->mNumMeshes; ++i)
            meshNodes[entry.first].push_back(entry.first->mMeshes[i]);
    std::map<unsigned, const aiNode*> nodeOfMesh;
    for (const auto& entry : meshNodes)
        for (const unsigned index : entry.second)
            if (!nodeOfMesh.count(index))
                nodeOfMesh[index] = entry.first;

    // The bone nodes of each skinned mesh; meshes sharing a bone node belong to one skeleton (union-find over bone nodes).
    std::map<unsigned, std::vector<const aiNode*>> meshBones;
    std::map<const aiNode*, const aiNode*> group; // bone node -> representative
    std::function<const aiNode*(const aiNode*)> find = [&](const aiNode* n) {
        const aiNode* root = n;
        while (group[root] != root)
            root = group[root];
        group[n] = root;
        return root;
    };
    for (unsigned m = 0; m < scene->mNumMeshes; ++m)
    {
        const aiMesh* mesh = scene->mMeshes[m];
        if (!mesh || !mesh->HasBones() || !nodeOfMesh.count(m))
            continue;
        std::vector<const aiNode*> bones;
        bool resolved = true;
        for (unsigned b = 0; b < mesh->mNumBones && resolved; ++b)
        {
            const auto found = byName.find(mesh->mBones[b]->mName.C_Str());
            if (found == byName.end() || found->second.size() != 1)
                resolved = false; // the viewer finds joints by name: an ambiguous or missing name cannot be bound
            else
                bones.push_back(found->second.front());
        }
        if (!resolved || bones.empty())
        {
            ++plan.unresolvedBones;
            continue;
        }
        meshBones[m] = bones;
        for (const aiNode* bone : bones)
            if (!group.count(bone))
                group[bone] = bone;
        for (const aiNode* bone : bones)
            group[find(bone)] = find(bones.front());
    }
    // Bones that hang in the same joint tree are one skeleton even when no mesh uses them together (meshes with one bone each are the common
    // case): the top of a bone's tree is the highest ancestor below the scene root that holds no mesh itself.
    {
        std::map<const aiNode*, const aiNode*> topOf;
        std::vector<const aiNode*> allBones;
        for (const auto& entry : group)
            allBones.push_back(entry.first);
        for (const aiNode* bone : allBones)
        {
            const aiNode* top = bone;
            while (parentOf.at(top) && parentOf.at(parentOf.at(top)) && parentOf.at(top)->mNumMeshes == 0)
                top = parentOf.at(top);
            const auto seen = topOf.find(top);
            if (seen == topOf.end())
                topOf[top] = bone;
            else
                group[find(bone)] = find(seen->second);
        }
    }

    std::map<const aiNode*, std::vector<unsigned>> meshesOfGroup;
    std::map<const aiNode*, std::set<const aiNode*>> bonesOfGroup;
    for (const auto& entry : meshBones)
    {
        const aiNode* key = find(entry.second.front());
        meshesOfGroup[key].push_back(entry.first);
        for (const aiNode* bone : entry.second)
            bonesOfGroup[key].insert(bone);
    }

    for (const auto& entry : meshesOfGroup)
    {
        const std::set<const aiNode*>& bones = bonesOfGroup[entry.first];
        SkeletonPlan skeleton;
        skeleton.meshes = entry.second;
        const std::vector<const aiNode*> boneList(bones.begin(), bones.end());
        const aiNode* ancestor = commonAncestor(boneList, parentOf);
        if (!ancestor)
            continue;
        skeleton.parent = bones.count(ancestor) ? parentOf.at(ancestor) : ancestor;
        if (!skeleton.parent)
            continue; // the root node itself is a joint: there is no node to hold the Skeleton
        // the joints: the bones and the nodes between them and the parent
        std::set<const aiNode*> jointSet;
        for (const aiNode* bone : bones)
            for (const aiNode* n = bone; n && n != skeleton.parent; n = parentOf.at(n))
                jointSet.insert(n);
        // a mesh below a joint cannot stay in the Xform tree; skinned meshes that sit there are not skinned
        std::function<void(const aiNode*, int, std::string, aiMatrix4x4)> add = [&](const aiNode* node, int parentIndex, std::string parentPath, aiMatrix4x4 parentSkel) {
            std::unordered_set<std::string> used;
            for (unsigned i = 0; i < node->mNumChildren; ++i)
            {
                const aiNode* child = node->mChildren[i];
                if (!child || !jointSet.count(child))
                    continue;
                const std::string name = primName(child->mName.C_Str(), "Joint", used);
                const int index = static_cast<int>(skeleton.joints.size());
                skeleton.joints.push_back(child);
                skeleton.jointParent.push_back(parentIndex);
                skeleton.jointPath.push_back(parentPath.empty() ? name : parentPath + "/" + name);
                skeleton.rest.push_back(child->mTransformation);
                skeleton.bind.push_back(parentSkel * child->mTransformation);
                skeleton.indexOf[child] = static_cast<size_t>(index);
                add(child, index, skeleton.jointPath.back(), skeleton.bind.back());
            }
        };
        add(skeleton.parent, -1, std::string(), aiMatrix4x4());
        if (skeleton.joints.empty())
            continue;

        // geomBindTransform per mesh, and the bind transforms
        auto offsetOf = [&](unsigned mesh, size_t bone) { return scene->mMeshes[mesh]->mBones[bone]->mOffsetMatrix; };
        bool consistent = true;
        std::map<unsigned, aiMatrix4x4> geom;
        for (const unsigned m : skeleton.meshes)
        {
            const std::vector<const aiNode*>& list = meshBones[m];
            aiMatrix4x4 first;
            for (size_t b = 0; b < list.size(); ++b)
            {
                const aiMatrix4x4 candidate = skeleton.bind[skeleton.indexOf.at(list[b])] * offsetOf(m, b);
                if (b == 0)
                {
                    first = candidate;
                    geom[m] = candidate;
                }
                else if (!nearlyEqual(candidate, first))
                    consistent = false;
            }
        }
        if (!consistent)
        {
            // bind = inverse(offset) of the first mesh that uses each joint; the geometry bind makes the other meshes agree
            std::vector<char> set(skeleton.joints.size(), 0);
            for (const unsigned m : skeleton.meshes)
            {
                const std::vector<const aiNode*>& list = meshBones[m];
                for (size_t b = 0; b < list.size(); ++b)
                {
                    const size_t j = skeleton.indexOf.at(list[b]);
                    if (set[j])
                        continue;
                    aiMatrix4x4 inverse = offsetOf(m, b);
                    inverse.Inverse();
                    skeleton.bind[j] = inverse;
                    set[j] = 1;
                }
            }
            geom.clear();
            for (const unsigned m : skeleton.meshes)
            {
                const std::vector<const aiNode*>& list = meshBones[m];
                aiMatrix4x4 first;
                for (size_t b = 0; b < list.size(); ++b)
                {
                    const aiMatrix4x4 candidate = skeleton.bind[skeleton.indexOf.at(list[b])] * offsetOf(m, b);
                    if (b == 0)
                    {
                        first = candidate;
                        geom[m] = candidate;
                    }
                    else if (!nearlyEqual(candidate, first))
                    {
                        ++plan.inconsistentMeshes; // its joints disagree about the bind pose: written with the first joint's
                        break;
                    }
                }
            }
        }
        skeleton.geomBind = geom;
        for (const aiNode* joint : skeleton.joints)
            plan.jointNodes.insert(joint);
        plan.skeletons.push_back(std::move(skeleton));
    }

    // The SkelRoot of each skeleton: the nearest node above the Skeleton's parent node and every mesh it skins.
    std::vector<const aiNode*> roots;
    for (const SkeletonPlan& skeleton : plan.skeletons)
    {
        std::vector<const aiNode*> nodes{ skeleton.parent };
        for (const unsigned m : skeleton.meshes)
            nodes.push_back(nodeOfMesh.at(m));
        const aiNode* root = commonAncestor(nodes, parentOf);
        if (root)
            roots.push_back(root);
    }
    for (const aiNode* root : roots) // SkelRoots do not nest: keep the topmost
    {
        bool nested = false;
        for (const aiNode* other : roots)
            nested = nested || (other != root && isAncestorOrSelf(other, root, parentOf));
        if (!nested)
            plan.skelRootNodes.insert(root);
    }
    // meshes that sit inside a joint subtree are not written as skinned
    for (SkeletonPlan& skeleton : plan.skeletons)
    {
        std::vector<unsigned> kept;
        for (const unsigned m : skeleton.meshes)
            if (plan.jointNodes.count(nodeOfMesh.at(m)))
                ++plan.meshesUnderJoints;
            else
                kept.push_back(m);
        skeleton.meshes = kept;
    }

    // Meshes with morph targets that no skeleton skins: USD binds blend shapes through a skeleton, so each gets a one-joint skeleton of its own
    // (identity bind, the joint never moves, weight 1 on every point) beside the mesh, below the node that holds it. The node becomes the SkelRoot.
    {
        std::set<unsigned> skinned;
        for (const SkeletonPlan& skeleton : plan.skeletons)
            skinned.insert(skeleton.meshes.begin(), skeleton.meshes.end());
        for (unsigned m = 0; m < scene->mNumMeshes; ++m)
        {
            const aiMesh* mesh = scene->mMeshes[m];
            if (!mesh || mesh->mNumAnimMeshes == 0 || skinned.count(m) || !nodeOfMesh.count(m) || plan.jointNodes.count(nodeOfMesh.at(m)))
                continue;
            SkeletonPlan skeleton;
            skeleton.synthetic = true;
            skeleton.parent = nodeOfMesh.at(m);
            skeleton.meshes.push_back(m);
            skeleton.jointParent.push_back(-1);
            skeleton.jointPath.push_back("Root");
            skeleton.bind.push_back(aiMatrix4x4());
            skeleton.rest.push_back(aiMatrix4x4());
            plan.skeletons.push_back(std::move(skeleton));
            plan.skelRootNodes.insert(nodeOfMesh.at(m));
        }
        // a SkelRoot does not nest in another: keep the topmost
        std::set<const aiNode*> topmost;
        for (const aiNode* root : plan.skelRootNodes)
        {
            bool nested = false;
            for (const aiNode* other : plan.skelRootNodes)
                nested = nested || (other != root && isAncestorOrSelf(other, root, parentOf));
            if (!nested)
                topmost.insert(root);
        }
        plan.skelRootNodes = topmost;
    }
    return plan;
}

// ---- Animation keys -----------------------------------------------------------------------------------------------------------------------

struct Trs
{
    aiVector3D t, s;
    aiQuaternion r;
};

Trs decomposeLocal(const aiMatrix4x4& m)
{
    Trs trs;
    m.Decompose(trs.s, trs.r, trs.t);
    return trs;
}

// A node's TRS at `ticks`: each component interpolated linearly (rotation: spherical) between its keys, held before the first and after the last;
// a component without keys keeps the node's own value.
Trs sampleChannel(const aiNodeAnim* channel, double ticks, const Trs& fallback)
{
    Trs out = fallback;
    auto between = [&](const auto* keys, unsigned count, auto& result, auto interpolate) {
        if (count == 0)
            return;
        if (ticks <= keys[0].mTime || count == 1)
        {
            result = keys[0].mValue;
            return;
        }
        if (ticks >= keys[count - 1].mTime)
        {
            result = keys[count - 1].mValue;
            return;
        }
        unsigned hi = 1;
        while (hi < count && keys[hi].mTime < ticks)
            ++hi;
        const double span = keys[hi].mTime - keys[hi - 1].mTime;
        const float f = span > 0.0 ? static_cast<float>((ticks - keys[hi - 1].mTime) / span) : 0.0f;
        interpolate(result, keys[hi - 1].mValue, keys[hi].mValue, f);
    };
    between(channel->mPositionKeys, channel->mNumPositionKeys, out.t, [](aiVector3D& r, const aiVector3D& a, const aiVector3D& b, float f) { r = a + (b - a) * f; });
    between(channel->mScalingKeys, channel->mNumScalingKeys, out.s, [](aiVector3D& r, const aiVector3D& a, const aiVector3D& b, float f) { r = a + (b - a) * f; });
    between(channel->mRotationKeys, channel->mNumRotationKeys, out.r, [](aiQuaternion& r, const aiQuaternion& a, const aiQuaternion& b, float f) {
        aiQuaternion::Interpolate(r, a, b, f);
    });
    return out;
}

aiMatrix4x4 composeTrs(const Trs& trs)
{
    aiMatrix4x4 t, s;
    aiMatrix4x4::Translation(trs.t, t);
    aiMatrix4x4::Scaling(trs.s, s);
    return t * aiMatrix4x4(trs.r.GetMatrix()) * s; // translate * rotate * scale, as glTF and the viewer compose a node
}

std::vector<double> unionTimes(const std::vector<const aiNodeAnim*>& channels)
{
    std::vector<double> times;
    for (const aiNodeAnim* channel : channels)
    {
        for (unsigned k = 0; k < channel->mNumPositionKeys; ++k)
            times.push_back(channel->mPositionKeys[k].mTime);
        for (unsigned k = 0; k < channel->mNumRotationKeys; ++k)
            times.push_back(channel->mRotationKeys[k].mTime);
        for (unsigned k = 0; k < channel->mNumScalingKeys; ++k)
            times.push_back(channel->mScalingKeys[k].mTime);
    }
    std::sort(times.begin(), times.end());
    times.erase(std::unique(times.begin(), times.end(), [](double a, double b) { return std::fabs(a - b) < 1e-9; }), times.end());
    return times;
}

// The blend shapes of a skinned mesh (step B4): the scene's morph targets (aiAnimMesh, absolute positions) become BlendShape prims below the mesh,
// with sparse offsets (only the points that move), bound by skel:blendShapes / skel:blendShapeTargets. A target without a name of its own gets
// one made from the mesh's name; the names are what a SkelAnimation's blendShapeWeights refer to.
void writeBlendShapes(Run& run, SkeletonPlan& skeleton, unsigned meshIndex, const aiMesh* mesh, const UsdPrim& prim, UsdSkelBindingAPI& binding)
{
    if (mesh->mNumAnimMeshes == 0 || !mesh->mAnimMeshes)
        return;
    std::unordered_set<std::string> used, usedNames;
    VtTokenArray names;
    SdfPathVector targets;
    std::vector<std::string>& nameList = skeleton.blendNames[meshIndex];
    std::vector<float>& defaults = skeleton.blendDefaults[meshIndex];
    for (unsigned t = 0; t < mesh->mNumAnimMeshes; ++t)
    {
        const aiAnimMesh* target = mesh->mAnimMeshes[t];
        std::string wanted = target && target->mName.length ? target->mName.C_Str() : std::string();
        if (wanted.empty() || wanted.rfind("target_", 0) == 0)
            wanted = prim.GetName().GetString() + "_" + (wanted.empty() ? "target_" + std::to_string(t) : wanted);
        // The shape's name (what weights refer to) is kept as it is, colons of namespaced names included; only the prim's name is made valid.
        std::string name = wanted;
        for (int i = 2; usedNames.count(name) != 0; ++i)
            name = wanted + "_" + std::to_string(i);
        usedNames.insert(name);
        const SdfPath path = prim.GetPath().AppendChild(TfToken(primName(wanted, "BlendShape", used)));
        UsdSkelBlendShape shape = UsdSkelBlendShape::Define(run.stage, path);
        VtVec3fArray offsets, normalOffsets;
        VtIntArray indices; // the schema types pointIndices as int[]
        if (target && target->mNumVertices == mesh->mNumVertices && target->mVertices)
        {
            const bool withNormals = target->mNormals && mesh->mNormals;
            std::vector<unsigned> moved;
            for (unsigned v = 0; v < mesh->mNumVertices; ++v)
            {
                const aiVector3D d = target->mVertices[v] - mesh->mVertices[v];
                const aiVector3D dn = withNormals ? target->mNormals[v] - mesh->mNormals[v] : aiVector3D();
                if (d.SquareLength() > 1e-14f || dn.SquareLength() > 1e-14f)
                    moved.push_back(v);
            }
            const bool dense = moved.size() == mesh->mNumVertices;
            for (const unsigned v : moved)
            {
                const aiVector3D d = target->mVertices[v] - mesh->mVertices[v];
                offsets.push_back(GfVec3f(finite(d.x, run.nonFiniteValues), finite(d.y, run.nonFiniteValues), finite(d.z, run.nonFiniteValues)));
                if (withNormals)
                {
                    const aiVector3D dn = target->mNormals[v] - mesh->mNormals[v];
                    normalOffsets.push_back(GfVec3f(dn.x, dn.y, dn.z));
                }
                if (!dense)
                    indices.push_back(static_cast<int>(v));
            }
        }
        shape.CreateOffsetsAttr().Set(offsets);
        if (!normalOffsets.empty())
            shape.CreateNormalOffsetsAttr().Set(normalOffsets);
        if (!indices.empty())
            shape.CreatePointIndicesAttr().Set(indices);
        names.push_back(TfToken(name));
        targets.push_back(path);
        nameList.push_back(name);
        defaults.push_back(target ? target->mWeight : 0.0f);
    }
    binding.CreateBlendShapesAttr().Set(names);
    binding.CreateBlendShapeTargetsRel().SetTargets(targets);
    ++run.result.blendShapeMeshes;
    run.result.blendShapes += names.size();
}

void writeSkinning(Run& run, SkinningPlan& plan, const std::map<unsigned, SdfPath>& meshPath, const std::map<const aiNode*, SdfPath>& nodePath)
{
    const aiScene* scene = run.scene;
    std::unordered_set<std::string> skeletonNames;
    for (SkeletonPlan& skeleton : plan.skeletons)
    {
        const auto parentPath = nodePath.find(skeleton.parent);
        if (parentPath == nodePath.end())
            continue;
        const std::string rootName = skeleton.synthetic ? std::string("Morph") : skeleton.joints.empty() ? "Skeleton" : skeleton.joints.front()->mName.C_Str();
        skeleton.path = parentPath->second.AppendChild(TfToken(primName(rootName + "_skeleton", "Skeleton", skeletonNames)));
        UsdSkelSkeleton usdSkeleton = UsdSkelSkeleton::Define(run.stage, skeleton.path);
        VtTokenArray joints;
        VtMatrix4dArray bind, rest;
        for (size_t i = 0; i < skeleton.jointPath.size(); ++i)
        {
            joints.push_back(TfToken(skeleton.jointPath[i]));
            bind.push_back(toUsd(skeleton.bind[i]));
            rest.push_back(toUsd(skeleton.rest[i]));
        }
        usdSkeleton.CreateJointsAttr().Set(joints);
        usdSkeleton.CreateBindTransformsAttr().Set(bind);
        usdSkeleton.CreateRestTransformsAttr().Set(rest);
        ++run.result.skeletons;
        run.result.joints += skeleton.joints.size();

        for (const unsigned m : skeleton.meshes)
        {
            const auto path = meshPath.find(m);
            if (path == meshPath.end())
                continue;
            const aiMesh* mesh = scene->mMeshes[m];
            UsdPrim prim = run.stage->GetPrimAtPath(path->second);
            if (!prim)
                continue;
            // the joints this mesh uses, in bone order; per vertex its influences, padded with zero weights
            VtTokenArray meshJoints;
            std::vector<std::vector<std::pair<int, float>>> influences(mesh->mNumVertices);
            for (unsigned b = 0; b < mesh->mNumBones; ++b)
            {
                const aiBone* bone = mesh->mBones[b];
                meshJoints.push_back(TfToken(skeleton.jointPath[skeleton.indexOf.at(run.nodeByName.at(bone->mName.C_Str()))]));
                for (unsigned w = 0; w < bone->mNumWeights; ++w)
                    if (bone->mWeights[w].mVertexId < mesh->mNumVertices && bone->mWeights[w].mWeight > 0.0f)
                        influences[bone->mWeights[w].mVertexId].emplace_back(static_cast<int>(b), bone->mWeights[w].mWeight);
            }
            if (skeleton.synthetic)
            {
                meshJoints.push_back(TfToken(skeleton.jointPath.front()));
                for (auto& list : influences)
                    list.emplace_back(0, 1.0f);
            }
            size_t width = 1;
            for (const auto& list : influences)
                width = std::max(width, list.size());
            VtIntArray indices(mesh->mNumVertices * width, 0);
            VtFloatArray weights(mesh->mNumVertices * width, 0.0f);
            for (size_t v = 0; v < influences.size(); ++v)
                for (size_t k = 0; k < influences[v].size(); ++k)
                {
                    indices[v * width + k] = influences[v][k].first;
                    weights[v * width + k] = influences[v][k].second;
                }
            UsdSkelBindingAPI binding = UsdSkelBindingAPI::Apply(prim);
            binding.CreateSkeletonRel().SetTargets(SdfPathVector{ skeleton.path });
            binding.CreateJointsAttr().Set(meshJoints);
            binding.CreateJointIndicesPrimvar(false, static_cast<int>(width)).Set(indices);
            binding.CreateJointWeightsPrimvar(false, static_cast<int>(width)).Set(weights);
            const auto geom = skeleton.geomBind.find(m);
            if (geom != skeleton.geomBind.end() && !(geom->second == aiMatrix4x4()))
                binding.CreateGeomBindTransformAttr().Set(toUsd(geom->second));
            writeBlendShapes(run, skeleton, m, mesh, prim, binding);
            ++run.result.skinnedMeshes;
        }
    }
}

// Clips: a SkelAnimation per animation that moves the joints of a skeleton (a variant set when a skeleton has several), and matrix samples
// on the nodes of the first animation that move other nodes.
void writeAnimations(Run& run, SkinningPlan& plan, const std::map<const aiNode*, SdfPath>& nodePath)
{
    const aiScene* scene = run.scene;
    bool anyBlendShapes = false;
    for (const SkeletonPlan& skeleton : plan.skeletons)
        anyBlendShapes = anyBlendShapes || !skeleton.blendNames.empty();
    if (scene->mNumAnimations == 0 && !anyBlendShapes)
        return;
    double stageRate = 0.0;
    double endCode = 0.0;
    for (unsigned a = 0; a < scene->mNumAnimations && stageRate <= 0.0; ++a)
        if (scene->mAnimations[a] && scene->mAnimations[a]->mTicksPerSecond > 0.0)
            stageRate = scene->mAnimations[a]->mTicksPerSecond;
    if (stageRate <= 0.0)
        stageRate = 24.0;
    // ticks of animation a -> stage time codes
    const auto codeOf = [&](const aiAnimation* animation, double ticks) {
        const double rate = animation->mTicksPerSecond > 0.0 ? animation->mTicksPerSecond : stageRate;
        return ticks / rate * stageRate;
    };

    std::unordered_set<std::string> variantSetNames;
    for (SkeletonPlan& skeleton : plan.skeletons)
    {
        if (skeleton.path.IsEmpty())
            continue;
        UsdPrim skeletonPrim = run.stage->GetPrimAtPath(skeleton.path);
        std::vector<std::pair<std::string, SdfPath>> clips; // name, SkelAnimation prim
        std::unordered_set<std::string> clipNames;

        // Blend shapes (step B4): every name of the skeleton's meshes once (a name that two meshes share is one weight) and its default weight.
        std::vector<std::string> blendOrder;
        std::map<std::string, float> blendDefault;
        bool anyDefault = false;
        for (const auto& entry : skeleton.blendNames)
            for (size_t i = 0; i < entry.second.size(); ++i)
                if (blendDefault.emplace(entry.second[i], skeleton.blendDefaults[entry.first][i]).second)
                {
                    blendOrder.push_back(entry.second[i]);
                    anyDefault = anyDefault || std::fabs(skeleton.blendDefaults[entry.first][i]) > 1e-6f;
                }
        using WeightKeys = std::vector<std::pair<double, float>>; // animation ticks, weight
        const auto weightAt = [](const WeightKeys& keys, double ticks) {
            if (ticks <= keys.front().first)
                return keys.front().second;
            if (ticks >= keys.back().first)
                return keys.back().second;
            const auto upper = std::upper_bound(keys.begin(), keys.end(), ticks, [](double t, const std::pair<double, float>& k) { return t < k.first; });
            const auto lower = upper - 1;
            const double span = upper->first - lower->first;
            const double f = span > 0.0 ? (ticks - lower->first) / span : 0.0;
            return static_cast<float>(lower->second + (upper->second - lower->second) * f);
        };

        for (unsigned a = 0; a < scene->mNumAnimations; ++a)
        {
            const aiAnimation* animation = scene->mAnimations[a];
            if (!animation)
                continue;
            // the weight series this animation gives the skeleton's blend shapes (a channel names the node of its mesh; the first mesh that
            // carries a shape name decides its series)
            std::map<std::string, WeightKeys> series;
            for (unsigned c = 0; !blendOrder.empty() && c < animation->mNumMorphMeshChannels; ++c)
            {
                const aiMeshMorphAnim* channel = animation->mMorphMeshChannels[c];
                const auto node = channel ? run.nodeByName.find(channel->mName.C_Str()) : run.nodeByName.end();
                if (node == run.nodeByName.end())
                    continue;
                for (unsigned i = 0; i < node->second->mNumMeshes; ++i)
                {
                    const auto names = skeleton.blendNames.find(node->second->mMeshes[i]);
                    if (names == skeleton.blendNames.end())
                        continue;
                    std::set<size_t> seen;
                    for (unsigned k = 0; k < channel->mNumKeys; ++k)
                    {
                        const aiMeshMorphKey& key = channel->mKeys[k];
                        for (unsigned w = 0; w < key.mNumValuesAndWeights; ++w)
                        {
                            if (key.mValues[w] >= names->second.size())
                                continue;
                            const std::string& name = names->second[key.mValues[w]];
                            if (series.count(name) && !seen.count(key.mValues[w]))
                                continue; // an earlier mesh already gave this shape's series
                            seen.insert(key.mValues[w]);
                            series[name].emplace_back(key.mTime, static_cast<float>(key.mWeights[w]));
                        }
                    }
                }
            }
            std::vector<const aiNodeAnim*> channels;
            std::vector<size_t> jointOfChannel;
            for (unsigned c = 0; c < animation->mNumChannels; ++c)
            {
                const aiNodeAnim* channel = animation->mChannels[c];
                const auto node = run.nodeByName.find(channel->mNodeName.C_Str());
                if (node == run.nodeByName.end())
                    continue;
                const auto joint = skeleton.indexOf.find(node->second);
                if (joint == skeleton.indexOf.end())
                    continue;
                channels.push_back(channel);
                jointOfChannel.push_back(joint->second);
            }
            const std::vector<double> times = channels.empty() ? std::vector<double>() : unionTimes(channels);
            if (times.empty() && series.empty())
                continue;
            const std::string name = primName(animation->mName.C_Str(), "Animation", clipNames);
            const SdfPath animationPath = skeleton.path.AppendChild(TfToken(name));
            UsdSkelAnimation usdAnimation = UsdSkelAnimation::Define(run.stage, animationPath);
            VtTokenArray joints;
            for (const size_t j : jointOfChannel)
                joints.push_back(TfToken(skeleton.jointPath[j]));
            usdAnimation.CreateJointsAttr().Set(joints);
            if (!series.empty() || anyDefault)
            {
                // blendShapeWeights: a sample at every time any series has a key; a shape the animation does not move keeps its default weight
                std::set<double> weightTimes;
                for (const auto& entry : series)
                    for (const auto& key : entry.second)
                        weightTimes.insert(key.first);
                VtTokenArray shapeNames;
                for (const std::string& shape : blendOrder)
                    shapeNames.push_back(TfToken(shape));
                usdAnimation.CreateBlendShapesAttr().Set(shapeNames);
                UsdAttribute weightsAttr = usdAnimation.CreateBlendShapeWeightsAttr();
                for (const double ticks : weightTimes)
                {
                    VtFloatArray weights;
                    for (const std::string& shape : blendOrder)
                    {
                        const auto own = series.find(shape);
                        weights.push_back(own != series.end() ? weightAt(own->second, ticks) : blendDefault[shape]);
                    }
                    const double code = codeOf(animation, ticks);
                    endCode = std::max(endCode, code);
                    weightsAttr.Set(weights, UsdTimeCode(code));
                }
                if (weightTimes.empty())
                {
                    VtFloatArray weights;
                    for (const std::string& shape : blendOrder)
                        weights.push_back(blendDefault[shape]);
                    weightsAttr.Set(weights);
                }
                run.result.blendShapeChannels += series.size();
            }
            if (times.empty())
            {
                clips.emplace_back(name, animationPath);
                ++run.result.clips;
                continue;
            }
            UsdAttribute translationsAttr = usdAnimation.CreateTranslationsAttr();
            UsdAttribute rotationsAttr = usdAnimation.CreateRotationsAttr();
            UsdAttribute scalesAttr = usdAnimation.CreateScalesAttr();
            for (const double ticks : times)
            {
                VtVec3fArray translations;
                VtQuatfArray rotations;
                VtVec3hArray scales;
                for (size_t c = 0; c < channels.size(); ++c)
                {
                    const Trs trs = sampleChannel(channels[c], ticks, decomposeLocal(skeleton.rest[jointOfChannel[c]]));
                    translations.push_back(GfVec3f(trs.t.x, trs.t.y, trs.t.z));
                    aiQuaternion q = trs.r;
                    q.Normalize();
                    rotations.push_back(GfQuatf(q.w, q.x, q.y, q.z));
                    scales.push_back(GfVec3h(trs.s.x, trs.s.y, trs.s.z));
                }
                const double code = codeOf(animation, ticks);
                endCode = std::max(endCode, code);
                translationsAttr.Set(translations, UsdTimeCode(code));
                rotationsAttr.Set(rotations, UsdTimeCode(code));
                scalesAttr.Set(scales, UsdTimeCode(code));
            }
            clips.emplace_back(name, animationPath);
            ++run.result.clips;
        }
        if (clips.empty() && anyDefault)
        {
            // no clip, but a pose of the blend shapes (the face of the skeleton example): an animation that holds the weights only
            const std::string name = primName("Pose", "Pose", clipNames);
            const SdfPath animationPath = skeleton.path.AppendChild(TfToken(name));
            UsdSkelAnimation pose = UsdSkelAnimation::Define(run.stage, animationPath);
            pose.CreateJointsAttr().Set(VtTokenArray());
            VtTokenArray shapeNames;
            VtFloatArray weights;
            for (const std::string& shape : blendOrder)
            {
                shapeNames.push_back(TfToken(shape));
                weights.push_back(blendDefault[shape]);
            }
            pose.CreateBlendShapesAttr().Set(shapeNames);
            pose.CreateBlendShapeWeightsAttr().Set(weights);
            clips.emplace_back(name, animationPath);
        }
        if (clips.empty())
            continue;
        UsdSkelBindingAPI binding = UsdSkelBindingAPI::Apply(skeletonPrim);
        if (clips.size() == 1)
        {
            binding.CreateAnimationSourceRel().SetTargets(SdfPathVector{ clips.front().second });
            continue;
        }
        // several clips: a variant set on the SkelRoot above chooses which one drives the skeleton (the first is the default)
        UsdPrim holder = skeletonPrim;
        while (holder && !holder.IsA<UsdSkelRoot>())
            holder = holder.GetParent();
        if (!holder)
            holder = skeletonPrim.GetParent();
        std::unordered_set<std::string> existing;
        for (const std::string& setName : holder.GetVariantSets().GetNames())
            existing.insert(setName);
        const std::string setName = primName("Animation", "Animation", existing);
        UsdVariantSet set = holder.GetVariantSets().AddVariantSet(setName);
        std::unordered_set<std::string> variantNames;
        std::string first;
        for (const auto& clip : clips)
        {
            const std::string variant = primName(clip.first, "Clip", variantNames);
            set.AddVariant(variant);
            set.SetVariantSelection(variant);
            {
                const UsdEditContext context(set.GetVariantEditContext());
                UsdSkelBindingAPI::Apply(run.stage->GetPrimAtPath(skeleton.path)).CreateAnimationSourceRel().SetTargets(SdfPathVector{ clip.second });
            }
            if (first.empty())
                first = variant;
        }
        set.SetVariantSelection(first);
        run.note("a skeleton with several animations: the animation is chosen by the variant set '" + setName + "'");
    }

    // The first animation that moves nodes other than joints: matrix samples on their prims.
    for (unsigned a = 0; a < scene->mNumAnimations; ++a)
    {
        const aiAnimation* animation = scene->mAnimations[a];
        if (!animation)
            continue;
        size_t written = 0;
        for (unsigned c = 0; c < animation->mNumChannels; ++c)
        {
            const aiNodeAnim* channel = animation->mChannels[c];
            const auto node = run.nodeByName.find(channel->mNodeName.C_Str());
            if (node == run.nodeByName.end() || plan.jointNodes.count(node->second) || node->second == scene->mRootNode)
                continue;
            const auto path = nodePath.find(node->second);
            if (path == nodePath.end())
                continue;
            UsdGeomXformable xformable(run.stage->GetPrimAtPath(path->second));
            if (!xformable)
                continue;
            UsdGeomXformOp transformOp;
            bool resetsStack = false;
            for (const UsdGeomXformOp& op : xformable.GetOrderedXformOps(&resetsStack))
                if (op.GetOpType() == UsdGeomXformOp::TypeTransform)
                    transformOp = op;
            if (!transformOp)
                transformOp = xformable.AddTransformOp();
            const std::vector<double> times = unionTimes({ channel });
            const Trs fallback = decomposeLocal(node->second->mTransformation);
            for (const double ticks : times)
            {
                const double code = codeOf(animation, ticks);
                endCode = std::max(endCode, code);
                transformOp.Set(toUsd(composeTrs(sampleChannel(channel, ticks, fallback))), UsdTimeCode(code));
            }
            ++written;
        }
        if (written)
        {
            run.result.movingNodes += written;
            for (unsigned other = a + 1; other < scene->mNumAnimations; ++other)
            {
                const aiAnimation* later = scene->mAnimations[other];
                for (unsigned c = 0; later && c < later->mNumChannels; ++c)
                {
                    const auto node = run.nodeByName.find(later->mChannels[c]->mNodeName.C_Str());
                    if (node != run.nodeByName.end() && !plan.jointNodes.count(node->second) && node->second != scene->mRootNode)
                    {
                        run.note("the node animation of the clips after the first is not written (only joints follow every clip)");
                        other = scene->mNumAnimations;
                        break;
                    }
                }
            }
            break;
        }
    }

    if (run.result.clips || run.result.movingNodes)
    {
        run.stage->SetTimeCodesPerSecond(stageRate);
        run.stage->SetFramesPerSecond(stageRate);
        run.stage->SetStartTimeCode(0.0);
        run.stage->SetEndTimeCode(endCode);
    }
}

// Variant sets on the root prim. A set changes materials (every variant binds each mesh it concerns; the meshes carry no binding of their
// own, it would beat the variants, so every variant also binds the meshes it does not change to their own material), the visibility of
// meshes (levels of detail, parts that come and go: every variant states each controlled mesh visible or invisible), or both. The variant
// that restores the own material and visibility of every mesh is the file's own selection; when no variant does, a variant "Default" is added
// for it. The variant the viewer had chosen is selected (the own selection when none was chosen).
size_t writeVariantSet(Run& run, const UsdPrim& holder, const std::string& setName, size_t first, size_t count, int selected,
                       std::unordered_set<std::string>& usedSetNames)
{
    const Options& o = run.options;

    // per controlled mesh: its own material and the material of each variant of the set (-1: the own one)
    struct Controlled
    {
        SdfPath path;
        unsigned own = 0;
        std::vector<long> byVariant;
    };
    std::map<unsigned, Controlled> controlled;
    for (const MeshVariant& mv : o.meshVariants)
    {
        const auto path = run.meshPath.find(mv.mesh);
        if (path == run.meshPath.end() || mv.variant < static_cast<int>(first) || static_cast<size_t>(mv.variant) >= first + count)
            continue;
        Controlled& c = controlled[mv.mesh];
        if (c.byVariant.empty())
        {
            c.path = path->second;
            c.own = run.scene->mMeshes[mv.mesh]->mMaterialIndex;
            c.byVariant.assign(count, -1);
        }
        c.byVariant[static_cast<size_t>(mv.variant) - first] = static_cast<long>(mv.material);
    }

    // per mesh the set hides or shows: what each variant says (-1: nothing, 0: invisible, 1: visible) and the state without a variant
    struct Shown
    {
        SdfPath path;
        std::vector<int> byVariant;
        bool base = true;
    };
    std::map<unsigned, Shown> shown;
    for (const MeshVisibilityVariant& mv : o.visibilityVariants)
    {
        const auto path = run.meshPath.find(mv.mesh);
        if (path == run.meshPath.end() || mv.variant < static_cast<int>(first) || static_cast<size_t>(mv.variant) >= first + count)
            continue;
        Shown& s = shown[mv.mesh];
        if (s.byVariant.empty())
        {
            s.path = path->second;
            s.byVariant.assign(count, -1);
        }
        s.byVariant[static_cast<size_t>(mv.variant) - first] = mv.visible ? 1 : 0;
        s.base = !mv.visible; // a variant that hides the mesh found it visible, one that shows it found it hidden
    }
    if (controlled.empty() && shown.empty())
        return 0;

    // which variant restores every mesh's own material and visibility
    long defaultVariant = -1;
    for (size_t v = 0; v < count && defaultVariant < 0; ++v)
    {
        bool all = true;
        for (const auto& entry : controlled)
            all = all && (entry.second.byVariant[v] < 0 || static_cast<unsigned>(entry.second.byVariant[v]) == entry.second.own);
        for (const auto& entry : shown)
            all = all && (entry.second.byVariant[v] < 0 || (entry.second.byVariant[v] == 1) == entry.second.base);
        if (all)
            defaultVariant = static_cast<long>(v);
    }

    UsdVariantSet set = holder.GetVariantSets().AddVariantSet(primName(setName, "Variants", usedSetNames));
    std::unordered_set<std::string> used;
    std::vector<std::string> names;
    for (size_t v = 0; v < count; ++v)
        names.push_back(primName(o.variantNames[first + v], "Variant", used));
    if (defaultVariant < 0)
    {
        names.push_back(primName("Default", "Variant", used));
        defaultVariant = static_cast<long>(names.size()) - 1;
    }
    for (size_t v = 0; v < names.size(); ++v)
    {
        // the Material prims first, outside the variant
        std::vector<std::pair<SdfPath, SdfPath>> bindings; // mesh, material
        for (const auto& entry : controlled)
        {
            const Controlled& c = entry.second;
            const long chosen = v < c.byVariant.size() ? c.byVariant[v] : -1;
            const SdfPath material = materialFor(run, chosen < 0 ? c.own : static_cast<unsigned>(chosen));
            if (!material.IsEmpty())
                bindings.emplace_back(c.path, material);
        }
        set.AddVariant(names[v]);
        set.SetVariantSelection(names[v]);
        const UsdEditContext context(set.GetVariantEditContext());
        for (const auto& binding : bindings)
        {
            UsdPrim mesh = run.stage->GetPrimAtPath(binding.first);
            UsdPrim material = run.stage->GetPrimAtPath(binding.second);
            if (mesh && material)
                UsdShadeMaterialBindingAPI::Apply(mesh).Bind(UsdShadeMaterial(material));
        }
        for (const auto& entry : shown)
        {
            const Shown& s = entry.second;
            const int state = v < s.byVariant.size() ? s.byVariant[v] : -1;
            const bool visible = state < 0 ? s.base : state == 1;
            const UsdPrim mesh = run.stage->GetPrimAtPath(s.path);
            if (mesh)
                UsdGeomImageable(mesh).GetVisibilityAttr().Set(visible ? UsdGeomTokens->inherited : UsdGeomTokens->invisible);
        }
    }
    const size_t choice = (selected >= 0 && static_cast<size_t>(selected) < count) ? static_cast<size_t>(selected) : static_cast<size_t>(defaultVariant);
    set.SetVariantSelection(names[choice]);
    return names.size();
}

void writeMaterialVariants(Run& run, const SdfPath& rootPath)
{
    const Options& o = run.options;
    if (o.variantNames.empty() || (o.meshVariants.empty() && o.visibilityVariants.empty()))
        return;
    UsdPrim holder = run.stage->GetPrimAtPath(rootPath);
    if (!holder)
        return;
    std::unordered_set<std::string> usedSetNames;
    size_t written = 0;
    if (o.variantSets.empty())
        written = writeVariantSet(run, holder, o.variantSetName, 0, o.variantNames.size(), -1, usedSetNames);
    else
        for (const VariantSetSpec& spec : o.variantSets)
            if (spec.first + spec.count <= o.variantNames.size())
                written += writeVariantSet(run, holder, spec.name, spec.first, spec.count, spec.selected, usedSetNames);
    run.result.variants = written;
}

// Nodes below the joints that are not joints themselves: they cannot stay in the Xform tree and are not written.
size_t nonJointBelow(const Run& run, const aiNode* node)
{
    size_t count = 0;
    for (unsigned i = 0; i < node->mNumChildren; ++i)
        if (node->mChildren[i])
            count += run.jointNodes.count(node->mChildren[i]) ? nonJointBelow(run, node->mChildren[i]) : 1;
    return count;
}

void writeNode(Run& run, const aiNode* node, const SdfPath& path, const aiMatrix4x4& extra)
{
    ++run.result.nodes;
    UsdGeomXformable xform = run.skelRootNodes.count(node) ? UsdGeomXformable(UsdSkelRoot::Define(run.stage, path))
                                                           : UsdGeomXformable(UsdGeomXform::Define(run.stage, path));
    run.nodePath[node] = path;
    const aiMatrix4x4 local = extra * node->mTransformation;
    if (!(local == aiMatrix4x4()))
        xform.AddTransformOp().Set(toUsd(local));

    std::unordered_set<std::string> used;
    for (unsigned i = 0; i < node->mNumMeshes; ++i)
    {
        const unsigned index = node->mMeshes[i];
        if (index >= run.scene->mNumMeshes || !run.scene->mMeshes[index])
            continue;
        const aiMesh* mesh = run.scene->mMeshes[index];
        if ((mesh->mPrimitiveTypes & (aiPrimitiveType_LINE | aiPrimitiveType_POINT)) != 0 && (mesh->mPrimitiveTypes & (aiPrimitiveType_TRIANGLE | aiPrimitiveType_POLYGON)) == 0)
        {
            ++run.linesAndPointsSkipped;
            continue;
        }
        const std::string name = primName(mesh->mName.C_Str(), "Mesh", used);
        writeMesh(run, mesh, path.AppendChild(TfToken(name)));
        run.meshPath.emplace(index, path.AppendChild(TfToken(name)));
    }
    for (unsigned i = 0; i < node->mNumChildren; ++i)
    {
        const aiNode* child = node->mChildren[i];
        if (!child)
            continue;
        if (run.jointNodes.count(child)) // a joint of a Skeleton prim, written there
        {
            run.droppedUnderJoints += nonJointBelow(run, child);
            continue;
        }
        const std::string name = primName(child->mName.C_Str(), "Node", used);
        writeNode(run, child, path.AppendChild(TfToken(name)), aiMatrix4x4());
    }
}
} // namespace

Result write(const aiScene* scene, const Options& options)
{
    Run run(scene, options);
    if (!scene || !scene->mRootNode)
    {
        run.result.message = "the scene is empty";
        return run.result;
    }
    try
    {
        run.stage = UsdStage::CreateNew(options.path);
        if (!run.stage)
        {
            run.result.message = "OpenUSD could not create the file (is the folder writable and the file not in use?)";
            return run.result;
        }
        UsdGeomSetStageUpAxis(run.stage, options.upAxis == 'Z' ? UsdGeomTokens->z : UsdGeomTokens->y);
        UsdGeomSetStageMetersPerUnit(run.stage, options.metersPerUnit > 0.0 ? options.metersPerUnit : 1.0);

        std::unordered_set<std::string> top;
        std::string rootName = primName(scene->mRootNode->mName.C_Str(), "Scene", top);
        const SdfPath rootPath = SdfPath::AbsoluteRootPath().AppendChild(TfToken(rootName));
        run.looksPath = rootPath.AppendChild(TfToken("Looks"));
        run.materialPaths.assign(std::max<size_t>(scene->mNumMaterials, options.materials.size()), SdfPath());
        SkinningPlan plan = planSkinning(run);
        run.jointNodes = plan.jointNodes;
        run.skelRootNodes = plan.skelRootNodes;
        for (const MeshVariant& mv : options.meshVariants)
            if (mv.mesh < scene->mNumMeshes && scene->mMeshes[mv.mesh])
                run.variantMeshes.insert(scene->mMeshes[mv.mesh]);
        writeNode(run, scene->mRootNode, rootPath, options.worldTransform);
        writeMaterialVariants(run, rootPath);
        writeSkinning(run, plan, run.meshPath, run.nodePath);
        writeAnimations(run, plan, run.nodePath);
        run.droppedUnderJoints += 0;
        {
            // blend shapes are carried by skinned meshes (UsdSkel binds them through a skeleton; a mesh without one gets a one-joint skeleton)
            std::set<unsigned> skinned;
            for (const SkeletonPlan& skeleton : plan.skeletons)
                skinned.insert(skeleton.meshes.begin(), skeleton.meshes.end());
            size_t unskinned = 0;
            for (unsigned m = 0; m < scene->mNumMeshes; ++m)
                if (scene->mMeshes[m] && scene->mMeshes[m]->mNumAnimMeshes > 0 && !skinned.count(m))
                    ++unskinned;
            if (unskinned)
                run.notes.insert(std::to_string(unskinned) + " meshes with morph targets are not held by a writable node; their morph targets are not written");
        }
        if (plan.unresolvedBones)
            run.notes.insert(std::to_string(plan.unresolvedBones) + " skinned meshes have bones whose node names are missing or not unique; they are written without skinning");
        if (plan.inconsistentMeshes)
            run.notes.insert(std::to_string(plan.inconsistentMeshes) + " skinned meshes have joints that disagree about the bind pose; the first joint's is written");
        if (plan.meshesUnderJoints)
            run.notes.insert(std::to_string(plan.meshesUnderJoints) + " skinned meshes sit below their own joints and are written without skinning");
        run.stage->SetDefaultPrim(run.stage->GetPrimAtPath(rootPath));
        if (run.result.meshes == 0)
        {
            run.result.message = "the scene has no triangle mesh that can be written";
            return run.result;
        }
        if (!run.stage->GetRootLayer()->Save())
        {
            run.result.message = "OpenUSD could not save the file";
            return run.result;
        }
        if (!options.usdzPath.empty() && !UsdUtilsCreateNewUsdzPackage(SdfAssetPath(options.path), options.usdzPath))
        {
            run.result.message = "OpenUSD could not create the .usdz package (is the folder writable and the file not in use?)";
            return run.result;
        }
        if (!options.usdzPath.empty())
        {
            // A package is a 32-bit ZIP: nothing may reach 4 GiB (specification, "Package"). A file that does is not a valid package.
            std::error_code ec;
            const std::uintmax_t size = std::filesystem::file_size(std::filesystem::u8path(options.usdzPath), ec);
            if (!ec && size >= 0xFFFFFFFFull)
            {
                std::filesystem::remove(std::filesystem::u8path(options.usdzPath), ec);
                run.result.message = "the .usdz package would be 4 GB or larger, which the format does not allow (it is a 32-bit ZIP); export as .usd or .usdc with the textures next to it, or reduce the textures";
                return run.result;
            }
        }
    }
    catch (const std::exception& e)
    {
        run.result.message = std::string("OpenUSD failed: ") + e.what();
        return run.result;
    }

    if (run.linesAndPointsSkipped)
        run.result.warnings.push_back(std::to_string(run.linesAndPointsSkipped) + " line or point meshes are not written (USD points and curves are not supported yet)");
    if (run.facesSkipped)
        run.result.warnings.push_back(std::to_string(run.facesSkipped) + " faces with fewer than three corners or invalid indices were left out");
    if (run.droppedUnderJoints)
        run.result.warnings.push_back(std::to_string(run.droppedUnderJoints) + " nodes below skeleton joints (rigid attachments) are not written");
    if (run.nonFiniteValues)
        run.result.warnings.push_back(std::to_string(run.nonFiniteValues) + " values that were not finite numbers were written as 0");
    for (const std::string& n : run.notes)
        run.result.warnings.push_back(n);
    run.result.success = true;
    return run.result;
}
}
#endif
