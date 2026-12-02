#include "Usd/ColorSpace.h"

#include "ThirdParty/stb_image.h"

#define STB_IMAGE_WRITE_STATIC
#define STB_IMAGE_WRITE_IMPLEMENTATION
#include <stb_image_write.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <memory>
#include <thread>

namespace UsdImport
{
namespace
{
float srgbDecode(float c)
{
    return c <= 0.04045f ? c / 12.92f : std::pow((c + 0.055f) / 1.055f, 2.4f);
}

float srgbEncode(float c)
{
    c = std::min(1.0f, std::max(0.0f, c));
    return c <= 0.0031308f ? c * 12.92f : 1.055f * std::pow(c, 1.0f / 2.4f) - 0.055f;
}

// Linear gamut -> linear Rec.709 (D65). P3-D65 is the published matrix; AP1 (ACEScg) includes the Bradford D60 -> D65 adaptation.
const float P3ToRec709[9] = { 1.2249401f, -0.2249404f, 0.0f, -0.0420569f, 1.0420571f, 0.0f, -0.0196376f, -0.0786361f, 1.0982735f };
const float Ap1ToRec709[9] = { 1.7050509f, -0.6217921f, -0.0832588f, -0.1302564f, 1.1408047f, -0.0105483f, -0.0240033f, -0.1289687f, 1.1529720f };

void applyMatrix(const float* m, float rgb[3])
{
    const float r = rgb[0], g = rgb[1], b = rgb[2];
    rgb[0] = m[0] * r + m[1] * g + m[2] * b;
    rgb[1] = m[3] * r + m[4] * g + m[5] * b;
    rgb[2] = m[6] * r + m[7] * g + m[8] * b;
}

std::string lowered(const std::string& text)
{
    std::string out = text;
    for (char& c : out)
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return out;
}

void writeToVector(void* context, void* data, int size)
{
    auto* out = static_cast<std::vector<unsigned char>*>(context);
    const unsigned char* bytes = static_cast<const unsigned char*>(data);
    out->insert(out->end(), bytes, bytes + size);
}
} // namespace

ColorSpaceInfo classifyColorSpace(const std::string& token)
{
    const std::string t = lowered(token);
    ColorSpaceInfo info;
    if (t.empty() || t == "raw" || t == "data" || t == "auto" || t == "none")
        return info;
    const bool p3 = t.find("p3") != std::string::npos;
    const bool ap1 = t.find("ap1") != std::string::npos || t.find("acescg") != std::string::npos;
    const bool linear = t.rfind("lin_", 0) == 0 || t.find("linear") != std::string::npos || t.find("acescg") != std::string::npos;
    if (p3)
    {
        info.gamut = Gamut::P3D65;
        info.linearEncoded = linear;
    }
    else if (ap1)
    {
        info.gamut = Gamut::AP1;
        info.linearEncoded = true; // ACEScg is a linear space
    }
    else if (linear && t.find("srgb") == std::string::npos)
        info.linearEncoded = true; // linear Rec.709
    return info;
}

void toLinearRec709(const ColorSpaceInfo& from, const float encoded[3], float linear[3])
{
    for (int c = 0; c < 3; ++c)
        linear[c] = from.linearEncoded ? encoded[c] : srgbDecode(encoded[c]);
    if (from.gamut == Gamut::P3D65)
        applyMatrix(P3ToRec709, linear);
    else if (from.gamut == Gamut::AP1)
        applyMatrix(Ap1ToRec709, linear);
}

bool convertImageToSrgb(const ColorSpaceInfo& from, const unsigned char* bytes, size_t size, const std::string& sourceExtension,
                        std::vector<unsigned char>& out, std::string& outExtension, std::string& message)
{
    // The viewer sets stb's global flip flag for its own loaders; a thread with its own flag keeps this decode upright.
    int width = 0, height = 0, channels = 0;
    std::unique_ptr<unsigned char, void (*)(void*)> pixels(nullptr, [](void* p) { stbi_image_free(p); });
    {
        unsigned char* decoded = nullptr;
        std::thread([&] {
            stbi_set_flip_vertically_on_load_thread(0);
            decoded = stbi_load_from_memory(bytes, static_cast<int>(size), &width, &height, &channels, 4);
        }).join();
        pixels.reset(decoded);
    }
    if (!pixels || width <= 0 || height <= 0)
    {
        message = "the image could not be decoded";
        return false;
    }

    // 256-entry table: stored 8-bit value -> linear (sRGB curve or linear), then the gamut matrix and the sRGB encode per pixel.
    std::array<float, 256> decode{};
    for (int i = 0; i < 256; ++i)
    {
        const float v = static_cast<float>(i) / 255.0f;
        decode[static_cast<size_t>(i)] = from.linearEncoded ? v : srgbDecode(v);
    }
    const float* matrix = from.gamut == Gamut::P3D65 ? P3ToRec709 : from.gamut == Gamut::AP1 ? Ap1ToRec709 : nullptr;
    const size_t count = static_cast<size_t>(width) * static_cast<size_t>(height);
    unsigned char* p = pixels.get();
    for (size_t i = 0; i < count; ++i, p += 4)
    {
        float rgb[3] = { decode[p[0]], decode[p[1]], decode[p[2]] };
        if (matrix)
            applyMatrix(matrix, rgb);
        for (int c = 0; c < 3; ++c)
            p[c] = static_cast<unsigned char>(std::lround(srgbEncode(rgb[c]) * 255.0f));
    }

    const bool png = lowered(sourceExtension) == "png" || channels == 4;
    out.clear();
    const int ok = png ? stbi_write_png_to_func(writeToVector, &out, width, height, 4, pixels.get(), width * 4)
                       : [&] {
                             // JPEG has no alpha: pack to 3 channels.
                             std::vector<unsigned char> rgb(count * 3);
                             for (size_t i = 0; i < count; ++i)
                                 for (int c = 0; c < 3; ++c)
                                     rgb[i * 3 + static_cast<size_t>(c)] = pixels.get()[i * 4 + static_cast<size_t>(c)];
                             return stbi_write_jpg_to_func(writeToVector, &out, width, height, 3, rgb.data(), 92);
                         }();
    if (!ok || out.empty())
    {
        message = "the converted image could not be encoded";
        return false;
    }
    outExtension = png ? "png" : "jpg";
    return true;
}
} // namespace UsdImport
