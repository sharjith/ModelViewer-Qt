#include "ThreeMfWriter.h"

#include "ExportMeshUtil.h"
#include "ExportSession.h"

#include <assimp/material.h>
#include <assimp/scene.h>

#include <QByteArray>
#include <QDate>
#include <QFile>
#include <QString>

#include <minizip/ioapi.h>
#include <minizip/zip.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <memory>
#include <unordered_map>
#include <utility>
#include <vector>

#include <config.h>

namespace
{
using namespace ExportMeshUtil;

constexpr int kFlushBytes = 4 * 1024 * 1024;

// ---- ZIP output through QFile (keeps Unicode paths working on Windows) ------------------------------------------------------------
class ZipOutput
{
public:
    ~ZipOutput()
    {
        if (_zip)
            zipClose(_zip, nullptr);
    }

    bool open(const QString& path)
    {
        _path = path;
        zlib_filefunc64_def io{};
        io.opaque = &_path;
        io.zopen64_file = [](voidpf opaque, const void*, int) -> voidpf {
            auto file = std::make_unique<QFile>(*static_cast<QString*>(opaque));
            return file->open(QIODevice::WriteOnly | QIODevice::Truncate) ? file.release() : nullptr;
        };
        io.zread_file = [](voidpf, voidpf, void*, uLong) -> uLong { return 0; };
        io.zwrite_file = [](voidpf, voidpf stream, const void* buffer, uLong size) -> uLong {
            const qint64 n = static_cast<QFile*>(stream)->write(static_cast<const char*>(buffer), size);
            return n < 0 ? 0 : static_cast<uLong>(n);
        };
        io.ztell64_file = [](voidpf, voidpf stream) -> ZPOS64_T { return static_cast<ZPOS64_T>(static_cast<QFile*>(stream)->pos()); };
        io.zseek64_file = [](voidpf, voidpf stream, ZPOS64_T offset, int origin) -> long {
            auto* file = static_cast<QFile*>(stream);
            if (offset > static_cast<ZPOS64_T>(std::numeric_limits<qint64>::max()))
                return -1;
            const qint64 base = origin == ZLIB_FILEFUNC_SEEK_CUR ? file->pos() : origin == ZLIB_FILEFUNC_SEEK_END ? file->size() : 0;
            return file->seek(base + static_cast<qint64>(offset)) ? 0 : -1;
        };
        io.zclose_file = [](voidpf, voidpf stream) -> int { delete static_cast<QFile*>(stream); return 0; };
        io.zerror_file = [](voidpf, voidpf stream) -> int { return static_cast<QFile*>(stream)->error() != QFile::NoError; };
        _zip = zipOpen2_64("QFile", APPEND_STATUS_CREATE, nullptr, &io);
        return _zip != nullptr;
    }

