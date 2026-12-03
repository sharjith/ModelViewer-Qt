# USD import and export: implementation plan after the full read

Status: written 2 December 2026 after the second reading pass recorded in [USD_SOURCES.md](USD_SOURCES.md) (findings F1 to F14). Proposal for the owner's decision; nothing here is accepted until the owner says so. It replaces the rows U7 to U9 of the table in [USD_RESEARCH.md](USD_RESEARCH.md) section 4.6 and answers its open question 6.

Labels: **[Obs]** read in a source or in this repository, **[Hyp]** not confirmed, **[Rec]** recommendation, **[Dec]** needs the owner.

## 1. Where the work stands

Refreshed 3 December 2026.

| Done, committed on `feature/usd` (nothing pushed) | U1 to U6 (import and export of geometry, materials, textures, `.usda`/`.usdc`/`.usdz`), import fixes, texture transform, second UV set, clear coat; V1 (material variant sets as the viewer's variant list) and `MaterialXBake` (`40e7fa7`, `a7009d5`); research register and plan (`0af469e`); C1 colour spaces for colour textures (`1a25a34`); U7b to U7e (skeleton, skin, clips, 128-joint split, animation variant sets, moving prims); U7f export of skeletons, skins, clips and material variants; faster export (original image bytes) and import (one hash per image); import progress fixes |
|---|---|
| Written, uncommitted, awaiting the owner's viewer test | Variant-collection fix for geometry-changing variant sets (expired prim handles, `HumanFemale.usd` failed to load) and the guide-purpose skeleton fix (skeleton under a guide prim was dropped, the skinned meshes of `HumanFemale.walk.usd` collapsed). Both are in `Importer.cpp`; checked outside the viewer with `import_check` (skeleton of 66 joints found, 89 skinned meshes bound, one clip) |
| Written 3 December 2026, awaiting the owner's build and test (`out/usd/V2A_RUNSHEET.md`) | V2a: variant sets that hide or show meshes (`import_check`: the skeleton example's LOD set hides 0 / 69 / 49 of 137 scene meshes for full / low / medium; the kitchen gives 29 subset sets). Importer (`analyseSubsetSet`), `GltfVariantData` sets and hidden / shown lists, per-set active variant in `SceneGraph`, `ModelViewer::applyVariantInSet`, a set level in the Variants panel (only for files with two or more sets), MVF save and restore |
| Written 3 December 2026, awaiting the owner's build and test (`out/usd/V2B_RUNSHEET.md`) | V2b: variants that add parts or replace a mesh's geometry. The parts are built from the stage while the variant is chosen (`extractVariantSubtree`), hung below the nearest ancestor node with the placement the variant composes, hidden at load, and shown / hidden by the V2a lists. Cap `Options::maxVariantMeshes` (4000; no settings entry yet). Skinned parts are not carried. Kitchen: 337 sets, 448 variant meshes; the Variants panel starts collapsed for files with more than 8 sets |
| Written 3 December 2026, awaiting the owner's build and test (`out/usd/V2C_RUNSHEET.md`) | V2c: a variant that only moves a mesh (same geometry, other world transform) is handled like a replacement: the mesh is built again where the variant puts it, the base one is hidden (costs the geometry twice per moved mesh, under the V2b cap; no sample needs it, a hand-made file `out/usd/test/placement_variant.usda` does). V2d (nested sets: a set that exists only inside a variant): none in the kitchen or the skeleton example; the importer counts them and says so in the report, nothing more until a file needs it |
| Written 3 December 2026, awaiting the owner's build and test (`out/usd/V3_RUNSHEET.md`) | V3: variant sets that only change the display colour become material variants. The display colour is excluded from the 'other changes' signature and compared per mesh (inherited colours included) when no material is bound; the variant's constant colour becomes the same stand-in material the importer already makes (palette material). Kitchen: 47 material sets (182 variants). Non-constant colours (vertex colours) are not carried |
| Decided | U7d part 2 (more than 4 influences per point) is **dropped** by the owner on 3 December 2026; decision 2 of section 6 is superseded. 18,608 of 78,735 points of the HumanFemale files have more than 4 influences; look at that figure in motion before reopening the question |
| Not started | R0 remainder, L1 lazy loading, V2 to V4 (further variants), C1 leftovers, M1, U8 packaging, U9 test sheet and release notes |

### Gaps found while testing (not yet planned)

