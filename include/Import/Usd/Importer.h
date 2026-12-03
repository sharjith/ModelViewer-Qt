#pragma once

// USD / USDA / USDC / USDZ importer (research/usd/USD_RESEARCH.md, section 4.3). Reads the composed stage with OpenUSD and builds an
// aiScene the viewer adopts like the JT and 3DXML scenes.
//
// Plain C++ on purpose: no Qt, no pxr include (pxr and the Qt keyword macros clash, see UsdRuntime.h), so the loader can include it.
// Only call read() after UsdRuntime::available() said yes.

#include <assimp/scene.h>

#include <functional>
#include <map>
#include <memory>
#include <string>
#include <unordered_set>
#include <vector>

namespace UsdImport
{
struct Options
{
    std::function<bool()> cancelled;    // polled between prims; true stops the import (read() then throws)
    std::function<void(int)> progress;  // per-mille of the whole import, roughly
    size_t maxVariantMeshes = 4000;     // meshes built for variants that replace or add geometry (step V2b); further ones are left out and reported
};

struct ImportResult
{
    std::unique_ptr<aiScene> scene;
    std::unordered_set<const aiNode*> hiddenNodes; // nodes the file marks invisible
    std::vector<std::string> warnings;             // notes and warnings for the import report (UTF-8)
    char upAxis = 'Y';                             // the stage's up axis: 'Y' or 'Z'. The geometry is not rotated.
    double metersPerUnit = 0.01;                   // the stage's metersPerUnit (0.01 when the file does not author it)
    bool unitAuthored = false;                     // whether the file authors metersPerUnit

    // Material variant sets (step V1): variant sets that change nothing but material bindings. variantNames is the flat list the viewer's
    // variant panel shows; variantMaterialsByMesh gives, per scene mesh, which scene material each variant (index into variantNames) uses.
    std::vector<std::string> variantNames;
    std::map<unsigned, std::map<unsigned, std::vector<int>>> variantMaterialsByMesh;

    // Variant sets as the panel shows them (step V2a): each set owns a contiguous range of variantNames and is chosen on its own.
    // A subset set (levels of detail, parts that come and go) also lists, per variant (index into variantNames), the scene meshes that
    // variant hides and the ones it shows compared with the file's own selection.
    struct VariantSetInfo
    {
        std::string label;   // "<holder> (<set>)"
        int first = 0;       // first index into variantNames
        int count = 0;
        int selected = -1;   // the variant (index within the set) the file itself selects; -1 when it selects none
    };
    std::vector<VariantSetInfo> variantSets;
    std::map<int, std::vector<unsigned>> variantHiddenMeshes;
    std::map<int, std::vector<unsigned>> variantShownMeshes;
};

class Importer
{
public:
    // Throws std::runtime_error when the file cannot be opened or holds nothing that can be shown, or when the import is cancelled.
    static ImportResult read(const std::string& utf8Path, const Options& options = {});
};
}
