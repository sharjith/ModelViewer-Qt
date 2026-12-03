# V2 design: general USD variant sets (geometry, placement, visibility)

Status: written 3 December 2026 as a proposal for the owner's review; nothing here is accepted until the owner says so. Belongs to step V2 of [USD_PLAN.md](USD_PLAN.md). Samples are named by neutral description (the Pixar skeleton example and the Pixar kitchen set are public sample sets).

Labels: **[Obs]** read in the code or measured, **[Hyp]** not confirmed, **[Rec]** recommendation, **[Dec]** needs the owner.

## 1. What a user gets

Open a USD file whose variant sets change more than materials (levels of detail, alternative parts, shown or hidden props, moved parts), see each set in the Variants panel, switch each set on its own, and see the model change. Export keeps the chosen state (V4 later writes the sets back as USD variant sets).

## 2. What the files need (measured)

`usd_spike variants` on the samples (output under `out/usd/survey/`):

| File | Sets | What they change [Obs] |
|---|---|---|
| Pixar skeleton example (HumanFemale) | `geometricLOD` (full, medium, low) on the group; `rigComplexity` (high, faceBones, reduced) on the group and on 8 parts | **LOD:** low drops 67 of the 89 meshes of full, changes 20 meshes' geometry, 28 bindings, 2 visibilities; medium drops 47 meshes, changes 40 geometries, 50 bindings. It adds no meshes. **Rig:** the two other rigs remove 1,229 blend shape prims and change 28 other properties; no mesh changes |
| Pixar kitchen set | 350 prims carry sets, 392 sets, 954 variants, about 692 extra meshes beside 488 (2.4 times) | `modelingVariant` (alternative geometry, placement, extra parts, e.g. one nail or the other, pan A or B) and `shadingVariant` (display colour, other data) |
| Apple samples | material-only sets (done in V1) and animation sets (done in U7e) | |

**[Obs]** The common shapes are therefore: (a) a variant shows a **subset** of the base (LOD, hidden parts), (b) a variant **replaces** a part (another mesh at the same place), (c) a variant **moves** a part, (d) a variant changes **materials** (done).

## 3. What the viewer has today [Obs]

