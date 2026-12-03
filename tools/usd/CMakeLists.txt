# OpenUSD spike: a command-line tool that reads a USD / USDA / USDC / USDZ file and writes a small USDZ, to measure what linking OpenUSD
# (vcpkg port "usd") costs and whether it does what the viewer would need. Not part of the application build; see research/usd/SPIKE.md.
cmake_minimum_required(VERSION 3.21)
project(usd_spike LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

find_package(pxr CONFIG REQUIRED)

add_executable(usd_spike usd_spike.cpp ../../src/Import/Usd/MaterialXBake.cpp ../../src/ThirdParty/stb_image.cpp)
target_include_directories(usd_spike PRIVATE ../../include ../../include/Import ../../vcpkg_installed/x64-windows/include)
target_compile_definitions(usd_spike PRIVATE NOMINMAX)
if(MSVC)
    target_compile_options(usd_spike PRIVATE /utf-8 /Zc:__cplusplus /wd4244 /wd4267 /wd4305 /wd4996)
endif()
# The USD libraries the spike uses (the names are the targets the pxr package exports).
target_link_libraries(usd_spike PRIVATE ar arch gf js kind pcp plug sdf tf trace usd usdGeom usdShade usdSkel usdUtils vt work)

# import_check: runs the viewer's USD importer (Qt-free) outside the viewer and checks the scene it builds (bind-pose skinning property).
# assimp: headers and import library come from the application's own vcpkg_installed folder (this project has no assimp of its own).
add_executable(import_check import_check.cpp ../../src/Import/Usd/Importer.cpp ../../src/Import/Usd/ColorSpace.cpp ../../src/Import/Usd/MaterialXBake.cpp
    ../../src/Import/Usd/UsdRuntime.cpp ../../src/ThirdParty/stb_image.cpp)
target_include_directories(import_check PRIVATE ../../include ../../include/Import ../../vcpkg_installed/x64-windows/include)
target_compile_definitions(import_check PRIVATE NOMINMAX MV_HAVE_USD=1)
if(MSVC)
    target_compile_options(import_check PRIVATE /utf-8 /Zc:__cplusplus /wd4244 /wd4267 /wd4305 /wd4996)
endif()
target_link_libraries(import_check PRIVATE ar arch gf js kind pcp plug sdf tf trace usd usdGeom usdShade usdSkel usdUtils vt work
    ${CMAKE_CURRENT_SOURCE_DIR}/../../vcpkg_installed/x64-windows/lib/assimp-vc145-mt.lib)

# export_check: round trip through the importer and the exporter (UsdStageWriter, Qt-free), then a comparison of the two scenes.
add_executable(export_check export_check.cpp ../../src/Import/Usd/Importer.cpp ../../src/Import/Usd/ColorSpace.cpp ../../src/Import/Usd/MaterialXBake.cpp
    ../../src/Import/Usd/UsdRuntime.cpp ../../src/Export/UsdStageWriter.cpp ../../src/ThirdParty/stb_image.cpp)
target_include_directories(export_check PRIVATE ../../include ../../include/Export ../../include/Import ../../vcpkg_installed/x64-windows/include)
target_compile_definitions(export_check PRIVATE NOMINMAX MV_HAVE_USD=1)
if(MSVC)
    target_compile_options(export_check PRIVATE /utf-8 /Zc:__cplusplus /wd4244 /wd4267 /wd4305 /wd4996)
endif()
target_link_libraries(export_check PRIVATE ar arch gf js kind pcp plug sdf tf trace usd usdGeom usdShade usdSkel usdUtils vt work
    ${CMAKE_CURRENT_SOURCE_DIR}/../../vcpkg_installed/x64-windows/lib/assimp-vc145-mt.lib)
