# USD / USDZ export: research note

Status: research only, written 30 November 2026. No application code. Written for step 7 of [EXPORTERS_PLAN.md](../export/EXPORTERS_PLAN.md) as an export-only proposal; **section 4 is superseded**: the owner decided the same day that USD / USDZ is supported only as a format with import and export together, on the branch `feature/usd`, and that the OpenUSD library (vcpkg port `usd` 26.5, which needs only `tbb` and `zlib`) is the route to evaluate first. Sections 1 to 3 (what the format needs, what the repository has) stay valid. The evaluation is in [SPIKE.md](SPIKE.md); section 4 is rewritten after it.

Labels used: **[Obs]** read in a primary source or observed in this repository, **[Hyp]** inference or knowledge not confirmed against a source or a reader, **[Rec]** recommendation, **[Open]** needs an owner decision or a test.

## 1. Sources and their limits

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

## 4. Proposal

### 4.1 Scope [Rec]

An own **USDA writer** (text) plus **USDZ packaging**, in the same shape as the other own writers (`UsdWriter`, ids `usda` and `usdz`). No binary `.usdc` writer: the crate format is a compressed binary structure that is not documented on the pages read and would need either a re-implementation or the OpenUSD library; neither pays off while text layers are allowed in a package. Linking OpenUSD itself is not recommended: it is a very large dependency for a viewer that needs one output path.

### 4.2 Mapping [Rec]

| Scene | USD |
|---|---|
| node | `Xform` with `xformOp:transform` (row-vector matrix, translation in the last row) |
| mesh | `Mesh` with `points`, `faceVertexCounts`, `faceVertexIndices`, `subdivisionScheme = "none"`, `normals` (vertex interpolation) |
| UV0 | `texCoord2f[] primvars:st` with `vertex` interpolation, V as stored (OpenGL convention) **[Hyp]**, checked against a reader |
| vertex colours | `color3f[] primvars:displayColor` and `float[] primvars:displayOpacity` |
| material | `Material` with a `UsdPreviewSurface` shader, bound with `material:binding` |
| texture | `UsdUVTexture` + `UsdPrimvarReader_float2` (+ `UsdTransform2d` for a texture transform); a glTF occlusion-roughness-metallic image feeds `occlusion` from `r`, `roughness` from `g`, `metallic` from `b`; the normal map gets scale 2, bias -1, `raw`; colour images `sRGB`, data images `raw` |
| mesh used by several nodes | one prototype `Mesh`, the uses refer to it (`references`, `instanceable`) **[Hyp]**, measured on the large assembly sample |
| lines, points | left out with a warning, as in STL, PLY and 3MF |

Not in the first version: lights (UsdLux), cameras, animation (UsdSkel and time samples), morph targets, variants. They are separate follow-ups.

### 4.3 USDZ packaging [Rec]

A small own zip writer in the writer's translation unit (about 100 lines): stored entries, CRC-32 (zlib is available), each file's data aligned to 64 bytes by padding in the local-header extra field, the default layer first, textures after it. This is simpler and safer than coaxing minizip to a known offset. Classic zip only; a file over 4 GB (not realistic for this viewer) is refused with a message. **[Hyp]** the extra-field padding technique is the one the specification's rationale describes ("padding in the local-header variable-length field"); a reader other than OpenUSD's must accept it.

### 4.4 Unit and up axis [Rec]

Declare them instead of converting: `upAxis` from the document's camera up axis (what you see as upright) and `metersPerUnit` from the scene unit when known, and 1.0 with a warning when not (the unauthored fallback would be centimetres). The dialog's Unit and Up axis choices still work: choosing a unit converts the coordinates and declares that unit; choosing Y or Z turns the scene about X (the existing `worldTransform`) and declares that axis. Default entry for USD: "as in the scene" for the axis.

### 4.5 Test plan [Rec]

- Structure: a script that checks a `.usda` and a `.usdz` (zip entry offsets all multiples of 64, first entry a USD layer, no compression, texture paths anchored and present, prim paths unique, `faceVertexCounts` sum equals the index count, indices in range). It would be `tools/export/usd_check.py`.
- Readers: **Blender 4.4.3** (installed) is the first; a second reader is open, see 5.
- Cases: the helmet (PBR textures, occlusion-roughness-metallic packing), K28 vertex colours, K30 primitive modes, K02 many materials, a Z-up CAD part (up-axis declaration), the large assembly (size and time).

### 4.6 Steps [Rec]

7a USDA writer: hierarchy, meshes, units, up axis, vertex colours; 7b materials and textures; 7c USDZ packaging and the validator; 7d instancing; 7e lights, cameras and animation as separate follow-ups if wanted.

## 5. Open questions for the owner

1. **[Open]** Is a text-only writer (no `.usdc`) acceptable? The main risk is a viewer that accepts only a binary default layer inside `.usdz`; Apple's behaviour could not be checked (section 1).
2. **[Open]** Which second reader can be used for the round-trip check? Blender 4.4.3 is available. Options: Apple Quick Look on a Mac or iPhone, if the owner has one; the OpenUSD tools (`usdview`, `usdchecker`) from the `usd-core` Python wheel (a download of roughly a hundred megabytes, which needs the owner's explicit yes); or a USD importer in the viewer itself (not planned).
3. **[Open]** Scope of the first version: geometry, materials and textures only (the proposal), or lights, cameras and animation too?
4. **[Open]** Should the Up axis default for USD be "as in the scene" (declare it, the proposal) or follow the rule of the other formats (Y up)?

## 6. Regenerating the evidence

The page text was fetched on 30 November 2026 from the URLs in section 1 (no local copies are kept in the repository). The repository facts in section 3 can be re-checked with:

```powershell
git grep -n "ExportMeshUtil" -- include src
git grep -n "metresPerSceneUnit\|worldTransform" -- include/Export/IModelWriter.h
```
