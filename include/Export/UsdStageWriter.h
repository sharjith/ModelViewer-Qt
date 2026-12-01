#pragma once

// USD export core (research/usd/USD_RESEARCH.md, section 4.4, step U5): an aiScene becomes a USD stage written as .usda (text) or .usdc
// (binary crate) with OpenUSD.
//
// Plain C++ on purpose: no Qt, no pxr include (pxr and the Qt keyword macros clash, see UsdRuntime.h). The Qt side is UsdWriter.
// Only call write() after UsdRuntime::available() said yes.
//
// What is written: the node tree as Xform prims (xformOp:transform), every mesh as a Mesh prim with points, face counts and indices,
// normals, the first UV set as primvars:st, vertex colours as displayColor / displayOpacity (or the material's base colour as one constant
// colour when the mesh has none), the stage's up axis and metersPerUnit. Materials and textures follow in step U6; lines and points are left
// out with a warning.

#include <assimp/matrix4x4.h>

#include <string>
#include <vector>

struct aiScene;

namespace UsdExport
{
struct Options
{
    std::string path;                     // UTF-8 path of the file; its extension (.usda or .usdc) selects the encoding
    char upAxis = 'Y';                    // the up axis the written geometry has ('Y' or 'Z'), declared in the stage
    double metersPerUnit = 1.0;           // declared in the stage
    aiMatrix4x4 worldTransform;           // applied above the scene's root node (turns the scene's up axis into upAxis)
};

struct Result
{
    bool success = false;
    std::string message;                  // the reason when !success
    std::vector<std::string> warnings;    // what the file could not represent
    size_t meshes = 0, triangles = 0, nodes = 0;
};

Result write(const aiScene* scene, const Options& options);
}
