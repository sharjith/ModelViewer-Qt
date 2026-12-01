#pragma once

#include <assimp/matrix4x4.h>

#include <QString>
#include <QStringList>

#include <vector>

#include "AssImpMeshExporter.h"

struct aiScene;
class SceneMesh;

// What an own model writer needs for one export. The scene is the aiScene that SceneGraphExporter::buildExportScene()
// produced (the same one the Assimp path gets); meshes are in 1:1 order with scene->mMeshes. Nothing here is owned.
struct ExportRequest
{
    const aiScene* scene = nullptr;
    const std::vector<SceneMesh*>* meshes = nullptr;
    const AssImpMeshExporter::ExportSettings* settings = nullptr;
    QString outputPath;
    QString formatId; // Assimp-style format id, for example "glb2" or "gltf2"
    // Metres per scene unit of each child of scene->mRootNode (the exported files), from the length unit the file declares or the
    // user set; 0 where that unit is not known. A writer for a format with a fixed unit (glTF: metres) scales a file by its entry
    // and writes an unknown one unchanged. Empty: nothing is known, nothing is scaled.
    std::vector<double> metresPerSceneUnit;
    // Applied above the whole scene: the rotation that turns the scene's up axis into the one the format expects (glTF: Y, 3MF / STL / PLY: Z;
    // identity when nothing is to be turned). A writer puts it in front of the node matrices (or, for glTF, on a node above all roots).
    aiMatrix4x4 worldTransform;
    // The up axis the exported geometry has after worldTransform: 'Y' or 'Z' (0: not known). A format that declares its up axis (USD) writes it.
    char upAxis = 0;
};

struct ExportResult
{
    bool success = false;
    QString message;       // the failure reason when !success
    QStringList warnings;  // things the file could not represent, listed for the log

    static ExportResult ok(const QStringList& warnings = QStringList())
    {
        ExportResult r;
        r.success = true;
        r.warnings = warnings;
        return r;
    }
    static ExportResult fail(const QString& reason, const QStringList& warnings = QStringList())
    {
        ExportResult r;
        r.message = reason;
        r.warnings = warnings;
        return r;
    }
};

// A writer for one file format family. Writers keep no state between exports (everything per export lives in the call).
class IModelWriter
{
public:
    virtual ~IModelWriter() = default;
    virtual ExportResult write(const ExportRequest& request) const = 0;
};
