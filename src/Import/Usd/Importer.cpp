// USD importer, step U2: composed stage -> node tree, meshes (positions, normals, UVs, display colour), transforms, visibility.
// Materials, textures, GeomSubsets, shared instancing and animation follow in later steps (research/usd/USD_RESEARCH.md, 4.6).
// No Qt headers in this file (pxr and Qt keyword macros clash), see UsdRuntime.h.

#include "Usd/Importer.h"
#include "Usd/UsdRuntime.h"

#include <assimp/material.h>
#include <assimp/metadata.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <map>
#include <stdexcept>
#include <unordered_map>
#include <unordered_set>

#if MV_HAVE_USD
#include <pxr/pxr.h>
#include <pxr/base/gf/matrix4d.h>
#include <pxr/base/gf/vec2f.h>
#include <pxr/base/gf/vec3f.h>
#include <pxr/base/tf/token.h>
#include <pxr/base/vt/array.h>
#include <pxr/usd/sdf/path.h>
#include <pxr/usd/sdf/valueTypeName.h>
#include <pxr/usd/usd/prim.h>
#include <pxr/usd/usd/primFlags.h>
#include <pxr/usd/usd/stage.h>
#include <pxr/usd/usd/timeCode.h>
#include <pxr/usd/usdGeom/imageable.h>
#include <pxr/usd/usdGeom/mesh.h>
#include <pxr/usd/usdGeom/metrics.h>
#include <pxr/usd/usdGeom/primvar.h>
#include <pxr/usd/usdGeom/primvarsAPI.h>
#include <pxr/usd/usdGeom/tokens.h>
#include <pxr/usd/usdGeom/xformable.h>
#endif

namespace UsdImport
{
#if !MV_HAVE_USD

ImportResult Importer::read(const std::string&, const Options&)
{
    throw std::runtime_error("This build was made without OpenUSD, so USD files cannot be read.");
}

#else

PXR_NAMESPACE_USING_DIRECTIVE

namespace
{
[[noreturn]] void cancelledError()
{
    throw std::runtime_error("Model loading cancelled by user.");
}

// ---- A primvar-like attribute channel: values, optional indices, and how it maps onto the mesh -------------------------------------

enum Mode { Constant = 0, Uniform = 1, Vertex = 2, FaceVarying = 3 };

Mode modeOf(const TfToken& interpolation)
{
    if (interpolation == UsdGeomTokens->constant)
        return Constant;
    if (interpolation == UsdGeomTokens->uniform)
        return Uniform;
    if (interpolation == UsdGeomTokens->faceVarying)
        return FaceVarying;
    return Vertex; // vertex and varying both give one value per point on a mesh
}

template <class T>
struct Channel
{
    VtArray<T> values;
    VtIntArray indices;
    bool indexed = false;
    bool present = false;
    Mode mode = Vertex;

    // Number of elements the mesh must provide for the channel to be usable.
    size_t count() const { return indexed ? indices.size() : values.size(); }

    bool fits(size_t faces, size_t corners, size_t points) const
    {
        switch (mode)
        {
        case Constant: return count() >= 1;
        case Uniform: return count() >= faces;
        case Vertex: return count() >= points;
        default: return count() >= corners;
        }
    }

