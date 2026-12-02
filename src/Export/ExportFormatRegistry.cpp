#include "ExportFormatRegistry.h"

#include "GltfWriter.h"
#include "ObjWriter.h"
#include "PlyWriter.h"
#include "StlWriter.h"
#include "ThreeMfWriter.h"
#include "UsdWriter.h"

const IModelWriter* ExportFormatRegistry::ownWriterFor(const QString& formatId)
{
    static const GltfWriter gltfWriter{}; // stateless: everything per export lives in write()
    static const ObjWriter objWriter{};
    static const PlyWriter plyWriter{};
    static const StlWriter stlWriter{};
    static const ThreeMfWriter threeMfWriter{};
    static const UsdWriter usdWriter{};
    if (formatId == QLatin1String("glb2") || formatId == QLatin1String("gltf2"))
        return &gltfWriter;
    if (formatId == QLatin1String("obj") || formatId == QLatin1String("objnomtl"))
        return &objWriter;
    if (formatId == QLatin1String("stl") || formatId == QLatin1String("stlb"))
        return &stlWriter;
    if (formatId == QLatin1String("ply") || formatId == QLatin1String("plyb"))
        return &plyWriter;
    if (formatId == QLatin1String("3mf"))
        return &threeMfWriter;
    if (formatId == QLatin1String("usda") || formatId == QLatin1String("usdc") || formatId == QLatin1String("usdz"))
        return &usdWriter;
    return nullptr;
}
