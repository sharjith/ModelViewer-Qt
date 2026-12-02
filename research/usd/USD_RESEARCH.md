# USD / USDZ export: research note

Status: research only, written 30 November 2026. No application code. Written for step 7 of [EXPORTERS_PLAN.md](../export/EXPORTERS_PLAN.md) as an export-only proposal; the owner decided on 30 November 2026 that USD / USDZ is supported only as a format with import and export together, on the branch `feature/usd`, through the OpenUSD library (vcpkg port `usd` 26.5, which needs only `tbb` and `zlib`). The spike ([SPIKE.md](SPIKE.md), measures M1 to M9) passed and the owner said go on 1 December 2026; **section 4 was rewritten after it** (importer, exporter, integration, steps). Sections 1 to 3 (what the format needs, what the repository has) stay valid; where they speak of an own writer, section 4 governs.

Labels used: **[Obs]** read in a primary source or observed in this repository, **[Hyp]** inference or knowledge not confirmed against a source or a reader, **[Rec]** recommendation, **[Open]** needs an owner decision or a test.

## 1. Sources and their limits

Update of 2 December 2026: the authoritative documents (AOUSD Core Specification 1.1.0, MaterialX 1.39.4, the OpenUSD UsdSkel pages, Apple ShaderGraph pages) were retrieved in full and are recorded in [USD_SOURCES.md](USD_SOURCES.md), with what each settles and what is still open. The list below is the first-round reading of 30 November.

All pages are from the OpenUSD documentation site (header "Universal Scene Description 26.11 documentation"), read on 30 November 2026 through an automated page reader. A plain fetch of the long specification pages is cut off before the spec text, so the parts below were re-read with character offsets. The figures marked *(verbatim)* come from text the reader returned unsummarised; *(summary)* means only a model-made summary of that part was available.

| Source | URL | What was used |
|---|---|---|
| USDZ file format specification (page says version 1.3) | https://openusd.org/release/spec_usdz.html | packaging rules, allowed file types, default layer *(verbatim)* |
| UsdPreviewSurface specification (version 2.6 "current head") | https://openusd.org/release/spec_usdpreviewsurface.html | shader inputs, UsdUVTexture, UsdTransform2d, UsdPrimvarReader_float2, opacity *(verbatim)* |
| UsdGeomMesh, UsdGeom front page, up-axis and linear-unit groups | https://openusd.org/release/api/class_usd_geom_mesh.html and sibling pages | mesh attributes, `upAxis`, `metersPerUnit`, `orientation` *(verbatim for stage metadata; the mesh attribute list is a summary)* |
| Primvars user guide, UsdGeomSubset, UsdShadeMaterialBindingAPI, UsdGeomPointBased, UsdGeomXformOp, GfMatrix4d | https://openusd.org/release/user_guides/primvars.html and the class pages | interpolation tokens, material binding, subsets, transform convention *(verbatim except where marked)* |
| OpenUSD "Hello World" and simple-shading tutorials, FAQ, render user guide | https://openusd.org/release/tut_helloworld.html and siblings | file formats (usda / usdc), image formats *(partly summary)* |

**Not obtained:** Apple's documentation for creating USD files for Apple devices (https://developer.apple.com/documentation/realitykit/creating-usd-files-for-apple-devices). The page body is rendered by script and the reader saw only its title. Everything about what Apple's viewers accept (Quick Look, RealityKit) is therefore **[Hyp]** in this note.

**Not in the pages read:** the attribute names `primvars:st` and the type `texCoord2f` are not stated on the pages above (they are the common convention for UsdPreviewSurface texturing and the Primvar Reader example refers to them); they are **[Hyp]** until checked against a reader. The same applies to `defaultPrim` (not found on the pages read).

## 2. What the format needs

### 2.1 File kinds

