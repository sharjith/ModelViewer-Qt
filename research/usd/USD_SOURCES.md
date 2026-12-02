# USD / MaterialX: authoritative sources and verification record

Status: written 2 December 2026 on the owner's authorisation of the same day ("find and refer to the most authentic and authoritative documents and keep it as the research records"). Records what was retrieved, how far each source was read, what it settles for the importer and exporter on `feature/usd`, and what is still open. Observations and hypotheses are kept apart; nothing here is owner acceptance.

Labels: **[Obs]** read in the named source, **[Hyp]** not confirmed against a source, **[Open]** needs a source or a decision.

## 1. Handling

- The documents are third-party material. They are kept local in the ignored folder `out/usd-spec/` and are never added to Git; this file is the tracked record.
- Regenerate the copies and the hash manifest (URL, bytes, SHA-256, repository commits) with:

  ```powershell
  powershell -ExecutionPolicy Bypass -File tools/usd/fetch_spec_sources.ps1
  ```

  The manifest is written to `out/usd-spec/MANIFEST.txt`; `-HashOnly` rewrites it without downloading. Pages on live sites change: a later retrieval can differ from the hashes of 2 December 2026.
- Licences: the AOUSD specification carries its own copyright licence agreement (section "Copyright License Agreement" of the document); the MaterialX documents are from an Apache-2.0 repository; the OpenUSD documentation is from the OpenUSD project; the Apple pages are Apple's. All were read for implementation facts only; no text is reproduced here beyond short facts and names.

## 2. Source register

Tiers: **N** normative specification, **R** reference-implementation documentation or source, **V** vendor documentation, **H** historical design document.

| ID | Tier | Source | Version / commit | Read |
|---|---|---|---|---|
| A1 | N | AOUSD USD Core Specification, markdown and PDF, repository `aousd/specifications-public` | Core 1.1.0 (released 2026-08-13), commit `83e25ac`; 1.0.1 also present | Scope, changelog, value resolution (time samples, interpolation), glossary headings read; composition, stage population, file formats **retrieved, not read** |
| A2 | N | AOUSD core spec supplemental (compliance, composition, data types, file formats), `aousd/core-spec-supplemental-public` | commit `1a4adb2` (2026-06-03) | **Retrieved, not read** |
| M1 | N | MaterialX Standard Nodes (markdown) | tag v1.39.4 | Nodes used by the importer read in full |
| M2 | N | MaterialX Specification and PBR Specification (markdown) | tag v1.39.4 | **Retrieved, not read** |
| M3 | R | MaterialX reference `stdlib_defs.mtlx` and `mx_hsv.glsl` | tag v1.39.4 | `mx_hsv.glsl` read in full; `stdlib_defs.mtlx` retrieved, not read |
| O1 | N | OpenUSD USDZ file format specification | page "1.3" (as in [USD_RESEARCH.md](USD_RESEARCH.md)) | Read on 30 November, copy retrieved again |
| O2 | N | OpenUSD UsdPreviewSurface specification | page "2.6" | Read on 30 November, copy retrieved again |
| O3 | R | OpenUSD UsdSkel documentation: schema overview, introduction, API introduction, object model | `openusd.org/release` pages (version header not recorded) | Schema overview and object model read for skinning, joints, bind and rest transforms; API introduction retrieved, not read |
| O4 | H | "Skinning Schemas for USD" design document (`SkinningOM.md.html`) | undated | Read; see finding F6 on where it disagrees with O3 |
| O5 | R | OpenUSD UsdShade and UsdMtlx front pages, glossary, tutorials index | `openusd.org/release` | **Retrieved, not read** |
| O6 | R | `schema.usda` of usdGeom, usdShade, usdSkel, usdLux in the OpenUSD source the application links | OpenUSD 26.5 (vcpkg port), in `vcpkg/buildtrees/usd/src` | Hashes in the manifest; usdSkel read earlier through the library headers |
| P1 | V | Apple "OpenUSD schemas for AR", "Validating USD files", ShaderGraph RealityKit node index, "Unlit Surface (RealityKit)" | pages of 2 December 2026 | Unlit Surface and the node index read; the other two skimmed |

Scope finding **[Obs]** (A1, "Core Scope" and "Domain Specific Specifications"): the Core Specification covers data types, the document model, composition, value resolution, stage population, file formats, colour and collections. It states that geometry, materials and physics are not covered and are left to later domain specifications. The repository `specifications-public` held only the Core specification on 2 December 2026. For UsdGeom, UsdSkel and UsdShade the authority is therefore the OpenUSD documentation (O3, O5) together with the `schema.usda` files and the behaviour of the linked library (O6), not a normative standard.

