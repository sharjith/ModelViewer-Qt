#pragma once

#include "IModelWriter.h"

// Writes Wavefront OBJ with its MTL file: format id "obj", or "objnomtl" for the OBJ without a material file (no MTL, no texture copies,
// no colour baking).
//
// The OBJ lists, per mesh, the positions, texture coordinates and normals it uses (equal values are written once per mesh), then a group
// with its material and its faces (triangles as `f`, two-index faces as `l`, single points as `p`). The node transforms are applied to the
// vertices, as OBJ has no hierarchy. Vertex colours that live in the vertices are turned into coloured copies of the material first
// (ObjColourBaking); a colour written beside the position is not used, because readers such as Assimp multiply it with the material colour.
//
// The MTL holds the classic values of the scene's materials (Kd, Ka, Ks, Ke, Ns, d, Ni, illum, map_Kd, bump) and the PBR extension lines
// (Pm, Pr, map_Pm, map_Pr, map_Ke, norm) that the viewer's own importer and most PBR-aware readers understand. Textures are copied to
// `<name>_textures` next to the file (PNG and JPEG unchanged, other formats encoded). Material names are unique and contain no spaces.
class ObjWriter : public IModelWriter
{
public:
    ExportResult write(const ExportRequest& request) const override;
};
