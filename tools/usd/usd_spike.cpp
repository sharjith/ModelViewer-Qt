// OpenUSD spike (see research/usd/SPIKE.md).
//
//   usd_spike info  <file.usd|usda|usdc|usdz>   open the file, print the stage metadata and a census of what is in it
//   usd_spike write <out.usdz>                  write a small stage (a cube with a UsdPreviewSurface material) and package it as USDZ
//   usd_spike pack  <in.usda> <out.usdz>        package an existing layer (and what it refers to) as USDZ
//   usd_spike survey <file>                     read-only survey for the animation step (U7): time codes, variant sets, UsdSkel skeletons,
//                                               skin weights, SkelAnimation time samples, animated transforms, schemas, purposes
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
#include <pxr/usd/usdShade/utils.h>
#include <pxr/usd/usdUtils/dependencies.h>
#include <pxr/usd/usd/editContext.h>
#include <pxr/usd/usd/modelAPI.h>
#include <pxr/usd/usd/variantSets.h>
#include <pxr/usd/usdGeom/imageable.h>
#include <pxr/usd/usdGeom/primvar.h>
#include <pxr/usd/usdGeom/xformable.h>
#include <pxr/usd/usdSkel/animation.h>
#include <pxr/usd/usdSkel/bindingAPI.h>
#include <pxr/usd/usdSkel/blendShape.h>
#include <pxr/usd/usdSkel/root.h>
#include <pxr/usd/usdSkel/skeleton.h>
#include <pxr/base/vt/value.h>
#include <pxr/base/gf/matrix4d.h>
#include <pxr/base/tf/stringUtils.h>
#include <pxr/usd/usd/relationship.h>
#include <pxr/usd/usdGeom/gprim.h>
#include <cstdint>
#include <fstream>
#include "Usd/MaterialXBake.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <iostream>
#include <map>
#include <set>
#include <string>
#include <vector>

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

std::size_t arraySize(const UsdAttribute& attribute, UsdTimeCode time = UsdTimeCode::Default())
{
    VtValue value;
    if (!attribute || !attribute.Get(&value, time) || !value.IsArrayValued())
        return 0;
    return value.GetArraySize();
}

std::string describeTimes(const std::vector<double>& times)
{
    if (times.empty())
        return "no samples";
    return std::to_string(times.size()) + " samples, " + std::to_string(times.front()) + " .. " + std::to_string(times.back());
}

// What each variant of one variant set changes: the materials bound to the meshes below the prim and how many of them are visible.
// The selection is changed in the session layer only and restored afterwards; nothing is saved.
void surveyVariants(const UsdStageRefPtr& stage, const UsdPrim& prim)
{
    UsdVariantSets sets = prim.GetVariantSets();
    for (const std::string& setName : sets.GetNames())
    {
        UsdVariantSet set = sets.GetVariantSet(setName);
        const std::string original = set.GetVariantSelection();
        std::cout << "variantset: " << prim.GetPath() << " set=" << setName << " selection=" << original << " variants=";
        for (const std::string& name : set.GetVariantNames())
            std::cout << name << " ";
        std::cout << "\n";
        UsdEditContext context(stage, stage->GetSessionLayer());
        for (const std::string& name : set.GetVariantNames())
        {
            set.SetVariantSelection(name);
            std::map<std::string, std::size_t> bound;
            std::size_t meshes = 0, visible = 0, prims = 0;
            for (const UsdPrim& p : UsdPrimRange(prim, UsdTraverseInstanceProxies()))
            {
                ++prims;
                if (!p.IsA<UsdGeomMesh>())
                    continue;
                ++meshes;
                if (UsdGeomImageable(p).ComputeVisibility() != UsdGeomTokens->invisible)
                    ++visible;
                const UsdShadeMaterial material = UsdShadeMaterialBindingAPI(p).ComputeBoundMaterial();
                ++bound[material ? material.GetPath().GetName() : std::string("(none)")];
            }
            std::cout << "  variant " << name << ": prims=" << prims << " meshes=" << meshes << " visible=" << visible << " materials:";
            for (const auto& entry : bound)
                std::cout << " " << entry.first << "x" << entry.second;
            std::cout << "\n";
        }
        if (original.empty())
            set.ClearVariantSelection();
        else
            set.SetVariantSelection(original);
    }
}

