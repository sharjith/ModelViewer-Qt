#pragma once

#include <QHash>
#include <QMap>
#include <QString>
#include <QStringList>
#include <QVector>

// ---------------------------------------------------------------------------
// GltfVariantData
//
// Data structures for KHR_materials_variants extension support.
//
// A glTF file may declare named material variants at the root level.  Each
// mesh primitive then carries a list of mappings: which material index to use
// for each variant.  The primitive's own "material" field remains the fallback
// (default) material shown when no variant is active.
//
// These structures are populated by AssImpModelLoader::parseGltfVariants()
// during import and stored in SceneGraph keyed by source file path.
// SceneMesh holds a per-mesh copy of the mappings and a pre-built
// Material for every material index referenced by its variants.
// ---------------------------------------------------------------------------

// Mapping for one mesh primitive: which material index is used by which
// subset of variants.  A single primitive may have several mappings (one
// per material that is referenced by at least one variant).
struct GltfVariantMapping
{
    int           materialIndex  = -1;   // index into aiScene::mMaterials[]
    QVector<int>  variantIndices;        // which variant indices use this material
};

// One independently chosen group of variants (USD variant sets, step V2a). variantNames of the file is the flat list of all sets; a set owns the
// range [first, first + count). glTF files have no sets here: the whole list is one implicit set.
struct GltfVariantSet
{
    QString label;      // shown as the set's row when the file has more than one set
    int     first = 0;
    int     count = 0;
    int     selected = -1;  // index into variantNames of the variant the file selects itself (-1: none); the radio mark starts there
};

// All variant information for one loaded glTF/GLB file.
struct GltfVariantData
{
    QString     sourceFile;   // absolute path of the source file

    // Ordered list of variant names declared in
    // extensions.KHR_materials_variants.variants[].name
    QStringList variantNames;

    // Key:   aiScene::mMeshes[] index (flat primitive index, matching
    //        AssImpMeshData::sceneIndex before global-scene merging).
    // Value: variant→material mappings for that primitive.
    //        Empty entry means the primitive has no variant overrides.
    QHash<int, QVector<GltfVariantMapping>> meshVariantMappings;

    // Variant sets (empty for glTF and for files with a single flat list) and, for sets whose variants show a different subset of the meshes,
    // per variant (index into variantNames) the scene meshes (SceneMesh::getSceneIndex, of this file) it hides and the ones it shows compared
    // with the file's own selection.
    QVector<GltfVariantSet> sets;
    QHash<int, QVector<int>> hiddenMeshes;
    QHash<int, QVector<int>> shownMeshes;

    bool isEmpty() const { return variantNames.isEmpty(); }

    // Index of the set a variant belongs to (0 when the file has no sets).
    int setOfVariant(int variantIndex) const
    {
        for (int i = 0; i < sets.size(); ++i)
            if (variantIndex >= sets[i].first && variantIndex < sets[i].first + sets[i].count)
                return i;
        return 0;
    }
    int setCount() const { return sets.isEmpty() ? 1 : sets.size(); }
    // True when variants carry visibility effects: the edit commands (capture, delete, set default) work on a flat material list only.
    bool hasSubsetEffects() const { return !hiddenMeshes.isEmpty() || !shownMeshes.isEmpty(); }
};