- **[Obs] (summary)** A USD layer is `.usda` (UTF-8 text), `.usdc` (binary "crate") or `.usd` (either). `.usdz` is a package.
- **[Obs] (verbatim)** A `.usdz` is a "zero compression, unencrypted" zip archive. The one hard layout rule: the data of each file must begin at a multiple of **64 bytes** from the start of the package (the rationale gives 8 bytes as the minimum and 64 as the requirement). The padding goes in the zip local-header extra field. Standard zip tools cannot do this, so a package needs its own zip writer. Zip64 is not mentioned by the specification.
- **[Obs] (verbatim)** Allowed inside a package: `usda`, `usdc`, `usd`, `usdz`; images `png`, `jpeg`, `exr`, `avif`; audio `m4a`, `mp3`, `wav`. The default layer is always the first file and must be a native USD file: with one USD file at root it is that file; with several, `defaultLayer.usd` is used.
- **[Obs] (verbatim)** Asset paths inside a package should be anchored (`./texture.png`) so that they resolve only inside the package.
- **[Hyp]** Text layers (`.usda`) are allowed inside a `.usdz` by the list above. Whether Apple's Quick Look reads a `.usda` default layer as well as a `.usdc` one is not confirmed (see section 1).

### 2.2 Stage metadata

- **[Obs] (verbatim)** `upAxis` is stage metadata with the values `Y` or `Z`; the fallback is `Y`. `metersPerUnit` falls back to **0.01 (centimetres)** when not authored. Both should always be authored by an exporter. USD stipulates a right-handed coordinate system.
- **[Obs]** Unlike glTF (Y up, metres) USD can **declare** the up axis and the unit. This changes the export rule from [step 8](EXPORTERS_PLAN.md): for USD the up axis need not be rotated at all; the file can say which axis is up.

### 2.3 Geometry

- **[Obs] (summary)** A mesh needs `points`, `faceVertexCounts` and `faceVertexIndices`; polygons of any size are allowed (no triangulation needed). `subdivisionScheme` defaults to `catmullClark`; `none` gives a polygon mesh. `orientation` defaults to `rightHanded`; a negative-determinant transform flips the effective orientation.
- **[Obs] (verbatim)** `points` are `point3f[]`, `normals` `normal3f[]` (both on UsdGeomPointBased); normals "should not be authored on a subdivision mesh" (summary), so set `subdivisionScheme = "none"` when writing normals.
- **[Obs] (verbatim)** Primvar interpolation tokens: `constant`, `uniform`, `varying`, `vertex`, `faceVarying`. `faceVarying` is one value per face-vertex in `faceVertexIndices` order and is how texture seams are authored. Indexed primvars use a companion `:indices` attribute.
- **[Obs] (summary)** `displayColor` is `color3f[]` and `displayOpacity` `float[]` primvars; their fallback interpolation is `constant`.
- **[Obs] (verbatim)** Transforms: an `xformOp:transform` is a 4x4 `GfMatrix4d`; USD uses **row vectors** (`v * M`) and "the last row of a matrix contains the translation". This is the same convention as the 3MF transform, so the 3MF writer's transposition (`ThreeMfWriter::transformText`) applies unchanged.

### 2.4 Materials