void printCounts(const char* name, const std::map<std::string, std::size_t>& values)
{
    std::cout << name << ":";
    for (const auto& entry : values)
        std::cout << " " << entry.first << "=" << entry.second;
    std::cout << "\n";
}

void surveySkeleton(const UsdStageRefPtr& stage, const UsdPrim& prim)
{
    const UsdSkelSkeleton skeleton(prim);
    VtTokenArray joints;
    skeleton.GetJointsAttr().Get(&joints);
    std::set<std::string> leaves;
    std::size_t maxDepth = 0;
    for (const TfToken& joint : joints)
    {
        const std::string text = joint.GetString();
        const std::size_t slash = text.rfind('/');
        leaves.insert(slash == std::string::npos ? text : text.substr(slash + 1));
        maxDepth = std::max(maxDepth, static_cast<std::size_t>(std::count(text.begin(), text.end(), '/')));
    }
    std::cout << "skeleton: " << prim.GetPath() << " joints=" << joints.size() << " uniqueLeafNames=" << leaves.size() << " maxDepth=" << maxDepth
              << " bindTransforms=" << arraySize(skeleton.GetBindTransformsAttr()) << " restTransforms=" << arraySize(skeleton.GetRestTransformsAttr()) << "\n";
    std::cout << "  joints:";
    for (std::size_t i = 0; i < joints.size() && i < 6; ++i)
        std::cout << " " << joints[i].GetString();
    std::cout << (joints.size() > 6 ? " ..." : "") << "\n";
    SdfPathVector animation;
    UsdSkelBindingAPI(prim).GetAnimationSourceRel().GetTargets(&animation);
    for (const SdfPath& target : animation)
        std::cout << "  animationSource: " << target << "\n";
    (void)stage;
}

void surveySkelAnimation(const UsdStageRefPtr& stage, const UsdPrim& prim)
{
    const UsdSkelAnimation animation(prim);
    VtTokenArray joints;
    animation.GetJointsAttr().Get(&joints);
    std::vector<double> translationTimes, rotationTimes, scaleTimes, weightTimes;
    animation.GetTranslationsAttr().GetTimeSamples(&translationTimes);
    animation.GetRotationsAttr().GetTimeSamples(&rotationTimes);
    animation.GetScalesAttr().GetTimeSamples(&scaleTimes);
    animation.GetBlendShapeWeightsAttr().GetTimeSamples(&weightTimes);
    const UsdTimeCode first = translationTimes.empty() ? UsdTimeCode::Default() : UsdTimeCode(translationTimes.front());
    VtValue rotationValue, scaleValue;
    animation.GetRotationsAttr().Get(&rotationValue, first);
    animation.GetScalesAttr().Get(&scaleValue, first);
    VtTokenArray shapes;
    animation.GetBlendShapesAttr().Get(&shapes);
    std::cout << "skelanimation: " << prim.GetPath() << " joints=" << joints.size() << " blendShapes=" << shapes.size() << "\n";
    std::cout << "  translations: " << describeTimes(translationTimes) << " count=" << arraySize(animation.GetTranslationsAttr(), first) << "\n";
    std::cout << "  rotations: " << describeTimes(rotationTimes) << " count=" << arraySize(animation.GetRotationsAttr(), first) << " type=" << rotationValue.GetTypeName() << "\n";
    std::cout << "  scales: " << describeTimes(scaleTimes) << " count=" << arraySize(animation.GetScalesAttr(), first) << " type=" << scaleValue.GetTypeName() << "\n";
    std::cout << "  blendShapeWeights: " << describeTimes(weightTimes) << "\n";

    // Are the animation's joints the skeleton's joints, in the same order? (A sample's arrays are indexed by the animation's own joint list.)
    for (const UsdPrim& other : stage->Traverse(UsdTraverseInstanceProxies()))
    {
        if (!other.IsA<UsdSkelSkeleton>())
            continue;
        VtTokenArray skeletonJoints;
        UsdSkelSkeleton(other).GetJointsAttr().Get(&skeletonJoints);
        std::set<std::string> animationSet, skeletonSet;
        for (const TfToken& joint : joints)
            animationSet.insert(joint.GetString());
        for (const TfToken& joint : skeletonJoints)
            skeletonSet.insert(joint.GetString());
        std::size_t animationOnly = 0;
        for (const std::string& joint : animationSet)
            animationOnly += skeletonSet.count(joint) ? 0 : 1;
        std::cout << "  vs skeleton " << other.GetPath() << ": sameOrder=" << (joints == skeletonJoints ? "yes" : "no") << " sameSet=" << (animationSet == skeletonSet ? "yes" : "no")
                  << " animationOnlyJoints=" << animationOnly << "\n";
    }
}