- One active variant index per source file (`SceneGraph::setActiveVariant`, `_activeVariantByFile`), one list of names per file (`GltfVariantData`), per mesh a map variant to material (`MaterialVariantsPanel`, `ModelViewer::activateVariant`, which loops over the file's meshes and swaps materials).
- The panel shows file, then "Default", then the variants as radio items. A selection replaces the previous one, so two independent sets cannot be shown.
- Meshes have an initial visibility (`initiallyVisible`, set by the loaders), a logical visible set (the "swap visible" feature) and node transforms. glTF `KHR_node_visibility` already drives node visibility in the animation path.
- MVF and scene states store the active variant per file.

## 4. Proposed model

A **variant set** is a named group of mutually exclusive variants with its own selection. Each variant carries a **delta** against the file's own selection (the base the importer builds):

| Part of a delta | Meaning | Reuses |
|---|---|---|
| material mapping | per mesh, which material | V1 structure (unchanged) |
| hidden / shown nodes | nodes (and so their meshes) that are not shown / shown only in this variant | visibility table, as `KHR_node_visibility` |
| transform overrides | per node, a local transform | node transform of the scene graph |
| extra subtrees | nodes and meshes that exist only in this variant, converted at import, hidden by default | normal import of a subtree |

Selecting a variant of a set: undo the delta of the set's previous variant, apply the new one. Independent sets do not reset each other. A replaced part is "base subtree hidden + variant subtree shown", so geometry replacement needs no new mechanism.

**Conflicts [Rec]:** two sets that touch the same node (for example `geometricLOD` on the group and a part's own set) are resolved by the order of the sets in the file (the outer, stronger set first); the panel shows a set whose holder is hidden by another set's choice as greyed out. **Nested sets** (a set inside a variant of another set, found in the kitchen) belong to the variant that contains them: their extra nodes carry the owner variant, and the set is only enabled while that variant is active.

## 5. Importer algorithm

For each holder prim and each set (the same loop as `collectMaterialVariants`, which already switches variants through the session layer and re-reads prims from paths after each switch):

1. Snapshot the base: for every prim below the holder its signature (`signaturesBelow` exists: geometry, visibility, bindings, transform, other).
2. For each variant: switch the selection, snapshot again, diff against the base.
   - prim only in base: hidden in this variant;
   - prim only in the variant: **extracted** as an extra subtree (converted by the normal node builder, initial visibility false, tagged with set and variant);
   - same path, geometry changed: base prim hidden, variant prim extracted as a sibling;
   - transform changed: override;
   - bindings changed: material mapping (V1 code);
   - "other" changes only (blend shapes, rig data, custom data): not carried; named in the report.
3. Restore the selection, clear the caches (as now).

**Cost [Obs, from the kitchen numbers]:** step 2 doubles the converted geometry on the kitchen (692 extra meshes beside 488) and its time scales with the number of variants (954 selections to switch and diff). **[Rec]** do the diff for all sets but **extract geometry only on first use** once L1 exists; until then extract eagerly under a cap (section 7, question 1).

## 6. Viewer side

- `GltfVariantData` becomes a list of sets, each with names, selection and per-variant deltas; the glTF path keeps one set (`KHR_materials_variants`), so nothing changes for glTF files. **[Hyp]** this is a header-level change used by about ten files (`rg variantNames` lists them); the compile impact must be checked before the step starts.
- `ModelViewer::activateVariant(file, set, variant)` applies the delta: materials (existing code), then node visibility and transform overrides through the scene graph, then one display-list update and one repaint (as `onMeshBatchReady` paces them).
- Panel: file, then set, then variants (a set level; a file with a single set shows exactly what it shows today). **[Dec]** tree levels or one combo box per set (section 7, question 2).
- Hidden variant meshes are excluded from bounds, statistics, picking, section capping and export, as any hidden mesh is today.
- MVF and scene states store the selection per set (a list instead of one index). Old files read as one set.

### glTF compatibility (rule of the design)

- A file with one set, which is every glTF and every V1 USD file, shows the panel exactly as today: file row, "Default", then the variants. The set row appears only when a file has two or more sets.
- The glTF data stays one set built from `KHR_materials_variants`; the new per-variant parts (hidden nodes, overrides, extra subtrees) are empty for it, so activation runs the existing material code only.
- The existing buttons keep their meaning for a glTF file: "Capture Current as Variant", "Set Default" and "Delete" act on the file's single set. On a multi-set file they act on the selected set row (Capture and Delete stay available only for the user-authored set, the one that exports to `KHR_materials_variants`).
- `GltfWriter`, the glTF exporter path and MVF keep reading one list of names and one active index per file; a set list is added next to them, never in place of them. Old MVF files read as one set.
- **Gate:** the glTF-Sample-Assets variant models (for example the shoe with variants) and a glTF export round trip must behave as before at every V2 step; this is part of each step's test.

## 7. Questions for the owner

1. **Extraction on import.** Extract geometry for every variant at load (simple; the kitchen load grows and uses more memory), only up to a cap (**[Rec]** a setting "Import geometry variants: all / up to N meshes / selected only", default up to a cap with a report line when the cap stops it), or wait for L1 and do it on demand? **[Rec]** the cap now, on demand later.
2. **Panel shape.** Tree with a set level (keeps radio items and the existing context menu), or one combo box per set above the list. **[Rec]** tree with a set level; a combo box scales badly to the kitchen's 350 holders.
3. **Kitchen scale.** 350 holders each with a set would make the panel enormous. **[Rec]** show only sets that have a visible effect on the shown model and group holders by their first ancestor assembly; a filter box for the rest.
4. **Names.** The base entry of every set: "(file's selection: name)" instead of a generic "Default".
5. **Rig sets.** `rigComplexity` swaps the skeleton and removes blend shapes; no mesh changes. **[Rec]** list the set as not carried (report line) until blend shapes are imported; it is a separate step.
6. **Export.** In V2 an export writes the model as shown (chosen variants applied, the others dropped) for non-glTF formats, and keeps `KHR_materials_variants` for glTF as today; USD `VariantSet` export is V4.

## 8. Steps and gates

| Step | Content | Test |
|---|---|---|
| V2a | Subset variants (hidden / shown nodes): the data model, the set level in the panel, activation, persistence of the selection. First sample: the skeleton example's LOD set (low and medium show fewer meshes) | switch full, medium, low: the visible mesh count follows the survey (89, 42, 22); the animation keeps playing; save and reload an MVF |
| V2b | Replacement and extra subtrees (geometry that differs per variant), eager under the cap | a hand-made file with a geometry variant; kitchen nail and pan variants |
| V2c | Transform overrides | a hand-made file with a placement variant |
| V2d | Nested and conflicting sets, grey-out rules | kitchen assembly with variant sets inside variants |
| V2e | Lazy extraction on first use (after L1) | kitchen load time and memory not worse than the current run |

Each step ends at a build and test for the owner (AGENTS.md); the importer part of each is checked first outside the viewer with `import_check` (mesh counts and visible sets per variant against `usd_spike variants`).

## 9. Not in V2

Rig and blend shape variants, `displayColor`-only sets (V3, after the set level exists), saving variants as USD sets (V4), animated visibility.
