// import_check: runs the viewer's USD importer (src/Import/Usd/Importer.cpp) outside the viewer and checks the scene it builds. For skinned
// meshes it verifies the bind-pose property the viewer's skinning relies on: for every vertex, sum(weight * jointWorld * offsetMatrix) * position
// must equal the position the file would show without skinning (meshWorld * position), with every joint node at its imported (bind) transform.
//
//   import_check <file.usd|usda|usdc|usdz>
//
// Not part of the application build; see research/usd/SPIKE.md and tools/usd/CMakeLists.txt.

#include "Usd/Importer.h"
#include "Usd/UsdRuntime.h"

#include <assimp/material.h>
#include <assimp/scene.h>

#include <pxr/pxr.h>
#include <pxr/usd/usd/primRange.h>
#include <pxr/usd/usd/stage.h>
#include <pxr/usd/usdGeom/mesh.h>
#include <pxr/usd/usdGeom/xformable.h>
#include <pxr/usd/usdSkel/animQuery.h>
#include <pxr/usd/usdSkel/binding.h>
#include <pxr/usd/usdSkel/cache.h>
#include <pxr/usd/usdSkel/root.h>
#include <pxr/usd/usdSkel/skeletonQuery.h>
#include <pxr/usd/usdSkel/skinningQuery.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <set>
#include <string>
#include <vector>

namespace
{
struct NodeInfo
{
    const aiNode* node = nullptr;
    aiMatrix4x4 world;
};

void collect(const aiNode* node, const aiMatrix4x4& parent, std::map<std::string, NodeInfo>& byName, std::map<unsigned, std::vector<aiMatrix4x4>>& meshWorlds,
             size_t& total, size_t& joints)
{
    NodeInfo info;
    info.node = node;
    info.world = parent * node->mTransformation;
    ++total;
    const std::string name = node->mName.C_Str();
    if (name.find(':') != std::string::npos)
        ++joints;
    byName[name] = info; // names of joint nodes are unique; other names may repeat (the last wins, they are not looked up)
    for (unsigned i = 0; i < node->mNumMeshes; ++i)
        meshWorlds[node->mMeshes[i]].push_back(info.world);
    for (unsigned i = 0; i < node->mNumChildren; ++i)
        collect(node->mChildren[i], info.world, byName, meshWorlds, total, joints);
}

aiVector3D transformPoint(const aiMatrix4x4& m, const aiVector3D& p)
{
    return m * p;
}
} // namespace


// ---- Animation check (step U7c) ------------------------------------------------------------------------------------------------------------
// For some frames of each clip: the viewer's skinning (joint nodes at the keyed local transforms, jointWorld * offsetMatrix * position, weights)
// against OpenUSD's own skinned points (UsdSkelSkinningQuery::ComputeSkinnedPoints on the skinning transforms the library computes), moved to
// world space by the skeleton's local-to-world transform.