    // Index into values for one face corner, or -1 when the file gives none.
    int at(size_t face, size_t corner, int point) const
    {
        size_t k = 0;
        switch (mode)
        {
        case Constant: k = 0; break;
        case Uniform: k = face; break;
        case Vertex: k = static_cast<size_t>(point); break;
        default: k = corner; break;
        }
        if (indexed)
        {
            if (k >= indices.size())
                return -1;
            const int i = indices[k];
            return (i >= 0 && static_cast<size_t>(i) < values.size()) ? i : -1;
        }
        return k < values.size() ? static_cast<int>(k) : -1;
    }
};

template <class T>
bool loadPrimvar(const UsdGeomPrimvar& primvar, UsdTimeCode time, Channel<T>& channel)
{
    if (!primvar || !primvar.HasValue())
        return false;
    VtArray<T> values;
    if (!primvar.Get(&values, time) || values.empty())
        return false;
    channel.values = values;
    channel.indexed = primvar.GetIndices(&channel.indices, time);
    channel.mode = modeOf(primvar.GetInterpolation());
    channel.present = true;
    return true;
}

// ---- Welding key: a mesh vertex is a point plus the attribute values seen at that corner ----------------------------------------------

struct VertexData
{
    int point = 0;
    aiVector3D normal;
    aiVector3D uv;
    aiColor4D color;
};

struct CornerKey
{
    uint32_t w[10];
    bool operator==(const CornerKey& other) const { return std::memcmp(w, other.w, sizeof(w)) == 0; }
};

struct CornerHash
{
    size_t operator()(const CornerKey& key) const
    {
        uint64_t h = 1469598103934665603ULL;
        for (uint32_t word : key.w)
        {
            h ^= word;
            h *= 1099511628211ULL;
        }
        return static_cast<size_t>(h);
    }
};

uint32_t bitsOf(float value)
{
    uint32_t bits = 0;
    std::memcpy(&bits, &value, sizeof(bits));
    return bits;
}

CornerKey keyOf(const VertexData& v)
{
    CornerKey key;
    key.w[0] = static_cast<uint32_t>(v.point);
    key.w[1] = bitsOf(v.normal.x);
    key.w[2] = bitsOf(v.normal.y);
    key.w[3] = bitsOf(v.normal.z);
    key.w[4] = bitsOf(v.uv.x);
    key.w[5] = bitsOf(v.uv.y);
    key.w[6] = bitsOf(v.color.r);
    key.w[7] = bitsOf(v.color.g);
    key.w[8] = bitsOf(v.color.b);
    key.w[9] = bitsOf(v.color.a);
    return key;
}

// ---- Polygon triangulation (ear clipping in the plane of the face) --------------------------------------------------------------------

// `p` are the corner positions of one face (n >= 3). Appends triangles as triples of local corner numbers.
void triangulatePolygon(const std::vector<GfVec3f>& p, std::vector<int>& out)
{
    const int n = static_cast<int>(p.size());
    if (n == 3)
    {
        out.insert(out.end(), { 0, 1, 2 });
        return;
    }
    // Newell normal picks the projection plane.
    double nx = 0, ny = 0, nz = 0;
    for (int i = 0; i < n; ++i)
    {
        const GfVec3f& a = p[i];
        const GfVec3f& b = p[(i + 1) % n];
        nx += (static_cast<double>(a[1]) - b[1]) * (static_cast<double>(a[2]) + b[2]);
        ny += (static_cast<double>(a[2]) - b[2]) * (static_cast<double>(a[0]) + b[0]);
        nz += (static_cast<double>(a[0]) - b[0]) * (static_cast<double>(a[1]) + b[1]);
    }
    const double ax = std::fabs(nx), ay = std::fabs(ny), az = std::fabs(nz);
    int u = 0, v = 1;
    double sign = nz >= 0 ? 1.0 : -1.0;
    if (ax >= ay && ax >= az)
    {
        u = 1; v = 2; sign = nx >= 0 ? 1.0 : -1.0;
    }
    else if (ay >= ax && ay >= az)
    {
        u = 2; v = 0; sign = ny >= 0 ? 1.0 : -1.0;
    }
    std::vector<std::array<double, 2>> q(n);
    for (int i = 0; i < n; ++i)
        q[i] = { static_cast<double>(p[i][u]), static_cast<double>(p[i][v]) };

    auto cross = [&](int a, int b, int c) {
        return ((q[b][0] - q[a][0]) * (q[c][1] - q[a][1]) - (q[b][1] - q[a][1]) * (q[c][0] - q[a][0])) * sign;
    };
    auto inside = [&](int a, int b, int c, int t) {
        const double d1 = cross(a, b, t), d2 = cross(b, c, t), d3 = cross(c, a, t);
        return d1 >= 0 && d2 >= 0 && d3 >= 0;
    };

    std::vector<int> ring(n);
    for (int i = 0; i < n; ++i)
        ring[i] = i;
    int guard = 0;
    while (ring.size() > 3 && guard++ < n * n)
    {
        bool clipped = false;
        const int m = static_cast<int>(ring.size());
        for (int i = 0; i < m; ++i)
        {
            const int a = ring[(i + m - 1) % m], b = ring[i], c = ring[(i + 1) % m];
            if (cross(a, b, c) <= 0)
                continue; // reflex or flat corner, not an ear
            bool empty = true;
            for (int j = 0; j < m && empty; ++j)
            {
                const int t = ring[j];
                if (t == a || t == b || t == c)
                    continue;
                if (inside(a, b, c, t))
                    empty = false;
            }
            if (!empty)
                continue;
            out.insert(out.end(), { a, b, c });
            ring.erase(ring.begin() + i);
            clipped = true;
            break;
        }
        if (!clipped)
        {
            // Degenerate or self-intersecting polygon: fan the rest so the face is not lost.
            for (size_t i = 1; i + 1 < ring.size(); ++i)
                out.insert(out.end(), { ring[0], ring[i], ring[i + 1] });
            return;
        }
    }
    if (ring.size() == 3)
        out.insert(out.end(), { ring[0], ring[1], ring[2] });
}

// ---- Import state ----------------------------------------------------------------------------------------------------------------------

struct Context
{
    const Options& options;
    ImportResult& result;
    UsdTimeCode time = UsdTimeCode::EarliestTime();

