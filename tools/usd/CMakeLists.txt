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