namespace
{
struct Pose
{
    aiVector3D t, s;
    aiQuaternion r;
};

// translate * rotate * scale, as the viewer (and glTF) compose a node's keys; aiMatrix4x4(scaling, rotation, position) scales after rotating.
aiMatrix4x4 composeTrs(const aiVector3D& scale, const aiQuaternion& rotation, const aiVector3D& translation)
{
    aiMatrix4x4 t, s;
    aiMatrix4x4::Translation(translation, t);
    aiMatrix4x4::Scaling(scale, s);
    return t * aiMatrix4x4(rotation.GetMatrix()) * s;
}

aiMatrix4x4 composePose(const Pose& p)
{
    return composeTrs(p.s, p.r, p.t);
}

void worldsOf(const aiNode* node, const aiMatrix4x4& parent, const std::map<std::string, Pose>& poses, std::map<std::string, aiMatrix4x4>& out)
{
    const auto pose = poses.find(node->mName.C_Str());
    const aiMatrix4x4 local = pose != poses.end() ? composePose(pose->second) : node->mTransformation;
    const aiMatrix4x4 world = parent * local;
    out[node->mName.C_Str()] = world;
    for (unsigned i = 0; i < node->mNumChildren; ++i)
        worldsOf(node->mChildren[i], world, poses, out);
}

aiMatrix4x4 toAi(const PXR_NS::GfMatrix4d& m)
{
    aiMatrix4x4 r;
    for (int row = 0; row < 4; ++row)
        for (int col = 0; col < 4; ++col)
            r[row][col] = static_cast<ai_real>(m[col][row]);
    return r;
}

struct Key3
{
    size_t x, y, z;
    bool operator<(const Key3& o) const { return x != o.x ? x < o.x : y != o.y ? y < o.y : z < o.z; }
};

Key3 keyOfPoint(const aiVector3D& p)
{
    union { float f; size_t u; } a{}, b{}, c{};
    a.f = p.x;
    b.f = p.y;
    c.f = p.z;
    return { a.u, b.u, c.u };
}

// Returns the number of frame checks that failed (0 is a pass).
size_t checkAnimation(const std::string& path, const aiScene* scene, const std::map<unsigned, std::vector<aiMatrix4x4>>& meshWorlds,
                      const aiNode* root)
{
    using namespace PXR_NS;
    size_t failures = 0;
    if (scene->mNumAnimations == 0)
        return 0;
    UsdStageRefPtr stage = UsdStage::Open(path, UsdStage::LoadAll);
    if (!stage)
        return 1;
    UsdSkelCache cache;
    for (const UsdPrim& prim : stage->Traverse())
    {
        if (!prim.IsA<UsdSkelRoot>())
            continue;
        const UsdSkelRoot skelRoot(prim);
        const auto predicate = UsdTraverseInstanceProxies(UsdPrimDefaultPredicate);
        std::vector<UsdSkelBinding> bindings;
        cache.Populate(skelRoot, predicate);
        cache.ComputeSkelBindings(skelRoot, &bindings, predicate);
        for (const UsdSkelBinding& binding : bindings)
        {
            const UsdSkelSkeletonQuery skelQuery = cache.GetSkelQuery(binding.GetSkeleton());
            const UsdSkelAnimQuery anim = skelQuery.GetAnimQuery();
            if (!anim)
                continue;
            std::vector<double> times;
            if (!anim.GetJointTransformTimeSamples(&times) || times.size() < 2)
                continue;
            // the clip of this skeleton: the one that animates the joints this skeleton's meshes are bound to (two skeletons may have
            // animations of the same name, and even the same joint names, told apart by the unique node names)
            std::set<std::string> boneNames;
            for (const UsdSkelSkinningQuery& target : binding.GetSkinningTargets())
                for (unsigned m = 0; m < scene->mNumMeshes; ++m)
                    if (scene->mMeshes[m]->HasBones() && std::string(scene->mMeshes[m]->mName.C_Str()).rfind(target.GetPrim().GetName().GetString(), 0) == 0)
                        for (unsigned bn = 0; bn < scene->mMeshes[m]->mNumBones; ++bn)
                            boneNames.insert(scene->mMeshes[m]->mBones[bn]->mName.C_Str());
            const aiAnimation* clip = nullptr;
            for (unsigned a = 0; a < scene->mNumAnimations && !clip; ++a)
                for (unsigned c = 0; c < scene->mAnimations[a]->mNumChannels && !clip; ++c)
                    if (boneNames.count(scene->mAnimations[a]->mChannels[c]->mNodeName.C_Str()))
                        clip = scene->mAnimations[a];
            if (!clip)
            {
                std::printf("  no clip named '%s'\n", anim.GetPrim().GetName().GetString().c_str());
                ++failures;
                continue;
            }
            std::printf("clip '%s': %u channels, %.6g ticks at %.6g per second (%zu samples)\n", clip->mName.C_Str(), clip->mNumChannels, clip->mDuration,
                        clip->mTicksPerSecond, times.size());
            const GfMatrix4d skelToWorld = UsdGeomXformable(binding.GetSkeleton().GetPrim()).ComputeLocalToWorldTransform(UsdTimeCode::EarliestTime());
            const aiMatrix4x4 skelWorldAi = toAi(skelToWorld);
            (void)skelWorldAi;
            const VtTokenArray skeletonJoints = skelQuery.GetJointOrder();
            for (const size_t frame : { size_t(0), times.size() / 3, times.size() / 2, times.size() - 1 })
            {
                // the viewer's side: joint poses from the keys of this frame
                std::map<std::string, Pose> poses;
                for (unsigned c = 0; c < clip->mNumChannels; ++c)
                {
                    const aiNodeAnim* ch = clip->mChannels[c];
                    if (frame >= ch->mNumPositionKeys)
                        continue;
                    poses[ch->mNodeName.C_Str()] = { ch->mPositionKeys[frame].mValue, ch->mScalingKeys[frame].mValue, ch->mRotationKeys[frame].mValue };
                }
                std::map<std::string, aiMatrix4x4> worlds;
                worldsOf(root, aiMatrix4x4(), poses, worlds);

                // the library's side
                VtArray<GfMatrix4d> skinningXforms;
                if (!skelQuery.ComputeSkinningTransforms(&skinningXforms, UsdTimeCode(times[frame])))
                    continue;
                double frameWorst = 0.0, frameScale = 1e-6;
                size_t frameMeshes = 0, frameVertices = 0;
                for (const UsdSkelSkinningQuery& target : binding.GetSkinningTargets())
                {
                    const UsdGeomMesh usdMesh(target.GetPrim());
                    VtVec3fArray points, skinned;
                    usdMesh.GetPointsAttr().Get(&points, UsdTimeCode::EarliestTime());
                    skinned = points;
                    if (!target.ComputeSkinnedPoints(skinningXforms, &skinned, UsdTimeCode::EarliestTime()))
                        continue;
                    const GfMatrix4d skelLocalToWorld = UsdGeomXformable(binding.GetSkeleton().GetPrim()).ComputeLocalToWorldTransform(UsdTimeCode(times[frame]));
                    std::map<Key3, size_t> byPosition;
                    for (size_t i = 0; i < points.size(); ++i)
                        byPosition.emplace(keyOfPoint(aiVector3D(points[i][0], points[i][1], points[i][2])), i);
                    // find the imported meshes of this prim: same name
                    for (unsigned m = 0; m < scene->mNumMeshes; ++m)
                    {
                        const aiMesh* mesh = scene->mMeshes[m];
                        if (!mesh->HasBones() || std::string(mesh->mName.C_Str()).rfind(usdMesh.GetPrim().GetName().GetString(), 0) != 0)
                            continue;
                        std::vector<aiMatrix4x4> jointMatrix(mesh->mNumBones);
                        for (unsigned b = 0; b < mesh->mNumBones; ++b)
                        {
                            const auto w = worlds.find(mesh->mBones[b]->mName.C_Str());
                            jointMatrix[b] = (w != worlds.end() ? w->second : aiMatrix4x4()) * mesh->mBones[b]->mOffsetMatrix;
                        }
                        std::vector<aiMatrix4x4> sum(mesh->mNumVertices, aiMatrix4x4(0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0));
                        for (unsigned b = 0; b < mesh->mNumBones; ++b)
                            for (unsigned w = 0; w < mesh->mBones[b]->mNumWeights; ++w)
                            {
                                const aiVertexWeight& vw = mesh->mBones[b]->mWeights[w];
                                for (int r = 0; r < 4; ++r)
                                    for (int cc = 0; cc < 4; ++cc)
                                        sum[vw.mVertexId][r][cc] += vw.mWeight * jointMatrix[b][r][cc];
                            }
                        double worst = 0.0, scale = 1e-6;
                        size_t compared = 0, cut = 0;
                        for (unsigned v = 0; v < mesh->mNumVertices; ++v)
                        {
                            const auto found = byPosition.find(keyOfPoint(mesh->mVertices[v]));
                            if (found == byPosition.end())
                                continue;
                            const GfVec3d ref = skelLocalToWorld.Transform(GfVec3d(skinned[found->second]));
                            const aiVector3D ours = sum[v] * mesh->mVertices[v];
                            worst = std::max(worst, static_cast<double>((aiVector3D(ref[0], ref[1], ref[2]) - ours).Length()));
                            scale = std::max(scale, static_cast<double>(ours.Length()));
                            ++compared;
                        }
                        (void)cut;
                        frameWorst = std::max(frameWorst, worst);
                        frameScale = std::max(frameScale, scale);
                        frameVertices += compared;
                        ++frameMeshes;
                    }
                }
                const bool ok = frameMeshes > 0 && frameWorst <= 2e-3 * std::max(1.0, frameScale);
                std::printf("  frame %zu: %zu meshes, %zu vertices, worst distance %.5g (largest coordinate %.5g) %s\n", frame, frameMeshes, frameVertices, frameWorst,
                            frameScale, ok ? "ok" : "DIFFERS");
                if (!ok)
                    ++failures;
            }
        }
    }
    return failures;
}

// Moving prims: every key of a channel on a prim node equals the library's local transform at that sample.
size_t checkMovingPrims(const std::string& path, const aiScene* scene, const aiNode* root)
{
    using namespace PXR_NS;
    std::map<std::string, std::string> primPathByNode;
    std::function<void(const aiNode*)> walk = [&](const aiNode* node) {
        aiString value;
        if (node->mMetaData && node->mMetaData->Get("UsdPrimPath", value))
            primPathByNode[node->mName.C_Str()] = value.C_Str();
        for (unsigned i = 0; i < node->mNumChildren; ++i)
            walk(node->mChildren[i]);
    };
    walk(root);
    UsdStageRefPtr stage = UsdStage::Open(path, UsdStage::LoadAll);
    size_t failures = 0, channels = 0;
    for (unsigned a = 0; a < scene->mNumAnimations; ++a)
        for (unsigned c = 0; c < scene->mAnimations[a]->mNumChannels; ++c)
        {
            const aiNodeAnim* ch = scene->mAnimations[a]->mChannels[c];
            const auto prim = primPathByNode.find(ch->mNodeName.C_Str());
            if (prim == primPathByNode.end())
                continue; // a joint
            const UsdGeomXformable xf(stage->GetPrimAtPath(SdfPath(prim->second)));
            std::vector<double> times;
            if (!xf || !xf.GetTimeSamples(&times) || times.size() != ch->mNumPositionKeys)
            {
                std::printf("  channel %s: %u keys but %zu samples\n", ch->mNodeName.C_Str(), ch->mNumPositionKeys, times.size());
                ++failures;
                continue;
            }
            ++channels;
            const double origin = times.front() - ch->mPositionKeys[0].mTime;
            double worst = 0.0;
            for (unsigned k = 0; k < ch->mNumPositionKeys; ++k)
            {
                GfMatrix4d expected(1.0);
                bool resets = false;
                xf.GetLocalTransformation(&expected, &resets, UsdTimeCode(times[k]));
                const aiMatrix4x4 e = toAi(expected);
                const aiMatrix4x4 got = composeTrs(ch->mScalingKeys[k].mValue, ch->mRotationKeys[k].mValue, ch->mPositionKeys[k].mValue);
                for (int r = 0; r < 4; ++r)
                    for (int cc = 0; cc < 4; ++cc)
                    {
                        const double d = std::fabs(e[r][cc] - got[r][cc]);
                        if (d > 1e-4 && worst < 1e-4)
                            std::printf("    key %u [%d][%d]: expected %.5g got %.5g (S %.4g %.4g %.4g)\n", k, r, cc, e[r][cc], got[r][cc], ch->mScalingKeys[k].mValue.x,
                                        ch->mScalingKeys[k].mValue.y, ch->mScalingKeys[k].mValue.z);
                        worst = std::max(worst, d);
                    }
                if (std::fabs(times[k] - ch->mPositionKeys[k].mTime - origin) > 1e-6)
                    worst = std::max(worst, 1.0);
            }
            std::printf("  moving prim %s (%s): %u keys, worst matrix difference %.3g %s\n", ch->mNodeName.C_Str(), prim->second.c_str(), ch->mNumPositionKeys, worst,
                        worst < 1e-4 ? "ok" : "DIFFERS");
            if (worst >= 1e-4)
                ++failures;
        }
    (void)channels;
    return failures;
}
} // namespace