    // Starts a member (level 1: the XML of a large scene is mostly numbers and the time matters more than the last 10 percent).
    bool begin(const char* name)
    {
        zip_fileinfo info{};
        return zipOpenNewFileInZip4_64(_zip, name, &info, nullptr, 0, nullptr, 0, nullptr, Z_DEFLATED, 1, 0, -MAX_WBITS, 8, Z_DEFAULT_STRATEGY,
                   nullptr, 0, 0, 0, 1) == ZIP_OK;
    }
    bool write(const QByteArray& data) { return data.isEmpty() || zipWriteInFileInZip(_zip, data.constData(), static_cast<unsigned int>(data.size())) == ZIP_OK; }
    bool end() { return zipCloseFileInZip(_zip) == ZIP_OK; }
    bool close()
    {
        const int result = zipClose(_zip, nullptr);
        _zip = nullptr;
        return result == ZIP_OK;
    }

private:
    QString _path;
    zipFile _zip = nullptr;
};

// ---- text helpers -------------------------------------------------------------------------------------------------------------------
QByteArray xmlEscaped(const QString& text)
{
    QString out;
    out.reserve(text.size());
    for (const QChar c : text)
    {
        switch (c.unicode())
        {
        case '&': out += QStringLiteral("&amp;"); break;
        case '<': out += QStringLiteral("&lt;"); break;
        case '>': out += QStringLiteral("&gt;"); break;
        case '"': out += QStringLiteral("&quot;"); break;
        default:
            if (c.unicode() >= 32)
                out += c;
            else
                out += QLatin1Char(' ');
        }
    }
    return out.toUtf8();
}

QByteArray hexColour(float r, float g, float b, float a, bool withAlpha)
{
    const auto byte = [](float v) { return static_cast<unsigned>(std::lround(std::clamp(std::isfinite(v) ? v : 1.0f, 0.0f, 1.0f) * 255.0f)); };
    char text[16];
    if (withAlpha)
        std::snprintf(text, sizeof(text), "#%02X%02X%02X%02X", byte(r), byte(g), byte(b), byte(a));
    else
        std::snprintf(text, sizeof(text), "#%02X%02X%02X", byte(r), byte(g), byte(b));
    return QByteArray(text);
}

bool isWhiteOpaque(const aiColor4D& c)
{
    return std::fabs(c.r - 1.0f) < 1e-4f && std::fabs(c.g - 1.0f) < 1e-4f && std::fabs(c.b - 1.0f) < 1e-4f && std::fabs(c.a - 1.0f) < 1e-4f;
}

bool hasVertexColours(const aiMesh* mesh)
{
    if (!mesh->mColors[0])
        return false;
    for (unsigned int i = 0; i < mesh->mNumVertices; ++i)
        if (!isWhiteOpaque(mesh->mColors[0][i]))
            return true;
    return false;
}

unsigned int triangleCount(const aiMesh* mesh)
{
    unsigned int count = 0;
    for (unsigned int f = 0; f < mesh->mNumFaces; ++f)
        if (mesh->mFaces[f].mNumIndices >= 3)
            count += mesh->mFaces[f].mNumIndices - 2;
    return count;
}

// The unit attribute of the model for the scene's metres per unit; empty when 3MF has no such unit.
struct UnitChoice
{
    QByteArray name = "millimeter";
    QString warning;
};

UnitChoice chooseUnit(const std::vector<double>& metresPerSceneUnit)
{
    UnitChoice choice;
    double value = 0.0;
    bool mixed = false;
    for (const double m : metresPerSceneUnit)
    {
        if (!(m > 0.0))
            continue;
        if (value == 0.0)
            value = m;
        else if (std::fabs(m - value) > value * 1e-6)
            mixed = true;
    }
    if (mixed)
    {
        choice.warning = QStringLiteral("the files in the scene use different length units; the 3MF declares millimetre and the coordinates are unchanged");
        return choice;
    }
    if (value == 0.0)
    {
        choice.warning = QStringLiteral("the length unit of the scene is not known; the 3MF declares millimetre and the coordinates are unchanged");
        return choice;
    }
    struct Known { double metres; const char* name; };
    static const Known known[] = { { 1e-6, "micron" }, { 1e-3, "millimeter" }, { 1e-2, "centimeter" }, { 0.0254, "inch" }, { 0.3048, "foot" }, { 1.0, "meter" } };
    for (const Known& k : known)
        if (std::fabs(value - k.metres) <= k.metres * 1e-6)
        {
            choice.name = k.name;
            return choice;
        }
    choice.warning = QStringLiteral("the scene unit (%1 m) is not one 3MF knows; the 3MF declares millimetre and the coordinates are unchanged").arg(value);
    return choice;
}

class ThreeMfRun
{
public:
    ThreeMfRun(const ExportRequest& request, ExportSession& session) : _request(request), _scene(request.scene), _session(session) {}
    ExportResult execute();

private:
    bool flush(bool force);
    void writeMaterials(const std::vector<Instance>& instances);
    unsigned int writeObject(const Instance& instance, bool bakeWorld);
    static QByteArray transformText(const aiMatrix4x4& m);

    const ExportRequest& _request;
    const aiScene* _scene;
    ExportSession& _session;
    ZipOutput _zip;
    QByteArray _chunk;
    bool _failed = false;

