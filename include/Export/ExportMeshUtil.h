#pragma once

#include <assimp/scene.h>

#include <QByteArray>

#include <charconv>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <vector>

// Small helpers of the writers for formats without a node hierarchy (OBJ, STL, PLY): the meshes with their world matrices, the mirror
// test, and number formatting.
namespace ExportMeshUtil
{
struct Instance
{
    const aiMesh* mesh;
    aiMatrix4x4 world;
};

// Every mesh reference of the node tree with the product of the node matrices above it.
inline void collectInstances(const aiScene* scene, const aiNode* node, const aiMatrix4x4& parent, std::vector<Instance>& out)
{
    if (!node)
        return;
    const aiMatrix4x4 world = parent * node->mTransformation;
    for (unsigned int i = 0; i < node->mNumMeshes; ++i)
        if (node->mMeshes[i] < scene->mNumMeshes)
            out.push_back({ scene->mMeshes[node->mMeshes[i]], world });
    for (unsigned int i = 0; i < node->mNumChildren; ++i)
        collectInstances(scene, node->mChildren[i], world, out);
}

// A matrix that turns the winding of a triangle inside out (negative determinant of its 3x3 part).
inline bool isMirrored(const aiMatrix4x4& m)
{
    const double det = double(m.a1) * (double(m.b2) * m.c3 - double(m.b3) * m.c2)
                     - double(m.a2) * (double(m.b1) * m.c3 - double(m.b3) * m.c1)
                     + double(m.a3) * (double(m.b1) * m.c2 - double(m.b2) * m.c1);
    return det < 0.0;
}

inline bool isIdentity(const aiMatrix4x4& m)
{
    return m.a1 == 1 && m.b2 == 1 && m.c3 == 1 && m.d4 == 1 && m.a2 == 0 && m.a3 == 0 && m.a4 == 0 && m.b1 == 0 && m.b3 == 0 && m.b4 == 0
        && m.c1 == 0 && m.c2 == 0 && m.c4 == 0 && m.d1 == 0 && m.d2 == 0 && m.d3 == 0;
}

// The shortest text that reads back as the same float; a value that is not finite is written as 0.
inline void appendFloatText(QByteArray& out, float value)
{
    if (!std::isfinite(value))
        value = 0.0f;
    char buffer[40];
    const auto result = std::to_chars(buffer, buffer + sizeof(buffer), value);
    out.append(buffer, static_cast<qsizetype>(result.ptr - buffer));
}

inline void appendLittleEndianFloat(QByteArray& out, float value)
{
    if (!std::isfinite(value))
        value = 0.0f;
    std::uint32_t bits;
    std::memcpy(&bits, &value, sizeof(bits));
    const char bytes[4] = { char(bits & 0xff), char((bits >> 8) & 0xff), char((bits >> 16) & 0xff), char((bits >> 24) & 0xff) };
    out.append(bytes, 4);
}

inline void appendLittleEndianInt(QByteArray& out, std::uint32_t value)
{
    const char bytes[4] = { char(value & 0xff), char((value >> 8) & 0xff), char((value >> 16) & 0xff), char((value >> 24) & 0xff) };
    out.append(bytes, 4);
}
}
