# OOP / encapsulation audit (first pass)

Date: 2026-12-17. Scope: desktop app `src/` and `include/` (third-party excluded). Method: static counts and targeted reads only; nothing was built or run.
Status: **observations** are counted from the tree; **hypotheses** are marked as such and have not been tested. Owner acceptance: none yet.

## Regenerating the numbers

Run from the repository root in Git Bash; each writes under `out/`.

```bash
mkdir -p out/oop-audit
find src -name '*.cpp' -not -path 'src/ThirdParty/*' -print0 | xargs -0 wc -l | sort -rn | head -25 > out/oop-audit/biggest_sources.txt
grep -cE "^\s+[A-Za-z_:<>\*& ,]+\s+\*?_[A-Za-z0-9]+(\s*=\s*[^;]+|\{[^}]*\})?;" include/App/MainWindow.h include/App/ModelViewer.h include/Viewport/ViewportWidget.h > out/oop-audit/data_members.txt
grep -cE "^\s+[A-Za-z_:<>\*& ,]+\s+[A-Za-z_0-9]+\(.*\)\s*(const)?\s*(override)?;" include/App/MainWindow.h include/App/ModelViewer.h include/Viewport/ViewportWidget.h > out/oop-audit/methods.txt
grep -rc "QSettings" src --include=*.cpp | sort -t: -k2 -rn | head -15 > out/oop-audit/qsettings_sites.txt
grep -rc "MainWindow::mainWindow()\|_mainWindow->" src --include=*.cpp | sort -t: -k2 -rn | head -15 > out/oop-audit/mainwindow_coupling.txt
```

The member/method counts are regex estimates (they miss multi-line declarations), so treat them as lower bounds.

## Observations

| Class | Source lines | Data members | Methods (decl.) |
|---|---|---|---|
| `ViewportWidget` | 24,369 (+3,162 header) | ~224 | ~721 |
| `ModelViewer` | 11,052 (+1,364 header) | ~126 | ~339 |
| `MainWindow` | 5,348 (+481 header) | ~85 | ~124 |