void surveySkinnedMesh(const UsdPrim& prim)
{
    const UsdSkelBindingAPI binding(prim);
    const UsdGeomMesh mesh(prim);
    VtVec3fArray points;
    mesh.GetPointsAttr().Get(&points);
    const UsdGeomPrimvar indexPrimvar = binding.GetJointIndicesPrimvar();
    const UsdGeomPrimvar weightPrimvar = binding.GetJointWeightsPrimvar();
    VtIntArray indices;
    VtFloatArray weights;
    indexPrimvar.Get(&indices);
    weightPrimvar.Get(&weights);
    const int elementSize = indexPrimvar.GetElementSize();
    std::map<int, std::size_t> influenceHistogram;
    std::size_t over4 = 0;
    int maxJoint = -1;
    double sumMin = 1e9, sumMax = -1e9;
    if (elementSize > 0 && indices.size() == weights.size())
    {
        const std::size_t pointCount = indices.size() / static_cast<std::size_t>(elementSize);
        for (std::size_t i = 0; i < pointCount; ++i)
        {
            int active = 0;
            double sum = 0;
            for (int k = 0; k < elementSize; ++k)
            {
                const float weight = weights[i * elementSize + k];
                if (weight > 1e-6f)
                {
                    ++active;
                    maxJoint = std::max(maxJoint, indices[i * elementSize + k]);
                }
                sum += weight;
            }
            ++influenceHistogram[active];
            over4 += active > 4 ? 1 : 0;
            sumMin = std::min(sumMin, sum);
            sumMax = std::max(sumMax, sum);
        }
    }
    SdfPathVector skeletonTargets;
    binding.GetSkeletonRel().GetTargets(&skeletonTargets);
    VtTokenArray subset;
    binding.GetJointsAttr().Get(&subset);
    std::cout << "skinned mesh: " << prim.GetPath() << " points=" << points.size() << " elementSize=" << elementSize << " interpolation=" << indexPrimvar.GetInterpolation()
              << " indices=" << indices.size() << " weights=" << weights.size() << " maxJointUsed=" << maxJoint << " pointsOver4=" << over4
              << " weightSum=" << sumMin << ".." << sumMax << "\n";
    std::cout << "  influences/point:";
    for (const auto& entry : influenceHistogram)
        std::cout << " " << entry.first << "=" << entry.second;
    std::cout << "\n  geomBindTransform authored: " << (binding.GetGeomBindTransformAttr().HasAuthoredValue() ? "yes" : "no") << " meshJointSubset=" << subset.size()
              << " skeletonTargets=" << skeletonTargets.size() << "\n";
    for (const SdfPath& target : skeletonTargets)
        std::cout << "  skeleton: " << target << "\n";
}

