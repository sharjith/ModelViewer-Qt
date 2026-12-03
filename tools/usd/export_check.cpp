// export_check: round trip through the viewer's USD importer and exporter, outside the viewer.
//
//   export_check <in.usd|usda|usdc|usdz> <out.usdc|usda>
//
// Imports the file, exports the scene with UsdExport::write (skeletons, skins and clips included), imports the result and compares the two scenes:
// for every clip (matched by name) and several times along it, the world position of every vertex of every mesh, computed the way the viewer
// computes it (joint nodes at the sampled key values, jointWorld * offsetMatrix * position, weights; rigid meshes by their node's world).
//
// Not part of the application build; see tools/usd/CMakeLists.txt.

#include "Export/UsdStageWriter.h"
#include "Usd/Importer.h"
#include "Usd/UsdRuntime.h"

#include <assimp/material.h>
#include <assimp/scene.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <functional>
#include <map>
#include <set>
#include <string>
#include <vector>

namespace
{
struct Trs
{
    aiVector3D t, s;
    aiQuaternion r;
};

aiMatrix4x4 composeTrs(const Trs& trs)
{
    aiMatrix4x4 t, s;
    aiMatrix4x4::Translation(trs.t, t);
    aiMatrix4x4::Scaling(trs.s, s);
    return t * aiMatrix4x4(trs.r.GetMatrix()) * s;
}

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

Trs decomposeLocal(const aiMatrix4x4& m)
{
    Trs trs;
    m.Decompose(trs.s, trs.r, trs.t);
    return trs;
}

void worldsOf(const aiNode* node, const aiMatrix4x4& parent, const std::map<std::string, Trs>& poses, std::map<const aiNode*, aiMatrix4x4>& out)
{
    const auto pose = poses.find(node->mName.C_Str());
    const aiMatrix4x4 local = pose != poses.end() ? composeTrs(pose->second) : node->mTransformation;
    const aiMatrix4x4 world = parent * local;
    out[node] = world;
    for (unsigned i = 0; i < node->mNumChildren; ++i)
        worldsOf(node->mChildren[i], world, poses, out);
}

void nodesByName(const aiNode* node, std::map<std::string, const aiNode*>& out, std::map<unsigned, const aiNode*>& meshOwner)
{
    out[node->mName.C_Str()] = node;
    for (unsigned i = 0; i < node->mNumMeshes; ++i)
        meshOwner.emplace(node->mMeshes[i], node);
    for (unsigned i = 0; i < node->mNumChildren; ++i)
        nodesByName(node->mChildren[i], out, meshOwner);
}

// World positions of every vertex of every mesh at `seconds` of clip `clip` (null: no animation).
std::vector<std::vector<aiVector3D>> worldPositions(const aiScene* scene, const aiAnimation* clip, double seconds)
{
    std::map<std::string, Trs> poses;
    std::map<std::string, const aiNode*> byName;
    std::map<unsigned, const aiNode*> meshOwner;
    nodesByName(scene->mRootNode, byName, meshOwner);
    if (clip)
    {
        const double ticks = seconds * (clip->mTicksPerSecond > 0.0 ? clip->mTicksPerSecond : 1.0);
        for (unsigned c = 0; c < clip->mNumChannels; ++c)
        {
            const aiNodeAnim* channel = clip->mChannels[c];
            const auto node = byName.find(channel->mNodeName.C_Str());
            if (node != byName.end())
                poses[channel->mNodeName.C_Str()] = sampleChannel(channel, ticks, decomposeLocal(node->second->mTransformation));
        }
    }
    std::map<const aiNode*, aiMatrix4x4> worlds;
    worldsOf(scene->mRootNode, aiMatrix4x4(), poses, worlds);

    std::vector<std::vector<aiVector3D>> result(scene->mNumMeshes);
    for (unsigned m = 0; m < scene->mNumMeshes; ++m)
    {
        const aiMesh* mesh = scene->mMeshes[m];
        const auto owner = meshOwner.find(m);
        if (owner == meshOwner.end())
            continue;
        std::vector<aiVector3D>& out = result[m];
        out.resize(mesh->mNumVertices);
        if (!mesh->HasBones())
        {
            for (unsigned v = 0; v < mesh->mNumVertices; ++v)
                out[v] = worlds[owner->second] * mesh->mVertices[v];
            continue;
        }
        std::vector<aiMatrix4x4> jointMatrix(mesh->mNumBones);
        for (unsigned b = 0; b < mesh->mNumBones; ++b)
        {
            const auto node = byName.find(mesh->mBones[b]->mName.C_Str());
            jointMatrix[b] = (node != byName.end() ? worlds[node->second] : aiMatrix4x4()) * mesh->mBones[b]->mOffsetMatrix;
        }
        std::vector<aiMatrix4x4> sum(mesh->mNumVertices, aiMatrix4x4(0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0));
        for (unsigned b = 0; b < mesh->mNumBones; ++b)
            for (unsigned w = 0; w < mesh->mBones[b]->mNumWeights; ++w)
            {
                const aiVertexWeight& vw = mesh->mBones[b]->mWeights[w];
                for (int r = 0; r < 4; ++r)
                    for (int c = 0; c < 4; ++c)
                        sum[vw.mVertexId][r][c] += vw.mWeight * jointMatrix[b][r][c];
            }
        for (unsigned v = 0; v < mesh->mNumVertices; ++v)
            out[v] = sum[v] * mesh->mVertices[v];
    }
    return result;
}

// the 4-influence cut of the importer makes the comparison between a scene and its own re-import exact: both hold the same weights
const aiAnimation* clipNamed(const aiScene* scene, const std::string& name)
{
    for (unsigned a = 0; a < scene->mNumAnimations; ++a)
        if (name == scene->mAnimations[a]->mName.C_Str())
            return scene->mAnimations[a];
    return nullptr;
}
} // namespace

