#pragma once

#include "IModelWriter.h"

// Writes PLY: format id "plyb" (binary, little endian) or "ply" (ASCII).
//
// One vertex element for the whole scene (the node transforms are applied, as PLY has no hierarchy) with x y z, then nx ny nz, s t and
// red green blue alpha when any mesh has normals, texture coordinates or vertex colours, then one face element (`vertex_indices`).
// Polygons keep their corners (a polygon of more than 255 corners is split into triangles); a mirrored node has its winding turned so
// the normals still point outwards. Lines and points are left out (and listed as a warning). Colours are written as 8-bit values;
// a mesh without colours gets white where others have them. No unit is stored: the coordinates are the scene's own.
class PlyWriter : public IModelWriter
{
public:
    ExportResult write(const ExportRequest& request) const override;
};