// Read-only survey for the animation step: everything that decides how animation, skinning and variants have to be imported.
int survey(const std::string& path)
{
    UsdStageRefPtr stage = UsdStage::Open(path);
    if (!stage)
    {
        std::cout << "open: FAILED\n";
        return 2;
    }
    std::cout << "upAxis: " << UsdGeomGetStageUpAxis(stage).GetString() << " metersPerUnit: " << UsdGeomGetStageMetersPerUnit(stage) << "\n";
    std::cout << "timeCodesPerSecond: " << stage->GetTimeCodesPerSecond() << " framesPerSecond: " << stage->GetFramesPerSecond() << " range: " << stage->GetStartTimeCode()
              << " .. " << stage->GetEndTimeCode() << " (authored: " << (stage->HasAuthoredTimeCodeRange() ? "yes" : "no") << ")\n";
    const SdfLayerHandle rootLayer = stage->GetRootLayer();
    std::cout << "documentation: " << rootLayer->GetDocumentation() << "\n";
    for (const auto& entry : rootLayer->GetCustomLayerData())
        std::cout << "customLayerData: " << entry.first << "\n";

    std::map<std::string, std::size_t> schemas, purposes, kinds, subdivision, orientations, primvarNames, animatedXformTypes;
    std::size_t doubleSided = 0, animatedXforms = 0, animatedPoints = 0, animatedVisibility = 0, animatedOther = 0;
    std::vector<UsdPrim> variantPrims;
    std::vector<std::string> animatedXformPaths;

    for (const UsdPrim& prim : stage->Traverse(UsdTraverseInstanceProxies()))
    {
        for (const TfToken& schema : prim.GetAppliedSchemas())
            ++schemas[schema.GetString()];
        if (prim.HasVariantSets())
            variantPrims.push_back(prim);
        TfToken kind;
        UsdModelAPI(prim).GetKind(&kind);
        if (!kind.IsEmpty())
            ++kinds[kind.GetString()];
        const UsdGeomImageable imageable(prim);
        if (imageable)
        {
            TfToken purpose;
            imageable.GetPurposeAttr().Get(&purpose);
            if (!purpose.IsEmpty())
                ++purposes[purpose.GetString()];
            if (imageable.GetVisibilityAttr().ValueMightBeTimeVarying())
                ++animatedVisibility;
        }
        const UsdGeomXformable xformable(prim);
        if (xformable && xformable.TransformMightBeTimeVarying())
        {
            ++animatedXforms;
            ++animatedXformTypes[prim.GetTypeName().GetString()];
            if (animatedXformPaths.size() < 8)
                animatedXformPaths.push_back(prim.GetPath().GetString());
        }
        if (prim.IsA<UsdGeomMesh>())
        {
            const UsdGeomMesh mesh(prim);
            TfToken value;
            mesh.GetSubdivisionSchemeAttr().Get(&value);
            ++subdivision[value.GetString()];
            mesh.GetOrientationAttr().Get(&value);
            ++orientations[value.GetString()];
            bool twoSided = false;
            mesh.GetDoubleSidedAttr().Get(&twoSided);
            doubleSided += twoSided ? 1 : 0;
            if (mesh.GetPointsAttr().ValueMightBeTimeVarying())
                ++animatedPoints;
            for (const UsdGeomPrimvar& primvar : UsdGeomPrimvarsAPI(prim).GetPrimvarsWithValues())
                ++primvarNames[primvar.GetPrimvarName().GetString()];
        }
        else if (!xformable && !prim.IsA<UsdSkelAnimation>() && !prim.IsA<UsdShadeShader>())
        {
            for (const UsdAttribute& attribute : prim.GetAttributes())
                if (attribute.ValueMightBeTimeVarying())
                {
                    ++animatedOther;
                    break;
                }
        }
    }

    printCounts("appliedSchemas", schemas);
    printCounts("purposes", purposes);
    printCounts("kinds", kinds);
    printCounts("subdivisionScheme", subdivision);
    printCounts("orientation", orientations);
    printCounts("primvars", primvarNames);
    std::cout << "doubleSidedMeshes: " << doubleSided << "\n";
    std::cout << "animated: xformables=" << animatedXforms << " meshPoints=" << animatedPoints << " visibility=" << animatedVisibility << " otherPrims=" << animatedOther << "\n";
    printCounts("animatedXformTypes", animatedXformTypes);
    for (const std::string& animatedPath : animatedXformPaths)
        std::cout << "  animatedXform " << animatedPath << "\n";

    for (const UsdPrim& prim : variantPrims)
        surveyVariants(stage, prim);

    for (const UsdPrim& prim : stage->Traverse(UsdTraverseInstanceProxies()))
    {
        if (prim.IsA<UsdSkelRoot>())
            std::cout << "skelroot: " << prim.GetPath() << "\n";
        else if (prim.IsA<UsdSkelSkeleton>())
            surveySkeleton(stage, prim);
        else if (prim.IsA<UsdSkelAnimation>())
            surveySkelAnimation(stage, prim);
        else if (prim.IsA<UsdSkelBlendShape>())
            std::cout << "blendshape: " << prim.GetPath() << " offsets=" << arraySize(UsdSkelBlendShape(prim).GetOffsetsAttr()) << "\n";
        else if (prim.IsA<UsdGeomMesh>() && prim.HasAPI<UsdSkelBindingAPI>())
            surveySkinnedMesh(prim);
    }
    return 0;
}

