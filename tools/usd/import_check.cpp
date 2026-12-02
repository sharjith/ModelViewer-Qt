// import_check: runs the viewer's USD importer (src/Import/Usd/Importer.cpp) outside the viewer and checks the scene it builds. For skinned
// meshes it verifies the bind-pose property the viewer's skinning relies on: for every vertex, sum(weight * jointWorld * offsetMatrix) * position
// must equal the position the file would show without skinning (meshWorld * position), with every joint node at its imported (bind) transform.
//
//   import_check <file.usd|usda|usdc|usdz>
//
// Not part of the application build; see research/usd/SPIKE.md and tools/usd/CMakeLists.txt.

#include "Usd/Importer.h"
#include "Usd/UsdRuntime.h"

#include <assimp/scene.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <map>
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

    const aiScene* scene = result.scene.get();
    std::map<std::string, NodeInfo> byName;
    std::map<unsigned, std::vector<aiMatrix4x4>> meshWorlds;
    size_t nodes = 0, jointNodes = 0;
    collect(scene->mRootNode, aiMatrix4x4(), byName, meshWorlds, nodes, jointNodes);
    std::printf("scene: %u meshes, %zu nodes (%zu joint nodes)\n", scene->mNumMeshes, nodes, jointNodes);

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
    return badVertices == 0 && missingNodes == 0 ? 0 : 4;
}