- **Blend shapes:** 1,229 `BlendShape` prims of the HumanFemale files are not imported; the face rig depends on them. Needs a viewer morph-target mapping (the viewer has morph target animation for glTF).
- **Animated visibility:** not imported (time-sampled `visibility`).
- **Geometry variants:** HumanFemale has nine non-material sets (`geometricLOD` full/medium/low swapping geometry files; `rigComplexity` high/faceBones/reduced swapping the skeleton and weights). Today only the file's own selection is shown. **[Rec]** V2 starts with LOD sets (one geometry choice per set, the Variants panel gets a set level); rig sets and blend shapes follow later.
- **Known U7f limits:** later clips' node animation is not written, rigid attachments below joints are not written, colours are written as sRGB, a mesh instanced in several nodes gets variants on its first path only.

## 2. Principles

1. **Lower USD onto the viewer's existing glTF-shaped constructs** (the owner's rule of 1 December): skeletons become joint nodes, bones and an animation clip; material variant sets become the variant list; visibility becomes node visibility. The panels (Variants, Animations, Cameras) and the glTF exporter then work without change.
2. **Ask the library, do not decode.** All value reading goes through `UsdSkelCache`, the queries, `Get(time)` and the variant API, so composition, retiming, splines, clips and inheritance are honoured (F3, F11, F14).
3. **Read the primary source before each step** (section 5 of USD_SOURCES.md), add a finding there, then implement.
4. **Gates:** every step ends at a build and test for the owner. I run only syntax-only checks and the spike tool (AGENTS.md).
5. **Say what is not carried over** in the import report, as now.

## 3. Steps

### R0. Robustness corpus and package checker (no viewer build; corpus run done)

- Run `usd_spike info` over the supplemental compliance assets (about 1,200 `.usd`, 40 `.usda`, 43 `.usdc`; F12) and the sample folders; list files the library cannot open or that crash the tool. Output under `out/usd/corpus/`.
- Extend `tools/usd/usdz_check.py` with the package rules of F8 (32-bit ZIP, root layer first, comment length zero, end of file is the end record).
- Exporter: refuse a `.usdz` that would exceed 4 GB with a clear message (F8).
- **Result of the corpus run (2 December 2026, done):** 1,283 assets were opened through the linked library (OpenUSD 26.5) with `usd_spike info`. 1,275 opened; 8 were rejected with a parse error and none crashed the tool. The 8 are test cases of the supplemental material that probe behaviour the 26.5 text parser does not accept: an animation-spline file (`splines.usda`, errors about undefined knot values and negative tangent widths), inherit paths that contain variant selections, connection lists set to `None`, and a clip file. The core specification's own compliance rules say a disagreement between the specification and the OpenUSD reference is an error in one of them (A1, Compliance Disagreements); for the importer it means these constructs cannot appear in files the application can open. Commands: `out/usd/corpus/run_corpus.sh`; per-file codes in `out/usd/corpus/results.txt`. The package-checker extension and the 4 GB refusal are still to do (small).
- **Gate:** none needed for the corpus run; the remaining two items are small code changes. Size: small.

### V1. Close the material variants (done, committed `40e7fa7`)

The owner builds and runs the six tests of `out/usd/V1_RUNSHEET.md`, chiefly the chameleon (Blue and Camo with baked textures), then says commit. Two commits are proposed: one for V1 with the texture fix and unlit support, one for `MaterialXBake` (separate, as AGENTS.md asks for unrelated changes). **[Dec]** whether to commit the research files in the same pass.

### U7. Animation (the Apple characters play like the glTF ones)

Design **[Obs]** from F13 and F14: the viewer already skins from `aiMesh` bones and plays `aiAnimation` node channels by node name; only the call to `parseSceneAnimations` is limited to glTF-like files. Open question 6 of USD_RESEARCH.md is therefore answered: no intermediate form is needed.