- **[Obs] (verbatim)** `UsdPreviewSurface` inputs and defaults: `diffuseColor` (0.18, 0.18, 0.18), `emissiveColor` 0, `useSpecularWorkflow` 0, `specularColor` 0, `metallic` 0, `roughness` 0.5, `clearcoat` 0, `clearcoatRoughness` 0.01, `opacity` 1, `opacityMode` `transparent` (new in 2.6), `opacityThreshold` 0, `ior` 1.5, `normal` (0,0,1), `displacement` 0, `occlusion` 1. Outputs `surface` and `displacement`.
- **[Obs] (verbatim)** `UsdUVTexture`: `file` (asset), `st` (float2), `wrapS`/`wrapT` (`black`, `clamp`, `repeat`, `mirror`, `useMetadata`), `scale`/`bias` (float4; `output = textureValue * scale + bias`), `sourceColorSpace` (`raw`, `sRGB`, `auto`; `auto` treats an 8-bit 3- or 4-channel image as sRGB when there is no metadata), outputs `r g b a rgb`. A single-channel image repeats into r g b.
- **[Obs] (verbatim)** Normal maps: for 8-bit data the prose requires `scale` (2,2,2,1) and `bias` (-1,-1,-1,0) and `sourceColorSpace = "raw"`. The spec's own sample uses (2,2,2,2) and (-1,-1,-1,-1), which contradicts the prose.
- **[Obs] (verbatim)** `UsdPrimvarReader_float2`: `varname` (string; a token before version 2.3) and `fallback`, output `result`.
- **[Obs] (verbatim)** `UsdTransform2d` (added in 2.2): inputs `in`, `rotation` (degrees, counter-clockwise), `scale`, `translation`; it transforms texture coordinates, not the image. **The specification is inconsistent about the formula** (`in * scale * rotate * translation` in the prose, `in * scale * rotate + translation` in the node's doc string).
- **[Obs] (verbatim)** Opacity: `opacityThreshold` above 0 masks (a cut-out); `opacityMode` is ignored then. The spec recommends threshold 0 with mode `presence` for a translucent material that must vanish at zero opacity.
- **[Obs] (verbatim)** The specification does not oblige any renderer to implement UsdPreviewSurface; its goal is native support in the renderers that ship with USD.
- **[Obs] (verbatim)** Binding: the relationship `material:binding`, from the single-apply API schema `UsdShadeMaterialBindingAPI` (`apiSchemas = ["MaterialBindingAPI"]` on the prim). Per-face binding uses child `GeomSubset` prims with `elementType = "face"`, `familyName = "materialBind"` and an `indices` array; the family type `nonOverlapping` (the default) or `partition`, never `unrestricted`.

## 3. What this repository already has

- **[Obs]** The `aiScene` from `buildExportScene()` has everything the writers use: hierarchy with node matrices, positions, normals, UV0 (stored with V flipped, the OpenGL / OBJ convention), tangents, vertex colours, materials. `SceneMesh::getMaterial()` gives the viewer's own `Material` with the glTF-extension values.
- **[Obs]** `GltfTextureStore` dedupes images and copies PNG and JPEG byte-exact (other formats are encoded as PNG); the OBJ writer already reuses it. Image data for a package can come from it.
- **[Obs]** The writers share `ExportMeshUtil.h` (instances with world matrices, the mirror test, float formatting) and `ExportRequest` carries `metresPerSceneUnit` and `worldTransform`; the export dialog already offers Unit and Up axis, which a USD entry would use.
- **[Obs]** minizip is a dependency (used by the 3MF writer and the 3DXML reader). Its writer can pad the local-header extra field, but the offset of the file data has to be known when the header is written (see 4.3).
- **[Obs]** Assimp 6 has **no USD writer**, and nothing in this repository imports USD; a round trip through the viewer is therefore not possible today.
- **[Obs]** **Blender 4.4.3 is installed** on the owner's machine; Blender imports and exports USD natively **[Hyp]** (from general knowledge, to be confirmed on first use). Windows 3D Viewer and an Apple device are not available here.

## 4. Proposal (rewritten 1 December 2026, after the spike)

Decision of the owner, 1 December 2026: go. USD / USDZ is added as a format with **import and export together**, built on the OpenUSD library, on the branch `feature/usd`. This replaces the earlier proposal of an own text writer. Evidence: [SPIKE.md](SPIKE.md), measures M1 to M9.

### 4.1 Why the library, not an own writer [Rec]

- **[Obs]** Reading needs the library. The Pixar Kitchen Set resolves 230 layers, 425 references, 425 payloads, 350 variant sets and 425 native instances (M9); Apple's files carry variants, skeletons and MaterialX nodes (M8). An own reader would have to implement composition, and the binary `.usdc` crate format; the library does both and opened every file in the spike in 9 to 230 ms.
- **[Obs]** Writing with the library gives `.usda`, `.usdc` and a correct `.usdz` (`UsdUtilsCreateNewUsdzPackage`) without an own zip writer (M4; Blender opened the result, M5).
- **[Obs]** The cost is known: first build of the port 59 minutes (once, then cached), about 27 MB of DLLs and 0.7 MB of plug-in files, one real integration risk (the plug-in folder, 4.2). The owner accepted it.

### 4.2 Integration [Rec]

1. **Dependency.** `usd` in the application's `vcpkg.json` with no optional features (so no Python, imaging, MaterialX or OpenImageIO). Its only dependencies are `tbb` and `zlib`. The port builds the libraries dynamically only (`vcpkg_check_linkage(ONLY_DYNAMIC_LIBRARY)`), also under the static Linux triplet; **[Open]** the Linux build must be tried (RPATH, plug-in folder) because the spike ran on Windows only.
2. **Isolation from Qt.** The pxr and `tbb` headers are heavy and clash with Qt's keyword macros (`slots`, `signals`, `emit`; see the memory note on Qt keyword macros). All pxr includes stay in a few `.cpp` files of `src/Import/Usd/` and `src/Export/` that are compiled with `QT_NO_KEYWORDS`; their interfaces are plain C++ structs and `aiScene`, so no other file includes a pxr header. Compile flags from the spike: `NOMINMAX`, `/Zc:__cplusplus`, `/utf-8`, warnings 4244 4267 4305 4996 off for those files.
3. **Plug-in folder (M3).** Without `usd/plugInfo.json` and `usd/<library>/resources/plugInfo.json` next to the USD DLLs **every USD call aborts the process silently**. The build copies them after the DLLs (CMake post-build step, like the existing WebP deployment); the installer and the `.deb` ship them; and the application checks **once at start-up, before any pxr call**, that `<USD DLL folder>/usd/plugInfo.json` exists (`UsdRuntime::available()`, plain C++). If it does not, the USD entries in the Open and Save dialogs are left out and a log line says why; a damaged installation then loses USD, not the whole application.
4. **Threads.** The library uses `tbb` threads of its own. Import runs in the existing loader thread; nothing is shared with the GL thread. **[Open]** confirm no clash with the loader's own thread pool on the 9k-mesh samples.
5. **Build time on the owner's machine.** The first configure after the dependency is added builds `usd` and `tbb` (about an hour; release and debug); later builds reuse vcpkg's binary cache. The owner should schedule that, and the vcpkg compiler-tracking note applies (a compiler update rebuilds it).

### 4.3 Importer [Rec]

New folder `include/Import/Usd/` + `src/Import/Usd/` (mirrored, files named like their classes, as for 3DXML and JT): `Importer` (opens the stage, resolves it, hands over a neutral document), `SceneBuilder` (neutral document to `aiScene`, the same hand-off the 3DXML and JT builders use), `UsdRuntime` (availability check). Extensions `.usd`, `.usda`, `.usdc`, `.usdz` in the Open dialog, dispatched in `AssImpModelLoader` next to the `3dxml` branch. Warnings go through `ImportDiagnostics`.

| USD | Scene | Seen in the spike |
|---|---|---|
| `upAxis` | the document's camera up axis (Z up like the other Z-up importers; Y up like glTF); **no geometry rotation**, as for the other importers | Blender files Z; Apple Y; Kitchen Z |
| `metersPerUnit` | scene unit, so the Unit option on export works; **unauthored → the library's fallback 0.01**, logged as a note | Apple 0.01 in 9 of 11; Kitchen unauthored |
| composed stage | read through `UsdStage::Open` with instance proxies traversed; payloads loaded; variants on their default selection | Kitchen, glove, chameleon, seahorse |
| `Xform` | node with the local transform (`UsdGeomXformCache`; row vectors, transposed into Assimp's matrix as for 3MF) | all |
| `Mesh` | triangles: faces are fan-triangulated (convex) with the existing face-fallback triangulator for concave ones; `orientation = leftHanded` reverses winding | all |
| normals | authored (`vertex` or `faceVarying`) are used, expanded to per-corner where needed; **none authored → computed** (smooth by angle, as in the other importers) | Kitchen: 0 of 1,788 authored |
| `primvars:st` (indexed, `vertex` or `faceVarying`) | UV0; V convention checked on the first slice against Blender (USD `st` has its origin at the bottom left like OBJ; the scene stores the OBJ/GL convention, so **[Hyp]** no flip is needed) | all textured samples |
| `displayColor`, `displayOpacity` | material base colour when the mesh has no material; per-vertex colour when it varies | Kitchen: colour only; Stratocaster |
| `material:binding` | `UsdShadeMaterialBindingAPI::ComputeBoundMaterial` (resolves collection and inherited bindings) | Apple, Blender |
| `GeomSubset` (`materialBind`) | the mesh is split into one scene mesh per subset (same method as mesh splitting by material) | Stratocaster, hummingbird, robot |
| `UsdPreviewSurface` | the viewer's `Material`: diffuse, metallic, roughness, emissive, opacity (threshold = cut-out), ior, clearcoat, occlusion; specular workflow mapped or warned | all |
| `UsdUVTexture` + `UsdPrimvarReader_float2` (+ `UsdTransform2d`) | texture slots with transform; wrap modes; `r`/`g`/`b` channel selection (an ORM image is shared by occlusion, roughness, metallic); normal-map scale and bias handled | Blender, Apple |
| image bytes | read through the library's resolver (works inside a `.usdz`), decoded by the existing texture loader; unknown or unsupported entries (Blender's `.hdr`, M6) are ignored | Blender usdz |
| MaterialX (`ND_*`) and RealityKit nodes | not interpreted; the `UsdPreviewSurface` network beside them is used and one warning per material says so | glove, chameleon, pancakes |
| `Skeleton`, `SkelAnimation` | first release: the authored (bind or rest) points are imported as a static mesh with one warning; **the goal is to play the animation like the glTF ones** (owner, 1 December 2026), see U7 | 6 of the Apple files |
| native instances (`instanceable`) | **[Rec]** shared meshes where the metadata allows it (owner, 1 December 2026: more memory efficient): an `instanceable` prim has a prototype (`GetPrototype()`) and every instance of one prototype uses the same scene mesh data with its own node transform, through the viewer's existing instancing; instances that cannot share (different material binding or overrides on the instance) get a copy. The first slice (U2, U3) imports copies, U4 switches to sharing and is measured on the 425-instance Kitchen file | Kitchen instanced |
| `Camera`, lights, `Scope` | cameras and lights skipped with a count in the import report | Blender |
| `Points`, `BasisCurves`, subdivision | not imported in the first version; a subdivision mesh is imported as its control mesh with a warning | not in the samples |

### 4.4 Exporter [Rec]

`UsdWriter` on `UsdStage` (ids `usda`, `usdc`, `usdz`), same shape as the other own writers (`IModelWriter`, `ExportRequest`, `ExportSession`, registry routing); pxr headers stay in its translation unit.

| Scene | USD |
|---|---|
| node | `Xform` with `xformOp:transform`; `defaultPrim` set |
| mesh | `Mesh` with `points`, `faceVertexCounts`, `faceVertexIndices`, `subdivisionScheme = "none"`, **`normals`** (without them Blender smooths over shared corners, M5; split vertices at hard edges as the other writers do) |
| UV0 | `texCoord2f[] primvars:st`, `vertex` interpolation, same convention as the importer (the round trip tests it) |
| vertex colours | `primvars:displayColor` and `displayOpacity` |
| material | `Material` + `UsdPreviewSurface`, bound with `UsdShadeMaterialBindingAPI`; per-face materials by `GeomSubset` |
| texture | `UsdUVTexture` + `UsdPrimvarReader_float2` (+ `UsdTransform2d`); ORM image feeds `occlusion`/`roughness`/`metallic` from r/g/b; normal map scale 2, bias -1, `raw`; colour `sRGB`, data `raw`; images written byte-exact PNG or JPEG through `GltfTextureStore` |
| shared mesh | prototype plus `references`/`instanceable` (later step) |
| lines, points, lights, cameras, animation | left out with a warning |
| stage | `upAxis` and `metersPerUnit` always authored (the dialog's Unit and Up axis choices work as for the other formats; default Up axis "as in the scene") |

**USDZ.** The writer writes the layer and the images to a temporary folder and packs them with `UsdUtilsCreateNewUsdzPackage` (stored, 64-byte alignment, layer first, M4); only the types the specification allows go in (`png`, `jpeg`; not Blender's `.hdr`, M6). The checker [usdz_check.py](../../tools/usd/usdz_check.py) stays as the independent check.

### 4.5 Test plan [Rec]

- **Files (all local, never committed):** the Blender files from the spike (cube, `from-blender` in three formats, the 1.5-million-triangle Khronos conversion), the eleven Apple samples in `out/usd-samples/apple/`, Pixar's Kitchen Set in `out/usd-samples/pixar/` (licence: personal non-commercial testing; kept out of the repository). Neutral IDs in tracked documents, the ID-to-path table in the local manifest.
- **Import checks per file:** the `usd_spike info` census is the reference (meshes, triangles, materials, instances); the application's import report must agree, and the warnings must name what was skipped. Visual comparison against Blender for orientation, unit, colours and textures.
- **Export checks:** `usdz_check.py` on every `.usdz`; `usd_spike info` on every output; open in Blender 4.4.3; round trip (export, import in the viewer, compare counts and look); the existing export cases (helmet, K28 vertex colours, K30 primitive modes, K02 materials, Z-up CAD part, large assembly) as for the other formats.
- **Robustness:** a start-up without the plug-in folder (the formats must disappear, the application must run); a damaged `.usdz`; a file with an unresolvable reference (must import the rest with a warning).
- **Performance:** import time and memory on the 1.5-million-triangle file and the Kitchen Set; export time on the large assembly with the usual `[ExportProfile]` lines.

### 4.6 Steps [Rec]

Each step ends at a build and test gate for the owner (AGENTS.md); no step starts before the previous one is confirmed.

| Step | Content | Gate |
|---|---|---|
| U1 | `usd` in `vcpkg.json`, CMake integration (include and link, plug-in folder deployment, `QT_NO_KEYWORDS` isolation), `UsdRuntime::available()`; no user-visible feature | the owner's full build (first one builds the port, about 1 h) and a start-up with and without the plug-in folder |
| U2 | Importer: stage metadata, hierarchy, meshes, normals, units, up axis, `displayColor`; Open dialog entries | Blender files, Kitchen Set, Apple geometry |
| U3 | Importer: materials, textures, `GeomSubset`, packages, diagnostics | Apple and Blender textured files |
| U4 | Importer: shared-mesh instancing, skeleton rest pose handling, large-file performance and memory | Kitchen instanced, the 1.5-million-triangle file |
| U5 | Exporter: `usda`, `usdc` (geometry, normals, UVs, colours, units, up axis), dialog entries | Blender and `usd_spike info` |
| U6 | Exporter: materials, textures, `usdz` packaging, validator | the helmet, K02, round trip |
| U7 | Animation: `UsdSkel` skinning and `SkelAnimation` (and transform time samples) mapped to the viewer's existing glTF animation and skin support, so the Apple characters play like the glTF ones; export of animation follows once import works | the Apple animated files against the glTF behaviour |
| U8 | Installer and `.deb` packaging of the DLLs and the plug-in folder; Linux build | clean installation on Windows; a Linux build |
| U9 | Test sheet, user documentation, release notes, plan update | final run |
| later | lights and cameras, MaterialX, `Points` and curves | separate decisions |

## 5. Decisions and open questions

Owner, 1 December 2026: "use your defaults for now", with two additions.

1. **[Decided, default]** Linux: the `.deb` bundles the OpenUSD libraries and the plug-in folder. Revisit when U8 is done if a system package turns out to be practical.
2. **[Decided]** Instancing: shared meshes where the USD metadata allows it (more memory efficient), copies otherwise. Import slices U2 and U3 use copies; U4 introduces the sharing (see 4.3).
3. **[Decided]** Animation: shown eventually like the glTF animations. The first release imports the rest pose with a warning; U7 adds playback through the viewer's existing glTF animation and skin support.
4. **[Decided, default]** Default Up axis for USD export: "as in the scene" (USD can declare it).
5. **[Closed]** Size of 27 MB accepted; go on the OpenUSD library; import and export together.
6. **[Open]** Whether the existing animation system can take `UsdSkel` data as it is (joint hierarchy, bind transforms, skin weights per point, time samples) or needs an intermediate form: to be answered by reading the glTF animation code at the start of U7, not now. **Answered on 2 December 2026:** yes, through `aiBone` and `aiAnimation` (the generic path of the loader); see [USD_PLAN.md](USD_PLAN.md) step U7.

## 6. Regenerating the evidence

Everything measured is in [SPIKE.md](SPIKE.md) with the commands (section 4 there). To rebuild the spike and reread a file:

```powershell
cmake -S tools/usd -B out/usd-spike -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_TOOLCHAIN_FILE="$PWD/vcpkg/scripts/buildsystems/vcpkg.cmake"
```

```powershell
cmake --build out/usd-spike
```

```powershell
out/usd-spike/usd_spike.exe info <file.usd|usda|usdc|usdz>
```

The repository facts in section 3 can be re-checked with:

```powershell
git grep -n "ExportMeshUtil" -- include src
git grep -n "metresPerSceneUnit\|worldTransform" -- include/Export/IModelWriter.h
```
