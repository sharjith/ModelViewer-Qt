#include "ExportFormatRegistry.h"

#include "GltfWriter.h"

const IModelWriter* ExportFormatRegistry::ownWriterFor(const QString& formatId)
{
    static const GltfWriter gltfWriter{}; // stateless: everything per export lives in write()
    if (formatId == QLatin1String("glb2") || formatId == QLatin1String("gltf2"))
        return &gltfWriter;
    return nullptr;
}
