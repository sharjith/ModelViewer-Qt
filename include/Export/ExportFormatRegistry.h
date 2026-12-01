#pragma once

#include <QString>

class IModelWriter;

// Maps a format id from the export dialog to the writer that handles it. Formats without an own writer are written by
// Assimp (AssImpMeshExporter), which stays the path for every format we do not write ourselves.
class ExportFormatRegistry
{
public:
    // The own writer for a format id ("glb2" / "gltf2": GltfWriter, "obj" / "objnomtl": ObjWriter, "stl" / "stlb": StlWriter, "ply" / "plyb": PlyWriter, "3mf": ThreeMfWriter, "usda" / "usdc": UsdWriter), or nullptr when Assimp writes that format.
    static const IModelWriter* ownWriterFor(const QString& formatId);
};
