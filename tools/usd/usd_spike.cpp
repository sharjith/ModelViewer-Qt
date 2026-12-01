// OpenUSD spike (see research/usd/SPIKE.md).
//
//   usd_spike info  <file.usd|usda|usdc|usdz>   open the file, print the stage metadata and a census of what is in it
//   usd_spike write <out.usdz>                  write a small stage (a cube with a UsdPreviewSurface material) and package it as USDZ
//   usd_spike pack  <in.usda> <out.usdz>        package an existing layer (and what it refers to) as USDZ
//
// Everything is printed as plain "key: value" lines so the output can be pasted into the spike record.

#include <pxr/pxr.h>
#include <pxr/base/gf/vec2f.h>
#include <pxr/base/gf/vec3f.h>
#include <pxr/base/tf/token.h>
#include <pxr/base/vt/array.h>
#include <pxr/usd/sdf/assetPath.h>
#include <pxr/usd/sdf/layer.h>
#include <pxr/usd/sdf/path.h>
#include <pxr/usd/sdf/types.h>
#include <pxr/usd/usd/prim.h>
#include <pxr/usd/usd/primRange.h>
#include <pxr/usd/usd/stage.h>
#include <pxr/usd/usdGeom/metrics.h>
#include <pxr/usd/usdGeom/mesh.h>
#include <pxr/usd/usdGeom/primvarsAPI.h>
#include <pxr/usd/usdGeom/tokens.h>
#include <pxr/usd/usdGeom/xform.h>
#include <pxr/usd/usdShade/connectableAPI.h>
#include <pxr/usd/usdShade/material.h>
#include <pxr/usd/usdShade/materialBindingAPI.h>
#include <pxr/usd/usdShade/shader.h>
#include <pxr/usd/usdUtils/dependencies.h>

#include <chrono>
#include <cstdio>
#include <iostream>
#include <map>
#include <string>

PXR_NAMESPACE_USING_DIRECTIVE