    unsigned int _nextId = 1;
    unsigned int _baseMaterialsId = 0;
    std::unordered_map<unsigned int, unsigned int> _baseIndexByMaterial;   // aiMaterial index -> index in the basematerials group
    std::unordered_map<const aiMesh*, unsigned int> _objectByMesh;          // a mesh stored once for its non-mirrored uses
    std::size_t _skippedLines = 0, _skippedPoints = 0;      // faces of two corners and of one, counted per use in the node tree
    std::size_t _objects = 0, _items = 0;
};

bool ThreeMfRun::flush(bool force)
{
    if (!_failed && !_chunk.isEmpty() && (force || _chunk.size() >= kFlushBytes))
    {
        if (!_zip.write(_chunk))
            _failed = true;
        _chunk.clear();
    }
    return !_failed;
}

// The 12 numbers of a 3MF transform: the matrix of row vectors (v' = v * M), so the transpose of Assimp's column-vector matrix.
QByteArray ThreeMfRun::transformText(const aiMatrix4x4& m)
{
    const float values[12] = { m.a1, m.b1, m.c1, m.a2, m.b2, m.c2, m.a3, m.b3, m.c3, m.a4, m.b4, m.c4 };
    QByteArray text;
    for (int i = 0; i < 12; ++i)
    {
        if (i > 0)
            text.append(' ');
        appendFloatText(text, values[i]);
    }
    return text;
}

void ThreeMfRun::writeMaterials(const std::vector<Instance>& instances)
{
    std::vector<unsigned int> order;
    for (const Instance& instance : instances)
    {
        const unsigned int index = instance.mesh->mMaterialIndex;
        if (index < _scene->mNumMaterials && triangleCount(instance.mesh) > 0 && !_baseIndexByMaterial.count(index))
        {
            _baseIndexByMaterial.emplace(index, static_cast<unsigned int>(order.size()));
            order.push_back(index);
        }
    }
    if (order.empty())
        return;

    _baseMaterialsId = _nextId++;
    _chunk.append("    <basematerials id=\"" + QByteArray::number(_baseMaterialsId) + "\">\n");
    for (const unsigned int index : order)
    {
        const aiMaterial* material = _scene->mMaterials[index];
        aiString name;
        if (material->Get(AI_MATKEY_NAME, name) != AI_SUCCESS || name.length == 0)
            name = aiString("material");
        aiColor4D colour(1.f, 1.f, 1.f, 1.f);
        aiColor3D rgb;
        if (material->Get(AI_MATKEY_COLOR_DIFFUSE, rgb) == AI_SUCCESS)
            colour = aiColor4D(rgb.r, rgb.g, rgb.b, 1.f);
        else if (material->Get(AI_MATKEY_BASE_COLOR, colour) != AI_SUCCESS)
            colour = aiColor4D(1.f, 1.f, 1.f, 1.f);
        float opacity = 1.0f;
        if (material->Get(AI_MATKEY_OPACITY, opacity) == AI_SUCCESS)
            colour.a = opacity;
        _chunk.append("      <base name=\"" + xmlEscaped(QString::fromUtf8(name.C_Str(), static_cast<qsizetype>(name.length))) + "\" displaycolor=\""
            + hexColour(colour.r, colour.g, colour.b, colour.a, colour.a < 0.999f) + "\"/>\n");
    }
    _chunk.append("    </basematerials>\n");
}

// One object for a use of a mesh: the mesh as it is, or (for a mirrored node) with the world matrix applied and the winding reversed.
unsigned int ThreeMfRun::writeObject(const Instance& instance, bool bakeWorld)
{
    const aiMesh* mesh = instance.mesh;
    const bool colours = hasVertexColours(mesh);
    unsigned int colourGroup = 0;

    if (colours)
    {
        colourGroup = _nextId++;
        _chunk.append("    <m:colorgroup id=\"" + QByteArray::number(colourGroup) + "\">\n");
        for (unsigned int v = 0; v < mesh->mNumVertices; ++v)
        {
            const aiColor4D& c = mesh->mColors[0][v];
            _chunk.append("      <m:color color=\"" + hexColour(c.r, c.g, c.b, c.a, true) + "\"/>\n");
            flush(false);
        }
        _chunk.append("    </m:colorgroup>\n");
    }

    const unsigned int objectId = _nextId++;
    QByteArray head = "    <object id=\"" + QByteArray::number(objectId) + "\" type=\"model\"";
    const QString meshName = QString::fromUtf8(mesh->mName.C_Str(), static_cast<qsizetype>(mesh->mName.length)).trimmed();
    if (!meshName.isEmpty())
        head.append(" name=\"" + xmlEscaped(meshName) + "\"");
    const auto base = _baseIndexByMaterial.find(mesh->mMaterialIndex);
    if (base != _baseIndexByMaterial.end())
        head.append(" pid=\"" + QByteArray::number(_baseMaterialsId) + "\" pindex=\"" + QByteArray::number(base->second) + "\"");
    head.append(">\n      <mesh>\n        <vertices>\n");
    _chunk.append(head);

    const aiMatrix4x4& world = instance.world;
    for (unsigned int v = 0; v < mesh->mNumVertices; ++v)
    {
        aiVector3D p = mesh->mVertices[v];
        if (bakeWorld)
            p = world * p;
        _chunk.append("          <vertex x=\"");
        appendFloatText(_chunk, p.x);
        _chunk.append("\" y=\"");
        appendFloatText(_chunk, p.y);
        _chunk.append("\" z=\"");
        appendFloatText(_chunk, p.z);
        _chunk.append("\"/>\n");
        flush(false);
    }
    _chunk.append("        </vertices>\n        <triangles>\n");

    const QByteArray groupId = QByteArray::number(colourGroup);
    const auto triangle = [&](unsigned int a, unsigned int b, unsigned int c) {
        if (bakeWorld)
            std::swap(b, c);
        _chunk.append("          <triangle v1=\"" + QByteArray::number(a) + "\" v2=\"" + QByteArray::number(b) + "\" v3=\"" + QByteArray::number(c) + "\"");
        if (colours)
            _chunk.append(" pid=\"" + groupId + "\" p1=\"" + QByteArray::number(a) + "\" p2=\"" + QByteArray::number(b) + "\" p3=\"" + QByteArray::number(c) + "\"");
        _chunk.append("/>\n");
    };
    for (unsigned int f = 0; f < mesh->mNumFaces; ++f)
    {
        const aiFace& face = mesh->mFaces[f];
        if (face.mNumIndices < 3)
            continue;
        for (unsigned int k = 1; k + 1 < face.mNumIndices; ++k)
            triangle(face.mIndices[0], face.mIndices[k], face.mIndices[k + 1]);
        flush(false);
    }
    _chunk.append("        </triangles>\n      </mesh>\n    </object>\n");
    ++_objects;
    return objectId;
}

ExportResult ThreeMfRun::execute()
{
    std::vector<Instance> instances;
    collectInstances(_scene, _scene->mRootNode, _request.worldTransform, instances);
    for (const Instance& instance : instances)
        for (unsigned int f = 0; f < instance.mesh->mNumFaces; ++f)
        {
            const unsigned int n = instance.mesh->mFaces[f].mNumIndices;
            if (n == 2)
                ++_skippedLines;
            else if (n == 1)
                ++_skippedPoints;
        }
    instances.erase(std::remove_if(instances.begin(), instances.end(), [](const Instance& i) { return triangleCount(i.mesh) == 0; }), instances.end());
    if (instances.empty())
    {
        // lines and points only, or nothing at all
        return ExportResult::fail(QStringLiteral("the scene has no triangle that can be written"), _session.warnings());
    }

    const UnitChoice unit = chooseUnit(_request.metresPerSceneUnit);
    if (!unit.warning.isEmpty())
        _session.warn(QStringLiteral("3MF: ") + unit.warning);

    if (!_zip.open(_request.outputPath))
        return ExportResult::fail(QStringLiteral("cannot write %1").arg(_request.outputPath), _session.warnings());

    // 1. [Content_Types].xml and the package relationship
    const char* contentTypes =
        "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
        "<Types xmlns=\"http://schemas.openxmlformats.org/package/2006/content-types\">\n"
        "  <Default Extension=\"rels\" ContentType=\"application/vnd.openxmlformats-package.relationships+xml\"/>\n"
        "  <Default Extension=\"model\" ContentType=\"application/vnd.ms-package.3dmanufacturing-3dmodel+xml\"/>\n"
        "</Types>\n";
    const char* relationships =
        "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
        "<Relationships xmlns=\"http://schemas.openxmlformats.org/package/2006/relationships\">\n"
        "  <Relationship Target=\"/3D/3dmodel.model\" Id=\"rel0\" Type=\"http://schemas.microsoft.com/3dmanufacturing/2013/01/3dmodel\"/>\n"
        "</Relationships>\n";
    if (!_zip.begin("[Content_Types].xml") || !_zip.write(contentTypes) || !_zip.end()
        || !_zip.begin("_rels/.rels") || !_zip.write(relationships) || !_zip.end())
        return ExportResult::fail(QStringLiteral("cannot write the 3MF package"), _session.warnings());
    _session.phase("1 package");

    // 2. the model
    if (!_zip.begin("3D/3dmodel.model"))
        return ExportResult::fail(QStringLiteral("cannot write the 3MF package"), _session.warnings());
    _chunk.append("<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n<model unit=\"" + unit.name
        + "\" xml:lang=\"en-US\" xmlns=\"http://schemas.microsoft.com/3dmanufacturing/core/2015/02\""
          " xmlns:m=\"http://schemas.microsoft.com/3dmanufacturing/material/2015/02\">\n");
    _chunk.append("  <metadata name=\"Application\">ModelViewer-Qt " + QByteArray(APP_VERSION_STRING) + "</metadata>\n");
    _chunk.append("  <metadata name=\"CreationDate\">" + QDate::currentDate().toString(Qt::ISODate).toUtf8() + "</metadata>\n");
    _chunk.append("  <resources>\n");

    writeMaterials(instances);

    struct Item { unsigned int object; QByteArray transform; };
    std::vector<Item> items;
    items.reserve(instances.size());
    for (const Instance& instance : instances)
    {
        if (isMirrored(instance.world))
        {
            items.push_back({ writeObject(instance, true), QByteArray() });
            continue;
        }
        auto known = _objectByMesh.find(instance.mesh);
        if (known == _objectByMesh.end())
            known = _objectByMesh.emplace(instance.mesh, writeObject(instance, false)).first;
        items.push_back({ known->second, isIdentity(instance.world) ? QByteArray() : transformText(instance.world) });
    }
    _chunk.append("  </resources>\n  <build>\n");
    for (const Item& item : items)
    {
        _chunk.append("    <item objectid=\"" + QByteArray::number(item.object) + "\"");
        if (!item.transform.isEmpty())
            _chunk.append(" transform=\"" + item.transform + "\"");
        _chunk.append("/>\n");
        ++_items;
        flush(false);
    }
    _chunk.append("  </build>\n</model>\n");
    flush(true);
    if (_failed || !_zip.end() || !_zip.close())
        return ExportResult::fail(QStringLiteral("cannot write %1 (disk full or no access?)").arg(_request.outputPath), _session.warnings());
    _session.phase("2 model");

    if (_skippedLines > 0)
        _session.warn(QStringLiteral("3MF holds triangles only: %1 line segments were left out").arg(_skippedLines));
    if (_skippedPoints > 0)
        _session.warn(QStringLiteral("3MF holds triangles only: %1 points were left out").arg(_skippedPoints));
    return ExportResult::ok(_session.warnings());
}
}

ExportResult ThreeMfWriter::write(const ExportRequest& request) const
{
    if (request.formatId != QLatin1String("3mf"))
        return ExportResult::fail(QStringLiteral("ThreeMfWriter does not write the format \"%1\"").arg(request.formatId));
    if (!request.scene || !request.scene->mRootNode)
        return ExportResult::fail(QStringLiteral("there is no scene to export"));

    ExportSession session(QStringLiteral("3mf"));
    ThreeMfRun run(request, session);
    return run.execute();
}