## 3. Findings

### F1. MaterialX evaluator against the standard (`MaterialXBake`)

Checked against M1 and M3 on 2 December 2026:

| Node | Source statement | Evaluator |
|---|---|---|
| `image` | a float image returns the red channel; a colour3 image the RGB channels; origin lower-left | matches (float = red); all images are sampled by the same relative position, so the orientation convention cancels |
| `image` address modes | default `periodic` | not applied; the files read set `clamp` and the sampling stays inside the image |
| `mix` | `fg*m + bg*(1-m)`, defaults 0 | matches |
| `add`, `multiply`, `power`, `clamp` | defaults: multiply `in2` 1, power `in2` 1, clamp low 0 and high 1 | matches |
| `rgbtohsv`, `hsvtorgb` | H and S in 0 to 1, not affected by colour space; algorithm in `mx_hsv.glsl` | algorithm matches line by line |
| `saturate` | linear interpolation between the luminance and the colour; default `lumacoeffs` are the ACEScg values (0.272287, 0.6740818, 0.0536895) when no colour space is known | matches; **[Open]** the working colour space of the Apple files is not stated, so the ACEScg weights are an assumption |
| `separate3`, `combine3`, `dot` | as documented | matches |

Not covered by the standard and therefore assumptions **[Hyp]**: `ND_convert_float_half` and the `ND_realitykit_*` nodes are Apple's (P1). `Environment Radiance (RealityKit)` is documented as the diffuse and specular radiance of the environment (a lighting term) and `Blurred Background (RealityKit)` as a sample of the blurred background. The evaluator takes the radiance as black and the background as white. In the Camo material the background term multiplies the albedo, so the intended look depends on what is behind the object; no fixed texture reproduces it. Colour spaces named on image files (`srgb_texture`, `srgb_displayp3`) are read as sRGB; the Display P3 primaries are not converted **[Open]**.

### F2. Unlit surface (P1)

**[Obs]** `Unlit Surface (RealityKit)` has the inputs Color (colour3), Opacity, Opacity Threshold, Apply Post Process Tone Map and Has Premultiplied Alpha, and one output. The importer reads Color; opacity, threshold and tone mapping of that node are not carried over **[Open]**.

### F3. Time-varying data (A1)

**[Obs]** A value query considers time samples first, then splines, then value clips; time samples win when both exist. Without an interpolation flag at the stage the default is linear. Core 1.1.0 added animation splines (tangents, non-monotonic curves), the automatic scaling of `timeCodesPerSecond` across a layer stack, and the behaviour of time-sample queries outside the first and last sample. Reference and sublayer offsets and scales retime the samples. **Consequence for U7:** the importer must read animated values through the library (`Get(time)` and the time-sample APIs), not decode time samples itself, so that splines, clips, retiming and `timeCodesPerSecond` are honoured. The survey of the Apple samples found time samples only **[Obs]**; splines and clips are untested.

### F4. Skeletons and skinning (O3)

**[Obs]** from the UsdSkel schema overview and object model:
- `bindTransforms` are world-space joint transforms at bind time; `restTransforms` are local-space and are the fallback for joints an animation does not override; both follow the order of the skeleton's `joints`.
- Joints must be ordered parent before child.
- `primvars:skel:geomBindTransform` is the world-space transform of the skinned primitive at bind time; the points are transformed by it before skinning. Absent, it is the identity.
- `primvars:skel:jointIndices` and `jointWeights` carry `elementSize` influences per point; constant interpolation is allowed for rigid parts; the primvars inherit down the namespace.
- When a primitive authors `skel:joints`, its `jointIndices` index that list, otherwise the skeleton's `joints`. This matches the survey (indices into a per-mesh subset).
- An animation's `joints` relationship names the joints it drives, and may name only some of them (a sparse animation); the packed arrays follow that order. The animation prim is also an Xformable and can carry a root transform.

Consequences for U7b and U7c: honour sparse animations and the animation's own root transform; resolve mesh joint subsets through `skel:joints`; the 128-joint and 4-influence limits of the viewer remain the open items from the survey.

### F5. Where sources disagree

The design document O4 describes `geomBindTransform` as "the inverse of the transformation that positions the gprim into the skeleton space". The current schema overview O3 describes it as the world-space transform at bind time, applied to the points before skinning. **[Obs]** The two cannot both be applied literally; the importer should follow O3 and the library's `UsdSkelBindingAPI` and `UsdSkelSkinningQuery`, and check the result on a sample (the chameleon and the drummer) **[Open]**.

### F6. Apple additions (P1)

