#pragma once

#include "IModelWriter.h"

// Writes USD (OpenUSD): format id "usda" (text) or "usdc" (binary crate). Step U5: geometry, normals, the first UV set, vertex colours (or the
// material's flat colour), the node hierarchy with its transforms, the stage's up axis and metersPerUnit. Materials with textures and the
// .usdz package follow in step U6 (research/usd/USD_RESEARCH.md, 4.4). The pxr code lives in UsdStageWriter (no Qt there).
class UsdWriter : public IModelWriter
{
public:
    ExportResult write(const ExportRequest& request) const override;
};
