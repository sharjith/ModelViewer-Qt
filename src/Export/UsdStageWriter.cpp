// USD export core, step U5: aiScene -> UsdStage -> .usda / .usdc. See UsdStageWriter.h.
// No Qt headers in this file (pxr and Qt keyword macros clash), see UsdRuntime.h.

#include "UsdStageWriter.h"

#include <assimp/material.h>
#include <assimp/mesh.h>
#include <assimp/scene.h>

#include <algorithm>
#include <cmath>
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
#include <pxr/base/tf/stringUtils.h>
#include <pxr/base/tf/token.h>
#include <pxr/base/vt/array.h>
#include <pxr/usd/sdf/layer.h>
#include <pxr/usd/sdf/path.h>
#include <pxr/usd/sdf/valueTypeName.h>
#include <pxr/usd/usd/prim.h>
#include <pxr/usd/usd/stage.h>
#include <pxr/usd/usdGeom/mesh.h>
#include <pxr/usd/usdGeom/metrics.h>
#include <pxr/usd/usdGeom/pointBased.h>
#include <pxr/usd/usdGeom/primvarsAPI.h>
#include <pxr/usd/usdGeom/tokens.h>
#include <pxr/usd/usdGeom/xform.h>
#include <pxr/usd/usdGeom/xformable.h>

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
        if (mesh->GetNumUVChannels() > 1)
            run.note("only the first texture coordinate set is written");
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
    usdMesh.CreateDoubleSidedAttr().Set(false);
    ++run.result.meshes;
}

void writeNode(Run& run, const aiNode* node, const SdfPath& path, const aiMatrix4x4& extra)
{
    ++run.result.nodes;
    UsdGeomXform xform = UsdGeomXform::Define(run.stage, path);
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
    }
    for (unsigned i = 0; i < node->mNumChildren; ++i)
    {
        const aiNode* child = node->mChildren[i];
        if (!child)
            continue;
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
        writeNode(run, scene->mRootNode, rootPath, options.worldTransform);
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
    if (run.nonFiniteValues)
        run.result.warnings.push_back(std::to_string(run.nonFiniteValues) + " values that were not finite numbers were written as 0");
    for (const std::string& n : run.notes)
        run.result.warnings.push_back(n);
    run.result.success = true;
    return run.result;
}
}
#endif