int main(int argc, char** argv)
{
    if (argc < 3)
    {
        std::fprintf(stderr, "usage: export_check <in> <out.usdc|out.usda>\n");
        return 2;
    }
    if (!UsdRuntime::available())
    {
        std::fprintf(stderr, "OpenUSD is not available: %s\n", UsdRuntime::unavailableReason().c_str());
        return 3;
    }
    UsdImport::ImportResult a, b;
    try
    {
        a = UsdImport::Importer::read(argv[1]);
    }
    catch (const std::exception& e)
    {
        std::fprintf(stderr, "import of the input failed: %s\n", e.what());
        return 1;
    }
    if (argc > 3 && std::string(argv[3]) == "dump")
    {
        const aiScene* s = a.scene.get();
        std::function<void(const aiNode*, int)> walk = [&](const aiNode* n, int depth) {
            std::printf("%*s%s", depth * 2, "", n->mName.C_Str());
            for (unsigned i = 0; i < n->mNumMeshes; ++i)
            {
                const aiMesh* m = s->mMeshes[n->mMeshes[i]];
                std::printf(" [mesh %u v=%u bones=%u", n->mMeshes[i], m->mNumVertices, m->mNumBones);
                for (unsigned b = 0; b < m->mNumBones && b < 4; ++b)
                    std::printf(" %s", m->mBones[b]->mName.C_Str());
                std::printf("]");
            }
            std::printf("\n");
            for (unsigned i = 0; i < n->mNumChildren; ++i)
                walk(n->mChildren[i], depth + 1);
        };
        walk(s->mRootNode, 0);
        return 0;
    }
    bool absoluteTargets = false; // the first scene's morph targets were turned into absolute positions before the export
    const bool compareOnly = argc > 3 && std::string(argv[3]) == "cmp"; // compare argv[1] with an existing file argv[2]
    if (!compareOnly)
    {
        UsdExport::Options options;
        options.path = argv[2];
        options.upAxis = a.upAxis;
        options.metersPerUnit = a.metersPerUnit;
        // materials (plain defaults, named after the scene's) and the material variants the importer found
        options.materials.assign(a.scene->mNumMaterials, UsdExport::Material());
        options.materialDescribed.assign(a.scene->mNumMaterials, true);
        for (unsigned m = 0; m < a.scene->mNumMaterials; ++m)
        {
            aiString name;
            if (a.scene->mMaterials[m] && a.scene->mMaterials[m]->Get(AI_MATKEY_NAME, name) == aiReturn_SUCCESS)
                options.materials[m].name = name.C_Str();
            aiColor3D diffuse;
            if (a.scene->mMaterials[m] && a.scene->mMaterials[m]->Get(AI_MATKEY_COLOR_DIFFUSE, diffuse) == aiReturn_SUCCESS)
            {
                options.materials[m].diffuse[0] = diffuse.r;
                options.materials[m].diffuse[1] = diffuse.g;
                options.materials[m].diffuse[2] = diffuse.b;
            }
        }
        options.variantNames = a.variantNames;
        for (const auto& mesh : a.variantMaterialsByMesh)
            for (const auto& material : mesh.second)
                for (const int variant : material.second)
                    options.meshVariants.push_back({ mesh.first, variant, material.first });
        // variant sets, and the meshes the variants hide or show (step V4b); the flat names of a file with several sets carry the label as a prefix
        for (const UsdImport::ImportResult::VariantSetInfo& set : a.variantSets)
        {
            const std::string prefix = set.label + ": ";
            if (a.variantSets.size() > 1)
                for (int v = set.first; v < set.first + set.count; ++v)
                    if (options.variantNames[v].rfind(prefix, 0) == 0)
                        options.variantNames[v].erase(0, prefix.size());
            options.variantSets.push_back({ set.label, static_cast<size_t>(set.first), static_cast<size_t>(set.count), -1 });
        }
        for (const auto& entry : a.variantHiddenMeshes)
            for (const unsigned mesh : entry.second)
                options.visibilityVariants.push_back({ mesh, entry.first, false });
        for (const auto& entry : a.variantShownMeshes)
            for (const unsigned mesh : entry.second)
                options.visibilityVariants.push_back({ mesh, entry.first, true });
        // The importer's morph targets hold offsets; the viewer's export scene holds absolute positions (SceneGraphExporter): do the same.
        for (unsigned m = 0; m < a.scene->mNumMeshes; ++m)
        {
            aiMesh* mesh = a.scene->mMeshes[m];
            for (unsigned t = 0; mesh && t < mesh->mNumAnimMeshes; ++t)
                if (mesh->mAnimMeshes[t] && mesh->mAnimMeshes[t]->mVertices && mesh->mAnimMeshes[t]->mNumVertices == mesh->mNumVertices)
                    for (unsigned v = 0; v < mesh->mNumVertices; ++v)
                        mesh->mAnimMeshes[t]->mVertices[v] += mesh->mVertices[v];
        }
        absoluteTargets = true;
        const UsdExport::Result written = UsdExport::write(a.scene.get(), options);
        for (const std::string& warning : written.warnings)
            std::printf("export warning: %s\n", warning.c_str());
        std::printf("blend shapes written: %zu on %zu meshes, %zu animated weight series\n", written.blendShapes, written.blendShapeMeshes, written.blendShapeChannels);
        if (!written.success)
        {
            std::fprintf(stderr, "export failed: %s\n", written.message.c_str());
            return 1;
        }
        std::printf("exported: %zu meshes, %zu nodes, %zu skeletons (%zu joints), %zu skinned meshes, %zu clips, %zu moving nodes\n", written.meshes, written.nodes,
                    written.skeletons, written.joints, written.skinnedMeshes, written.clips, written.movingNodes);
    }
    try
    {
        b = UsdImport::Importer::read(argv[2]);
    }
    catch (const std::exception& e)
    {
        std::fprintf(stderr, "import of the exported file failed: %s\n", e.what());
        return 1;
    }
    for (const std::string& line : b.warnings)
        if (line.find("USD skeletons") != std::string::npos || line.find("USD animation") != std::string::npos || line.find("ariant") != std::string::npos)
            std::printf("re-import report: %s\n", line.c_str());

    const aiScene* sa = a.scene.get();
    const aiScene* sb = b.scene.get();
    {
        // material variants: the same variant names, and per mesh and variant the same material (compared by name)
        auto materialName = [](const aiScene* sc, unsigned m) {
            aiString n;
            return sc->mMaterials[m] && sc->mMaterials[m]->Get(AI_MATKEY_NAME, n) == aiReturn_SUCCESS ? std::string(n.C_Str()) : std::string();
        };
        auto table = [&](const UsdImport::ImportResult& r) {
            std::map<std::pair<unsigned, std::string>, std::string> out; // (mesh, variant name) -> material name
            for (const auto& mesh : r.variantMaterialsByMesh)
                for (const auto& material : mesh.second)
                    for (const int variant : material.second)
                        if (variant >= 0 && static_cast<size_t>(variant) < r.variantNames.size())
                            out[{ mesh.first, r.variantNames[variant] }] = materialName(r.scene.get(), material.first);
            return out;
        };
        auto includes = [](const auto& big, const auto& small) { for (const auto& e : small) { const auto f = big.find(e.first); if (f == big.end() || f->second != e.second) return false; } return true; };
        const auto ta = table(a), tb = table(b);
        std::printf("material variants: %zu names, %zu mesh/variant bindings -> %zu names, %zu bindings: %s\n", a.variantNames.size(), ta.size(), b.variantNames.size(), tb.size(),
                    includes(tb, ta) ? "same" : "DIFFERENT");
        if (!includes(tb, ta))
            return 5;
    }
    {
        // variants that hide or show meshes: how many sets, and how many hide and show entries (the same meshes, as sets of pairs)
        auto entries = [](const std::map<int, std::vector<unsigned>>& table) {
            size_t n = 0;
            for (const auto& e : table)
                n += e.second.size();
            return n;
        };
        const size_t hideA = entries(a.variantHiddenMeshes), showA = entries(a.variantShownMeshes);
        const size_t hideB = entries(b.variantHiddenMeshes), showB = entries(b.variantShownMeshes);
        const bool same = a.variantSets.size() == b.variantSets.size() && hideA == hideB && showA == showB;
        std::printf("visibility variants: %zu sets, %zu hide, %zu show entries -> %zu sets, %zu hide, %zu show: %s\n", a.variantSets.size(), hideA, showA,
                    b.variantSets.size(), hideB, showB, same ? "same" : "DIFFERENT");
        if (!same)
            return 6;
    }
    {
        // vertex colours that are not all white: how many meshes carry them before and after
        auto coloured = [](const aiScene* sc) {
            size_t n = 0;
            for (unsigned m = 0; m < sc->mNumMeshes; ++m)
            {
                const aiMesh* mesh = sc->mMeshes[m];
                bool real = false;
                for (unsigned v = 0; mesh->HasVertexColors(0) && v < mesh->mNumVertices && !real; ++v)
                {
                    const aiColor4D& c = mesh->mColors[0][v];
                    real = std::fabs(c.r - 1.0f) > 1e-3f || std::fabs(c.g - 1.0f) > 1e-3f || std::fabs(c.b - 1.0f) > 1e-3f;
                }
                n += real;
            }
            return n;
        };
        const size_t ca = coloured(sa), cb = coloured(sb);
        std::printf("meshes with vertex colours: %zu -> %zu: %s\n", ca, cb, ca == cb ? "same" : "DIFFERENT");
        if (ca != cb)
            return 7;
    }
    std::printf("meshes: %u -> %u, skinned: ", sa->mNumMeshes, sb->mNumMeshes);
    unsigned skinnedA = 0, skinnedB = 0;
    for (unsigned m = 0; m < sa->mNumMeshes; ++m)
        skinnedA += sa->mMeshes[m]->HasBones();
    for (unsigned m = 0; m < sb->mNumMeshes; ++m)
        skinnedB += sb->mMeshes[m]->HasBones();
    std::printf("%u -> %u, clips: %u -> %u\n", skinnedA, skinnedB, sa->mNumAnimations, sb->mNumAnimations);
    if (sa->mNumMeshes != sb->mNumMeshes)
    {
        std::printf("the mesh counts differ: no comparison\n");
        return 4;
    }
    for (unsigned m = 0; m < sa->mNumMeshes; ++m)
        if (sa->mMeshes[m]->mNumVertices != sb->mMeshes[m]->mNumVertices)
        {
            std::printf("mesh %u has %u vertices, after the round trip %u: no comparison\n", m, sa->mMeshes[m]->mNumVertices, sb->mMeshes[m]->mNumVertices);
            return 4;
        }

    size_t failures = 0;
    auto compare = [&](const aiAnimation* ca, const aiAnimation* cb, double seconds, const char* label) {
        const auto pa = worldPositions(sa, ca, seconds);
        const auto pb = worldPositions(sb, cb, seconds);
        if (compareOnly)
        {
            // the viewer reorders vertices: compare each mesh by its centroid and bounding box in the posed state
            double worstMesh = 0.0, big = 1e-6;
            unsigned worstIndex = 0;
            for (unsigned m = 0; m < sa->mNumMeshes; ++m)
            {
                auto summary = [](const std::vector<aiVector3D>& pts, aiVector3D& c, aiVector3D& lo, aiVector3D& hi) {
                    c = aiVector3D(); lo = aiVector3D(1e30f, 1e30f, 1e30f); hi = aiVector3D(-1e30f, -1e30f, -1e30f);
                    for (const aiVector3D& v : pts)
                    {
                        c += v;
                        lo.x = std::min(lo.x, v.x); lo.y = std::min(lo.y, v.y); lo.z = std::min(lo.z, v.z);
                        hi.x = std::max(hi.x, v.x); hi.y = std::max(hi.y, v.y); hi.z = std::max(hi.z, v.z);
                    }
                    if (!pts.empty()) c = c / static_cast<float>(pts.size());
                };
                aiVector3D ca3, la, ha, cb3, lb, hb;
                summary(pa[m], ca3, la, ha);
                summary(pb[m], cb3, lb, hb);
                const double d = std::max({ (ca3 - cb3).Length(), (la - lb).Length(), (ha - hb).Length() });
                big = std::max(big, static_cast<double>(ha.Length()));
                if (d > worstMesh) { worstMesh = d; worstIndex = m; }
                if (d > 2e-3 * 14.0)
                    std::printf("    mesh %u (%s): centroid/box off by %.4g\n", m, sa->mMeshes[m]->mName.C_Str(), d);
            }
            const bool okc = worstMesh <= 2e-3 * 14.0;
            std::printf("  %s at %.4g s: worst mesh %u off by %.5g %s\n", label, seconds, worstIndex, worstMesh, okc ? "ok" : "DIFFERS");
            if (!okc) ++failures;
            return;
        }
        double worst = 0.0, scale = 1e-6;
        size_t vertices = 0;
        for (unsigned m = 0; m < sa->mNumMeshes; ++m)
            for (size_t v = 0; v < pa[m].size() && v < pb[m].size(); ++v)
            {
                worst = std::max(worst, static_cast<double>((pa[m][v] - pb[m][v]).Length()));
                scale = std::max(scale, static_cast<double>(pa[m][v].Length()));
                ++vertices;
            }
        if (compareOnly && ca == nullptr)
            for (unsigned m = 0; m < sa->mNumMeshes; ++m)
            {
                double w = 0.0;
                for (size_t v = 0; v < pa[m].size() && v < pb[m].size(); ++v)
                    w = std::max(w, static_cast<double>((pa[m][v] - pb[m][v]).Length()));
                if (w > 1e-3)
                    std::printf("    mesh %u (%s, %u bones): worst %.4g\n", m, sa->mMeshes[m]->mName.C_Str(), sa->mMeshes[m]->mNumBones, w);
            }
        const bool ok = worst <= 2e-3 * std::max(1.0, scale);
        std::printf("  %s at %.4g s: %zu vertices, worst distance %.5g (largest coordinate %.5g) %s\n", label, seconds, vertices, worst, scale, ok ? "ok" : "DIFFERS");
        if (!ok)
            ++failures;
    };
    compare(nullptr, nullptr, 0.0, "rest pose");
    for (unsigned c = 0; c < sa->mNumAnimations; ++c)
    {
        const aiAnimation* ca = sa->mAnimations[c];
        const aiAnimation* cb = clipNamed(sb, ca->mName.C_Str());
        if (!cb)
        {
            std::printf("clip '%s' is missing after the round trip\n", ca->mName.C_Str());
            ++failures;
            continue;
        }
        const double seconds = ca->mDuration / (ca->mTicksPerSecond > 0.0 ? ca->mTicksPerSecond : 1.0);
        std::printf("clip '%s': %.5g s -> %.5g s, %u -> %u channels\n", ca->mName.C_Str(), seconds,
                    cb->mDuration / (cb->mTicksPerSecond > 0.0 ? cb->mTicksPerSecond : 1.0), ca->mNumChannels, cb->mNumChannels);
        for (unsigned i = 0; i < ca->mNumChannels; ++i)
        {
            bool found = false;
            for (unsigned j = 0; j < cb->mNumChannels; ++j)
                found = found || ca->mChannels[i]->mNodeName == cb->mChannels[j]->mNodeName;
            if (!found)
                std::printf("    channel lost: '%s' (%u position, %u rotation, %u scaling keys)\n", ca->mChannels[i]->mNodeName.C_Str(), ca->mChannels[i]->mNumPositionKeys,
                            ca->mChannels[i]->mNumRotationKeys, ca->mChannels[i]->mNumScalingKeys);
        }
        for (const double fraction : { 0.0, 0.25, 0.5, 0.75, 1.0 })
            compare(ca, cb, seconds * fraction, "clip");
    }
    // blend shapes (step B4): the same targets (names, default weights, offsets) and the same animated weights after the round trip
    {
        size_t shapesA = 0, shapesB = 0, namesDiffer = 0, countsDiffer = 0;
        float worstOffset = 0.0f, worstWeight = 0.0f;
        for (unsigned m = 0; m < sa->mNumMeshes && m < sb->mNumMeshes; ++m)
        {
            const aiMesh* ma = sa->mMeshes[m];
            const aiMesh* mb = sb->mMeshes[m];
            shapesA += ma->mNumAnimMeshes;
            shapesB += mb->mNumAnimMeshes;
            if (ma->mNumAnimMeshes != mb->mNumAnimMeshes)
            {
                ++countsDiffer;
                continue;
            }
            for (unsigned t = 0; t < ma->mNumAnimMeshes; ++t)
            {
                const aiAnimMesh* ta = ma->mAnimMeshes[t];
                const aiAnimMesh* tb = mb->mAnimMeshes[t];
                if (!ta || !tb || ta->mNumVertices != tb->mNumVertices)
                {
                    ++countsDiffer;
                    continue;
                }
                if (ta->mName != tb->mName)
                {
                    if (++namesDiffer <= 3)
                        std::printf("    target name '%s' became '%s'\n", ta->mName.C_Str(), tb->mName.C_Str());
                }
                worstWeight = std::max(worstWeight, std::fabs(ta->mWeight - tb->mWeight));
                for (unsigned v = 0; v < ta->mNumVertices && ta->mVertices && tb->mVertices; ++v)
                {
                    const aiVector3D offsetA = absoluteTargets ? ta->mVertices[v] - ma->mVertices[v] : ta->mVertices[v];
                    worstOffset = std::max(worstOffset, (offsetA - tb->mVertices[v]).Length());
                }
            }
        }
        size_t seriesA = 0, seriesB = 0, seriesDiffer = 0;
        float worstSeries = 0.0f;
        for (unsigned c = 0; c < sa->mNumAnimations; ++c)
        {
            const aiAnimation* ca = sa->mAnimations[c];
            const aiAnimation* cb = clipNamed(sb, ca->mName.C_Str());
            for (unsigned i = 0; i < ca->mNumMorphMeshChannels; ++i)
            {
                ++seriesA;
                const aiMeshMorphAnim* channelA = ca->mMorphMeshChannels[i];
                // the node of a mesh can be renamed by the re-import (the exporter writes an Xform and a Mesh of one name): pair the channels by order
                const aiMeshMorphAnim* channelB = cb && i < cb->mNumMorphMeshChannels ? cb->mMorphMeshChannels[i] : nullptr;
                if (!channelB || channelB->mNumKeys != channelA->mNumKeys)
                {
                    ++seriesDiffer;
                    continue;
                }
                const double rateA = ca->mTicksPerSecond > 0.0 ? ca->mTicksPerSecond : 1.0;
                const double rateB = cb->mTicksPerSecond > 0.0 ? cb->mTicksPerSecond : 1.0;
                for (unsigned k = 0; k < channelA->mNumKeys; ++k)
                {
                    const aiMeshMorphKey& keyA = channelA->mKeys[k];
                    const aiMeshMorphKey& keyB = channelB->mKeys[k];
                    worstSeries = std::max(worstSeries, static_cast<float>(std::fabs(keyA.mTime / rateA - keyB.mTime / rateB)));
                    for (unsigned w = 0; w < keyA.mNumValuesAndWeights && w < keyB.mNumValuesAndWeights; ++w)
                        worstSeries = std::max(worstSeries, static_cast<float>(std::fabs(keyA.mWeights[w] - keyB.mWeights[w])));
                }
            }
            for (unsigned j = 0; cb && j < cb->mNumMorphMeshChannels; ++j)
                ++seriesB;
        }
        if (shapesA || shapesB || seriesA || seriesB)
        {
            const bool ok = shapesA == shapesB && countsDiffer == 0 && namesDiffer == 0 && worstOffset < 1e-3f && worstWeight < 1e-5f && seriesDiffer == 0
                            && seriesA == seriesB && worstSeries < 1e-3f;
            std::printf("blend shapes: %zu -> %zu targets (%zu mesh/target mismatches, %zu names differ), worst offset %.5g, worst default weight %.5g; "
                        "weight series: %zu -> %zu (%zu differ), worst time/weight difference %.5g: %s\n",
                        shapesA, shapesB, countsDiffer, namesDiffer, worstOffset, worstWeight, seriesA, seriesB, seriesDiffer, worstSeries, ok ? "ok" : "DIFFERS");
            if (!ok)
                ++failures;
        }
    }
    std::printf("%s\n", failures ? "ROUND TRIP DIFFERS" : "round trip ok");
    return failures ? 4 : 0;
}
