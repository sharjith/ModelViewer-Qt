// MaterialX colour graph evaluation for the USD importer. No Qt headers in this file (pxr and Qt keyword macros clash), see UsdRuntime.h.

#include "Usd/MaterialXBake.h"

#include <pxr/base/gf/half.h>
#include <pxr/base/gf/vec3d.h>
#include <pxr/base/gf/vec3f.h>
#include <pxr/base/gf/vec3h.h>
#include <pxr/base/vt/value.h>
#include <pxr/usd/ar/asset.h>
#include <pxr/usd/ar/resolver.h>
#include <pxr/usd/ar/resolvedPath.h>
#include <pxr/usd/sdf/assetPath.h>
#include <pxr/usd/usd/attribute.h>
#include <pxr/usd/usdShade/input.h>
#include <pxr/usd/usdShade/utils.h>

#include "ThirdParty/stb_image.h"

#define STB_IMAGE_WRITE_STATIC
#define STB_IMAGE_WRITE_IMPLEMENTATION
#include <stb_image_write.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <map>
#include <thread>
#include <memory>
#include <utility>

PXR_NAMESPACE_USING_DIRECTIVE

namespace UsdImport
{
namespace
{

// A value in a register. Scalars are stored in all three components so that every per-component node works on them unchanged.
struct Val
{
    float v[3] = { 0, 0, 0 };
};

Val scalar(float f)
{
    Val r;
    r.v[0] = r.v[1] = r.v[2] = f;
    return r;
}

enum class Kind
{
    Const, Image, Mix, Add, Multiply, Power, Saturate, Clamp, RgbToHsv, HsvToRgb, Separate, Combine, Pass
};

struct Op
{
    Kind kind = Kind::Const;
    int in[4] = { -1, -1, -1, -1 };
    int comp = 0;          // Separate: which component
    int image = -1;        // Image: index into the image list
    bool single = false;   // Image: one channel (red) replicated
    Val constant;
    Val lumaCoefficients;  // Saturate
};

struct Pixels
{
    std::unique_ptr<unsigned char, void (*)(void*)> data{ nullptr, [](void* p) { stbi_image_free(p); } };
    int width = 0, height = 0;
    bool srgb = false;
};

bool toFloat(const VtValue& value, float& out)
{
    if (value.IsHolding<float>())
        out = value.UncheckedGet<float>();
    else if (value.IsHolding<double>())
        out = static_cast<float>(value.UncheckedGet<double>());
    else if (value.IsHolding<GfHalf>())
        out = static_cast<float>(value.UncheckedGet<GfHalf>());
    else if (value.IsHolding<int>())
        out = static_cast<float>(value.UncheckedGet<int>());
    else
        return false;
    return true;
}

bool toVal(const VtValue& value, Val& out)
{
    float f = 0;
    if (toFloat(value, f))
    {
        out = scalar(f);
        return true;
    }
    if (value.IsHolding<GfVec3f>())
    {
        const GfVec3f c = value.UncheckedGet<GfVec3f>();
        out.v[0] = c[0]; out.v[1] = c[1]; out.v[2] = c[2];
        return true;
    }
    if (value.IsHolding<GfVec3d>())
    {
        const GfVec3d c = value.UncheckedGet<GfVec3d>();
        out.v[0] = static_cast<float>(c[0]); out.v[1] = static_cast<float>(c[1]); out.v[2] = static_cast<float>(c[2]);
        return true;
    }
    if (value.IsHolding<GfVec3h>())
    {
        const GfVec3h c = value.UncheckedGet<GfVec3h>();
        out.v[0] = static_cast<float>(c[0]); out.v[1] = static_cast<float>(c[1]); out.v[2] = static_cast<float>(c[2]);
        return true;
    }
    return false;
}

float srgbToLinear(float c)
{
    return c <= 0.04045f ? c / 12.92f : std::pow((c + 0.055f) / 1.055f, 2.4f);
}

float linearToSrgb(float c)
{
    c = std::min(1.0f, std::max(0.0f, c));
    return c <= 0.0031308f ? c * 12.92f : 1.055f * std::pow(c, 1.0f / 2.4f) - 0.055f;
}

// ---- Graph compilation: the nodes below the output become a flat list of operations in dependency order ---------------------------------

class Compiler
{
public:
    explicit Compiler(UsdTimeCode time) : _time(time)
    {
        for (int i = 0; i < 256; ++i)
            _lut[static_cast<size_t>(i)] = srgbToLinear(static_cast<float>(i) / 255.0f);
    }

