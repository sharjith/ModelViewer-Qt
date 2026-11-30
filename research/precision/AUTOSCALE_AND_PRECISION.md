# Numerical precision of very small (and very large) models: how other tools handle it

Written 30 November 2026. Status: **research, nothing implemented from section 3 yet.**
Evidence labels: **[Obs]** read in this repository on the date above, **[Src]** taken from a source listed in section 4 (search-result summaries only; the full texts were not read, so each claim is a pointer to check, not a verified fact), **[Rec]** recommendation.

## 1. Why this exists

The importer scales a model up when its smallest dimension is below 0.01 units, and down when it is above 100000 (`AssImpModelLoader::calculateConditionalScale`). The owner states the reason: very small models gave wrong selection and broken fit / zoom through floating-point round-off. The same factor makes lengths in the viewer differ from the file's own numbers, so this change also (a) adds a setting to switch auto-scale off (default on) and (b) marks a scaled file in the scene tree with a warning and the factor. The question here is whether the round-off can be handled at its source, so that auto-scale stops being the only protection.

## 2. What the code does today

- **[Obs]** Vertex data, normals and the transforms applied to them are single precision (`std::vector<float>` throughout `MeshInstanceState`).
- **[Obs]** The auto-scale thresholds are the only guard: `minDimension < 0.01` scales up so that dimension reaches 0.01; `maxDimension > 100000` scales down if the minimum stays above 0.01. Everything else is single precision.
- **[Obs]** Picking: `SelectionManager` first tests the bounding sphere (`BoundingSphere::intersectsWithRay`) and then the mesh (`SceneMesh::intersectsWithRay`), in single precision, then a GPU colour pass. The repository also contains `TriangleMollerTrumbore` and `TriangleBaldwinWeber` (ray tracing). Which of these the picking path uses was **not** traced here.
- **[Obs]** No use of `glClipControl` or a reversed depth range was found. 32-bit float depth textures exist for the shadow and sub-surface passes (`SceneRenderController.cpp`), the main framebuffer's depth format was not checked.
- **[Obs]** Camera fit samples vertices and, since the commit "Viewport: lights, floor, shadows and camera fit no longer depend on the camera or on vertex order", also takes extreme vertices in 13 fixed directions.
- **[Obs] First reproduction (owner, 30 November 2026, "Auto Scale Models" off, a small fruit model):** hover highlighting worked only at some places, click selection was unaffected. Cause found in code: fast-mode hover uses only the CPU ray test, while a click finishes with the GPU colour pass; the CPU test (`intersectTriangle`, `MeshInstanceState.cpp`) discarded every triangle whose Moller-Trumbore determinant was below an absolute 1e-7, and that determinant scales with triangle area, so small triangles were always "parallel". Fixed by making the tolerances relative to the triangle's edge lengths (not yet confirmed by the owner). `TriangleMollerTrumbore.cpp` (ray tracing) has the same absolute tolerance and was not touched.
- **Not known:** which of selection, fit and zoom fails on an unscaled tiny model, and at what size. That needs a measurement (section 3, step 1) before any of the methods below is chosen.

## 3. Methods used elsewhere and how they would apply here

| # | Method | What it removes | Fit for this code base |
|---|---|---|---|
| 1 | **Camera-relative (relative-to-eye) rendering:** compute the model-view matrix in double precision on the CPU, subtract the camera position, send only small single-precision values to the GPU [Src 1, 2, 3] | Vertex jitter and depth error that come from adding a large translation to a large coordinate in 32-bit | Medium. The model-view matrix is built per frame, so moving its construction to double is local. It helps large coordinates much more than small models, because a tiny model near the origin has small translations already. |
| 2 | **Per-object local origin:** store vertices relative to the object's own centre and put the centre in the node transform, in double precision [Src 2, 4] | Precision lost when geometry is generated or stored at a large offset | Medium. Our importers already produce per-mesh data; the centre could be subtracted at load and carried in the mesh transform. glTF 2.0 deliberately dropped `CESIUM_RTC` in favour of exactly this (a root-node translation) [Src 4]. |
| 3 | **Reversed-Z with a floating-point depth buffer** (`glClipControl` or `ARB_clip_control`, near plane mapped to 1) [Src 5, 6] | Depth-comparison error and z-fighting; independent of the far plane choice | Small to medium and well isolated (projection matrix, depth clear and test, every depth-reading shader). Helps depth, not picking. |
| 4 | **Robust ray / triangle test** (watertight single-precision algorithm, translation + shear + scale transform of the ray, conservative bounds in the BVH) [Src 7] | Missed or double hits on shared edges, thin and small triangles in CPU picking | Small, replaces the intersection routine only. Needs the picking path traced first (section 2). |
| 5 | **Do the ray in the object's local space** (transform the ray by the inverse of the mesh transform in double, test against local vertices) | Round-off from the scale and offset in the world matrix | Small. Complements 4. |
| 6 | **Normalise the model on load** (what auto-scale does, also recentring on the bounding box before geometry is created) [Src 2] | Everything, at the price that numbers change | Already present for scale; recentring on load is not. Auto-scale stays the cheapest protection and remains the default. |

