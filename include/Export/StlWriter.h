#pragma once

#include "IModelWriter.h"

// Writes STL: format id "stlb" (binary) or "stl" (ASCII).
//
// STL holds triangles only. The node transforms are applied to the vertices (STL has no hierarchy), a polygon with more than three
// corners is split into a fan of triangles, lines and points are left out (and listed as a warning). The normal of each facet is
// computed from the triangle that is written, so it agrees with the winding even for a mirrored node. No unit is stored: the
// coordinates are the scene's own.
//
// Binary: an 80-byte header that does not start with "solid", the triangle count, and 50 bytes per triangle (attribute bytes 0).
// ASCII: one `solid` per mesh, named after the mesh.
class StlWriter : public IModelWriter
{
public:
    ExportResult write(const ExportRequest& request) const override;
};