    std::vector<Op> ops;
    std::vector<Pixels> images;
    std::string error;
    std::array<float, 256> _lut{};

    int output(const UsdShadeShader& node, const std::string& outName)
    {
        const std::string key = node.GetPath().GetString() + "." + outName;
        const auto memo = _memo.find(key);
        if (memo != _memo.end())
            return memo->second;
        const int reg = compileNode(node, outName);
        if (reg >= 0)
            _memo[key] = reg;
        return reg;
    }

private:
    UsdTimeCode _time;
    std::map<std::string, int> _memo;
    std::map<std::string, int> _imageByKey;

    int fail(const std::string& message)
    {
        if (error.empty())
            error = message;
        return -1;
    }

    int emit(Op op)
    {
        ops.push_back(std::move(op));
        return static_cast<int>(ops.size()) - 1;
    }

    int constant(const Val& value)
    {
        Op op;
        op.kind = Kind::Const;
        op.constant = value;
        return emit(std::move(op));
    }

    // An input of a node: the output of another node, or a constant (the authored value, else the default).
    int input(const UsdShadeShader& node, const char* name, const Val& fallback)
    {
        const UsdShadeInput in = node.GetInput(TfToken(name));
        if (in)
        {
            const UsdShadeAttributeVector producing = UsdShadeUtils::GetValueProducingAttributes(in);
            if (!producing.empty())
            {
                const UsdAttribute& attribute = producing.front();
                const std::pair<TfToken, UsdShadeAttributeType> parts = UsdShadeUtils::GetBaseNameAndType(attribute.GetName());
                if (parts.second == UsdShadeAttributeType::Output)
                {
                    const UsdShadeShader source(attribute.GetPrim());
                    if (!source)
                        return fail(std::string("the input ") + name + " is connected to something that is not a shader");
                    return output(source, parts.first.GetString());
                }
                VtValue value;
                Val parsed;
                if (attribute.Get(&value, _time) && toVal(value, parsed))
                    return constant(parsed);
            }
        }
        return constant(fallback);
    }

    int loadImage(const UsdShadeShader& node, const std::string& id)
    {
        const UsdShadeInput file = node.GetInput(TfToken("file"));
        if (!file)
            return fail("an image node without a file");
        const UsdShadeAttributeVector producing = UsdShadeUtils::GetValueProducingAttributes(file);
        if (producing.empty())
            return fail("an image node without a file");
        const UsdAttribute& attribute = producing.front();
        VtValue value;
        if (!attribute.Get(&value, _time) || !value.IsHolding<SdfAssetPath>())
            return fail("an image node whose file is not an asset");
        const SdfAssetPath asset = value.UncheckedGet<SdfAssetPath>();
        const std::string resolved = asset.GetResolvedPath();
        if (resolved.empty())
            return fail("an image file could not be found: " + asset.GetAssetPath());
        if (const UsdShadeInput texcoord = node.GetInput(TfToken("texcoord")))
        {
            const UsdShadeAttributeVector coordinates = UsdShadeUtils::GetValueProducingAttributes(texcoord);
            if (!coordinates.empty() && UsdShadeUtils::GetBaseNameAndType(coordinates.front().GetName()).second == UsdShadeAttributeType::Output)
                return fail("an image node with its own texture coordinates");
        }

        // Colour images are in the colour space named on the file (sRGB, Display P3 are read as sRGB); the others are raw data.
        const std::string colorSpace = attribute.GetColorSpace().GetString();
        std::string lower = colorSpace;
        for (char& c : lower)
            c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        const bool srgb = id == "ND_image_color3" && lower.find("srgb") != std::string::npos;

        const std::string key = resolved + (srgb ? "#srgb" : "#raw");
        const auto found = _imageByKey.find(key);
        if (found != _imageByKey.end())
            return found->second;

        const std::shared_ptr<ArAsset> data = ArGetResolver().OpenAsset(ArResolvedPath(resolved));
        const std::shared_ptr<const char> buffer = data ? data->GetBuffer() : nullptr;
        if (!data || !buffer || data->GetSize() == 0)
            return fail("an image file could not be read: " + asset.GetAssetPath());
        Pixels pixels;
        int channels = 0;
        // The viewer sets stb's process-wide "flip vertically on load" flag for its own texture loaders. This evaluator works in image
        // space (row 0 = top, as the file stores it), so it decodes on a short-lived thread whose own flag overrides the global one;
        // the setting of the other loaders stays untouched.
        stbi_uc* decoded = nullptr;
        const stbi_uc* source = reinterpret_cast<const stbi_uc*>(buffer.get());
        const int sourceSize = static_cast<int>(data->GetSize());
        std::thread([&] {
            stbi_set_flip_vertically_on_load_thread(0);
            decoded = stbi_load_from_memory(source, sourceSize, &pixels.width, &pixels.height, &channels, 3);
        }).join();
        pixels.data.reset(decoded);
        if (!pixels.data)
            return fail("an image file could not be decoded: " + asset.GetAssetPath());
        pixels.srgb = srgb;
        images.push_back(std::move(pixels));
        const int index = static_cast<int>(images.size()) - 1;
        _imageByKey[key] = index;
        return index;
    }

