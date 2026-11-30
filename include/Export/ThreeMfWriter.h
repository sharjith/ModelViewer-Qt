#pragma once

#include "IModelWriter.h"

// Writes 3MF (3D Manufacturing Format): format id "3mf".
//
// A 3MF file is a ZIP package with the model as XML (3D/3dmodel.model). Each mesh becomes one object (a mesh used by several nodes is
// stored once); each use of it in the node tree becomes a build item with that node's world transform. A mirrored node would give an
// item with a negative determinant, which 3MF does not allow, so such a use gets an object of its own with the transform applied and the
// winding reversed. Polygons are split into triangles; lines and points are left out (and listed as a warning).
//
// Colours: the diffuse colour (and opacity) of each material is a `basematerials` entry that the objects refer to. Vertex colours become a
// colour group of the Materials extension (namespace m, not marked as required, so a reader without it still opens the geometry) that
// the triangles of that object refer to, one colour per corner. Textures are not written.
//
// Unit: the file declares the unit of the scene (from ExportRequest::metresPerSceneUnit) when it is one that 3MF knows (micron,
// millimetre, centimetre, inch, foot, metre) and the coordinates are written unchanged; otherwise it declares millimetre and the
// export logs a warning. No axis conversion is made (3MF is Z up; the scene's axes are written as they are).
class ThreeMfWriter : public IModelWriter
{
public:
    ExportResult write(const ExportRequest& request) const override;
};
