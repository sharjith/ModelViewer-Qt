# Qt Inspector density: `.ui` audit and design

Status: audit of the `.ui` files complete; design proposed, not implemented. Observations come from reading the files under `ui/`; the target sizes come from the Web workbench review notes (`PANEL_REVIEW_AND_ACCEPTANCE.md`). Nothing here has been measured at runtime yet.

## 1. Audit (observations)

| Panel (`.ui`) | Lines | Group boxes | Notable sizes |
|---|---|---|---|
| `Materials/MaterialPropertiesPanel.ui` | 5579 | 8 | 28 double spin boxes, 135 labels, 31 push buttons, 36 tool buttons; 24 texture slot buttons fixed 96x96; scalar tab 34 label/field rows in one flat 2-column grid; fonts 7 pt on some labels; spacing 2-6, margins 0-2; no style sheets |
| `Viewport/VisualizationEnvironmentPanel.ui` | 1486 | 9 (non-collapsible) | the hosting `QScrollArea` has minimum size 450x650, so the Inspector cannot be narrower than about 450 px; 8 sliders, 7 spin boxes, 12 check boxes; spacing 5 |
| `Scene/ObjectTransformPanel.ui` | 408 | 3 | 9 spin boxes, no width cap (they stretch); minimum height 613 |
| Simulation, Plot 3D panels | code-built | - | built in `src/Simulation/UI` and `src/Plot3D/UI`; to be measured in step 1 |

Observations that drive the design:
1. Fixed minimum sizes, not fonts, set how wide the Inspector must be (Environment 450 px; Materials spin boxes and the 96 px texture buttons).
2. Controls use the native style height; no panel applies a shared field or row height.
3. Flat lists (Materials scalars, Environment group boxes) hide most content below the fold; the Web groups them into collapsible sections.
4. Spin boxes stretch to the full column; the Web caps numeric fields at about 140 px.
5. No `.ui` carries a style sheet, so a shared Workbench style can be applied from code without fighting per-panel styles.

## 2. Target (from the Web)

Fields 24 px, rows 28 px, numeric fields at most 140 px wide, collapsible section headers, compact tab rows, 11-12 px text. Environment opens Lighting, Punctual lights and Sky box; the rest are collapsed.

## 3. Design

1. **Shared Workbench Inspector style**: one function applied to the right-panel host in Workbench layout only (Classic untouched). It sets the field/combo/spin box minimum height 24, row spacing 4, panel margins 6, 11 px font for labels, and a 140 px maximum width for `QDoubleSpinBox`/`QSpinBox` in two-column forms.
2. **Collapsible sections**: reuse the `MaterialSection` pattern (header button with arrow, body) for Environment (9 group boxes), Transform (3), Simulation and Plot 3D. Open sections are remembered per panel.
3. **Lower the minimum widths**: replace the Environment scroll area's 450x650 minimum with a width minimum of about 300; scale the texture slot buttons from 96 to 64 px in Workbench layout.
4. **Textures and Physical tabs**: group slots into collapsible sections like the Properties tab.
5. **Acceptance**: Inspector usable at 320 px width; no horizontal scroll bar; Classic layout unchanged.

## 4. Open points

- Measure the code-built Simulation and Plot 3D panels at runtime before step 3.
- Confirm Classic stays as it is (recommended).
