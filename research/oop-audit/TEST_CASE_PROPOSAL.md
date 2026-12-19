# Proposal: automated test cases after the OOP refactor

Date: 2026-12-19. Status: **proposal**, nothing built or run. Owner acceptance: none yet.
Basis: the structure left by refactor steps 1 to 6 (see [OOP_AUDIT.md](OOP_AUDIT.md)) and the tests already in `tests/`.

## What exists today (observation)

- `tests/CMakeLists.txt`, enabled with `-DMV_BUILD_TESTS=ON`. Each test is its own executable that compiles only the few sources it covers plus `Qt6::Core`, so it never links the application.
- Style: a small `CHECK` macro and a counter in each file (see `tests/mvf_tests.cpp`), run through CTest. No QTest, no test framework.
- About 11,800 lines in six executables (simulation readers, Plot3D, 3D PDF, exploded view, MVF rules, import trace) plus per-format folders (`3dxml`, `inventor`, `jt`, `parasolid`) and the opt-in `tests/render` OpenGL checks.
- Not covered: the settings layer, anything under `include/App/Workbench`, the typed host interfaces, the viewport controller classes extracted in step 4, translations, and import/export round-trips as a whole.

## Why the refactor makes more testing possible (hypothesis, to be proven by the first tests)

Steps 1 to 4 turned logic that lived inside `MainWindow`, `ModelViewer` and `ViewportWidget` into classes with narrow inputs. A class that takes its collaborators through a small interface (`IDocumentHost`, `ITransformGizmoHost`, `ILightGizmoHost`, `IExplosionHost`) can be driven with a hand-written fake. The first test that needs a real `MainWindow` or GL context would show where that is not yet true.

## Proposed layers, in order of value for effort

### Layer 1: pure logic, no GUI (same harness as today)

| Area | What to assert | Sources compiled in | Effort |
|---|---|---|---|
| Typed settings (`WorkbenchSettings`, `ViewportSettings`, `ImportSettings`, `GeneralSettings`, `ExportSettings`, ...) | Each getter returns its documented default on an empty store; set then get round-trips; clamps hold (for example canvas hide time 500..20000); stored key strings are the old ones, so an existing settings file still loads (compare against a literal list of keys) | the `*Settings.cpp` files | Low |
| `InertiaPacer` | frame and timer stepping decisions, pan remainder, clock scale for a fixed list of inputs | `InertiaPacer.cpp` | Low |
| `ExplosionLayoutController` through a fake `IExplosionHost` | `NothingToExplode` / `Rescaled` / `Recomputed` results for three or four scripted scenes | that class + fake | Medium |
| Transform and light drag controllers through fake hosts | a drag sequence produces the expected transform and one undo entry | those classes + fakes | Medium |
| `RayTracingParameters`, `RtSessionSettings` | defaults, clamps, `applyTo` forwards every field (use a recording fake session) | those classes | Low |
| `LanguageManager` and translations | every `.ts` file has no `unfinished` entries for de/es/fr/it and the same `%1`/`%n` placeholders as its source text (port `out/ts_probe/check_ts.py` into `tools/` and call it from CTest); no duplicate source in one context | python script + `.ts` | Low |
| `StaticState` rules | the inventory script reports no new class F item (compare against the classification table in `STATIC_STATE_CLASSIFICATION.md`) | script | Low |

### Layer 2: widgets offscreen, with the `CHECK` macro

Run with `QT_QPA_PLATFORM=offscreen` and a bare `QApplication`; link `Qt6::Widgets` for these executables only. Nothing needs OpenGL. Events are driven through Qt's public API (`QAbstractButton::click()`, `QApplication::sendEvent`), and signals are observed with a lambda that bumps a counter, because `QTest` and `QSignalSpy` are not available (see Decisions).

| Widget | Assertions |
|---|---|
| `WorkbenchInspector` | pin and overlay toggles change presentation and persist; width is remembered; `retranslate()` changes button text |
| `WorkbenchRail` | clicking a workspace emits the signal and checks the button; collapse hides labels; tooltips are non-empty |
| `WorkbenchDensity` | compact bundle applies the three settings in one step |
| `RibbonBar`, `FileToolbar` | each `MainWindow::Command` produces a button whose action is the one `command()` returns; changing language changes group captions |
| `MaterialPropertiesPanel` | section tabs switch pages; language change updates the tabs, chip, footer and group titles (this was the last bug found by hand) |
| `StartPageWidget` | language change rebuilds the page and keeps the "Show on startup" state |

The `MainWindow` itself is too large to construct in a test today. Where a widget needs one, give it a fake `IDocumentHost` rather than a real window. If that turns out to be impossible for a particular widget, record it as a finding instead of building the window.

### Layer 3: round trips on shipped sample data (opt-in)

Gate behind `-DMV_BUILD_ROUNDTRIP_TESTS=ON` and a sample-folder path argument, like `MV_SIMULATION_SAMPLES_DIR`. Samples stay under ignored `out/` or outside the repository, per `AGENTS.md`; the tests read them, never copy them.

- Import a small model, export to glTF/GLB, import again; compare mesh count, vertex and index counts, material count and names, node names, transforms within a tolerance.
- Save to MVF and reload; same comparison plus view state.
- Load two files one after the other in one process and compare the second result with a fresh-process load. This is the "nothing leaks from the first document" check step 6 asked for; it also covers the cancel flag and temp-image findings if they are changed.

These need the real importer, which links Assimp, OpenCascade and others, so they are slow to build. They belong in their own executable that is not part of the default test build.

## Not proposed

- Pixel comparison of GL output. Fragile across drivers; `tests/render` already holds the few opt-in checks.
- Full `MainWindow` or `ModelViewer` construction in a unit test.
- Mouse-driven end-to-end scripts of the whole application.

## Suggested order and gates

1. **T1** typed settings + translation checker + static-state check (Layer 1, rows marked Low). One CMake target each, no new dependencies. Owner builds with `-DMV_BUILD_TESTS=ON` and runs CTest.
2. **T2** pacer, explosion, drag controllers, ray-tracing parameters with fakes.
3. **T3** offscreen widget tests, starting with the Workbench classes and the language-change cases.
4. **T4** round-trip executable on sample data.

Each is a separate commit, and per `AGENTS.md` I would not build or run any of them: you build, run CTest and confirm before the next one starts.

## Decisions (owner, 2026-12-19)

1. **Qt6::Test: not now.** Qt comes from vcpkg with `default-features: false` for `qtbase`, and the installed tree has no `Qt6Test`. Using it would mean adding a testlib feature to `vcpkg.json` and rebuilding `qtbase`, so the owner chose to leave it. Widget tests use the `CHECK` macro with a bare `QApplication`. Revisit only if a test needs real mouse or keyboard simulation that the public API cannot do.
2. **Translation checker: de/es/fr/it only.** English entries need no translation into English and stay `unfinished` by convention.
3. **Round-trip samples: two fixed inputs, referenced by neutral ID only.** The owner named a CAD assembly and a glTF skateboard. In tracked files they are called **RT-1** (assembly) and **RT-2** (glTF). The mapping to local paths and hashes goes in the local manifest under `out/`, never in the repository.