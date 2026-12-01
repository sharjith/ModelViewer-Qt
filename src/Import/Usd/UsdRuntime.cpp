// OpenUSD run-time check. No Qt headers in this file (pxr and Qt keyword macros clash), see UsdRuntime.h.

#include "Usd/UsdRuntime.h"

#if MV_HAVE_USD
#include <pxr/pxr.h>
#include <pxr/base/gf/vec3f.h>
#include <pxr/base/vt/array.h>
#include <pxr/usd/sdf/path.h>
#include <pxr/usd/usd/stage.h>
#include <pxr/usd/usdGeom/mesh.h>
#include <pxr/usd/usdGeom/metrics.h>
#include <pxr/usd/usdGeom/tokens.h>
#include <pxr/usd/usdGeom/xform.h>
#endif

#include <filesystem>
#include <mutex>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <unistd.h>
#endif

namespace UsdRuntime
{
namespace
{
namespace fs = std::filesystem;

fs::path executableFolder()
{
#if defined(_WIN32)
    wchar_t buffer[MAX_PATH * 4] = {};
    const DWORD length = GetModuleFileNameW(nullptr, buffer, static_cast<DWORD>(sizeof(buffer) / sizeof(buffer[0])));
    if (length == 0)
        return {};
    return fs::path(std::wstring(buffer, length)).parent_path();
#else
    std::error_code error;
    const fs::path self = fs::read_symlink("/proc/self/exe", error);
    return error ? fs::path() : self.parent_path();
#endif
}

struct Probe
{
    bool found = false;
    fs::path folder;
    std::string reason;
};

const Probe& probe()
{
    static Probe result;
    static std::once_flag once;
    std::call_once(once, [] {
#if !MV_HAVE_USD
        result.reason = "this build was made without OpenUSD";
#else
        const fs::path exeFolder = executableFolder();
        if (exeFolder.empty())
        {
            result.reason = "the folder of the executable could not be determined";
            return;
        }
        // Windows and a Linux build tree: next to the executable (where the DLLs / shared libraries are). A Linux installation keeps the
        // libraries in ../lib, so its plug-in folder is ../lib/usd.
        const fs::path candidates[] = { exeFolder / "usd", exeFolder.parent_path() / "lib" / "usd" };
        for (const fs::path& candidate : candidates)
        {
            std::error_code error;
            if (fs::exists(candidate / "plugInfo.json", error))
            {
                result.found = true;
                result.folder = candidate;
                return;
            }
        }
        result.folder = candidates[0];
        result.reason = "the plug-in file " + (candidates[0] / "plugInfo.json").string() + " was not found";
#endif
    });
    return result;
}
}

bool compiledIn()
{
#if MV_HAVE_USD
    return true;
#else
    return false;
#endif
}

bool available()
{
    return probe().found;
}

std::string pluginFolder()
{
    return probe().folder.string();
}

std::string unavailableReason()
{
    return probe().found ? std::string() : probe().reason;
}

std::string statusLine()
{
#if MV_HAVE_USD
    if (available())
        return "[USD] OpenUSD " + std::to_string(PXR_MINOR_VERSION) + "." + std::to_string(PXR_PATCH_VERSION) + " available, plug-ins in " + pluginFolder();
    return "[USD] disabled: " + unavailableReason();
#else
    return "[USD] disabled: " + unavailableReason();
#endif
}

std::string selfTest()
{
#if MV_HAVE_USD
    if (!available())
        return "not available: " + unavailableReason();
    PXR_NAMESPACE_USING_DIRECTIVE
    UsdStageRefPtr stage = UsdStage::CreateInMemory();
    if (!stage)
        return "UsdStage::CreateInMemory returned no stage";
    UsdGeomSetStageUpAxis(stage, UsdGeomTokens->y);
    UsdGeomSetStageMetersPerUnit(stage, 1.0);
    const UsdGeomXform root = UsdGeomXform::Define(stage, SdfPath("/Root"));
    stage->SetDefaultPrim(root.GetPrim());
    const UsdGeomMesh mesh = UsdGeomMesh::Define(stage, SdfPath("/Root/Triangle"));
    mesh.GetPointsAttr().Set(VtVec3fArray{ GfVec3f(0, 0, 0), GfVec3f(1, 0, 0), GfVec3f(0, 1, 0) });
    mesh.GetFaceVertexCountsAttr().Set(VtIntArray{ 3 });
    mesh.GetFaceVertexIndicesAttr().Set(VtIntArray{ 0, 1, 2 });

    VtVec3fArray points;
    if (!mesh.GetPointsAttr().Get(&points) || points.size() != 3)
        return "the mesh points were not read back";
    if (UsdGeomGetStageUpAxis(stage) != UsdGeomTokens->y)
        return "the up axis was not read back";
    if (UsdGeomGetStageMetersPerUnit(stage) != 1.0)
        return "the unit was not read back";
    return std::string();
#else
    return "this build was made without OpenUSD";
#endif
}
}