int main(int argc, char** argv)
{
    if (argc < 2)
    {
        std::fprintf(stderr, "usage: import_check <file>\n");
        return 2;
    }
    if (!UsdRuntime::available())
    {
        std::fprintf(stderr, "OpenUSD is not available: %s\n", UsdRuntime::unavailableReason().c_str());
        return 3;
    }
    UsdImport::ImportResult result;
    try
    {
        result = UsdImport::Importer::read(argv[1]);
    }
    catch (const std::exception& e)
    {
        std::fprintf(stderr, "import failed: %s\n", e.what());
        return 1;
    }
    for (const std::string& line : result.warnings)
        std::printf("report: %s\n", line.c_str());
    for (const auto& set : result.variantSets)
    {
        std::printf("variant set '%s': %d variants from %d\n", set.label.c_str(), set.count, set.first);
        for (int v = set.first; v < set.first + set.count; ++v)
        {
            const auto hidden = result.variantHiddenMeshes.find(v);
            const auto shown = result.variantShownMeshes.find(v);
            std::printf("  variant %d '%s': hides %zu meshes, shows %zu meshes\n", v, result.variantNames[static_cast<size_t>(v)].c_str(),
                        hidden == result.variantHiddenMeshes.end() ? size_t(0) : hidden->second.size(), shown == result.variantShownMeshes.end() ? size_t(0) : shown->second.size());
        }
    }

    const aiScene* scene = result.scene.get();
    std::map<std::string, NodeInfo> byName;
    std::map<unsigned, std::vector<aiMatrix4x4>> meshWorlds;
    size_t nodes = 0, jointNodes = 0;
    collect(scene->mRootNode, aiMatrix4x4(), byName, meshWorlds, nodes, jointNodes);
    std::printf("scene: %u meshes, %zu nodes (%zu joint nodes)\n", scene->mNumMeshes, nodes, jointNodes);

    // Environment variable IMPORT_CHECK_MATERIALS=1: one line per material with its factors and texture slots (to compare two imports).
    if (std::getenv("IMPORT_CHECK_MATERIALS"))
    {
        const std::pair<aiTextureType, const char*> slots[] = { { aiTextureType_BASE_COLOR, "base" }, { aiTextureType_DIFFUSE, "diffuse" }, { aiTextureType_METALNESS, "metal" },
                                                                { aiTextureType_DIFFUSE_ROUGHNESS, "rough" }, { aiTextureType_NORMALS, "normal" },
                                                                { aiTextureType_AMBIENT_OCCLUSION, "occl" }, { aiTextureType_EMISSION_COLOR, "emis" },
                                                                { aiTextureType_OPACITY, "opac" }, { aiTextureType_SPECULAR, "spec" } };
        for (unsigned m = 0; m < scene->mNumMaterials; ++m)
        {
            const aiMaterial* mat = scene->mMaterials[m];
            aiString name;
            mat->Get(AI_MATKEY_NAME, name);
            aiColor4D base(-1, -1, -1, -1), diffuse(-1, -1, -1, -1), emissive(-1, -1, -1, -1);
            float metallic = -1.0f, roughness = -1.0f, opacity = -1.0f;
            mat->Get(AI_MATKEY_BASE_COLOR, base);
            mat->Get(AI_MATKEY_COLOR_DIFFUSE, diffuse);
            mat->Get(AI_MATKEY_COLOR_EMISSIVE, emissive);
            mat->Get(AI_MATKEY_METALLIC_FACTOR, metallic);
            mat->Get(AI_MATKEY_ROUGHNESS_FACTOR, roughness);
            mat->Get(AI_MATKEY_OPACITY, opacity);
            std::printf("material %s: base (%.3f %.3f %.3f %.3f) diffuse (%.3f %.3f %.3f) emissive (%.3f %.3f %.3f) metallic %.3f roughness %.3f opacity %.3f; textures:", name.C_Str(),
                        base.r, base.g, base.b, base.a, diffuse.r, diffuse.g, diffuse.b, emissive.r, emissive.g, emissive.b, metallic, roughness, opacity);
            for (const auto& slot : slots)
                if (mat->GetTextureCount(slot.first) > 0)
                {
                    aiString path;
                    mat->GetTexture(slot.first, 0, &path);
                    std::printf(" %s=%s", slot.second, path.C_Str());
                }
            std::printf("\n");
        }
    }

    // Material variants: for a few meshes, which variant uses which diffuse colour.
    {
        size_t shown = 0;
        for (const auto& mesh : result.variantMaterialsByMesh)
        {
            if (shown++ >= 4)
                break;
            std::printf("material variants of mesh %u:", mesh.first);
            for (const auto& material : mesh.second)
            {
                aiColor4D colour(0, 0, 0, 1);
                aiGetMaterialColor(scene->mMaterials[material.first], AI_MATKEY_COLOR_DIFFUSE, &colour);
                std::printf(" [material %u rgb %.2f %.2f %.2f: variants", material.first, colour.r, colour.g, colour.b);
                for (const int v : material.second)
                    std::printf(" %d", v);
                std::printf("]");
            }
            std::printf("\n");
        }
    }

    // Variants that replace parts: where the hidden and the shown meshes sit in the world (they should be about the same place).
    if (!result.variantShownMeshes.empty())
    {
        const auto centreOf = [&](const std::vector<unsigned>& meshes, aiVector3D& centre) {
            aiVector3D lo(1e30f, 1e30f, 1e30f), hi(-1e30f, -1e30f, -1e30f);
            bool any = false;
            for (const unsigned m : meshes)
            {
                const auto world = meshWorlds.find(m);
                if (m >= scene->mNumMeshes || world == meshWorlds.end() || world->second.empty())
                    continue;
                const aiMesh* mesh = scene->mMeshes[m];
                for (unsigned i = 0; i < mesh->mNumVertices; ++i)
                {
                    const aiVector3D p = world->second.front() * mesh->mVertices[i];
                    lo = aiVector3D(std::min(lo.x, p.x), std::min(lo.y, p.y), std::min(lo.z, p.z));
                    hi = aiVector3D(std::max(hi.x, p.x), std::max(hi.y, p.y), std::max(hi.z, p.z));
                    any = true;
                }
            }
            centre = (lo + hi) * 0.5f;
            return any;
        };
        std::vector<std::pair<double, int>> distances;
        for (const auto& shown : result.variantShownMeshes)
        {
            const auto hidden = result.variantHiddenMeshes.find(shown.first);
            if (hidden == result.variantHiddenMeshes.end())
                continue;
            aiVector3D a, b;
            if (centreOf(hidden->second, a) && centreOf(shown.second, b))
                distances.emplace_back((a - b).Length(), shown.first);
        }
        std::sort(distances.rbegin(), distances.rend());
        std::printf("variant replacements: %zu pairs; farthest hidden-to-shown centre distances (scene units):\n", distances.size());
        for (size_t i = 0; i < distances.size() && i < 6; ++i)
            std::printf("  variant %d '%s': %g\n", distances[i].second, result.variantNames[static_cast<size_t>(distances[i].second)].c_str(), distances[i].first);
        if (!distances.empty())
            std::printf("  median %g\n", distances[distances.size() / 2].first);
    }

    size_t skinned = 0, checkedVertices = 0, badVertices = 0, missingNodes = 0, zeroWeight = 0;
    double worstError = 0.0, worstScale = 0.0;
    unsigned maxBones = 0;
    for (unsigned m = 0; m < scene->mNumMeshes; ++m)
    {
        const aiMesh* mesh = scene->mMeshes[m];
        if (!mesh->HasBones())
            continue;
        ++skinned;
        maxBones = std::max(maxBones, mesh->mNumBones);
        const auto world = meshWorlds.find(m);
        if (world == meshWorlds.end() || world->second.empty())
            continue;
        const aiMatrix4x4 meshWorld = world->second.front();
        // joint matrices at the imported pose
        std::vector<aiMatrix4x4> jointMatrix(mesh->mNumBones);
        std::vector<char> ok(mesh->mNumBones, 1);
        for (unsigned b = 0; b < mesh->mNumBones; ++b)
        {
            const auto node = byName.find(mesh->mBones[b]->mName.C_Str());
            if (node == byName.end())
            {
                ++missingNodes;
                ok[b] = 0;
                continue;
            }
            jointMatrix[b] = node->second.world * mesh->mBones[b]->mOffsetMatrix;
        }
        // per vertex: the weighted sum of the joint matrices
        std::vector<aiMatrix4x4> sum(mesh->mNumVertices);
        std::vector<float> total(mesh->mNumVertices, 0.0f);
        for (aiMatrix4x4& s : sum)
            s = aiMatrix4x4(0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0);
        for (unsigned b = 0; b < mesh->mNumBones; ++b)
        {
            if (!ok[b])
                continue;
            for (unsigned w = 0; w < mesh->mBones[b]->mNumWeights; ++w)
            {
                const aiVertexWeight& vw = mesh->mBones[b]->mWeights[w];
                total[vw.mVertexId] += vw.mWeight;
                for (int r = 0; r < 4; ++r)
                    for (int c = 0; c < 4; ++c)
                        sum[vw.mVertexId][r][c] += vw.mWeight * jointMatrix[b][r][c];
            }
        }
        for (unsigned v = 0; v < mesh->mNumVertices; ++v)
        {
            if (total[v] <= 0.0f)
            {
                ++zeroWeight;
                continue;
            }
            const aiVector3D skinnedPoint = transformPoint(sum[v], mesh->mVertices[v]);
            const aiVector3D rigidPoint = transformPoint(meshWorld, mesh->mVertices[v]);
            const double error = (skinnedPoint - rigidPoint).Length();
            const double scale = std::max(1e-6, static_cast<double>(rigidPoint.Length()));
            worstError = std::max(worstError, error);
            worstScale = std::max(worstScale, scale);
            ++checkedVertices;
            if (error > 1e-3 * std::max(1.0, scale))
                ++badVertices;
        }
    }
    std::printf("skinned meshes: %zu (most bones in one mesh: %u), joint nodes missing for %zu bones, %zu vertices without weight\n", skinned, maxBones,
                missingNodes, zeroWeight);
    std::printf("bind-pose check: %zu vertices, worst distance %.6g (largest coordinate %.6g), %zu beyond 1e-3 relative\n", checkedVertices, worstError, worstScale,
                badVertices);
    {
        // blend shapes: meshes with morph targets, the targets, how many carry a non-zero default weight, and the largest offset
        size_t meshesWithShapes = 0, shapes = 0, active = 0, movingVertices = 0;
        double largest = 0.0;
        for (unsigned m = 0; m < scene->mNumMeshes; ++m)
        {
            const aiMesh* mesh = scene->mMeshes[m];
            if (!mesh->mNumAnimMeshes)
                continue;
            ++meshesWithShapes;
            for (unsigned a = 0; a < mesh->mNumAnimMeshes; ++a)
            {
                const aiAnimMesh* shape = mesh->mAnimMeshes[a];
                ++shapes;
                active += std::fabs(shape->mWeight) > 1e-4f;
                for (unsigned v = 0; v < shape->mNumVertices; ++v)
                {
                    const double length = shape->mVertices[v].Length();
                    largest = std::max(largest, length);
                    movingVertices += length > 0.0;
                }
            }
        }
        if (shapes)
            std::printf("blend shapes: %zu on %zu meshes, %zu with a non-zero default weight, %zu moved vertices in all, largest offset %.6g\n", shapes,
                        meshesWithShapes, active, movingVertices, largest);
    }
    std::printf("animations: %u\n", scene->mNumAnimations);
    for (unsigned a = 0; a < scene->mNumAnimations; ++a)
    {
        const aiAnimation* animation = scene->mAnimations[a];
        for (unsigned c = 0; c < animation->mNumMorphMeshChannels; ++c)
        {
            const aiMeshMorphAnim* channel = animation->mMorphMeshChannels[c];
            std::printf("morph channel: clip '%s' node '%s' %u keys, %u weights per key; first key", animation->mName.C_Str(), channel->mName.C_Str(),
                        channel->mNumKeys, channel->mNumKeys ? channel->mKeys[0].mNumValuesAndWeights : 0u);
            for (unsigned k = 0; k < channel->mNumKeys; ++k)
            {
                std::printf(" t=%.3f[", channel->mKeys[k].mTime);
                for (unsigned i = 0; i < channel->mKeys[k].mNumValuesAndWeights && i < 4; ++i)
                    std::printf("%s%.2f", i ? " " : "", channel->mKeys[k].mWeights[i]);
                std::printf("]");
            }
            std::printf("\n");
        }
    }
    const size_t animationFailures = checkAnimation(argv[1], scene, meshWorlds, scene->mRootNode) + checkMovingPrims(argv[1], scene, scene->mRootNode);
    if (animationFailures)
        std::printf("animation check: %zu frame checks differ from OpenUSD\n", animationFailures);
    return badVertices == 0 && missingNodes == 0 && animationFailures == 0 ? 0 : 4;
}