| Slice | Content | Source to read first | Files | Gate (owner) |
|---|---|---|---|---|
| U7b | Skeleton and skinning at rest. Joints become `aiNode`s under the skeleton node, with unique names built from the joint path. Per skinned mesh: `aiBone`s with offset matrix = inverse of the bind transform, weights from `UsdSkelSkinningQuery`; the `geomBindTransform` is applied to the points once at import. Influences above 4 are cut to the 4 largest and renormalised; a mesh with more than 128 joints is reported and left unskinned (until U7d). Replaces the warning "shown in their authored (rest) points". | F4, F14 (re-read the UsdSkel API pages on `ComputeSkinningTransforms`, `GetJointMapper`) | `Importer.cpp` (skeleton pass), `Importer.h` | the biplane, drummer, robot, chameleon look **exactly as before** (bind pose), select and export normally |
| U7c | `SkelAnimation` clips. For each animation: sample at the union of the authored times (`GetTimeSamples`), joint local transforms through `UsdSkelSkeletonQuery` (rest fallback for sparse animations), decomposed to translation, rotation, scale keys; ticks per second = the stage's effective `timeCodesPerSecond` (F11). Clip name = the animation prim's name. Extend the `isGltfLike` condition so `parseSceneAnimations` runs for USD. Root transform of the animation prim applied (F4). | F3, F11, F4 | `Importer.cpp`, `AssImpModelLoader.cpp` (one condition and the animation hand-over) | Animations panel plays all four files; speed matches the file's frame rate; loop and scrub like a glTF clip |
| U7d | Lift the limits found by the survey: more than 128 joints (the seahorse subset has 193, the hummingbird 192) and more than 4 influences per point (chameleon, seahorse, hummingbird up to 11 to 15). | viewer shader code, glTF `JOINTS_1`/`WEIGHTS_1` | the three vertex shaders using `jointMatrices[128]` (`main_scene.vert`, `main_scene_flat.vert`, `clipped_mesh.vert`), vertex layout, the path tracer's skinning if it has one | the glTF sample assets that use skinning must look unchanged (a regression run, since the shaders are shared) and the two animal files must deform correctly. **[Dec]** accept the shared-shader change, or keep U7b's cut as the permanent limit |
| U7e | Seahorse's `Animation` variant set (Idle1/Idle2): both `SkelAnimation`s become clips of the panel, not variants. Time-sampled transforms and visibility on plain prims (none in the samples, but Kitchen-like files may carry them): node channels. | F3, F10 | `Importer.cpp` | seahorse shows two clips; a synthetic file with an animated Xform |
| U7f | Export of animation: `UsdSkelAnimation` written from `GltfAnimationData` (after the import is confirmed). | UsdSkel schema pages, `schema.usda` of usdSkel (O6) | `src/Export/Usd*.cpp` | round trip of the drummer |

**Status 2 December 2026:** U7b is done and committed (`6b32758`; viewer confirmed, bind-pose property verified to 3e-6 by `tools/usd/import_check`). U7c is written (clips per skeleton animation, loader hook), checked outside the viewer against OpenUSD's own skinned points at several frames (exact for drummer, robot, biplane, chameleon; about 0.5 percent off for hummingbird and seahorse because of the 4-influence cut, U7d), and awaits the owner's build (`out/usd/U7C_RUNSHEET.md`).

**U7d part 1 (2 December 2026):** the 128-joint limit is lifted without touching the shaders by cutting such a mesh into parts of at most 128 joints at import (seahorse body: 2 parts); verified outside the viewer, awaiting the owner's build (`out/usd/U7D_RUNSHEET.md`). Part 2, the 4-influence limit, was an open owner question and is dropped (3 December 2026): measured cost of keeping 4 is 0.3 to 0.5 percent of model size; lifting it costs +32 bytes on every vertex and changes in six shaders, the path tracer, MVF and the exporter.

**U7f (3 December 2026), done and committed (`bf4340b`; owner built and tested):** export of skeletons (one Skeleton per joint tree, SkelRoot at the common ancestor), skinned meshes (4 largest influences, geomBind), one SkelAnimation per clip (several clips become a variant set `Animation`; nodes that are not joints animate through `xformOp:transform` samples for the first clip only), and material variants (bindings only inside the variants, a restoring default variant). Round trips agree to about 1e-5 of model size (`tools/usd/export_check`). Related commits: channel lookup by node name in the scene exporter (`a333a6c`, fixed the drummer), original PNG/JPEG bytes written unchanged on export plus one hash per embedded image on import (`f916b10`; owner: import and export noticeably faster), import progress counters clamped and a 'Creating meshes' status (`1a609e3`). Known limits: later clips' node animation, rigid attachments below joints, colours written as sRGB, a mesh instanced in several nodes gets variants on its first path only. **Decision (owner, 3 December 2026): the 4-influence limit stays; no measurement pass, no influence setting.**

Sizes: U7b medium, U7c medium, U7d large (shared shaders), U7e small, U7f medium.

### V2. General variant sets (geometry, placement, visibility)

