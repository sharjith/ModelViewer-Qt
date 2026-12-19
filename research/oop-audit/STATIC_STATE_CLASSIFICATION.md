# Step 6: mutable static and singleton state, classified

Date: 2026-12-19. Scope: `src/` and `include/` (third-party excluded). Nothing was built or run for this document.
Status: **observations** come from reading each declaration and its uses. The **classification** is the author's reading; owner acceptance: none yet.

## Regenerating the inventory

From the repository root (Git Bash or PowerShell):

```bash
mkdir -p out/oop-audit
python tools/oop-audit/static_state_inventory.py > out/oop-audit/static_state.tsv
```

The scan is line-based: 108 hits (6 file-scope, 58 function-local, 39 class-member statics in headers, 5 singleton accessors). It over-reports slightly and can miss multi-line declarations. Constants and `const` statics are excluded by design.

## Classes used

| Class | Meaning | Action |
|---|---|---|
| **A** Singleton / registry | One instance by design, loaded once or owning a shared resource | Keep |
| **B** Shared cache | Safe to share between documents; key identifies the content; bounded or invalidated | Keep |
| **C** Process-wide UI or settings mirror | One value for the whole application (last directory, counters, dialog pointer) | Keep |
| **D** Render-pass context | Written before a draw pass and read during it; correct only while all GL painting runs on the GUI thread | Keep now; note the constraint |
| **E** Diagnostics | Env-gated or log-throttling state, no effect on behaviour | Keep |
| **F** Per-document or per-load state | Would leak or collide between two documents | Move to its owner |

## Result

**No class F state was found.** Every item below is A to E. The earlier namespace-state audit had already moved the per-load state it knew of (the BRep converter statics and the definition-prep cache, now owned by the loader). The remaining candidates need an owner decision rather than a code move; they are listed under "Findings to decide".

## Table

| Location | State | Class | Reason |
|---|---|---|---|
| `LanguageManager.cpp` `mgr`; `MaterialRegistry`; `MaterialTextureLibrary`; `RibbonState`; `Logger` | singleton instance | A | One per process by design. |
| `main.cpp` `tooltipSuppressor` | event filter | A | Installed once. |
| `ModelViewerApplication` `_supportedExtensions`, `_slowEventTrace`, `_supportedMSAASamples`, `_supportedAnisotropicFilteringLevel` | capabilities read at start-up | C | Describe the machine, not a document. |
| `ModelViewerApplication.cpp` `limiter`, `logged` | log throttle | E | |
| `MainWindow::_viewerCount`, `_mainWindow`, `_helpDialog`; `MainWindow.cpp` `logViewer`, `lastDarkMode` | shell state | C | One main window. `_viewerCount` only numbers new documents. |
| `MainWindow::_fileLoadCancelRequested` | Cancel flag | C (see finding 1) | Mirrors the one shared Cancel button. |
| `ModelViewer::_lastOpenedDir`, `_lastSelectedFilter` | file dialog memory | C | Shared across documents on purpose. |
| `ModelViewer::s_clipboard`, `s_clipboardSourceViewer`, `s_clipboardGeneration` | cross-document paste | C | Cross-document paste is the feature. |
| `ModelViewer::_simulationLoadsInFlight` | busy counter | C | Drives one wait cursor; incremented and decremented in matched pairs. |
| `ModelViewer.cpp` `remembered`, `redirectingToNewDocument`, `embeddedStateFiles()` | answer memory, recursion guard, temp files keyed by content signature | B/C | Guard is single-threaded; temp files deduplicate by signature. |
| `StartupSplash::s_instance` | `QPointer` | C | |
| `MaterialLibraryWidget::s_userMaterialKeys`, `s_groups`, `s_jsonPath`, `s_userJsonPath` | library tables shared by all library widgets | A/B | Registry-like. A later cleanup could move them under `MaterialRegistry`; no behaviour problem. |
| `EmbeddedImageBytes.h` mutex, store, total | bounded (1 GiB) image registry | B | Mutex-protected, has a limit. |
| `MvfMeshPreparationWorker.cpp` `s_embeddedImageDir` | temp directory for embedded images | B (see finding 3) | File names carry a UUID, so documents cannot collide. |
| `XtLayout.cpp` mutex + layout cache | Parasolid layout tables by (schema, version) | B | Immutable once built; locked. |
| `UsdRuntime.cpp` `Probe`, `once_flag` | one-time runtime probe | B | |
| `ImportDiagnostics.cpp` `Trace` | crash/trace file | E | |
| `BRepToAssimpConverter.cpp`, `PartSolid.cpp`, `XtOcct.cpp`, `ResultStreamlines.cpp` `thread_local` | per-thread scratch and depth counters | B | `thread_local`, so loads on different threads do not share them. |
| `U3dWriter.cpp` `libraryMutex`, `s_comInitialised` | library loader guard | B | |
| `RtDenoiser.cpp` `loggedOnce` flags | log throttle | E | |
| `DrawBatcher.cpp` `clock`, `cached` settings, `last[]` | settings re-read at intervals, counters | B/E | |
| `FastGlObjects.cpp` mutex + pending buffers | deferred GL deletion queue | B | Locked queue drained on the GUI thread. |
| `RenderableMesh.cpp` `s_diagnosticsDisplayMode`, `lastFaults`, `s_renderDiagnostics` | diagnostics | E | |
| `RenderableMesh.cpp` attribute-location cache | (program id, name literal) to location | B | Shaders fix locations with `layout(location = N)`, so a reused program id returns the same location. |
| `RenderableMesh.cpp` `s_geometryRevisionCounter`, `s_gpuRestoreCount`; `MeshInstanceState` epochs; `Drawable::_count`; `MeshInstanceState::_runtimeBoundsRevision` | atomic counters | B | Atomic, monotonic. |
| `RenderableMesh::_currentGlobalModelMatrix`, `_currentViewMatrix`, `_eyeContextView`, `_eyeContextPosition`, `_eyeContextValid`, `_lodPolicyUseLod1` | render-pass context | D (finding 2) | |
| `SceneMesh::_currentUniformStateShader`, `_currentUniformStateSignature`, `_currentUniformStateHadDebugOverrides`, `_currentBlendEnabled`, `_currentFrontFace` | mirror of GL state to skip redundant calls | D (finding 2) | Reset by the constructor and by `resetSharedUniformStateCache()`. |
| `SceneMesh.cpp` `mutex`, `clock`, `cached`, `cachedProgramId`, locations | setting cache, program cache | B/D | |
| `SceneGraphExporter.cpp` `dumpedNames` | log once | E | |
| `SceneTreeWidget.cpp` `TreeIcons`, pixmap cache | icon cache | B | |
| `IconCursor.h`, `InPlaneText.h` caches | cursor / outline caches | B | Keyed by content. |
| `ViewportWidget.cpp` setting clocks and cached values (cull pixels, profile flag, byte budget), `previousDrawEvidence`, `baselineLogged`, `detailLogged`, `extensionOverrideDefs()` | setting caches, diagnostics, a table built once | B/E | |
| `TeapotData.h` `patchdata`, `cpdata` | constant tables (the scan cannot tell `static` arrays are not `const`) | B | Not written. |