**[Obs]** Apple describes AR schemas (anchoring, reference image, text, behaviours, actions and triggers) and the metadata `autoPlay` and `playbackMode` as "preliminary" additions. None of it is geometry or material data; the importer ignores it. The page on validating USD files states that renderers support MaterialX nodes to different degrees. **[Hyp]** Apple's other nodes (Blurred Background, Environment Radiance) behave as their one-line descriptions say; the pages do not give formulas.

### F7. Colour spaces (A1, chapter Color)

**[Obs]** The default colour space is Linear Rec.709. Canonical tokens include `srgb_rec709_scene` (sRGB-encoded Rec.709), `srgb_p3d65_scene` ("Display P3": the same as linear P3-D65 but sRGB-encoded), `lin_rec709_scene`, `lin_ap1_scene` (ACEScg), and `data` (not colour; the legacy `raw` means the same). A colour-typed attribute or asset path resolves its colour space from the attribute's own `colorSpace` metadata, then a `ColorSpaceAPI` on its prim or an ancestor, else the default. Colour is conditionally mandatory: an implementation that meets colour data must follow these rules. **Consequence:** the importer reads texture colour spaces only as sRGB or raw; `srgb_p3d65_scene` and the other gamuts are treated as sRGB (F1), and the exporter writes sRGB only. A P3 or ACEScg texture would be shown with shifted colours **[Open]**.

### F8. USDZ package rules in the core specification (A1, "Package")

**[Obs]** A package must be stored without compression and without encryption, must be a 32-bit ZIP (not Zip64), must begin with the root layer as the first entry in the central directory and in the file, must align every file header to 64 bytes, and must end with the End of Central Directory record with no comment and nothing after it. Recommended content: usd, usda, usdc; png, jpg, jpeg, exr, avif; m4a, mp3, wav. Readers are not required to validate and may accept out-of-spec packages; writers must follow the rules. **Consequence:** the 32-bit limit means a package over 4 GB cannot be written; the exporter must fail with a message and the checker `tools/usd/usdz_check.py` should test the comment length and the end-of-file position as well **[Open]**.

### F9. Stage population, payloads and lazy loading (A1)

**[Obs]** Stage population takes a root layer and an optional **population mask** (a set of absolute paths; ancestors are populated as well) and a **payload-load flag**; payload arcs are ignored when the flag says so. The specification explicitly leaves the population strategy to the implementation, naming "lazy populate" as one option. Prims with `active = false` are not populated below them. Instanceable prims share one composed subtree. **[Hyp]** In the OpenUSD library this is `UsdStage::InitialLoadSet` (`LoadAll` or `LoadNone`), `UsdStage::Load` and `Unload` per path, and `UsdStagePopulationMask`; the names are from knowledge of the library and must be checked against the linked headers before use. **Consequence:** USD already provides the mechanism for on-demand loading of large assemblies (the Pixar Kitchen set has 425 payloads), the natural foundation for the lazy assembly loading the owner asked about; see [USD_PLAN.md](USD_PLAN.md).

### F10. Variants (A1, composition)

**[Obs]** The selection for a variant set is the strongest `variantSelection` opinion that names the set; a variant set with no selection contributes nothing; a selection decided in one layer stack must be used for the same set in other layer stacks; variants are evaluated after all other arcs; variants do not remap namespace. Strength order: Local, Inherits, Variants, Relocates, References, Payloads, Specializes (LIVERPS). **Consequence:** switching a variant in memory (as `collectMaterialVariants` does through the session layer) changes the composed result in exactly the way a viewer user would expect; opinions on a variant set can come from several layers, so the importer must always use the library's `GetVariantSelection` and never read one layer.

### F11. Value resolution and animation data (A1)

**[Obs]** For a queried time an attribute consults, per layer from strongest, `timeSamples`, then `spline`, then `default`, then value clips; a blocked value hides weaker opinions and yields the fallback; fallback values need the schema to be registered. Time samples interpolate linearly by default, or held, per the stage; matrices are interpolated element by element (not decomposed), quaternions by slerp; after the last sample the value is held. Relationship targets can be read raw or forwarded; attribute connections are raw only. The effective `timeCodesPerSecond` is the layer's, else `framesPerSecond`, else 24; reference, payload and sublayer offsets are scaled by the ratio of the two layers' rates (the authored samples are never rewritten). Quaternion element order is (i, j, k), w in the specification's text; the in-memory order is the implementation's choice **[Obs]**, so the importer uses the library's `GfQuatf` accessors, never raw array positions. Vectors are row vectors and matrices pre-multiply (`v * S * R * T`).

### F12. Supplemental material (A2)