    std::vector<std::unique_ptr<aiMesh>> meshes;
    std::vector<std::unique_ptr<aiMaterial>> materials;
    std::map<std::array<int, 4>, unsigned> palette;

    size_t primCount = 0;
    size_t triangles = 0;
    size_t invalidMeshes = 0, emptyMeshes = 0, subdividedMeshes = 0, normalsComputed = 0, collapsedTriangles = 0, holeFaces = 0;
    size_t proxyOrGuide = 0, resetXforms = 0, skinnedRoots = 0, droppedChannels = 0;
    std::map<std::string, size_t> skippedTypes;

    Context(const Options& o, ImportResult& r) : options(o), result(r) {}

    void check() const
    {
        if (options.cancelled && options.cancelled())
            cancelledError();
    }

    // A flat PBR material of one colour (the file's display colour). Real UsdPreviewSurface materials arrive in step U3.
    unsigned colourMaterial(float r, float g, float b, float a)
    {
        auto byte = [](float v) { return static_cast<int>(std::lround(std::min(1.0f, std::max(0.0f, v)) * 255.0f)); };
        const std::array<int, 4> key = { byte(r), byte(g), byte(b), byte(a) };
        const auto found = palette.find(key);
        if (found != palette.end())
            return found->second;
        auto material = std::make_unique<aiMaterial>();
        char name[40];
        std::snprintf(name, sizeof(name), "usd_color_%02x%02x%02x", key[0], key[1], key[2]);
        const aiString materialName(name);
        const aiColor4D color(key[0] / 255.0f, key[1] / 255.0f, key[2] / 255.0f, key[3] / 255.0f);
        const aiColor3D ambient(0, 0, 0), specular(0.2f, 0.2f, 0.2f);
        const ai_real metallic = 0, roughness = 0.6f, shininess = 24, opacity = color.a;
        const int shading = aiShadingMode_PBR_BRDF;
        material->AddProperty(&materialName, AI_MATKEY_NAME);
        material->AddProperty(&color, 1, AI_MATKEY_BASE_COLOR);
        material->AddProperty(&color, 1, AI_MATKEY_COLOR_DIFFUSE);
        material->AddProperty(&ambient, 1, AI_MATKEY_COLOR_AMBIENT);
        material->AddProperty(&specular, 1, AI_MATKEY_COLOR_SPECULAR);
        material->AddProperty(&metallic, 1, AI_MATKEY_METALLIC_FACTOR);
        material->AddProperty(&roughness, 1, AI_MATKEY_ROUGHNESS_FACTOR);
        material->AddProperty(&shininess, 1, AI_MATKEY_SHININESS);
        material->AddProperty(&opacity, 1, AI_MATKEY_OPACITY);
        material->AddProperty(&shading, 1, AI_MATKEY_SHADING_MODEL);
        const unsigned index = static_cast<unsigned>(materials.size());
        palette[key] = index;
        materials.push_back(std::move(material));
        return index;
    }
};

// ---- Mesh conversion ------------------------------------------------------------------------------------------------------------------

// Returns the index of the new mesh in ctx.meshes, or -1 when the prim holds no usable mesh.
int convertMesh(const UsdGeomMesh& usdMesh, const std::string& name, Context& ctx)
{
    const UsdTimeCode t = ctx.time;
    VtVec3fArray points;
    if (!usdMesh.GetPointsAttr().Get(&points, t) || points.empty())
    {
        ++ctx.emptyMeshes;
        return -1;
    }
    VtIntArray counts, indices;
    usdMesh.GetFaceVertexCountsAttr().Get(&counts, t);
    usdMesh.GetFaceVertexIndicesAttr().Get(&indices, t);
    const size_t np = points.size(), nFaces = counts.size(), nCorners = indices.size();
    if (nFaces == 0 || nCorners == 0)
    {
        ++ctx.emptyMeshes;
        return -1;
    }
    {
        long long total = 0;
        for (int c : counts)
            total += c;
        bool valid = total == static_cast<long long>(nCorners);
        for (size_t i = 0; valid && i < nCorners; ++i)
            valid = indices[i] >= 0 && static_cast<size_t>(indices[i]) < np;
        if (!valid)
        {
            ++ctx.invalidMeshes;
            return -1;
        }
    }

    std::unordered_set<int> holes;
    {
        VtIntArray holeIndices;
        if (usdMesh.GetHoleIndicesAttr().Get(&holeIndices, t))
            holes.insert(holeIndices.begin(), holeIndices.end());
    }
    bool leftHanded = false;
    {
        TfToken orientation;
        if (usdMesh.GetOrientationAttr().Get(&orientation, t))
            leftHanded = orientation == UsdGeomTokens->leftHanded;
    }
    {
        TfToken scheme;
        if (usdMesh.GetSubdivisionSchemeAttr().Get(&scheme, t) && scheme != UsdGeomTokens->none)
            ++ctx.subdividedMeshes;
    }

    // Channels: normals, first UV set, display colour and opacity.
    const UsdGeomPrimvarsAPI primvars(usdMesh.GetPrim());
    Channel<GfVec3f> normals;
    {
        VtVec3fArray authored;
        if (usdMesh.GetNormalsAttr().Get(&authored, t) && !authored.empty())
        {
            normals.values = authored;
            normals.mode = modeOf(usdMesh.GetNormalsInterpolation());
            normals.present = true;
        }
        else
            loadPrimvar(primvars.FindPrimvarWithInheritance(TfToken("normals")), t, normals);
    }
    Channel<GfVec2f> uvs;
    {
        UsdGeomPrimvar uvPrimvar = primvars.FindPrimvarWithInheritance(TfToken("st"));
        if (!uvPrimvar || !uvPrimvar.HasValue())
        {
            uvPrimvar = UsdGeomPrimvar();
            for (const UsdGeomPrimvar& candidate : primvars.FindPrimvarsWithInheritance())
                if (candidate.GetTypeName() == SdfValueTypeNames->TexCoord2fArray && candidate.HasValue())
                {
                    uvPrimvar = candidate;
                    break;
                }
        }
        loadPrimvar(uvPrimvar, t, uvs);
    }
    Channel<GfVec3f> colours;
    loadPrimvar(primvars.FindPrimvarWithInheritance(TfToken("displayColor")), t, colours);
    Channel<float> opacities;
    loadPrimvar(primvars.FindPrimvarWithInheritance(TfToken("displayOpacity")), t, opacities);

    // Count faces that take part (after holes) for the "fits" checks, which use the element counts of the whole mesh.
    auto drop = [&](auto& channel) {
        if (channel.present && !channel.fits(nFaces, nCorners, np))
        {
            channel.present = false;
            ++ctx.droppedChannels;
        }
    };
    drop(normals);
    drop(uvs);
    drop(colours);
    drop(opacities);

    const bool needsCorners = (normals.present && (normals.mode == Uniform || normals.mode == FaceVarying))
        || (uvs.present && (uvs.mode == Uniform || uvs.mode == FaceVarying))
        || (colours.present && (colours.mode == Uniform || colours.mode == FaceVarying))
        || (opacities.present && (opacities.mode == Uniform || opacities.mode == FaceVarying));
    const bool vertexColours = (colours.present && colours.mode != Constant) || (opacities.present && opacities.mode != Constant);

    std::vector<VertexData> vertices;
    auto make = [&](size_t face, size_t corner, int point) {
        VertexData v;
        v.point = point;
        v.normal = aiVector3D(0, 0, 0);
        v.uv = aiVector3D(0, 0, 0);
        v.color = aiColor4D(1, 1, 1, 1);
        if (normals.present)
        {
            const int i = normals.at(face, corner, point);
            if (i >= 0)
                v.normal = aiVector3D(normals.values[i][0], normals.values[i][1], normals.values[i][2]);
        }
        if (uvs.present)
        {
            const int i = uvs.at(face, corner, point);
            if (i >= 0)
                v.uv = aiVector3D(uvs.values[i][0], uvs.values[i][1], 0);
        }
        if (vertexColours)
        {
            if (colours.present && colours.mode != Constant)
            {
                const int i = colours.at(face, corner, point);
                if (i >= 0)
                    v.color = aiColor4D(colours.values[i][0], colours.values[i][1], colours.values[i][2], 1);
            }
            if (opacities.present && opacities.mode != Constant)
            {
                const int i = opacities.at(face, corner, point);
                if (i >= 0)
                    v.color.a = opacities.values[i];
            }
        }
        return v;
    };

    std::vector<int> cornerVertex(nCorners, -1);
    if (!needsCorners)
    {
        // Every attribute is per point (or constant): one mesh vertex per point.
        vertices.reserve(np);
        for (size_t p = 0; p < np; ++p)
            vertices.push_back(make(0, 0, static_cast<int>(p)));
        for (size_t c = 0; c < nCorners; ++c)
            cornerVertex[c] = indices[c];
    }
    else
    {
        std::unordered_map<CornerKey, int, CornerHash> welded;
        welded.reserve(nCorners / 2);
        size_t corner = 0;
        for (size_t f = 0; f < nFaces; ++f)
        {
            const size_t n = static_cast<size_t>(std::max(0, counts[f]));
            if (n >= 3 && holes.find(static_cast<int>(f)) == holes.end())
                for (size_t k = 0; k < n; ++k)
                {
                    const VertexData v = make(f, corner + k, indices[corner + k]);
                    const CornerKey key = keyOf(v);
                    const auto found = welded.find(key);
                    if (found != welded.end())
                        cornerVertex[corner + k] = found->second;
                    else
                    {
                        const int index = static_cast<int>(vertices.size());
                        welded.emplace(key, index);
                        vertices.push_back(v);
                        cornerVertex[corner + k] = index;
                    }
                }
            corner += n;
        }
    }

    // Triangles.
    std::vector<unsigned> tris;
    tris.reserve(nCorners); // about one triangle's three indices per corner of a triangle mesh
    {
        std::vector<GfVec3f> polygon;
        std::vector<int> local;
        size_t corner = 0;
        for (size_t f = 0; f < nFaces; ++f)
        {
            const size_t n = static_cast<size_t>(std::max(0, counts[f]));
            const bool hole = holes.find(static_cast<int>(f)) != holes.end();
            if (hole && n >= 3)
                ++ctx.holeFaces;
            if (n >= 3 && !hole)
            {
                local.clear();
                if (n == 3)
                    local = { 0, 1, 2 };
                else
                {
                    polygon.resize(n);
                    for (size_t k = 0; k < n; ++k)
                        polygon[k] = points[indices[corner + k]];
                    triangulatePolygon(polygon, local);
                }
                for (size_t i = 0; i + 2 < local.size(); i += 3)
                {
                    int a = cornerVertex[corner + local[i]], b = cornerVertex[corner + local[i + 1]], c = cornerVertex[corner + local[i + 2]];
                    if (a < 0 || b < 0 || c < 0)
                        continue;
                    if (a == b || b == c || a == c)
                    {
                        ++ctx.collapsedTriangles;
                        continue;
                    }
                    if (leftHanded)
                        std::swap(b, c);
                    tris.push_back(static_cast<unsigned>(a));
                    tris.push_back(static_cast<unsigned>(b));
                    tris.push_back(static_cast<unsigned>(c));
                }
            }
            corner += n;
        }
    }
    if (tris.empty())
    {
        ++ctx.emptyMeshes;
        return -1;
    }

    // Normals the file does not give (or gives as zero) are the smooth normals of the points' triangles.
    {
        bool missing = !normals.present;
        if (!missing)
            for (const VertexData& v : vertices)
                if (v.normal.SquareLength() < 1e-20f)
                {
                    missing = true;
                    break;
                }
        if (missing)
        {
            std::vector<aiVector3D> accumulated(np, aiVector3D(0, 0, 0));
            for (size_t i = 0; i < tris.size(); i += 3)
            {
                const GfVec3f& pa = points[static_cast<size_t>(vertices[tris[i]].point)];
                const GfVec3f& pb = points[static_cast<size_t>(vertices[tris[i + 1]].point)];
                const GfVec3f& pc = points[static_cast<size_t>(vertices[tris[i + 2]].point)];
                const aiVector3D e1(pb[0] - pa[0], pb[1] - pa[1], pb[2] - pa[2]);
                const aiVector3D e2(pc[0] - pa[0], pc[1] - pa[1], pc[2] - pa[2]);
                const aiVector3D face = e1 ^ e2; // area-weighted
                for (int k = 0; k < 3; ++k)
                    accumulated[static_cast<size_t>(vertices[tris[i + k]].point)] += face;
            }
            for (VertexData& v : vertices)
            {
                if (normals.present && v.normal.SquareLength() >= 1e-20f)
                    continue;
                aiVector3D n = accumulated[static_cast<size_t>(v.point)];
                if (n.SquareLength() > 0)
                    n.Normalize();
                v.normal = n;
            }
            if (!normals.present)
                ++ctx.normalsComputed; // counted as "normals computed"
        }
    }

    auto mesh = std::make_unique<aiMesh>();
    mesh->mName = aiString(name);
    mesh->mPrimitiveTypes = aiPrimitiveType_TRIANGLE;
    mesh->mNumVertices = static_cast<unsigned>(vertices.size());
    mesh->mVertices = new aiVector3D[vertices.size()];
    mesh->mNormals = new aiVector3D[vertices.size()];
    for (size_t i = 0; i < vertices.size(); ++i)
    {
        const GfVec3f& p = points[static_cast<size_t>(vertices[i].point)];
        mesh->mVertices[i] = aiVector3D(p[0], p[1], p[2]);
        mesh->mNormals[i] = vertices[i].normal;
    }
    if (uvs.present)
    {
        mesh->mTextureCoords[0] = new aiVector3D[vertices.size()];
        mesh->mNumUVComponents[0] = 2;
        for (size_t i = 0; i < vertices.size(); ++i)
            mesh->mTextureCoords[0][i] = vertices[i].uv;
    }
    if (vertexColours)
    {
        mesh->mColors[0] = new aiColor4D[vertices.size()];
        for (size_t i = 0; i < vertices.size(); ++i)
            mesh->mColors[0][i] = vertices[i].color;
    }
    mesh->mNumFaces = static_cast<unsigned>(tris.size() / 3);
    mesh->mFaces = new aiFace[mesh->mNumFaces];
    for (unsigned i = 0; i < mesh->mNumFaces; ++i)
    {
        mesh->mFaces[i].mNumIndices = 3;
        mesh->mFaces[i].mIndices = new unsigned[3]{ tris[i * 3], tris[i * 3 + 1], tris[i * 3 + 2] };
    }
    ctx.triangles += mesh->mNumFaces;

    // Material: the constant display colour, or white under vertex colours.
    float r = 0.7f, g = 0.7f, b = 0.7f, a = 1.0f;
    if (vertexColours)
        r = g = b = 1.0f;
    if (colours.present && colours.mode == Constant)
    {
        const int i = colours.at(0, 0, 0);
        if (i >= 0)
        {
            r = colours.values[i][0];
            g = colours.values[i][1];
            b = colours.values[i][2];
        }
    }
    if (opacities.present && opacities.mode == Constant)
    {
        const int i = opacities.at(0, 0, 0);
        if (i >= 0)
            a = opacities.values[i];
    }
    mesh->mMaterialIndex = ctx.colourMaterial(r, g, b, a);

    ctx.meshes.push_back(std::move(mesh));
    return static_cast<int>(ctx.meshes.size() - 1);
}

// ---- Scene graph ------------------------------------------------------------------------------------------------------------------------

aiMatrix4x4 toAssimp(const GfMatrix4d& m)
{
    // USD stores row vectors (translation in the last row); assimp uses column vectors.
    aiMatrix4x4 result;
    for (int row = 0; row < 4; ++row)
        for (int col = 0; col < 4; ++col)
            result[row][col] = static_cast<ai_real>(m[col][row]);
    return result;
}

bool isSkippedType(const std::string& type)
{
    static const std::unordered_set<std::string> skipped = {
        "Material", "Shader", "NodeGraph", "Camera", "DistantLight", "DomeLight", "SphereLight", "RectLight", "DiskLight",
        "CylinderLight", "GeometryLight", "PortalLight", "SkelAnimation", "BlendShape", "RenderSettings", "RenderProduct",
        "RenderVar", "GeomSubset", "PhysicsScene", "Skeleton"
    };
    return skipped.count(type) != 0;
}

void setMetadata(aiNode& node, const UsdPrim& prim)
{
    node.mMetaData = aiMetadata::Alloc(2);
    node.mMetaData->Set(0, "UsdPrimPath", aiString(prim.GetPath().GetString()));
    node.mMetaData->Set(1, "UsdPrimType", aiString(prim.GetTypeName().GetString()));
}

std::unique_ptr<aiNode> buildNode(const UsdPrim& prim, Context& ctx, bool parentVisible, int depth)
{
    ctx.check();
    ++ctx.primCount;
    if (ctx.options.progress && (ctx.primCount & 63u) == 0)
        ctx.options.progress(static_cast<int>(950.0 * static_cast<double>(ctx.primCount) / (static_cast<double>(ctx.primCount) + 5000.0)));

    const std::string type = prim.GetTypeName().GetString();
    if (isSkippedType(type))
    {
        ++ctx.skippedTypes[type];
        return nullptr;
    }
    if (depth > 512)
    {
        ++ctx.skippedTypes["(nesting deeper than 512)"];
        return nullptr;
    }
    bool visible = parentVisible;
    const UsdGeomImageable imageable(prim);
    if (imageable)
    {
        const TfToken purpose = imageable.ComputePurpose();
        if (purpose == UsdGeomTokens->guide || purpose == UsdGeomTokens->proxy)
        {
            ++ctx.proxyOrGuide;
            return nullptr;
        }
        visible = imageable.ComputeVisibility(ctx.time) != UsdGeomTokens->invisible;
    }
    if (type == "SkelRoot")
        ++ctx.skinnedRoots;

    auto node = std::make_unique<aiNode>(prim.GetName().GetString());
    setMetadata(*node, prim);
    const UsdGeomXformable xformable(prim);
    if (xformable)
    {
        GfMatrix4d local(1.0);
        bool resets = false;
        if (xformable.GetLocalTransformation(&local, &resets, ctx.time))
            node->mTransformation = toAssimp(local);
        if (resets)
            ++ctx.resetXforms;
    }

    std::vector<unsigned> attached;
    if (const UsdGeomMesh usdMesh = UsdGeomMesh(prim))
    {
        const int index = convertMesh(usdMesh, prim.GetName().GetString(), ctx);
        if (index >= 0)
            attached.push_back(static_cast<unsigned>(index));
    }
    else if (type == "Points" || type == "BasisCurves" || type == "NurbsCurves" || type == "NurbsPatch" || type == "HermiteCurves"
             || type == "Cube" || type == "Sphere" || type == "Cylinder" || type == "Cone" || type == "Capsule" || type == "Plane"
             || type == "PointInstancer" || type == "Volume")
        ++ctx.skippedTypes[type];

    std::vector<std::unique_ptr<aiNode>> children;
    for (const UsdPrim& child : prim.GetFilteredChildren(UsdTraverseInstanceProxies(UsdPrimDefaultPredicate)))
        if (auto built = buildNode(child, ctx, visible, depth + 1))
            children.push_back(std::move(built));

    if (attached.empty() && children.empty())
        return nullptr; // Scope, Xform or other prim that leads to nothing that can be shown

    if (!attached.empty())
    {
        node->mNumMeshes = static_cast<unsigned>(attached.size());
        node->mMeshes = new unsigned[attached.size()];
        std::copy(attached.begin(), attached.end(), node->mMeshes);
    }
    if (!children.empty())
    {
        node->mNumChildren = static_cast<unsigned>(children.size());
        node->mChildren = new aiNode*[children.size()]{};
        for (size_t i = 0; i < children.size(); ++i)
        {
            children[i]->mParent = node.get();
            node->mChildren[i] = children[i].release();
        }
    }
    if (!visible)
        ctx.result.hiddenNodes.insert(node.get());
    return node;
}

} // namespace

ImportResult Importer::read(const std::string& utf8Path, const Options& options)
{
    if (!UsdRuntime::available())
        throw std::runtime_error("OpenUSD is not available: " + UsdRuntime::unavailableReason());

    ImportResult result;
    Context ctx(options, result);
    ctx.check();

    UsdStageRefPtr stage = UsdStage::Open(utf8Path, UsdStage::LoadAll);
    if (!stage)
        throw std::runtime_error("OpenUSD could not open the file as a USD stage.");

    const TfToken upAxis = UsdGeomGetStageUpAxis(stage);
    result.upAxis = (upAxis == UsdGeomTokens->z) ? 'Z' : 'Y';
    result.unitAuthored = stage->HasAuthoredMetadata(UsdGeomTokens->metersPerUnit);
    result.metersPerUnit = UsdGeomGetStageMetersPerUnit(stage);
    if (!(result.metersPerUnit > 0.0))
    {
        result.metersPerUnit = 0.01;
        result.unitAuthored = false;
    }

    result.scene = std::make_unique<aiScene>();
    auto root = std::make_unique<aiNode>();
    {
        // The file name without folder and extension, cut on the UTF-8 text itself (no code-page conversion).
        std::string rootName = utf8Path;
        const size_t slash = rootName.find_last_of("/\\");
        if (slash != std::string::npos)
            rootName.erase(0, slash + 1);
        const size_t dot = rootName.find_last_of('.');
        if (dot != std::string::npos && dot > 0)
            rootName.erase(dot);
        if (rootName.empty())
            rootName = "USD";
        root->mName = aiString(rootName);
    }
    std::vector<std::unique_ptr<aiNode>> top;
    for (const UsdPrim& child : stage->GetPseudoRoot().GetFilteredChildren(UsdTraverseInstanceProxies(UsdPrimDefaultPredicate)))
        if (auto built = buildNode(child, ctx, true, 0))
            top.push_back(std::move(built));
    if (!top.empty())
    {
        root->mNumChildren = static_cast<unsigned>(top.size());
        root->mChildren = new aiNode*[top.size()]{};
        for (size_t i = 0; i < top.size(); ++i)
        {
            top[i]->mParent = root.get();
            root->mChildren[i] = top[i].release();
        }
    }

    if (ctx.meshes.empty())
    {
        std::string why = "The USD file holds no mesh geometry that can be shown.";
        if (!ctx.skippedTypes.empty())
        {
            why += " Not imported yet:";
            for (const auto& entry : ctx.skippedTypes)
                why += " " + entry.first + " (" + std::to_string(entry.second) + ")";
            why += ".";
        }
        throw std::runtime_error(why);
    }

    // A unit that is none of the viewer's (mm, cm, m, in, ft) is carried by a scale on the root node, declaring metres.
    // The caller maps metersPerUnit; nothing is scaled here for the supported ones.
    result.scene->mRootNode = root.release();
    result.scene->mNumMeshes = static_cast<unsigned>(ctx.meshes.size());
    result.scene->mMeshes = new aiMesh*[ctx.meshes.size()]{};
    for (size_t i = 0; i < ctx.meshes.size(); ++i)
        result.scene->mMeshes[i] = ctx.meshes[i].release();
    result.scene->mNumMaterials = static_cast<unsigned>(ctx.materials.size());
    result.scene->mMaterials = new aiMaterial*[ctx.materials.size()]{};
    for (size_t i = 0; i < ctx.materials.size(); ++i)
        result.scene->mMaterials[i] = ctx.materials[i].release();
    result.scene->mMetaData = aiMetadata::Alloc(1);
    result.scene->mMetaData->Set(0, "UpAxis", aiString(std::string(1, result.upAxis)));

    // Report.
    auto& w = result.warnings;
    w.push_back("USD: " + std::to_string(result.scene->mNumMeshes) + " meshes, " + std::to_string(ctx.triangles) + " triangles, "
                + std::to_string(ctx.primCount) + " prims read; up axis " + result.upAxis + ", metersPerUnit "
                + std::to_string(result.metersPerUnit) + (result.unitAuthored ? "." : " (not authored, the USD default)."));
    if (ctx.subdividedMeshes)
        w.push_back("USD tally: " + std::to_string(ctx.subdividedMeshes) + " meshes have a subdivision scheme; they are shown as their control cage.");
    if (ctx.normalsComputed)
        w.push_back("USD tally: " + std::to_string(ctx.normalsComputed) + " meshes carry no normals; smooth normals were computed.");
    if (ctx.proxyOrGuide)
        w.push_back("USD tally: " + std::to_string(ctx.proxyOrGuide) + " prims with the proxy or guide purpose were not imported (the render purpose is shown).");
    if (ctx.holeFaces)
        w.push_back("USD tally: " + std::to_string(ctx.holeFaces) + " faces are marked as holes and were left out.");
    if (ctx.collapsedTriangles)
        w.push_back("USD tally: " + std::to_string(ctx.collapsedTriangles) + " collapsed triangles were skipped.");
    if (ctx.invalidMeshes)
        w.push_back("USD warning: " + std::to_string(ctx.invalidMeshes) + " meshes have inconsistent face or index data and were skipped.");
    if (ctx.emptyMeshes)
        w.push_back("USD warning: " + std::to_string(ctx.emptyMeshes) + " meshes have no usable faces and were skipped.");
    if (ctx.droppedChannels)
        w.push_back("USD warning: " + std::to_string(ctx.droppedChannels) + " normal, UV or colour arrays did not match their mesh and were ignored.");
    if (ctx.resetXforms)
        w.push_back("USD warning: " + std::to_string(ctx.resetXforms) + " prims reset their parent's transform stack; that is not applied yet.");
    if (ctx.skinnedRoots)
        w.push_back("USD warning: " + std::to_string(ctx.skinnedRoots) + " skeleton roots; skinned meshes are shown in their authored (rest) points, without animation.");
    for (const auto& entry : ctx.skippedTypes)
        w.push_back("USD note: " + std::to_string(entry.second) + " prims of type " + entry.first + " are not imported yet.");
    w.push_back("USD materials: only the display colour is used for now; the file's materials and textures are not imported yet.");
    if (options.progress)
        options.progress(1000);
    return result;
}

#endif // MV_HAVE_USD
}