    int compileNode(const UsdShadeShader& node, const std::string& outName)
    {
        TfToken idToken;
        node.GetShaderId(&idToken);
        const std::string id = idToken.GetString();

        if (id.rfind("ND_image_", 0) == 0)
        {
            if (id != "ND_image_color3" && id != "ND_image_float" && id != "ND_image_vector3")
                return fail("image nodes of type " + id + " are not supported");
            const int image = loadImage(node, id);
            if (image < 0)
                return -1;
            Op op;
            op.kind = Kind::Image;
            op.image = image;
            op.single = (id == "ND_image_float");
            return emit(std::move(op));
        }
        if (id.rfind("ND_dot_", 0) == 0 || id == "ND_convert_float_half")
        {
            const int in = input(node, "in", Val{});
            return in < 0 ? -1 : in;
        }
        if (id == "ND_mix_color3" || id == "ND_mix_float")
        {
            const int bg = input(node, "bg", scalar(0)), fg = input(node, "fg", scalar(0)), mix = input(node, "mix", scalar(0));
            if (bg < 0 || fg < 0 || mix < 0)
                return -1;
            Op op;
            op.kind = Kind::Mix;
            op.in[0] = bg; op.in[1] = fg; op.in[2] = mix;
            return emit(std::move(op));
        }
        if (id.rfind("ND_add_", 0) == 0 || id.rfind("ND_multiply_", 0) == 0)
        {
            const bool add = id.rfind("ND_add_", 0) == 0;
            const int a = input(node, "in1", scalar(0)), b = input(node, "in2", scalar(add ? 0.0f : 1.0f));
            if (a < 0 || b < 0)
                return -1;
            Op op;
            op.kind = add ? Kind::Add : Kind::Multiply;
            op.in[0] = a; op.in[1] = b;
            return emit(std::move(op));
        }
        if (id.rfind("ND_power_", 0) == 0)
        {
            const int a = input(node, "in1", scalar(1)), b = input(node, "in2", scalar(1));
            if (a < 0 || b < 0)
                return -1;
            Op op;
            op.kind = Kind::Power;
            op.in[0] = a; op.in[1] = b;
            return emit(std::move(op));
        }
        if (id == "ND_saturate_color3")
        {
            const int in = input(node, "in", Val{}), amount = input(node, "amount", scalar(1));
            if (in < 0 || amount < 0)
                return -1;
            Op op;
            op.kind = Kind::Saturate;
            op.in[0] = in; op.in[1] = amount;
            op.lumaCoefficients.v[0] = 0.2722287168f; op.lumaCoefficients.v[1] = 0.6740817658f; op.lumaCoefficients.v[2] = 0.0536895174f;
            const UsdShadeInput luma = node.GetInput(TfToken("lumacoeffs"));
            if (luma)
            {
                VtValue value;
                Val parsed;
                if (luma.Get(&value) && toVal(value, parsed))
                    op.lumaCoefficients = parsed;
            }
            return emit(std::move(op));
        }
        if (id == "ND_clamp_float")
        {
            const int in = input(node, "in", scalar(0)), low = input(node, "low", scalar(0)), high = input(node, "high", scalar(1));
            if (in < 0 || low < 0 || high < 0)
                return -1;
            Op op;
            op.kind = Kind::Clamp;
            op.in[0] = in; op.in[1] = low; op.in[2] = high;
            return emit(std::move(op));
        }
        if (id == "ND_rgbtohsv_color3" || id == "ND_hsvtorgb_color3")
        {
            const int in = input(node, "in", Val{});
            if (in < 0)
                return -1;
            Op op;
            op.kind = (id == "ND_rgbtohsv_color3") ? Kind::RgbToHsv : Kind::HsvToRgb;
            op.in[0] = in;
            return emit(std::move(op));
        }
        if (id == "ND_separate3_color3")
        {
            const int in = input(node, "in", Val{});
            if (in < 0)
                return -1;
            Op op;
            op.kind = Kind::Separate;
            op.in[0] = in;
            op.comp = outName == "outg" ? 1 : outName == "outb" ? 2 : 0;
            return emit(std::move(op));
        }
        if (id == "ND_combine3_color3")
        {
            const int a = input(node, "in1", scalar(0)), b = input(node, "in2", scalar(0)), c = input(node, "in3", scalar(0));
            if (a < 0 || b < 0 || c < 0)
                return -1;
            Op op;
            op.kind = Kind::Combine;
            op.in[0] = a; op.in[1] = b; op.in[2] = c;
            return emit(std::move(op));
        }
        // RealityKit's lighting nodes: not evaluated outside RealityKit. The unlit colour keeps the albedo only.
        if (id == "ND_realitykit_environment_radiance")
            return constant(scalar(0));
        if (id == "ND_realitykit_background_blur_color3")
            return constant(scalar(1));
        return fail("MaterialX nodes of type " + (id.empty() ? std::string("(unknown)") : id) + " are not supported");
    }
};

// ---- Evaluation ----------------------------------------------------------------------------------------------------------------------

Val rgbToHsv(const Val& c)
{
    const float r = c.v[0], g = c.v[1], b = c.v[2];
    const float high = std::max(r, std::max(g, b)), low = std::min(r, std::min(g, b)), delta = high - low;
    float h = 0, s = 0;
    const float v = high;
    if (high != 0.0f)
        s = delta / high;
    if (s != 0.0f)
    {
        if (r >= high)
            h = (g - b) / delta;
        else if (g >= high)
            h = 2.0f + (b - r) / delta;
        else
            h = 4.0f + (r - g) / delta;
        h /= 6.0f;
        if (h < 0.0f)
            h += 1.0f;
    }
    Val out;
    out.v[0] = h; out.v[1] = s; out.v[2] = v;
    return out;
}

Val hsvToRgb(const Val& c)
{
    float h = c.v[0];
    const float s = c.v[1], v = c.v[2];
    Val out;
    if (s < 1e-4f)
    {
        out.v[0] = out.v[1] = out.v[2] = v;
        return out;
    }
    h = 6.0f * (h - std::floor(h));
    const int hi = static_cast<int>(std::floor(h));
    const float f = h - static_cast<float>(hi);
    const float p = v * (1.0f - s), q = v * (1.0f - s * f), t = v * (1.0f - s * (1.0f - f));
    switch (hi)
    {
    case 0: out.v[0] = v; out.v[1] = t; out.v[2] = p; break;
    case 1: out.v[0] = q; out.v[1] = v; out.v[2] = p; break;
    case 2: out.v[0] = p; out.v[1] = v; out.v[2] = t; break;
    case 3: out.v[0] = p; out.v[1] = q; out.v[2] = v; break;
    case 4: out.v[0] = t; out.v[1] = p; out.v[2] = v; break;
    default: out.v[0] = v; out.v[1] = p; out.v[2] = q; break;
    }
    return out;
}

void writeToVector(void* context, void* data, int size)
{
    auto* bytes = static_cast<std::vector<unsigned char>*>(context);
    const auto* begin = static_cast<const unsigned char*>(data);
    bytes->insert(bytes->end(), begin, begin + size);
}

} // namespace

bool MaterialXBake::isGraphNode(const std::string& id)
{
    return !(id == "UsdUVTexture" || id.rfind("ND_image_", 0) == 0 || id == "ND_normalmap");
}

bool MaterialXBake::bakeColor(const UsdShadeShader& node, const TfToken& outputName, UsdTimeCode time, Image& out, std::string& message) const
{
    Compiler compiler(time);
    const int result = compiler.output(node, outputName.IsEmpty() ? std::string("out") : outputName.GetString());
    if (result < 0)
    {
        message = compiler.error.empty() ? "the graph could not be read" : compiler.error;
        return false;
    }
    if (compiler.images.empty())
    {
        message = "the graph holds no image";
        return false;
    }

    // The result has the size of the largest image of the graph, capped; every image is sampled by its relative position.
    int width = 0, height = 0;
    for (const Pixels& image : compiler.images)
    {
        width = std::max(width, image.width);
        height = std::max(height, image.height);
    }
    const int longest = std::max(width, height);
    if (longest > _maxSize)
    {
        const double scale = static_cast<double>(_maxSize) / longest;
        width = std::max(1, static_cast<int>(width * scale));
        height = std::max(1, static_cast<int>(height * scale));
    }

    std::vector<unsigned char> rgb(static_cast<size_t>(width) * height * 3);
    std::vector<Val> registers(compiler.ops.size());
    for (int y = 0; y < height; ++y)
    {
        for (int x = 0; x < width; ++x)
        {
            for (size_t i = 0; i < compiler.ops.size(); ++i)
            {
                const Op& op = compiler.ops[i];
                Val& r = registers[i];
                switch (op.kind)
                {
                case Kind::Const:
                    r = op.constant;
                    break;
                case Kind::Image:
                {
                    const Pixels& image = compiler.images[static_cast<size_t>(op.image)];
                    const int ix = std::min(image.width - 1, static_cast<int>((static_cast<int64_t>(x) * image.width) / width));
                    const int iy = std::min(image.height - 1, static_cast<int>((static_cast<int64_t>(y) * image.height) / height));
                    const unsigned char* p = image.data.get() + (static_cast<size_t>(iy) * image.width + ix) * 3;
                    if (op.single)
                        r = scalar(static_cast<float>(p[0]) / 255.0f);
                    else
                        for (int c = 0; c < 3; ++c)
                            r.v[c] = image.srgb ? compiler._lut[p[c]] : static_cast<float>(p[c]) / 255.0f;
                    break;
                }
                case Kind::Mix:
                {
                    const Val &bg = registers[static_cast<size_t>(op.in[0])], &fg = registers[static_cast<size_t>(op.in[1])], &m = registers[static_cast<size_t>(op.in[2])];
                    for (int c = 0; c < 3; ++c)
                        r.v[c] = bg.v[c] * (1.0f - m.v[c]) + fg.v[c] * m.v[c];
                    break;
                }
                case Kind::Add:
                    for (int c = 0; c < 3; ++c)
                        r.v[c] = registers[static_cast<size_t>(op.in[0])].v[c] + registers[static_cast<size_t>(op.in[1])].v[c];
                    break;
                case Kind::Multiply:
                    for (int c = 0; c < 3; ++c)
                        r.v[c] = registers[static_cast<size_t>(op.in[0])].v[c] * registers[static_cast<size_t>(op.in[1])].v[c];
                    break;
                case Kind::Power:
                    for (int c = 0; c < 3; ++c)
                        r.v[c] = std::pow(std::max(0.0f, registers[static_cast<size_t>(op.in[0])].v[c]), registers[static_cast<size_t>(op.in[1])].v[c]);
                    break;
                case Kind::Saturate:
                {
                    const Val& in = registers[static_cast<size_t>(op.in[0])];
                    const float amount = registers[static_cast<size_t>(op.in[1])].v[0];
                    const float luma = in.v[0] * op.lumaCoefficients.v[0] + in.v[1] * op.lumaCoefficients.v[1] + in.v[2] * op.lumaCoefficients.v[2];
                    for (int c = 0; c < 3; ++c)
                        r.v[c] = luma * (1.0f - amount) + in.v[c] * amount;
                    break;
                }
                case Kind::Clamp:
                    for (int c = 0; c < 3; ++c)
                        r.v[c] = std::min(registers[static_cast<size_t>(op.in[2])].v[c], std::max(registers[static_cast<size_t>(op.in[1])].v[c], registers[static_cast<size_t>(op.in[0])].v[c]));
                    break;
                case Kind::RgbToHsv:
                    r = rgbToHsv(registers[static_cast<size_t>(op.in[0])]);
                    break;
                case Kind::HsvToRgb:
                    r = hsvToRgb(registers[static_cast<size_t>(op.in[0])]);
                    break;
                case Kind::Separate:
                    r = scalar(registers[static_cast<size_t>(op.in[0])].v[op.comp]);
                    break;
                case Kind::Combine:
                    r.v[0] = registers[static_cast<size_t>(op.in[0])].v[0];
                    r.v[1] = registers[static_cast<size_t>(op.in[1])].v[0];
                    r.v[2] = registers[static_cast<size_t>(op.in[2])].v[0];
                    break;
                case Kind::Pass:
                    r = registers[static_cast<size_t>(op.in[0])];
                    break;
                }
            }
            const Val& colour = registers[static_cast<size_t>(result)];
            unsigned char* p = rgb.data() + (static_cast<size_t>(y) * width + x) * 3;
            for (int c = 0; c < 3; ++c)
                p[c] = static_cast<unsigned char>(std::lround(linearToSrgb(colour.v[c]) * 255.0f));
        }
    }

    out.bytes.clear();
    if (!stbi_write_jpg_to_func(writeToVector, &out.bytes, width, height, 3, rgb.data(), 92) || out.bytes.empty())
    {
        message = "the baked image could not be encoded";
        return false;
    }
    out.width = width;
    out.height = height;
    return true;
}

} // namespace UsdImport