## Findings to decide

1. **Cancel flag is global, and the importer reads it through `MainWindow`.** `MainWindow::_fileLoadCancelRequested` is set by the Cancel button and cleared whenever any load shows its progress bar. `AssImpModelLoader` polls `_loadingCancelled || MainWindow::isFileLoadCancelRequested()` at about 25 sites. Observation: there is one progress bar and one Cancel button, so one flag matches the UI. Consequence: cancelling one load cancels every load in progress, and a load starting just after a cancel clears it. Two documents loading at once is rare, and the first load wins the button anyway. The cleaner shape is a cancel predicate handed to the loader (`std::function<bool()>`, set by whoever creates it), which also removes the importer's dependency on `MainWindow`, the dependency step 3 removed elsewhere. It is mechanical (about 25 call sites in one file plus three in `ViewportWidget.cpp`). **Recommendation: do it together with the exporter branch, not now**; the current behaviour is not wrong for a single shared Cancel button.
2. **Render-pass context is static.** The six `RenderableMesh` fields and the five `SceneMesh` GL-state mirrors are written before a pass and read during it. They are correct while every paint runs on the GUI thread, one viewport at a time, which is true today (compare panes are one widget; offline renders use their own snapshot path). They would break the moment two viewports paint concurrently, for example a background batch render using the same mesh objects. Passing a small `RenderPassContext` to `draw()` is the fix but changes a very wide signature. **Recommendation: leave, and record the constraint.** It becomes necessary only if multi-threaded rendering is planned.
3. **MVF embedded images accumulate until exit.** Each MVF load writes its embedded images into a process-lifetime temporary directory and never removes them while the program runs. Names are unique, so documents cannot collide; the cost is disk space for sessions opened repeatedly. **Recommendation: small fix when convenient:** one sub-folder per load, removed with the document.

## Verification

No code was changed by this step, so no owner test is pending for it. The two-document test the plan mentions has nothing new to cover: it applies to class F state, and none was found. If finding 1 or 3 is done later, the test is: open two files back to back (and, for finding 1, two at once from the command line), cancel one, and confirm the other completes.