**[Obs]** The supplemental repository holds reference implementations in Python and a compliance corpus: about 1,200 `.usd`, 40 `.usda` and 43 `.usdc` test assets for composition, value resolution and the file formats. It is explicitly non-normative. **Use:** a robustness corpus; opening every asset through the linked library (`usd_spike info`) needs no viewer build and shows crashes or load failures. **Run on 2 December 2026:** 1,275 of 1,283 assets open with the linked OpenUSD 26.5, 8 are rejected by its parser (a spline file, inherit paths with variant selections, `None` connection lists, a clip file), none crashes; see [USD_PLAN.md](USD_PLAN.md) step R0.

### F13. How the viewer takes skeletons and animation (this repository)

**[Obs]** The loader's mesh pass turns `aiMesh` bones (offset matrix, weights) into per-vertex joint indices and weights (up to 4 influences, `jointMatrices[128]` in the vertex shaders), and `parseSceneAnimations` converts `aiAnimation` node channels (position, rotation and scaling keys, ticks per second) into clips keyed by node **name**; the JSON-specific part of that function only adds glTF-only data and returns early for other formats. The call itself is only made for glTF-like files today. **Consequence:** a USD skeleton can be lowered to the same constructs (joints as `aiNode`s, `aiBone`s, an `aiAnimation` per SkelAnimation) and reuse the viewer's skinning, animation panel and glTF export; see U7 in [USD_PLAN.md](USD_PLAN.md).

### F14. UsdSkel API (O3)

**[Obs]** The library resolves everything F4 describes: `UsdSkelCache` finds the skeleton and the skinned primitives under a `UsdSkelRoot`; `UsdSkelSkeletonQuery` gives joint local and skeleton-space transforms at a time (rest or animated) and the skinning transforms; `UsdSkelSkinningQuery` gives the primitive's joint indices, weights, `geomBindTransform` and the mapping from the primitive's joint order to the skeleton's. **Consequence:** the importer uses these queries and does not decode the primvars itself, so sparse animations, inheritance and joint subsets are handled by the library.

### F15. Skinning arithmetic as the library states it (O3, linked 26.5 headers `skinningQuery.h`, `skeletonQuery.h`)

**[Obs]** `ComputeSkinnedPoints` takes points and joint transforms in _skeleton space_; the skinning transform of a joint is `inverse(bindTransform) * jointTransform` (row vectors), the `geomBindTransform` is applied to the points first, and joint indices follow the primitive's own joint order when it authors `skel:joints`. `GetJointWorldBindTransforms` returns the bind transforms in the skeleton's coordinate system, whatever its name suggests. **Consequence (U7b):** the offset matrix of a joint is `geomBindTransform * inverse(bindTransform)` (column-vector form by transposition), the joint nodes are placed at the bind pose below the Skeleton prim's node, and at the bind pose the viewer's `jointWorld * offset * p` equals the authored position whatever the bind transforms are in absolute terms. `tools/usd/import_check.cpp` tests this property per vertex **[Open: not run yet, needs the owner's build]**.

## 4. Still open

- Read on 2 December 2026 (second pass, prose; code examples and the USDA and USDC grammar and byte-layout chapters skipped): A1 Introduction, Compliance, Composition (arcs, strength ordering, namespace mapping, time codes per second, instancing), Stage Population, Value Resolution (attribute resolution, interpolation), Color, Package. O3 API introduction in outline (the queries named in F14).
- Retrieved, read only for headings or not at all: A1 Foundational Data Types, Document Data Model, Paths, Schemas, Collections, the USDA grammar, the USDC byte layout, spline evaluation details, value clips; A2 source code; M2 (MaterialX Specification, PBR Specification); O5; `stdlib_defs.mtlx` (needed to check node defaults and the Apple-compatible type names). The grammar and byte-layout chapters are the library's job (it reads and writes both formats); the others are read when a step needs them.
- Not yet retrieved: UsdLux and UsdGeomCamera documentation (later steps), UsdGeom curves and points, UsdGeomXformable time-sample behaviour, UsdPhysics (out of scope).
- The version of the OpenUSD documentation site against the 26.5 library: the retrieved pages carry no version header that was recorded; where a page and the library's `schema.usda` differ, the schema file wins.
- Display P3 conversion, the working colour space of the Apple MaterialX graphs, and the opacity of the unlit node (F1, F2).

## 5. Use

Before a new USD feature step (U7 animation, V2 geometry variants, lights, cameras), read the matching primary source from section 2 first, add a finding here, and only then implement. The importer's own behaviour on sample files is recorded in [USD_RESEARCH.md](USD_RESEARCH.md); sample files stay local with neutral IDs.