**Detailed design (3 December 2026, for the owner's review): [USD_V2_DESIGN.md](USD_V2_DESIGN.md).** Design as agreed on 2 December: lower each non-material variant set to per-variant nodes carrying their own geometry and transform, with a visibility table (the viewer already supports `KHR_node_visibility`); the Variants panel gets a set level so that independent sets are chosen separately; selecting a variant of one set no longer resets the others. Variant selection semantics are those of F10 (the library applies them; the importer only switches and reads).

- **Size problem [Obs]:** the Kitchen has 392 sets and 954 variants and about 692 extra meshes beside 488 (about 2.4 times); extracting them all at load is too costly. This is where lazy loading (L1) matters: extract a variant's subtree only when it is first chosen.
- **Source to read first:** O5 (UsdShade/UsdMtlx), A1 composition (re-check instancing, because variants inside native-instance prototypes are skipped today).
- **Gate:** Kitchen load time and memory not worse than the current run; a small hand-made file with a placement variant and a geometry variant.

### L1. Lazy loading foundation (separate branch, per the owner's earlier decision on large assemblies)

**[Obs]** F9: stage population may be partial (population mask, payload-load flag), and the specification names lazy population as an allowed strategy. **[Hyp]** the library calls (`UsdStage::LoadNone`, `Load`, `Unload`, `UsdStagePopulationMask`) must be checked in the linked headers first. Proposed first slice: open the stage with payloads unloaded, list the top-level model hierarchy (the `component` prims; the Kitchen's assembly kinds), import each component's payload on demand (when made visible or selected), and keep the importer's hand-over per component, not per file. This is also the base for the on-demand JT assembly loading designed in `research/assembly-loading/ON_DEMAND_ASSEMBLY_LOADING.md`: the viewer needs a "component not loaded yet" state in the scene tree, which both formats can share. **[Dec]** start this after U7, as its own branch and design review; V2's lazy variant extraction would then reuse it.

**L1 measurement (3 December 2026) [Obs]:** `import_check` on the Kitchen set (2,236 meshes, 689,671 triangles, 384 variant sets, 448 meshes built from variants) takes 2.5 s on the owner's machine, importer only (no viewer upload). The size problem named under V2 (Kitchen about 2.4 times its own meshes) is therefore not a load-time problem at this size, and no local USD file is slow to import. **[Rec, Claude]** keep L1 as designed but do not start its implementation until a file shows an import or memory cost that matters (the ALab scenes or a Moana-class asset would); the shared "component not loaded" scene-tree state belongs to the JT/3DXML on-demand work (`research/assembly-loading/ON_DEMAND_ASSEMBLY_LOADING.md`), which would be built once for all formats. Awaiting the owner's decision.

### V3 and V4. Further variants and persistence

- V3: variant sets that change only `displayColor` become variant materials built from the colour (reuses the V1 structure).
- V4: save and restore of the chosen variants in MVF and scene states; export of variants (as glTF `KHR_materials_variants` already works; USD `VariantSet` export later).

**V4 status (3 December 2026):** V4a (`c1f35a2`): scene states keep the chosen variant of every set (also in MVF), recall moves the Variants tab marks. V4b (`06864a4`): a USD export writes each viewer set as a USD variant set on the root prim (material bindings and mesh visibility per variant, the chosen variant selected) and keeps the variant-only parts; the file's own selection marks the radio on load. Owner-tested. Not done: rig sets and blend shapes (one feature: HumanFemale's `rigComplexity` variants differ only by whether the 1,229 BlendShape prims exist). **V6 (3 December 2026, owner-tested):** the variant mesh limit is a setting (`7a01611`), the Variants tab has a filter box for long lists (`9defc87`), and two sets that control the same mesh resolve to the later set's effect (`8384d5e`). **V5 (3 December 2026):** skinned replacements are done (`5d1412d`): HumanFemale `geometricLOD` low and medium build their 20 and 40 replaced skinned meshes against the existing skeleton; owner-tested with the walk clip and an export. The test found that vertex colours were lost on a USD round trip (white skin, white hair after the first fix attempt); fixed in `fb79473` (a base colour read from `displayColor`; constant colours included). The coarse levels have no materials in the file, only display colours, so they look flat by design. Loading check over the local samples: `tools/usd/import_corpus.sh` (Apple, Pixar, spike samples load; ALab entities need `fragment/geo` from the techvar download linked into the asset-structure tree).

**Blend shapes (3 December 2026, owner-tested):** B1 (`cb065b8`): UsdSkel blend shapes of a skinned mesh become the viewer's morph targets, with the default weights taken from the skeleton animation at its first time (HumanFemale: 1,609 shapes on 30 meshes including the variant-built ones, 105 with a non-zero default weight; no load-time or memory change seen). `pointIndices` can be `int[]` in older files (read as such). In-between shapes are not carried (their weights move the points linearly). B2 (`d225608`): the weights a SkelAnimation gives its blend shapes over time become weight channels of the clip (one per mesh, matched by blend shape name, only when the weights change); the loader turns them into the viewer's morph weight playback for every format. Test file `out/usd/b2/blend_weights.usda` (two meshes with opposite shape order). **B3 (rig sets) deferred [Dec, Claude]:** `rigComplexity` high/faceBones/reduced swaps the skeleton and weights and removes the blend shapes; carrying only the blend shape part would show a neutral face without the matching skeleton change, which is misleading, and it needs a new variant effect kind (morphs off) in the viewer's variant data, MVF and the exporter. Revisit if a file needs it. Not done: USD export of blend shapes and of animated weights (the exporter writes neither), blend shapes on meshes built for variants are not animated by clips.

### C1. Colour spaces (small, independent)

**Written 2 December 2026, awaiting the owner's build and test (`out/usd/C1_RUNSHEET.md`):** `ColorSpace.h/.cpp` classify the declared space (file attribute `colorSpace`, else `sourceColorSpace`) and convert a colour texture (base colour, emissive) to sRGB Rec.709 at embed time: Display P3, linear Rec.709, ACEScg (matrices checked to sum to 1 per row). Not yet done: `ColorSpaceAPI` on ancestor prims, the MaterialX evaluator's own images (still read P3 as sRGB), exporter writing the space explicitly, 16-bit images (reduced to 8 bit on conversion). Original plan: F7: honour `srgb_p3d65_scene` (and other tokens) on texture inputs by converting to sRGB during the embed or baking step; write the exporter's colour space explicitly. **[Dec]** worth doing before the release or noted as a limit.

### M1. MaterialX follow-ups (small, as needed)

Evaluate roughness, metallic, occlusion and opacity graphs with the same evaluator; the `texcoord`/`place2d` nodes; read `stdlib_defs.mtlx` for the type names; a standalone `.mtlx` import is a separate decision. Camo's result is an approximation (F1); revisit only if the owner wants it exact.

### U8 and U9. Packaging and release

U8: installer, `.deb` and Linux build of the library and plug-in folder (unchanged from the earlier plan; the Linux build has never been tried). U9: test sheet, user documentation, release notes, plan update.

## 4. Order and dependencies

R0 now, in parallel with the owner's V1 test. Then V1 commit, then U7b, U7c, U7e (the useful core), then the owner's decision on U7d. L1 and V2 follow as their own pieces; C1 and M1 slot in where the owner wants them. U7f after U7c is confirmed. U8 and U9 last.

## 5. Evidence and tests

- Files: the Apple samples (neutral IDs in tracked documents), Pixar's Kitchen set, the Blender files, the supplemental compliance corpus (F12), and the glTF sample assets for regression of anything that touches shared code (U7d).
- Per step: the import report must agree with `usd_spike info`/`survey`; comparison against Blender for pose, orientation and colour; round trip (export, import, compare) for the exporter steps.
- Regenerating the evidence: the commands are in USD_SOURCES.md section 1, `usd_spike` in SPIKE.md, and the survey outputs under `out/usd/survey/`.

## 6. Decisions of the owner (2 December 2026)

1. **[Owner]** Commit V1 and `MaterialXBake` as two separate commits, only when the owner signals after the test.
2. **[Owner]** U7d goes ahead: lift the 128-joint and 4-influence limits, accepting the change to the shared skinning shaders. **Superseded 3 December 2026:** the 128-joint limit is lifted by cutting meshes into parts; the 4-influence limit stays (no setting, no measurement pass). Consequence: the glTF skinning sample assets become a mandatory regression run at that gate.
3. **[Owner]** L1 (lazy loading) and V2 (general variants) start after U7, each on its own.
4. **[Owner]** C1 (colour spaces) is implemented as early as appropriate. **[Rec]** Slot it right after the V1 commit and before U7b: it is small, independent of skinning, and touches the same texture embed code as V1, so doing it on top of an untested V1 would muddy the owner's test.

Resulting order: V1 test and commits, C1, U7b, U7c, U7d, U7e, U7f (all done), then L1 and V2 as separate designs, then M1, U8, U9.