namespace
{
using Clock = std::chrono::steady_clock;

double millisecondsSince(const Clock::time_point& start)
{
    return std::chrono::duration<double, std::milli>(Clock::now() - start).count();
}

int info(const std::string& path)
{
    const auto openStart = Clock::now();
    UsdStageRefPtr stage = UsdStage::Open(path);
    if (!stage)
    {
        std::cout << "open: FAILED (no stage; if the message above names a missing plugin or file format, the USD plug-in files were not found)\n";
        return 2;
    }
    std::cout << "open_ms: " << millisecondsSince(openStart) << "\n";

    std::cout << "upAxis: " << UsdGeomGetStageUpAxis(stage).GetString() << "\n";
    std::cout << "metersPerUnit: " << UsdGeomGetStageMetersPerUnit(stage) << " (authored: " << (UsdGeomStageHasAuthoredMetersPerUnit(stage) ? "yes" : "no") << ")\n";
    const UsdPrim defaultPrim = stage->GetDefaultPrim();
    std::cout << "defaultPrim: " << (defaultPrim ? defaultPrim.GetPath().GetString() : std::string("(none)")) << "\n";
    std::cout << "layers_used: " << stage->GetUsedLayers().size() << "\n";
    std::cout << "root_layer: " << stage->GetRootLayer()->GetIdentifier() << "\n";

    const auto walkStart = Clock::now();
    std::map<std::string, std::size_t> typeCounts;
    std::size_t prims = 0, instances = 0, withReferences = 0, withPayloads = 0, withVariants = 0, withInherits = 0;
    std::size_t meshes = 0, points = 0, faces = 0, triangles = 0, withNormals = 0, withSt = 0, withDisplayColor = 0, withSubsets = 0;
    std::size_t materials = 0, shaders = 0;
    std::map<std::string, std::size_t> shaderIds;

    for (const UsdPrim& prim : stage->Traverse(UsdTraverseInstanceProxies()))
    {
        ++prims;
        ++typeCounts[prim.GetTypeName().IsEmpty() ? std::string("(untyped)") : prim.GetTypeName().GetString()];
        if (prim.IsInstance())
            ++instances;
        if (prim.HasAuthoredReferences())
            ++withReferences;
        if (prim.HasAuthoredPayloads())
            ++withPayloads;
        if (prim.HasVariantSets())
            ++withVariants;
        if (prim.HasAuthoredInherits())
            ++withInherits;

        if (prim.IsA<UsdGeomMesh>())
        {
            ++meshes;
            const UsdGeomMesh mesh(prim);
            VtVec3fArray pointValues;
            VtIntArray counts;
            mesh.GetPointsAttr().Get(&pointValues);
            mesh.GetFaceVertexCountsAttr().Get(&counts);
            points += pointValues.size();
            faces += counts.size();
            for (const int count : counts)
                if (count >= 3)
                    triangles += static_cast<std::size_t>(count - 2);
            if (mesh.GetNormalsAttr().HasAuthoredValue())
                ++withNormals;
            const UsdGeomPrimvarsAPI primvars(prim);
            if (primvars.GetPrimvar(TfToken("st")).HasValue())
                ++withSt;
            if (primvars.GetPrimvar(TfToken("displayColor")).HasValue())
                ++withDisplayColor;
            if (!prim.GetChildren().empty())
                for (const UsdPrim& child : prim.GetChildren())
                    if (child.GetTypeName() == TfToken("GeomSubset"))
                    {
                        ++withSubsets;
                        break;
                    }
        }
        else if (prim.IsA<UsdShadeMaterial>())
        {
            ++materials;
        }
        else if (prim.IsA<UsdShadeShader>())
        {
            ++shaders;
            TfToken id;
            UsdShadeShader(prim).GetShaderId(&id);
            ++shaderIds[id.IsEmpty() ? std::string("(no id)") : id.GetString()];
        }
    }
    std::cout << "walk_ms: " << millisecondsSince(walkStart) << "\n";
    std::cout << "prims: " << prims << "\n";
    for (const auto& entry : typeCounts)
        std::cout << "  type " << entry.first << ": " << entry.second << "\n";
    std::cout << "instances: " << instances << "\n";
    std::cout << "composition: references=" << withReferences << " payloads=" << withPayloads << " variantSets=" << withVariants << " inherits=" << withInherits << "\n";
    std::cout << "meshes: " << meshes << " points=" << points << " faces=" << faces << " triangles=" << triangles << "\n";
    std::cout << "mesh_data: normals=" << withNormals << " st=" << withSt << " displayColor=" << withDisplayColor << " geomSubsets=" << withSubsets << "\n";
    std::cout << "materials: " << materials << " shaders=" << shaders << "\n";
    for (const auto& entry : shaderIds)
        std::cout << "  shader " << entry.first << ": " << entry.second << "\n";
    return 0;
}

// A cube with one UsdPreviewSurface material: the smallest stage that exercises geometry, units, axis, material binding and packaging.
bool writeLayer(const std::string& layerPath)
{
    UsdStageRefPtr stage = UsdStage::CreateNew(layerPath);
    if (!stage)
        return false;
    UsdGeomSetStageUpAxis(stage, UsdGeomTokens->y);
    UsdGeomSetStageMetersPerUnit(stage, 1.0);

    const UsdGeomXform root = UsdGeomXform::Define(stage, SdfPath("/Root"));
    stage->SetDefaultPrim(root.GetPrim());

    const UsdGeomMesh mesh = UsdGeomMesh::Define(stage, SdfPath("/Root/Cube"));
    VtVec3fArray points = { GfVec3f(-1, -1, -1), GfVec3f(1, -1, -1), GfVec3f(1, 1, -1), GfVec3f(-1, 1, -1),
                            GfVec3f(-1, -1, 1),  GfVec3f(1, -1, 1),  GfVec3f(1, 1, 1),  GfVec3f(-1, 1, 1) };
    VtIntArray counts = { 4, 4, 4, 4, 4, 4 };
    VtIntArray indices = { 0, 3, 2, 1,   4, 5, 6, 7,   0, 1, 5, 4,   2, 3, 7, 6,   0, 4, 7, 3,   1, 2, 6, 5 };
    mesh.GetPointsAttr().Set(points);
    mesh.GetFaceVertexCountsAttr().Set(counts);
    mesh.GetFaceVertexIndicesAttr().Set(indices);
    mesh.GetSubdivisionSchemeAttr().Set(UsdGeomTokens->none);

    UsdShadeMaterial material = UsdShadeMaterial::Define(stage, SdfPath("/Root/Looks/Orange"));
    UsdShadeShader shader = UsdShadeShader::Define(stage, SdfPath("/Root/Looks/Orange/Surface"));
    shader.CreateIdAttr(VtValue(TfToken("UsdPreviewSurface")));
    shader.CreateInput(TfToken("diffuseColor"), SdfValueTypeNames->Color3f).Set(GfVec3f(0.9f, 0.5f, 0.1f));
    shader.CreateInput(TfToken("metallic"), SdfValueTypeNames->Float).Set(0.0f);
    shader.CreateInput(TfToken("roughness"), SdfValueTypeNames->Float).Set(0.4f);
    material.CreateSurfaceOutput().ConnectToSource(shader.ConnectableAPI(), TfToken("surface"));
    UsdShadeMaterialBindingAPI::Apply(mesh.GetPrim()).Bind(material);

    stage->GetRootLayer()->Save();
    return true;
}

int write(const std::string& usdzPath)
{
    const std::string layerPath = usdzPath + ".layer.usda";
    if (!writeLayer(layerPath))
    {
        std::cout << "write: FAILED (could not create the stage)\n";
        return 2;
    }
    std::cout << "layer: " << layerPath << "\n";
    const auto start = Clock::now();
    const bool packed = UsdUtilsCreateNewUsdzPackage(SdfAssetPath(layerPath), usdzPath);
    std::cout << "pack_ms: " << millisecondsSince(start) << "\n";
    std::cout << "pack: " << (packed ? "ok" : "FAILED") << "\n";
    return packed ? 0 : 2;
}

int pack(const std::string& layerPath, const std::string& usdzPath)
{
    const auto start = Clock::now();
    const bool packed = UsdUtilsCreateNewUsdzPackage(SdfAssetPath(layerPath), usdzPath);
    std::cout << "pack_ms: " << millisecondsSince(start) << "\n";
    std::cout << "pack: " << (packed ? "ok" : "FAILED") << "\n";
    return packed ? 0 : 2;
}
}

int main(int argc, char** argv)
{
    if (argc == 3 && std::string(argv[1]) == "info")
        return info(argv[2]);
    if (argc == 3 && std::string(argv[1]) == "write")
        return write(argv[2]);
    if (argc == 4 && std::string(argv[1]) == "pack")
        return pack(argv[2], argv[3]);
    std::cerr << "usage: usd_spike info <file> | write <out.usdz> | pack <in.usda> <out.usdz>\n";
    return 1;
}
