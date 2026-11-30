#include "PlyWriter.h"

#include "ExportMeshUtil.h"
#include "ExportSession.h"

#include <assimp/scene.h>

#include <QByteArray>
#include <QFile>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <vector>

#include <config.h>

namespace
{
using namespace ExportMeshUtil;

constexpr int kFlushBytes = 8 * 1024 * 1024;

std::uint8_t toByte(float value)
{
    if (!std::isfinite(value))
        return 255;
    return static_cast<std::uint8_t>(std::lround(std::clamp(value, 0.0f, 1.0f) * 255.0f));
}

void appendUnsigned(QByteArray& out, unsigned int value)
{
    out.append(QByteArray::number(value));
}

// The matrix that carries normals along with a transformed mesh: inverse transpose of the 3x3 part; identity when that cannot be inverted.
aiMatrix3x3 normalMatrix(const aiMatrix4x4& world)
{
    aiMatrix3x3 m(world);
    if (m.Determinant() == 0.0f)
        return aiMatrix3x3();
    m.Inverse().Transpose();
    return m;
}
}

ExportResult PlyWriter::write(const ExportRequest& request) const
{
    const bool binary = request.formatId == QLatin1String("plyb");
    if (!binary && request.formatId != QLatin1String("ply"))
        return ExportResult::fail(QStringLiteral("PlyWriter does not write the format \"%1\"").arg(request.formatId));
    if (!request.scene || !request.scene->mRootNode)
        return ExportResult::fail(QStringLiteral("there is no scene to export"));

    ExportSession session(QStringLiteral("ply"));
    std::vector<Instance> instances;
    collectInstances(request.scene, request.scene->mRootNode, request.worldTransform, instances);

    // What the file carries, and how many vertices and faces it holds.
    bool anyNormals = false, anyUv = false, anyColour = false;
    std::uint64_t vertexCount = 0, faceCount = 0;
    std::size_t skippedLines = 0, skippedPoints = 0;
    for (const Instance& instance : instances)
    {
        const aiMesh* mesh = instance.mesh;
        bool hasTriangles = false;
        for (unsigned int f = 0; f < mesh->mNumFaces; ++f)
        {
            const unsigned int n = mesh->mFaces[f].mNumIndices;
            if (n >= 3)
            {
                faceCount += n <= 255 ? 1 : n - 2;
                hasTriangles = true;
            }
            else if (n == 2)
                ++skippedLines;
            else if (n == 1)
                ++skippedPoints;
        }
        if (!hasTriangles)
            continue;
        vertexCount += mesh->mNumVertices;
        anyNormals = anyNormals || mesh->mNormals != nullptr;
        anyUv = anyUv || mesh->mTextureCoords[0] != nullptr;
        if (mesh->mColors[0] && !anyColour)
            for (unsigned int i = 0; i < mesh->mNumVertices && !anyColour; ++i)
            {
                const aiColor4D& c = mesh->mColors[0][i];
                anyColour = std::fabs(c.r - 1.0f) >= 1e-4f || std::fabs(c.g - 1.0f) >= 1e-4f || std::fabs(c.b - 1.0f) >= 1e-4f
                    || std::fabs(c.a - 1.0f) >= 1e-4f;
            }
    }
    if (skippedLines > 0)
        session.warn(QStringLiteral("PLY is written with faces only: %1 line segments were left out").arg(skippedLines));
    if (skippedPoints > 0)
        session.warn(QStringLiteral("PLY is written with faces only: %1 points were left out").arg(skippedPoints));
    if (faceCount == 0)
        return ExportResult::fail(QStringLiteral("the scene has no face that can be written"), session.warnings());
    if (vertexCount > 0x7FFFFFFFull || faceCount > 0x7FFFFFFFull)
        return ExportResult::fail(QStringLiteral("this scene has more vertices or faces than a PLY file can number (%1 vertices, %2 faces)")
            .arg(vertexCount).arg(faceCount), session.warnings());
    session.phase("1 count");

    QFile file(request.outputPath);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate))
        return ExportResult::fail(QStringLiteral("cannot write %1: %2").arg(request.outputPath, file.errorString()), session.warnings());

    QByteArray chunk;
    const auto flush = [&](bool force) {
        if (!chunk.isEmpty() && (force || chunk.size() >= kFlushBytes))
        {
            file.write(chunk);
            chunk.clear();
        }
    };

    chunk.append("ply\n");
    chunk.append(binary ? "format binary_little_endian 1.0\n" : "format ascii 1.0\n");
    chunk.append(QByteArray("comment Written by ModelViewer-Qt ") + QByteArray(APP_VERSION_STRING) + "\n");
    chunk.append(QByteArray("element vertex ") + QByteArray::number(static_cast<qulonglong>(vertexCount)) + "\n");
    chunk.append("property float x\nproperty float y\nproperty float z\n");
    if (anyNormals)
        chunk.append("property float nx\nproperty float ny\nproperty float nz\n");
    if (anyUv)
        chunk.append("property float s\nproperty float t\n");
    if (anyColour)
        chunk.append("property uchar red\nproperty uchar green\nproperty uchar blue\nproperty uchar alpha\n");
    chunk.append(QByteArray("element face ") + QByteArray::number(static_cast<qulonglong>(faceCount)) + "\n");
    chunk.append("property list uchar int vertex_indices\nend_header\n");

    // Vertices of every mesh that has faces, in the order of the instances; the faces below number them the same way.
    std::vector<std::uint32_t> firstVertex(instances.size(), 0);
    std::uint32_t next = 0;
    for (std::size_t i = 0; i < instances.size(); ++i)
    {
        const aiMesh* mesh = instances[i].mesh;
        bool hasFaces = false;
        for (unsigned int f = 0; f < mesh->mNumFaces && !hasFaces; ++f)
            hasFaces = mesh->mFaces[f].mNumIndices >= 3;
        if (!hasFaces)
            continue;

        firstVertex[i] = next;
        next += mesh->mNumVertices;
        const aiMatrix4x4& world = instances[i].world;
        const bool identity = isIdentity(world);
        const aiMatrix3x3 normals = normalMatrix(world);

        for (unsigned int v = 0; v < mesh->mNumVertices; ++v)
        {
            aiVector3D p = mesh->mVertices[v];
            if (!identity)
                p = world * p;
            aiVector3D n(0.f, 0.f, 0.f);
            if (anyNormals && mesh->mNormals)
            {
                n = identity ? mesh->mNormals[v] : normals * mesh->mNormals[v];
                if (!identity)
                    n.NormalizeSafe();
            }
            const aiVector3D uv = (anyUv && mesh->mTextureCoords[0]) ? mesh->mTextureCoords[0][v] : aiVector3D();
            std::uint8_t rgba[4] = { 255, 255, 255, 255 };
            if (anyColour && mesh->mColors[0])
            {
                const aiColor4D& c = mesh->mColors[0][v];
                rgba[0] = toByte(c.r); rgba[1] = toByte(c.g); rgba[2] = toByte(c.b); rgba[3] = toByte(c.a);
            }

            if (binary)
            {
                appendLittleEndianFloat(chunk, p.x);
                appendLittleEndianFloat(chunk, p.y);
                appendLittleEndianFloat(chunk, p.z);
                if (anyNormals)
                {
                    appendLittleEndianFloat(chunk, n.x);
                    appendLittleEndianFloat(chunk, n.y);
                    appendLittleEndianFloat(chunk, n.z);
                }
                if (anyUv)
                {
                    appendLittleEndianFloat(chunk, uv.x);
                    appendLittleEndianFloat(chunk, uv.y);
                }
                if (anyColour)
                    chunk.append(reinterpret_cast<const char*>(rgba), 4);
            }
            else
            {
                appendFloatText(chunk, p.x);
                chunk.append(' ');
                appendFloatText(chunk, p.y);
                chunk.append(' ');
                appendFloatText(chunk, p.z);
                if (anyNormals)
                {
                    chunk.append(' ');
                    appendFloatText(chunk, n.x);
                    chunk.append(' ');
                    appendFloatText(chunk, n.y);
                    chunk.append(' ');
                    appendFloatText(chunk, n.z);
                }
                if (anyUv)
                {
                    chunk.append(' ');
                    appendFloatText(chunk, uv.x);
                    chunk.append(' ');
                    appendFloatText(chunk, uv.y);
                }
                if (anyColour)
                    for (const std::uint8_t channel : rgba)
                    {
                        chunk.append(' ');
                        appendUnsigned(chunk, channel);
                    }
                chunk.append('\n');
            }
            flush(false);
        }
    }

    // Faces: the corners of a face, in reverse order for a mirrored node.
    const auto writeFace = [&](const std::uint32_t* corners, unsigned int count) {
        if (binary)
        {
            chunk.append(static_cast<char>(count));
            for (unsigned int k = 0; k < count; ++k)
                appendLittleEndianInt(chunk, corners[k]);
        }
        else
        {
            appendUnsigned(chunk, count);
            for (unsigned int k = 0; k < count; ++k)
            {
                chunk.append(' ');
                appendUnsigned(chunk, corners[k]);
            }
            chunk.append('\n');
        }
    };
    std::vector<std::uint32_t> corners;
    for (std::size_t i = 0; i < instances.size(); ++i)
    {
        const aiMesh* mesh = instances[i].mesh;
        const bool mirrored = isMirrored(instances[i].world);
        const std::uint32_t base = firstVertex[i];
        for (unsigned int f = 0; f < mesh->mNumFaces; ++f)
        {
            const aiFace& face = mesh->mFaces[f];
            if (face.mNumIndices < 3)
                continue;
            corners.assign(face.mIndices, face.mIndices + face.mNumIndices);
            for (std::uint32_t& c : corners)
                c += base;
            if (mirrored)
                std::reverse(corners.begin(), corners.end());
            if (corners.size() <= 255)
                writeFace(corners.data(), static_cast<unsigned int>(corners.size()));
            else
                for (std::size_t k = 1; k + 1 < corners.size(); ++k)
                {
                    const std::uint32_t triangle[3] = { corners[0], corners[k], corners[k + 1] };
                    writeFace(triangle, 3);
                }
            flush(false);
        }
    }
    flush(true);
    file.close();
    session.phase(binary ? "2 binary ply" : "2 ascii ply");
    return ExportResult::ok(session.warnings());
}