1. **Three god classes.** `ViewportWidget` is by far the largest unit in the repository (24k lines, ~720 methods). It already has helper classes (`ViewportInteractionController`, `ViewportViewCommands`, `RibbonBar`), so the split has started but the core still holds rendering state, selection, camera, overlays and settings together.
2. **Constructor-time lambdas as the wiring style.** `MainWindow.cpp` has ~210 lambdas capturing `this` and ~210 direct `ui->` accesses. Behaviour lives in closures and in widget members instead of in an owning class.
3. **Settings are read from everywhere.** `QSettings` appears in `MainWindow` (50 sites), `ViewportWidget` (24), `ModelViewer` (18), `BackgroundColor` (14) and a long tail of dialogs. Keys are repeated string literals, so there is no single owner of a setting and no way to see which code depends on it. (This session's density switch added four more keys read from several places.)
4. **Upward coupling.** `ModelViewer` reaches into `MainWindow` (~12 sites via `mainWindow()` or a stored pointer), and `MainWindow` looks widgets up by name with `findChild<>` (37 `findChild`/`qobject_cast` sites). A document should not need to know the shell; a shell should not need to find parts by object name.
5. **Shared panels rebound by hand.** The Document/Properties/Environment panels are single instances rebound to the active document in `rebindSharedPanelsTo()`. That works but leaves ownership split: neither the panel nor the document owns the binding.
6. **Singletons.** Present: `LanguageManager`, `Logger`, `MaterialRegistry`, `MaterialTextureLibrary`, `IsoCornerIcons`. Registries and a logger are reasonable singletons; the open question is whether any of them hold mutable per-document state (see hypotheses).
7. **Mutable file-scope statics** exist in `ModelViewer.cpp`, `RenderableMesh.cpp`, `SceneTreeWidget.cpp`, `ExplodedViewRuntimeController.cpp`, `TextureDebugPanel.cpp` and `VisualizationEnvironmentPanel.cpp` (pattern match; each needs a read to confirm it is mutable state, not a constant). A separate memory note already lists hidden per-load/export statics in the Gltf, BRep and AssImp paths.
8. **Large importers are single files.** `XtOcct.cpp` (6.8k), `AssImpModelLoader.cpp` (5.5k), `Usd/Importer.cpp` (3.7k) are long but are importer pipelines rather than UI state; lower priority than items 1–5.
9. **Friend use is low** (2 declarations), which is a good sign: classes mostly go through their interfaces.

## Hypotheses (not verified)

- H1: Most `ViewportWidget` state clusters into 5–8 cohesive groups (camera, selection, overlays/annotations, background/environment, display modes, picking, floor/shadow, interaction). Each could be an owned component with a small interface. Needs a member-by-member read to confirm the clusters.
- H2: Several `ModelViewer` → `MainWindow` calls are only there to reach shared panels; a small interface or signals would remove most of them.
- H3: Some singleton registries are mutated during load/export and can race or leak state between documents.

## Recommended order (smallest risk first; each step is move-only, no behaviour change)

1. **Workbench pieces out of `MainWindow`** (already agreed): `WorkbenchInspector`, then `WorkbenchRail`, `WorkbenchHeader`, `WorkbenchDensity`. These are the newest, least entangled and best understood.
2. **A typed settings layer.** One small class per area (for example `WorkbenchSettings`, `ViewportSettings`) owning keys, defaults and change signals, replacing scattered `QSettings` string literals. This also gives the owner one place to see each setting.
3. **Break the `ModelViewer` → `MainWindow` dependency** with an interface or signals for what documents need from the shell (status messages, shared panels, active-document state).
4. **Split `ViewportWidget` along the clusters in H1**, one component per commit, starting with the most self-contained (probably the background/environment or the overlays).
5. **Replace `findChild` name lookups** with held, typed pointers owned by the class that creates the widget.
6. **Audit mutable statics and singleton state** (items 6–7, H3) before the exporter branch, as already planned in the namespace-state audit.

## Expanded plans for steps 2 to 6

Each plan below must be read, adjusted and accepted by the owner before the step is implemented. Every step is move-only (no behaviour change), one small commit per class or area, owner builds and tests between commits. Counts come from the same regeneration commands plus the extra ones listed per step.

### Step 2 - typed settings layer

**Problem (observed).** About 690 distinct literal keys are read or written with `QSettings` across `src/`. Prefix counts: `UI/` 27, `pdf3d/` 26, `raytracing/` 25, `Background/` 18, `logviewer/` 10, `Print/` 10, `logging/` 8, `Export/` 8, then a long tail. The same key is often spelled in several files (this session's `UI/workbenchCompactRail`, `UI/workbenchInspectorOverlay`, `UI/workbenchSingleRow`, `UI/compactTree` are each read from more than one place). Typos fail silently and defaults can differ between call sites.

**Target.** One small class per area that owns its keys, defaults, typed getters/setters and a change signal. Nothing outside it spells a key.

**Design.**
- `class WorkbenchSettings` (first, because it is the area just touched): `compactRail()`, `inspectorOverlay()`, `inspectorPinned()`, `singleRowHeader()`, `compactTree()`, `inspectorWidth()`, `canvasPinned()`, `railCollapsed()`, `workspace()`, plus `compactMode()` which sets the whole group. Header-only constants for the keys; `QSettings` created inside, never passed around.
- Same shape for `ViewportSettings`, `BackgroundSettings`, `RayTracingSettings`, `PrintSettings`, `Pdf3dSettings`, `LogSettings`; each lives next to the code that owns the feature (for example `src/Render/BackgroundColor.cpp` already holds 14 sites).
- Keep the stored key strings unchanged, so nothing migrates and an older settings file still works.
- Signals only where something reacts live (density, pin); everything else is plain getters.

**Order.** (a) Workbench keys while the Workbench classes are being extracted (step 1); (b) the five areas with most call sites (`MainWindow` 50, `ViewportWidget` 24, `ModelViewer` 18, `BackgroundColor` 14, `AssImpModelLoader` 11); (c) the long tail only when a file is touched for another reason.

**Risks.** Behaviour must stay identical, including defaults; the regeneration command below lists every key so a before/after diff proves no key was lost. Some keys are built dynamically (for example from a name); those stay as they are and are listed in the audit output instead of being forced into a typed class.

**Verification.** Extract the literal key list before and after (`out/oop-audit/settings_keys_before.txt` / `_after.txt`); the sets must match. Owner test: change a setting in each touched area, restart, confirm it persisted.

```bash
grep -rhoE "(value|setValue)\(\s*(QStringLiteral\()?\"[A-Za-z0-9_/ .-]+\"" src --include=*.cpp | grep -oE "\"[^\"]+\"" | sort -u > out/oop-audit/settings_keys_before.txt
```

### Step 3 - break the `ModelViewer` to `MainWindow` dependency

**Problem (observed).** `ModelViewer.cpp` calls `MainWindow::mainWindow()` at 12 places. They fall into three groups:
1. Fetching the four shared panels in the constructor (lines about 545-548): `materialPropertiesPanel()`, `objectTransformPanel()`, `propertiesTabWidget()`, `visualizationEnvironmentPanel()`.
2. Asking the shell to show a page (about 6133-6148): `showEnvironmentDockPage()`, `showMaterialsPropertiesPage()`, `showTransformationsPropertiesPage()`.
3. Shell actions: `openFile(...)` (two places), `activateWindow()` and `QApplication::alert(...)`.

**Target.** A document knows an interface, not the shell. The shell implements it.

**Design.**
- `class IDocumentHost` (pure abstract, `include/App/IDocumentHost.h`): `SharedPanels sharedPanels()` returning a small struct of the four panel pointers; `void showInspectorPage(InspectorPage page)` (an enum: Document, Materials, Transform, Environment); `bool openFile(const QString&)`; `void requestAttention()`.
- `MainWindow` implements `IDocumentHost`; `ModelViewer` receives an `IDocumentHost*` in its constructor (set where documents are created) instead of calling the static `mainWindow()`.
- Group 2 may become signals on `ModelViewer` (`inspectorPageRequested(page)`) connected by `MainWindow` when it creates the document; that removes the pointer entirely for those calls. Group 1 stays a constructor argument because the panels are needed immediately.
- After this step `ModelViewer.cpp` no longer includes `MainWindow.h`, which also shortens rebuilds.

**Order.** Groups 2 and 3 first (signals and the interface, no panel changes), group 1 last because it interacts with `rebindSharedPanelsTo()`.

**Risks.** Document creation paths (open, new, MVF load, drag/drop) must all pass the host; a missed path would leave a null host. A null-host guard that logs once makes that visible instead of crashing.

**Verification.** `grep -c "MainWindow::mainWindow()" src/App/ModelViewer.cpp` goes from 12 to 0; owner test: open each file type, open the Materials/Transform/Environment pages from the viewport's own buttons, drop a file onto a document, close and reopen documents.

### Step 4 - split `ViewportWidget`

**Problem (observed).** `ViewportWidget.cpp` is 24,369 lines and the header 3,162; about 720 methods and 220 data members by regex count. Existing helpers (`ViewportInteractionController`, `ViewportViewCommands`, `RibbonBar`) show the pattern already works.

**Method.** Do not guess the split; derive it from the code.
1. Generate a member-to-method usage table (which methods touch which `_member`) into `out/oop-audit/viewport_member_usage.txt` (tooling under `tools/oop-audit/`, regenerated by one command).
2. Cluster by shared members. Expected clusters, to be confirmed (hypothesis H1): camera and projection; selection and highlighting; overlays and annotations; background, environment and skybox; display modes and wireframe; floor, shadow and light; picking; transform gizmo; capture and export.
3. Propose each cluster as a class with its own state and a narrow interface; `ViewportWidget` keeps GL context ownership and forwards.

**Rules for each extraction.**
- One cluster per commit; the class owns its state, `ViewportWidget` holds it by pointer or value and exposes only forwarding methods that already exist (no public API change in the first pass).
- Pure data and logic first (selection state, camera maths), GL-bound code last.
- No behaviour change; the owner builds, runs the checks listed for that cluster and confirms before the next one.

**Order (proposed, adjust after step 1 of the method).** Background/environment (self-contained, 18 settings sites already), then selection, then overlays/annotations, then display modes, camera last (most entangled with interaction).

**Risks.** GL state ordering, signal connections made from many places, and the Measurement controller's closeness to the viewport (see the earlier memory note on measurement bloating the widget). Each extraction therefore lists the signals and slots it moves.

**Verification.** `wc -l` and member counts per class before and after; owner test per cluster (for example for selection: click, box and lasso select, hide and isolate, undo; for the background: change colour, gradient, skybox, restart).

### Step 5 - replace `findChild` name lookups with held pointers

**Problem (observed).** `MainWindow.cpp` has 17 `findChild<>(QStringLiteral(...))` lookups by object name plus `qobject_cast` chains (37 sites in total); `ModelViewer.cpp` has 17. Name lookups break silently if a name changes and hide who owns the widget.

**Design.**
- For each lookup, find the code that creates the widget and give that class a typed accessor or signal (for example `workbenchCanvasControls`, `workbenchSelectionActions`, `workbenchCanvasHideTimer` belong to a canvas-controls class, not looked up from the main window by name).
- The creator owns the pointer; others ask the owner. Where several documents each have one, the owner is the document (`ModelViewer::canvasControls()`), not the main window scanning children.
- `QAction` lookups by name (for example `actionViewExploded`) become accessors on the class that builds the menu, or remain `ui->` members when they come from the `.ui` file (those are already typed).

**Order.** Do it together with the class that creates each widget: the canvas-controls lookups with the Workbench canvas class, the rail and header lookups with `WorkbenchRail` / `WorkbenchHeader` (step 1), the rest afterwards.

**Risks.** Low individually, but each lookup must be checked for the case where the widget does not exist yet (documents created before the Workbench layout is enabled).

**Verification.** `grep -c "findChild<[A-Za-z*]*>(QStringLiteral" src/App/MainWindow.cpp` falls from 17 toward 0 step by step; owner test: toggle Workbench/Classic, open and close documents, use canvas controls and selection actions in both layouts.

### Step 6 - mutable statics and singleton state

**Problem (observed and hypothesis).** File-scope statics matched in `ModelViewer.cpp`, `RenderableMesh.cpp`, `SceneTreeWidget.cpp`, `ExplodedViewRuntimeController.cpp`, `TextureDebugPanel.cpp`, `VisualizationEnvironmentPanel.cpp`; singletons `LanguageManager`, `Logger`, `MaterialRegistry`, `MaterialTextureLibrary`, `IsoCornerIcons`. Not yet known which are mutable per-document or per-load state (hypothesis H3). The earlier namespace-state audit already names hidden statics in the Gltf, BRep and AssImp paths.

**Method.**
1. Classify every static and singleton by reading it: constant, cache that is safe to share, registry loaded once, or mutable state tied to a document or a load/export run. Output a table in this folder.
2. For the last class only, move the state into an object owned by the thing it belongs to (the document, or a load/export context object passed down).
3. Shared caches keep a single owner with explicit invalidation instead of ad-hoc `static` locals.

**Order.** After step 3 (documents no longer reach into the shell), and before the exporter branch starts, as the namespace-state memory already requires.

**Risks.** Hidden coupling: some statics exist to share a value between two functions in a file; moving them needs the call chain read first. Threading: importers run on worker threads, so a context object must not be shared across loads.

**Verification.** The classification table; for each moved state an owner test that loads two documents (or exports twice) in a row and confirms nothing leaks from the first into the second.

## Status of step 1

`WorkbenchInspector` (the Inspector's header button, route tabs, docked/card presentation, pin, auto-hide, remembered width and dock chrome) was extracted from `MainWindow` as `include/App/Workbench/WorkbenchInspector.h` and `src/App/Workbench/WorkbenchInspector.cpp`. It never reaches back into the main window; `MainWindow` creates it with a `Hosts` struct and forwards commands. `WorkbenchRail`, `WorkbenchHeader` and `WorkbenchDensity` follow, each after the owner has built and tested the previous one.

## Status of step 2 (typed settings)

Step 2(a) done: `WorkbenchSettings` (`include/App/Workbench/WorkbenchSettings.h`) is the only place that spells the 14 stored Workbench keys (`UI/workbench*`, `UI/compactTree`), with their defaults and types; the key strings are unchanged. `MainWindow`, `WorkbenchInspector`, `WorkbenchDensity`, `WorkbenchRail`, `ModelViewer` and `RibbonBar` use it. Step 2(b) done for every area whose keys are read or written by more than one class: `BackgroundSettings`, `ImportSettings` (now also progressive loading and purge-redundant-nodes), `ViewportSettings` (display, navigation, shading, section capping, performance, MSAA/vsync, floating toolbar), `RayTracingSettings` (with the one-time `pathtracing/*` migration), `GeneralSettings` (undo limit, tree font size, default skybox, tutorial mode, navigation panel pin), `ExportSettings` and `Pdf3DSettings`. Key strings are unchanged.

Deliberately left as they are: keys used by a single class that is already their owner (the `Print/*` keys in `PrintDialog`, `logviewer/*` in `LogViewer`, `logging/*` in `Logger`, `filterBy*/*` and the other dialogs' own geometry). Wrapping those would add a file per dialog without removing any duplicated key. Still open: the Settings dialog is the writer of many of the keys above and still spells them itself; moving it onto the typed classes is a separate step.

Step 3 done: IDocumentHost (include/App/IDocumentHost.h) is implemented by MainWindow and handed to each ModelViewer when it is created (new ModelViewer(this, nullptr)). ModelViewer.cpp, ModelViewerSimulation.cpp and ModelViewerPlot3D.cpp no longer include MainWindow.h or call MainWindow::mainWindow() or its static status and progress helpers; those go through the host (showMessage, showBalloon, beginProgress / setProgress / endProgress, showInspectorPage, openDocument, requestAttention, sharedPanels). The plan counted 12 mainWindow() calls; the status and progress statics (about 45 more) were a fourth group the plan had not listed, and are routed the same way. Other files (ViewportWidget, AssImpModelLoader, the mesh-tool dialogs) still call the statics and are left for later steps.

## Status of step 4 (split `ViewportWidget`)

Done and owner-tested (commit `e249893`). Cohesive clusters now live in their own classes under `include/Viewport/` and `src/Viewport/`: ray-tracing parameters and session settings, the offline ray-traced renderer, Plot3D notes and probe overlays, pick tools, compare panes, plane-gizmo interaction, lighting resources, the lasso tool, display state, the transform-gizmo and scene-light drag controllers, the explosion layout, and the inertia pacer. Where a class needs widget services it takes a small host interface (`ITransformGizmoHost`, `ILightGizmoHost`, `IExplosionHost`) that `ViewportWidget` implements privately. `ViewportWidget` keeps the public API as one-line forwards, the OpenGL drawing and the Qt event handlers. The ray-traced session lifecycle was left in place on purpose: it is entangled with the interaction controller, the presenter and `paintGL`.

## Status of step 5 (typed pointers instead of `findChild` by name)

Done. Workbench header, rail and canvas-overlay widgets are held as typed members; tool windows are found through `ModelViewer::toolWindow<T>()` (registered at creation) instead of `findChild`; toolbar and ribbon actions are reached through `MainWindow::command(Command)`; the material panel's texture metadata labels come from `_ui->`. `TabbedViewportToolbar` was renamed `RibbonBar`. Two real bugs surfaced and were fixed on the way: the Workbench home label was looked up as the wrong widget type, and ribbon group captions did not follow a language change. The remaining `findChild`/`findChildren` calls are style or retranslate sweeps over children and Qt internals, kept on purpose. The last part (the `Command` enum and the label pointers) was built but its owner test is the one pending item.

## Status of step 6 (mutable statics and singletons)

Inventoried and classified in [STATIC_STATE_CLASSIFICATION.md](STATIC_STATE_CLASSIFICATION.md); the scan is `tools/oop-audit/static_state_inventory.py`. Result: no per-document or per-load state found; three findings are left for an owner decision (global cancel flag read by the importer, static render-pass context, MVF embedded-image temp files accumulating).

## Also done during the refactor

Live language switching was audited: the material panel's code-built texts, the Start Page, the Exploded View panel's self-set texts, and a few tooltips and titles now follow `LanguageManager::languageChanged`. Dialogs that are built when opened still keep the language they were opened in.
## Gates

No code is changed by this audit. Per the working rules, refactors start only after the owner has tested and confirmed the current uncommitted batch, and each step is a separate commit that the owner builds and tests.