// ---- V0: classification of variant sets (what does each variant change?) -------------------------------------------------------------------------

std::uint64_t fnv(const void* data, std::size_t size, std::uint64_t seed = 1469598103934665603ull)
{
    const unsigned char* bytes = static_cast<const unsigned char*>(data);
    std::uint64_t hash = seed;
    for (std::size_t i = 0; i < size; ++i)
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

// Everything about one prim that a variant could change, reduced to hashes.
struct PrimSignature
{
    std::string type;
    bool invisible = false;
    std::uint64_t geometry = 0;       // points, face counts and indices of a mesh
    std::uint64_t displayColor = 0;
    std::uint64_t transform = 0;      // local transformation
    std::string material;             // the bound material's path ("" when none)
    std::uint64_t materialContent = 0;// every authored value below the bound material
    std::uint64_t other = 0;          // all other attributes (non-mesh prims) and relationships except material bindings
    std::size_t nestedVariantSets = 0;
};

std::uint64_t hashAttributes(const UsdPrim& prim, bool includeValues)
{
    std::uint64_t hash = 1469598103934665603ull;
    for (const UsdAttribute& attribute : prim.GetAuthoredAttributes())
    {
        hash = fnvText(attribute.GetName().GetString(), hash);
        SdfPathVector connections;
        attribute.GetConnections(&connections);
        for (const SdfPath& connection : connections)
            hash = fnvText(connection.GetString(), hash);
        if (!includeValues)
            continue;
        std::vector<double> samples;
        attribute.GetTimeSamples(&samples);
        hash = fnv(&samples, 0, hash);
        VtValue value;
        if (attribute.Get(&value))
            hash = fnvText(TfStringify(value), hash);
    }
    return hash;
}

PrimSignature signatureOf(const UsdPrim& prim, std::map<std::string, std::uint64_t>& materialCache)
{
    PrimSignature sig;
    sig.type = prim.GetTypeName().GetString();
    if (const UsdGeomImageable imageable = UsdGeomImageable(prim))
        sig.invisible = imageable.ComputeVisibility() == UsdGeomTokens->invisible;
    sig.nestedVariantSets = prim.HasVariantSets() ? prim.GetVariantSets().GetNames().size() : 0;
    if (prim.IsA<UsdGeomMesh>())
    {
        const UsdGeomMesh mesh(prim);
        VtVec3fArray points;
        VtIntArray counts, indices;
        mesh.GetPointsAttr().Get(&points);
        mesh.GetFaceVertexCountsAttr().Get(&counts);
        mesh.GetFaceVertexIndicesAttr().Get(&indices);
        std::uint64_t hash = fnv(points.data(), points.size() * sizeof(GfVec3f));
        hash = fnv(counts.data(), counts.size() * sizeof(int), hash);
        hash = fnv(indices.data(), indices.size() * sizeof(int), hash);
        sig.geometry = hash;
        VtVec3fArray colors;
        mesh.GetDisplayColorPrimvar().Get(&colors);
        sig.displayColor = fnv(colors.data(), colors.size() * sizeof(GfVec3f));
        sig.other = hashAttributes(prim, false);
    }
    else
    {
        sig.other = hashAttributes(prim, true);
    }
    if (const UsdGeomXformable xformable = UsdGeomXformable(prim))
    {
        GfMatrix4d matrix(1.0);
        bool reset = false;
        xformable.GetLocalTransformation(&matrix, &reset);
        sig.transform = fnv(matrix.GetArray(), sizeof(double) * 16);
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
    if (prim.HasAPI<UsdShadeMaterialBindingAPI>() || prim.IsA<UsdGeomMesh>())
    {
        const UsdShadeMaterial material = UsdShadeMaterialBindingAPI(prim).ComputeBoundMaterial();
        if (material)
        {
            sig.material = material.GetPath().GetString();
            auto cached = materialCache.find(sig.material);
            if (cached == materialCache.end())
            {
                std::uint64_t hash = 1469598103934665603ull;
                for (const UsdPrim& p : UsdPrimRange(material.GetPrim(), UsdTraverseInstanceProxies()))
                    hash = hashAttributes(p, true) ^ (hash * 1099511628211ull);
                cached = materialCache.emplace(sig.material, hash).first;
            }
            sig.materialContent = cached->second;
        }
    }
    return sig;
}

using SignatureMap = std::map<std::string, PrimSignature>;

SignatureMap collect(const UsdPrim& root)
{
    SignatureMap signatures;
    std::map<std::string, std::uint64_t> materialCache;
    for (const UsdPrim& prim : UsdPrimRange(root, UsdTraverseInstanceProxies()))
        signatures[prim.GetPath().GetString()] = signatureOf(prim, materialCache);
    return signatures;
}

struct Diff
{
    std::size_t added = 0, removed = 0, visibility = 0, geometry = 0, binding = 0, materialContent = 0, displayColor = 0, transform = 0, other = 0, nested = 0;
    std::size_t addedMeshes = 0, removedMeshes = 0;
    bool any() const { return added || removed || visibility || geometry || binding || materialContent || displayColor || transform || other || nested; }
};

Diff compare(const SignatureMap& base, const SignatureMap& variant)
{
    Diff diff;
    for (const auto& entry : base)
        if (!variant.count(entry.first))
        {
            ++diff.removed;
            diff.removedMeshes += entry.second.type == "Mesh" ? 1 : 0;
        }
    for (const auto& entry : variant)
    {
        const auto found = base.find(entry.first);
        if (found == base.end())
        {
            ++diff.added;
            diff.addedMeshes += entry.second.type == "Mesh" ? 1 : 0;
            continue;
        }
        const PrimSignature& a = found->second;
        const PrimSignature& b = entry.second;
        diff.visibility += a.invisible != b.invisible;
        diff.geometry += a.geometry != b.geometry;
        diff.binding += a.material != b.material;
        diff.materialContent += (a.material == b.material && a.materialContent != b.materialContent);
        diff.displayColor += a.displayColor != b.displayColor;
        diff.transform += a.transform != b.transform;
        diff.other += a.other != b.other;
        diff.nested += a.nestedVariantSets != b.nestedVariantSets;
    }
    return diff;
}

std::string kindOf(const Diff& d)
{
    std::string kind;
    auto add = [&](bool on, const char* name) { if (on) kind += std::string(kind.empty() ? "" : "+") + name; };
    add(d.added || d.removed, "structure");
    add(d.geometry, "geometry");
    add(d.visibility, "visibility");
    add(d.binding, "materialBinding");
    add(d.materialContent, "materialContent");
    add(d.displayColor, "displayColor");
    add(d.transform, "transform");
    add(d.other, "other");
    add(d.nested, "nestedSets");
    return kind.empty() ? "none" : kind;
}

int variants(const std::string& path)
{
    UsdStageRefPtr stage = UsdStage::Open(path);
    if (!stage)
    {
        std::cout << "open: FAILED\n";
        return 2;
    }
    std::vector<UsdPrim> prims;
    for (const UsdPrim& prim : stage->Traverse(UsdTraverseInstanceProxies()))
        if (prim.HasVariantSets())
            prims.push_back(prim);
    std::cout << "primsWithVariantSets: " << prims.size() << "\n";

    std::map<std::string, std::size_t> kindTotals, setNameTotals;
    std::size_t sets = 0, variantsTotal = 0, meshesAdded = 0, instanceProxyPrims = 0;
    const UsdEditContext context(stage, stage->GetSessionLayer());
    for (const UsdPrim& prim : prims)
    {
        UsdVariantSets variantSets = prim.GetVariantSets();
        const std::vector<std::string> names = variantSets.GetNames();
        if (prim.IsInstanceProxy())
            ++instanceProxyPrims;
        for (const std::string& setName : names)
        {
            UsdVariantSet set = variantSets.GetVariantSet(setName);
            const std::string original = set.GetVariantSelection();
            const SignatureMap base = collect(prim);
            std::string setKind;
            std::string lines;
            std::size_t meshesInSubtree = 0;
            for (const auto& entry : base)
                meshesInSubtree += entry.second.type == "Mesh" ? 1 : 0;
            for (const std::string& name : set.GetVariantNames())
            {
                set.SetVariantSelection(name);
                const Diff diff = compare(base, collect(prim));
                const std::string kind = kindOf(diff);
                ++variantsTotal;
                meshesAdded += diff.addedMeshes;
                if (name != original)
                {
                    for (const char* part : { "structure", "geometry", "visibility", "materialBinding", "materialContent", "displayColor", "transform", "other", "nestedSets" })
                        if (kind.find(part) != std::string::npos && setKind.find(part) == std::string::npos)
                            setKind += std::string(setKind.empty() ? "" : "+") + part;
                }
                lines += "    " + name + (name == original ? " (selected)" : "") + ": " + kind + " [+prims " + std::to_string(diff.added) + " (meshes " + std::to_string(diff.addedMeshes)
                         + ") -prims " + std::to_string(diff.removed) + " (meshes " + std::to_string(diff.removedMeshes) + ") geom " + std::to_string(diff.geometry)
                         + " vis " + std::to_string(diff.visibility) + " bind " + std::to_string(diff.binding) + " matContent " + std::to_string(diff.materialContent)
                         + " color " + std::to_string(diff.displayColor) + " xf " + std::to_string(diff.transform) + " other " + std::to_string(diff.other) + "]\n";
            }
            if (original.empty())
                set.ClearVariantSelection();
            else
                set.SetVariantSelection(original);
            ++sets;
            ++kindTotals[setKind.empty() ? "none" : setKind];
            ++setNameTotals[setName];
            std::cout << "set: " << prim.GetPath() << " name=" << setName << " siblingSets=" << names.size() << " meshesInSubtree=" << meshesInSubtree << " kind=" << (setKind.empty() ? "none" : setKind) << "\n"
                      << lines;
        }
    }
    std::cout << "summary: sets=" << sets << " variants=" << variantsTotal << " instanceProxyPrims=" << instanceProxyPrims << "\n";
    printCounts("setKinds", kindTotals);
    printCounts("setNames", setNameTotals);
    return 0;
}
}

int main(int argc, char** argv)
{
    if (argc == 3 && std::string(argv[1]) == "info")
        return info(argv[2]);
    if (argc == 3 && std::string(argv[1]) == "variants")
        return variants(argv[2]);
    if (argc == 3 && std::string(argv[1]) == "survey")
        return survey(argv[2]);
    if (argc == 5 && std::string(argv[1]) == "bake")
    {
        // bake <file> <material name> <out.jpg>: the colour graph of the material's surface, evaluated (MaterialXBake)
        const UsdStageRefPtr stage = UsdStage::Open(argv[2], UsdStage::LoadAll);
        if (!stage)
            return 1;
        for (const UsdPrim& prim : stage->Traverse())
        {
            if (prim.GetName().GetString() != argv[3] || !prim.IsA<UsdShadeMaterial>())
                continue;
            UsdShadeShader surface = UsdShadeMaterial(prim).ComputeSurfaceSource();
            if (!surface)
                surface = UsdShadeMaterial(prim).ComputeSurfaceSource(std::vector<TfToken>{ TfToken("mtlx") });
            if (!surface)
            {
                std::cout << "no surface source\n";
                return 2;
            }
            TfToken id;
            surface.GetShaderId(&id);
            const bool unlit = id.GetString() == "ND_realitykit_unlit_surfaceshader";
            const UsdShadeInput color = surface.GetInput(TfToken(unlit ? "color" : "diffuseColor"));
            const UsdShadeAttributeVector producing = color ? UsdShadeUtils::GetValueProducingAttributes(color) : UsdShadeAttributeVector();
            if (producing.empty())
            {
                std::cout << "no colour input\n";
                return 3;
            }
            const auto parts = UsdShadeUtils::GetBaseNameAndType(producing.front().GetName());
            UsdImport::MaterialXBake::Image image;
            std::string message;
            const auto start = Clock::now();
            if (!UsdImport::MaterialXBake().bakeColor(UsdShadeShader(producing.front().GetPrim()), parts.first, UsdTimeCode::EarliestTime(), image, message))
            {
                std::cout << "bake failed: " << message << "\n";
                return 4;
            }
            std::ofstream file(argv[4], std::ios::binary);
            file.write(reinterpret_cast<const char*>(image.bytes.data()), static_cast<std::streamsize>(image.bytes.size()));
            std::cout << "surface " << id.GetString() << ", baked " << image.width << "x" << image.height << ", " << image.bytes.size() / 1024 << " KB, "
                      << std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - start).count() << " ms\n";
            return 0;
        }
        std::cout << "material not found\n";
        return 5;
    }
    if (argc == 4 && std::string(argv[1]) == "colors")
    {
        // colors <file> <prim path>: per variant set of the prim and per variant, the display colour and opacity of every mesh below it
        const UsdStageRefPtr stage = UsdStage::Open(argv[2], UsdStage::LoadAll);
        if (!stage)
            return 1;
        const SdfPath path(argv[3]);
        for (const std::string& setName : stage->GetPrimAtPath(path).GetVariantSets().GetNames())
        {
            UsdVariantSet set = stage->GetPrimAtPath(path).GetVariantSets().GetVariantSet(setName);
            const std::string original = set.GetVariantSelection();
            for (const std::string& name : set.GetVariantNames())
            {
                set.SetVariantSelection(name);
                std::cout << setName << " = " << name << (name == original ? " (selected)" : "") << '\n';
                for (const UsdPrim& prim : UsdPrimRange(stage->GetPrimAtPath(path)))
                {
                    if (!prim.IsA<UsdGeomMesh>())
                        continue;
                    const UsdGeomPrimvarsAPI primvars(prim);
                    for (const char* pv : { "displayColor", "displayOpacity" })
                    {
                        const UsdGeomPrimvar primvar = primvars.FindPrimvarWithInheritance(TfToken(pv));
                        VtValue value;
                        std::cout << "  " << prim.GetPath() << " " << pv << ": ";
                        if (primvar && primvar.ComputeFlattened(&value))
                            std::cout << TfStringify(value).substr(0, 80) << " [" << primvar.GetInterpolation().GetString() << "]" << '\n';
                        else
                            std::cout << "none" << '\n';
                    }
                }
            }
            set.SetVariantSelection(original);
        }
        return 0;
    }
    if (argc == 3 && std::string(argv[1]) == "usda")
    {
        const UsdStageRefPtr stage = UsdStage::Open(argv[2], UsdStage::LoadAll);
        if (!stage)
            return 1;
        std::string text;
        stage->GetRootLayer()->ExportToString(&text);
        std::cout << text;
        return 0;
    }
    if (argc == 3 && std::string(argv[1]) == "write")
        return write(argv[2]);
    if (argc == 4 && std::string(argv[1]) == "pack")
        return pack(argv[2], argv[3]);
    std::cerr << "usage: usd_spike info <file> | survey <file> | write <out.usdz> | pack <in.usda> <out.usdz>\n";
    return 1;
}
