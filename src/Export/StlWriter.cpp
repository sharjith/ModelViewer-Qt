#include "StlWriter.h"

#include "ExportMeshUtil.h"
#include "ExportSession.h"

#include <assimp/scene.h>

#include <QByteArray>
#include <QFile>

#include <charconv>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <utility>
#include <vector>

#include <config.h>

namespace
{
using namespace ExportMeshUtil;

constexpr int kFlushBytes = 8 * 1024 * 1024;

// The unit normal of the triangle (a, b, c), computed in double so that a very small or very large triangle keeps its direction;
// (0, 0, 0) for a degenerate one.
aiVector3D facetNormal(const aiVector3D& a, const aiVector3D& b, const aiVector3D& c)
{
    const double ux = double(b.x) - a.x, uy = double(b.y) - a.y, uz = double(b.z) - a.z;
    const double vx = double(c.x) - a.x, vy = double(c.y) - a.y, vz = double(c.z) - a.z;
    double nx = uy * vz - uz * vy;
    double ny = uz * vx - ux * vz;
    double nz = ux * vy - uy * vx;
    const double length = std::sqrt(nx * nx + ny * ny + nz * nz);
    if (!(length > 0.0) || !std::isfinite(length))
        return aiVector3D(0.f, 0.f, 0.f);
    return aiVector3D(float(nx / length), float(ny / length), float(nz / length));
}

void appendVector(QByteArray& out, const char* prefix, const aiVector3D& v)
{
    out.append(prefix);
    appendFloatText(out, v.x);
    out.append(' ');
    appendFloatText(out, v.y);
    out.append(' ');
    appendFloatText(out, v.z);
    out.append('\n');
}

// A name on one line, without control characters; STL names have no quoting, so spaces stay and line breaks go.
QString solidName(const aiMesh* mesh, std::size_t index)
{
    QString name = QString::fromUtf8(mesh->mName.C_Str(), static_cast<qsizetype>(mesh->mName.length));
    for (QChar& c : name)
        if (c.unicode() < 32)
            c = QLatin1Char(' ');
    name = name.trimmed();
    if (name.isEmpty())
        name = QStringLiteral("mesh_%1").arg(index + 1);
    return name;
}
}

ExportResult StlWriter::write(const ExportRequest& request) const
{
    const bool binary = request.formatId == QLatin1String("stlb");
    if (!binary && request.formatId != QLatin1String("stl"))
        return ExportResult::fail(QStringLiteral("StlWriter does not write the format \"%1\"").arg(request.formatId));
    if (!request.scene || !request.scene->mRootNode)
        return ExportResult::fail(QStringLiteral("there is no scene to export"));

    ExportSession session(QStringLiteral("stl"));
    std::vector<Instance> instances;
    collectInstances(request.scene, request.scene->mRootNode, request.worldTransform, instances);

    // The triangles that will be written: a face of n >= 3 corners gives n - 2.
    std::uint64_t triangles = 0;
    std::size_t skippedLines = 0, skippedPoints = 0;
    for (const Instance& instance : instances)
    {
        const aiMesh* mesh = instance.mesh;
        for (unsigned int f = 0; f < mesh->mNumFaces; ++f)
        {
            const unsigned int n = mesh->mFaces[f].mNumIndices;
            if (n >= 3)
                triangles += n - 2;
            else if (n == 2)
                ++skippedLines;
            else if (n == 1)
                ++skippedPoints;
        }
    }
    if (skippedLines > 0)
        session.warn(QStringLiteral("STL holds triangles only: %1 line segments were left out").arg(skippedLines));
    if (skippedPoints > 0)
        session.warn(QStringLiteral("STL holds triangles only: %1 points were left out").arg(skippedPoints));
    if (triangles == 0)
        return ExportResult::fail(QStringLiteral("the scene has no triangle that can be written"), session.warnings());
    if (binary && triangles > 0xFFFFFFFFull)
        return ExportResult::fail(QStringLiteral("a binary STL holds at most 4294967295 triangles; this scene has %1").arg(triangles), session.warnings());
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

    if (binary)
    {
        QByteArray header = QByteArray("ModelViewer-Qt ") + QByteArray(APP_VERSION_STRING) + " binary STL";
        header.truncate(80);
        header.append(QByteArray(80 - header.size(), ' ')); // never "solid" at the start: readers would take the file for ASCII
        chunk.append(header);
        const std::uint32_t count = static_cast<std::uint32_t>(triangles);
        const char bytes[4] = { char(count & 0xff), char((count >> 8) & 0xff), char((count >> 16) & 0xff), char((count >> 24) & 0xff) };
        chunk.append(bytes, 4);
    }

    std::size_t meshIndex = 0;
    for (const Instance& instance : instances)
    {
        const aiMesh* mesh = instance.mesh;
        const bool identity = isIdentity(instance.world);
        const bool mirrored = isMirrored(instance.world);
        QString name;
        if (!binary)
        {
            name = solidName(mesh, meshIndex);
            chunk.append("solid ");
            chunk.append(name.toUtf8());
            chunk.append('\n');
        }
        ++meshIndex;

        const auto position = [&](unsigned int vertex) {
            aiVector3D p = mesh->mVertices[vertex];
            return identity ? p : instance.world * p;
        };
        const auto writeTriangle = [&](aiVector3D a, aiVector3D b, aiVector3D c) {
            if (mirrored)
                std::swap(b, c); // a mirror turns the winding inside out; the normal is computed from the order written
            const aiVector3D normal = facetNormal(a, b, c);
            if (binary)
            {
                appendLittleEndianFloat(chunk, normal.x);
                appendLittleEndianFloat(chunk, normal.y);
                appendLittleEndianFloat(chunk, normal.z);
                for (const aiVector3D* v : { &a, &b, &c })
                {
                    appendLittleEndianFloat(chunk, v->x);
                    appendLittleEndianFloat(chunk, v->y);
                    appendLittleEndianFloat(chunk, v->z);
                }
                chunk.append(2, '\0');
            }
            else
            {
                appendVector(chunk, "  facet normal ", normal);
                chunk.append("    outer loop\n");
                appendVector(chunk, "      vertex ", a);
                appendVector(chunk, "      vertex ", b);
                appendVector(chunk, "      vertex ", c);
                chunk.append("    endloop\n  endfacet\n");
            }
        };

        for (unsigned int f = 0; f < mesh->mNumFaces; ++f)
        {
            const aiFace& face = mesh->mFaces[f];
            if (face.mNumIndices < 3)
                continue;
            const aiVector3D first = position(face.mIndices[0]);
            for (unsigned int k = 1; k + 1 < face.mNumIndices; ++k)
                writeTriangle(first, position(face.mIndices[k]), position(face.mIndices[k + 1]));
            flush(false);
        }

        if (!binary)
        {
            chunk.append("endsolid ");
            chunk.append(name.toUtf8());
            chunk.append('\n');
        }
    }
    flush(true);
    file.close();
    session.phase(binary ? "2 binary stl" : "2 ascii stl");
    return ExportResult::ok(session.warnings());
}
