#pragma once

#include "IModelWriter.h"

// Writes USD (OpenUSD): format id "usda" (text), "usdc" (binary crate) or "usdz" (package). Step U5: geometry, normals, the first UV set, vertex
// colours (or the material's flat colour), the node hierarchy with its transforms, the stage's up axis and metersPerUnit. Step U6: a
// UsdPreviewSurface per material with its textures (images beside the file in "<name>_textures", or inside the .usdz package).
// See research/usd/USD_RESEARCH.md, 4.4. The pxr code lives in UsdStageWriter (no Qt there).
class UsdWriter : public IModelWriter
{
public:
    ExportResult write(const ExportRequest& request) const override;
};
