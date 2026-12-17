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

1. **Three god classes.** `ViewportWidget` is by far the largest unit in the repository (24k lines, ~720 methods). It already has helper classes (`ViewportInteractionController`, `ViewportViewCommands`, `TabbedViewportToolbar`), so the split has started but the core still holds rendering state, selection, camera, overlays and settings together.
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

## Gates

No code is changed by this audit. Per the working rules, refactors start only after the owner has tested and confirmed the current uncommitted batch, and each step is a separate commit that the owner builds and tests.