## 4. Sources (search results of 30 November 2026)

1. AGI / Cesium, "Precisions, Precisions" (double-precision model-view on the CPU, relative-to-eye): <https://help.agi.com/STKComponents/html/BlogPrecisionsPrecisions.htm>
2. Orillusion, rendering relative to centre (store vertices as offsets from an object centre): <https://www.orillusion.com/en/guide/advanced/rte.html>
3. Matt Pharr, "Rendering in Camera Space(ish)": <https://pharr.org/matt/blog/2018/03/02/rendering-in-camera-space>
4. Cesium community discussions of `CESIUM_RTC` and its replacement by a node translation: <https://community.cesium.com/t/how-to-convert-cesium-rtc-rtc-center-to-root-node-translation-in-gltf-asset/25427> and the extension text <https://kcoley.github.io/glTF/extensions/1.0/Vendor/CESIUM_RTC>
5. Nathan Reed, "Depth Precision Visualized" (NVIDIA developer blog): <https://developer.nvidia.com/blog/visualizing-depth-precision/>
6. Nathan Reed, same article: <https://www.reedbeta.com/blog/depth-precision-visualized/>
7. Woop, Benthin, Wald, "Watertight Ray/Triangle Intersection", JCGT 2013: <https://jcgt.org/published/0002/01/05/paper.pdf>
8. HOOPS Luminate, floating origins: <https://docs.techsoft3d.com/hoops/luminate/book/subjects/bk_ra/bk_ra_floating_origins.html>

## 5. Recommended order

1. **[Rec] Reproduce first.** With "Auto Scale Models" switched off, import one model whose smallest dimension is about 0.001 and one about 0.00001, and record for each whether selection (click and box), fit, zoom, depth (z-fighting) or edges fail, and at which scale. Output as a Markdown record under `research/precision/`, evidence under ignored `out/`. Without this the table in section 3 is a list of candidates, not a plan.
2. **[Rec]** Fix what the measurement shows, cheapest first: robust ray test and local-space ray (4, 5), then reversed-Z (3), then double-precision camera-relative matrices (1) and per-mesh local origins (2) only if the failure is positional.
3. **[Rec]** Keep auto-scale on by default regardless; the methods above lower the scale at which it is needed, they do not make its protection redundant for the worst cases.

## 6. Result of the first test round (30 November 2026, owner)

With "Auto Scale Models" off, after the relative-tolerance fix in the CPU pick test, the owner imported a set of the smallest models of the public glTF sample collection (overall size 0.004 to 0.1 units; the smallest is a metal / roughness sphere grid with a smallest side of about 0.0037) and found no remaining problem with hover highlighting, selection, fit or zoom. **[Obs]** the failure at these sizes was the absolute tolerance in one routine, not single-precision geometry in general. **[Hyp]** Sizes well below 0.0037 (the auto-scale threshold is 0.01 on the smallest side, so a model that small is exactly where it matters) have not been tried; the methods in section 3 are only needed if a test at those sizes fails, and the next test should use a generated model scaled down by a further factor of 10 and of 100 so the limit is found and not guessed.

## 7. Findings from the synthetic tiny-model round (30 November 2026)

Synthetic copies of three sample models, vertex data scaled by 1e-1 .. 1e-4 (`tools/precision/scale_gltf.py`, output under ignored `out/`), "Auto Scale Models" off. **[Obs]** each item was confirmed by the owner's run unless marked.

1. **Camera limits.** Absolute lower limits of 1e-4 on the view range, the scene radius and the perspective near plane (`Camera.cpp`, about ten places in `ViewportWidget.cpp`) made a model below about 1e-4 impossible to frame or zoom into. Replaced by limits that follow the scene radius (unchanged for radius 0.1 and up). Fit and zoom then worked on the 1e-4 copies; **[Obs]** fit on load did not.
2. **Fit on load.** The fit animation reached its target range by subtracting steps from the large starting range, leaving a round-off error of about 1e-7 of that range, as large as a 1e-5 model's whole range. The last animation tick now sets the target exactly. **[Not yet confirmed by the owner.]**
3. **Vertex joining.** **[Obs]** Assimp's `aiProcess_JoinIdenticalVertices` treats vertices closer than an absolute 1e-5 as the same (`JoinVerticesProcess.cpp`, `CompareVerticesAlmostEqual`, read from the public repository on this date). The text-label meshes of the 1e-4 copy of the sphere sample imported with 8 vertices for 283 to 490 faces (log), and showed correctly again with "Remove Duplicate Vertices" off (owner). It runs inside Assimp, before auto-scale, so auto-scale does not protect against it. Fix written for glTF / GLB: when the smallest mesh (diagonal of its POSITION bounds, read from the file's JSON) is below 0.01, the join is not requested. In the public sample collection that affects one model. **Open:** other Assimp formats (STL, OBJ, FBX) are not covered; a general remedy would scale each mesh by a power of two before the join and back after it (exact in floating point), which touches every import and is not done.
4. **Not a defect:** missing textures on the synthetic copies (the tool drops them).
