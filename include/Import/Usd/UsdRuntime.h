#pragma once

// The OpenUSD run-time check (research/usd/USD_RESEARCH.md, section 4.2).
//
// OpenUSD finds its plug-ins in a "usd" folder next to its DLLs / shared libraries. When that folder is missing, every call into the
// library aborts the process silently (spike measure M3), so nothing may touch OpenUSD before available() has said yes. This header is
// plain C++ on purpose: no Qt and no pxr include, so any file can use it.
//
// MV_HAVE_USD is defined by CMake when the build found the OpenUSD package (the vcpkg port "usd").

#include <string>

namespace UsdRuntime
{
// True when this build was compiled with OpenUSD (MV_HAVE_USD).
bool compiledIn();

// True when OpenUSD is compiled in AND its plug-in folder was found next to the executable. Cheap (a file check, cached); never calls pxr.
bool available();

// The folder checked, and why available() is false (empty when it is true).
std::string pluginFolder();
std::string unavailableReason();

// One line for the log, e.g. "[USD] OpenUSD 0.26.5, plug-ins in <folder>" or "[USD] disabled: <reason>".
std::string statusLine();

// Opens an in-memory stage, authors a cube and reads it back. Returns an empty string on success, otherwise what failed.
// Only call it after available() returned true. Used by MODELVIEWER_USD_SELFTEST=1 and by the tests.
std::string selfTest();
}
