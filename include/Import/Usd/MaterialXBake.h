#pragma once

// Evaluates a MaterialX colour graph found in a USD material (Apple's tools write colour grading such as hue shifts, tints and masks as
// MaterialX nodes next to or instead of a UsdPreviewSurface) and bakes the result into one image. Qt-free: this header and its .cpp are the
// only places besides the importer that include pxr headers (see UsdRuntime.h).
//
// The nodes that are supported are the per-pixel ones the sample files use: image (colour, float, vector), mix, add, multiply, power,
// saturate, clamp, rgb<->hsv, separate3/combine3, dot and the float/half convert. RealityKit's lighting nodes (environment radiance,
// background blur) cannot be evaluated outside RealityKit: the radiance is taken as black (the unlit colour is the albedo alone) and the
// background blur as white. Texture coordinates other than the mesh's own set, and any other node, make the evaluation fail so that the
// importer can fall back (it never guesses silently).

#include <string>
#include <vector>

#include <pxr/pxr.h>
#include <pxr/base/tf/token.h>
#include <pxr/usd/usd/timeCode.h>
#include <pxr/usd/usdShade/shader.h>

namespace UsdImport
{

class MaterialXBake
{
public:
    // One baked image: JPEG bytes, as the importer embeds them.
    struct Image
    {
        std::vector<unsigned char> bytes;
        int width = 0;
        int height = 0;
    };

    // maxSize: the longer side of the result is at most this many pixels (the images of the graph are sampled by their relative position).
    explicit MaterialXBake(int maxSize = 4096) : _maxSize(maxSize) {}

    // The colour output `outputName` of `node`, evaluated per pixel. False with `message` set when the graph holds something that is not supported.
    bool bakeColor(const PXR_NS::UsdShadeShader& node, const PXR_NS::TfToken& outputName, PXR_NS::UsdTimeCode time, Image& out, std::string& message) const;

    // True for a node that is part of a graph to evaluate, false for the ones the importer reads itself (UsdUVTexture, image, normal map).
    static bool isGraphNode(const std::string& shaderId);

private:
    int _maxSize;
};

} // namespace UsdImport
