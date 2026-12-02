// USD colour spaces for texture images (step C1). The viewer treats a colour texture (base colour, emissive) as sRGB-encoded Rec.709. A USD
// file may declare another space on the texture: `srgb_p3d65_scene` (Display P3), a linear space (`lin_rec709_scene`, `lin_p3d65_scene`,
// `lin_ap1_scene` = ACEScg) and others. This converts such an image to sRGB Rec.709 once at import, so the viewer needs no change.
// Authority: AOUSD Core Specification 1.1.0, chapter Color (research/usd/USD_SOURCES.md, F7). Qt-free.
#pragma once

#include <cstddef>
#include <string>
#include <vector>

namespace UsdImport
{
enum class Gamut { Rec709, P3D65, AP1 };

struct ColorSpaceInfo
{
    Gamut gamut = Gamut::Rec709;
    bool linearEncoded = false; // false: sRGB transfer curve
    // Nothing to do: the image already is sRGB-encoded Rec.709 (also what an unknown or data space falls back to).
    bool needsConversion() const { return gamut != Gamut::Rec709 || linearEncoded; }
};

// Reads a colour space token (`srgb_texture`, `srgb_p3d65_scene`, `lin_ap1_scene`, `raw`, ...). Unknown tokens give "no conversion".
ColorSpaceInfo classifyColorSpace(const std::string& token);

// Decodes an embedded image (any format stb reads), converts its colour to sRGB Rec.709 (alpha untouched, out-of-gamut values clamped) and
// encodes it again: PNG when the source is a PNG or carries alpha, JPEG otherwise. Decoding never flips the image. Returns false with a
// message when the image cannot be read.
bool convertImageToSrgb(const ColorSpaceInfo& from, const unsigned char* bytes, size_t size, const std::string& sourceExtension,
                        std::vector<unsigned char>& out, std::string& outExtension, std::string& message);

// One pixel: values 0..1 as stored in the image -> linear Rec.709. Used by the MaterialX evaluator for its images as well.
void toLinearRec709(const ColorSpaceInfo& from, const float encoded[3], float linear[3]);
} // namespace UsdImport
