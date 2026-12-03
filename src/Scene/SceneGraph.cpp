#include "SceneGraph.h"

#include <QCoreApplication>
#include <QFileInfo>
#include <QJsonObject>
#include <QJsonValue>
#include <QVector4D>
#include <cmath>
#include <functional>

namespace
{
// Version history:
//   1 — initial
//   2 — added importCorrection matrix to fileNode serialization
//   3 — added autoOrientApplied / autoScaleApplied flags to fileNode serialization
//   4 — added importUnit / importUnitUserOverridden to node serialization
//       (units policy - see LengthUnits.h). Exact-match gate below means this
//       intentionally invalidates old (v3) *session* files only; MVF
//       documents stay fully compatible via the JSON read path, which has no
//       such gate and tolerates missing keys.
// Version 5 adds the per-node import issue; version 4 streams are still read.
constexpr quint32 SCENEGRAPH_SESSION_VERSION = 5;

void writeMatrix(QDataStream& out, const aiMatrix4x4& m)
{
    out << m.a1 << m.a2 << m.a3 << m.a4
        << m.b1 << m.b2 << m.b3 << m.b4
        << m.c1 << m.c2 << m.c3 << m.c4
        << m.d1 << m.d2 << m.d3 << m.d4;
}

// A file whose import was auto-scaled (a model with tiny parts is scaled up so selection, fit and zoom stay numerically reliable)
// shows lengths in the viewer that are not the file's own numbers. The file node carries a warning that says so, with the factor, and
// the scene tree shows it as the warning badge and tooltip that every import issue already uses.
const QString& autoScaleNoticeMarker()
{
    static const QString marker = QStringLiteral("Auto-scaled");
    return marker;
}

void addAutoScaleNotice(SceneNode* fileNode)
{
    if (!fileNode || !fileNode->autoScaleApplied || fileNode->importIssue.severity == ImportIssue::Severity::Error)
        return;
    if (fileNode->importIssue.message.contains(autoScaleNoticeMarker()))
        return; // restored together with the node

    const aiMatrix4x4& m = fileNode->importCorrection;
    const double factor = std::sqrt(static_cast<double>(m.a1) * m.a1 + static_cast<double>(m.b1) * m.b1 + static_cast<double>(m.c1) * m.c1);
    if (!std::isfinite(factor) || factor <= 0.0)
        return;

    const QString notice = QCoreApplication::translate("SceneGraph",
        "Auto-scaled by a factor of %1 on import, to keep selection, fit and zoom numerically reliable. "
        "Lengths shown in the viewer (measurements, bounding-box labels) are %1 times the numbers in the file. "
        "Turn off \"Auto Scale Models\" in Settings > Import / Export to import at the file's own scale; "
        "very small models can then show selection, fit and zoom errors from floating-point round-off.")
        .arg(QString::number(factor, 'g', 4));

    fileNode->importIssue.message = fileNode->importIssue.message.isEmpty()
        ? notice : fileNode->importIssue.message + QLatin1Char('\n') + notice;
    fileNode->importIssue.severity = ImportIssue::Severity::Warning;
}

bool readMatrix(QDataStream& in, aiMatrix4x4& m)
{
    in >> m.a1 >> m.a2 >> m.a3 >> m.a4
       >> m.b1 >> m.b2 >> m.b3 >> m.b4
       >> m.c1 >> m.c2 >> m.c3 >> m.c4
       >> m.d1 >> m.d2 >> m.d3 >> m.d4;
    return in.status() == QDataStream::Ok;
}

QMatrix4x4 aiToQMatrix(const aiMatrix4x4& m)
{
    QMatrix4x4 out;
    out.setRow(0, QVector4D(m.a1, m.a2, m.a3, m.a4));
    out.setRow(1, QVector4D(m.b1, m.b2, m.b3, m.b4));
    out.setRow(2, QVector4D(m.c1, m.c2, m.c3, m.c4));
    out.setRow(3, QVector4D(m.d1, m.d2, m.d3, m.d4));
    return out;
}
}

// ---------------------------------------------------------------------------
// Construction / destruction
// ---------------------------------------------------------------------------

SceneGraph::SceneGraph(QObject* parent)
    : QObject(parent)
{
    _root           = new SceneNode();
    _root->nodeUuid = QUuid::createUuid();
    _root->name     = QStringLiteral("__SceneRoot__");
}

SceneGraph::~SceneGraph()
{
    freeSubtree(_root);
}

// ---------------------------------------------------------------------------
// Build
// ---------------------------------------------------------------------------

void SceneGraph::appendFromScene(const aiScene*                   scene,
                                 const QString&                   sourceFile,
                                 const QList<QUuid>&              meshUuidsInOrder,
                                 const aiMatrix4x4&               importCorrection,
                                 bool                             autoOrientApplied,
                                 bool                             autoScaleApplied)
{
    if (!scene || !scene->mRootNode)
        return;

    // Store per-file punctual lights (full GltfLightData with names, already
    // set by the caller before or after this call via setLightData()).
    // appendFromScene itself does not touch _lightDataByFile — the caller
    // (ViewportWidget) calls setLightData() separately, which emits lightDataChanged().

    // --- Synthetic file-level node ------------------------------------------
    // This sits directly under _root and provides a clean per-import boundary
    // in the tree.  Its display name is the bare filename (e.g. "Model1.obj").
    SceneNode* fileNode        = new SceneNode();
    fileNode->nodeUuid         = QUuid::createUuid();
    fileNode->name             = QFileInfo(sourceFile).fileName();
    fileNode->isSynthetic        = true;
    fileNode->sourceFile         = sourceFile;
    fileNode->importCorrection   = importCorrection;
    fileNode->autoOrientApplied  = autoOrientApplied;
    fileNode->autoScaleApplied   = autoScaleApplied;
    addAutoScaleNotice(fileNode);
    // localTransform stays default-constructed (identity).
    fileNode->parent           = _root;
    _root->children.append(fileNode);

    // --- Mirror the aiNode tree under the file node -------------------------
    // Option B: always preserve the full aiNode hierarchy verbatim, including
    // the root node even when its name matches the filename.  This guarantees
    // that all node transforms are preserved for a lossless export round-trip.
    int cursor = 0;
    SceneNode* subtreeRoot = buildSubtree(scene->mRootNode,
                                          fileNode,
                                          meshUuidsInOrder,
                                          cursor);
    fileNode->children.append(subtreeRoot);

    notifyStructureChanged();
}

void SceneGraph::rebuildFlat(const QString& sessionName,
                             const QList<QUuid>& meshUuids)
{
    _meshUuidToNode.clear();
    _lightDataByFile.clear();
    _variantDataByFile.clear();
    _activeVariantByFile.clear();
    _animationDataByFile.clear();
    _activeAnimationClipByFile.clear();
    freeSubtree(_root);

    _root           = new SceneNode();
    _root->nodeUuid = QUuid::createUuid();
    _root->name     = QStringLiteral("__SceneRoot__");

    SceneNode* fileNode    = new SceneNode();
    fileNode->nodeUuid     = QUuid::createUuid();
    fileNode->name         = sessionName;
    fileNode->isSynthetic  = true;
    fileNode->sourceFile   = sessionName;
    fileNode->parent       = _root;
    _root->children.append(fileNode);

    for (const QUuid& uuid : meshUuids)
    {
        fileNode->meshUuids.append(uuid);
        _meshUuidToNode[uuid] = fileNode;
    }

    notifyStructureChanged();
}

SceneNode* SceneGraph::buildSubtree(const aiNode*       ainode,
                                    SceneNode*          parent,
                                    const QList<QUuid>& uuids,
                                    int&                cursor)
{
    SceneNode* node       = new SceneNode();
    node->nodeUuid        = QUuid::createUuid();
    node->name            = QString::fromUtf8(ainode->mName.C_Str());
    node->localTransform  = ainode->mTransformation;
    node->parent          = parent;

    // An importer that skipped or only partly loaded this part records it as metadata on the aiNode.
    if (ainode->mMetaData)
    {
        aiString severity, message;
        if (ainode->mMetaData->Get("ModelViewer.ImportIssue.Severity", severity))
        {
            const QString level = QString::fromUtf8(severity.C_Str());
            node->importIssue.severity = level == QLatin1String("error") ? ImportIssue::Severity::Error
                                                                          : ImportIssue::Severity::Warning;
            if (ainode->mMetaData->Get("ModelViewer.ImportIssue.Message", message))
                node->importIssue.message = QString::fromUtf8(message.C_Str());
        }
    }

    // Assign mesh UUIDs in the same order that processNode() encountered them:
    // inner loop over mMeshes before recursing into children.
    for (unsigned int i = 0; i < ainode->mNumMeshes; ++i)
    {
        if (cursor < uuids.size())
        {
            const QUuid& uuid = uuids.at(cursor++);
            node->meshUuids.append(uuid);
            _meshUuidToNode[uuid] = node;
        }
    }

    for (unsigned int i = 0; i < ainode->mNumChildren; ++i)
    {
        SceneNode* child = buildSubtree(ainode->mChildren[i],
                                        node,
                                        uuids,
                                        cursor);
        node->children.append(child);
    }

    return node;
}

// ---------------------------------------------------------------------------
// Clear
// ---------------------------------------------------------------------------

void SceneGraph::clear()
{
    _meshUuidToNode.clear();
    _lightDataByFile.clear();
    _variantDataByFile.clear();
    _activeVariantByFile.clear();
    _animationDataByFile.clear();
    _activeAnimationClipByFile.clear();
    freeSubtree(_root);

    _root           = new SceneNode();
    _root->nodeUuid = QUuid::createUuid();
    _root->name     = QStringLiteral("__SceneRoot__");

    notifyStructureChanged();
}

void SceneGraph::rebuildFromMvf(const QJsonArray& documentNodes,
                                const QJsonArray& sceneRootNodes)
{
    _meshUuidToNode.clear();
    _lightDataByFile.clear();
    _variantDataByFile.clear();
    _activeVariantByFile.clear();
    _animationDataByFile.clear();
    _activeAnimationClipByFile.clear();
    _gltfCameraDataByFile.clear();
    freeSubtree(_root);

    _root           = new SceneNode();
    _root->nodeUuid = QUuid::createUuid();
    _root->name     = QStringLiteral("__SceneRoot__");

    std::function<SceneNode*(int, SceneNode*)> buildNode =
        [&](int idx, SceneNode* parent) -> SceneNode*
    {
        if (idx < 0 || idx >= documentNodes.size())
            return nullptr;

        const QJsonObject obj = documentNodes[idx].toObject();

        SceneNode* node    = new SceneNode();
        node->parent       = parent;

        const QString idStr = obj[QStringLiteral("id")].toString();
        node->nodeUuid = idStr.isEmpty() ? QUuid::createUuid()
                                         : QUuid::fromString(idStr);
        node->name = obj[QStringLiteral("name")].toString();
        node->isSynthetic = obj[QStringLiteral("isSynthetic")].toBool(false);
        node->sourceFile = obj[QStringLiteral("sourceFile")].toString();

        // Optional key: an importer problem recorded for this node. Older MVF files simply lack it.
        const QJsonObject issueObj = obj[QStringLiteral("importIssue")].toObject();
        if (!issueObj.isEmpty())
        {
            const QString severity = issueObj[QStringLiteral("severity")].toString();
            node->importIssue.severity = severity == QLatin1String("error")   ? ImportIssue::Severity::Error
                                       : severity == QLatin1String("warning") ? ImportIssue::Severity::Warning
                                                                              : ImportIssue::Severity::None;
            node->importIssue.message = issueObj[QStringLiteral("message")].toString();
        }

        auto readJsonMatrix = [](const QJsonArray& mat, aiMatrix4x4& m) {
            if (mat.size() != 16) return;
            m.a1 = (float)mat[0].toDouble();  m.a2 = (float)mat[1].toDouble();
            m.a3 = (float)mat[2].toDouble();  m.a4 = (float)mat[3].toDouble();
            m.b1 = (float)mat[4].toDouble();  m.b2 = (float)mat[5].toDouble();
            m.b3 = (float)mat[6].toDouble();  m.b4 = (float)mat[7].toDouble();
            m.c1 = (float)mat[8].toDouble();  m.c2 = (float)mat[9].toDouble();
            m.c3 = (float)mat[10].toDouble(); m.c4 = (float)mat[11].toDouble();
            m.d1 = (float)mat[12].toDouble(); m.d2 = (float)mat[13].toDouble();
            m.d3 = (float)mat[14].toDouble(); m.d4 = (float)mat[15].toDouble();
        };

        readJsonMatrix(obj[QStringLiteral("matrix")].toArray(), node->localTransform);

        // Restore autoOrient+autoScale correction (written since MVF format v2).
        // Older MVF files omit this key; in that case importCorrection stays identity,
        // meaning the exporter will not factor it out on the next export — acceptable
        // for old files since the correction data is simply unavailable.
        const QJsonArray corrMat = obj[QStringLiteral("importCorrection")].toArray();
        if (!corrMat.isEmpty())
            readJsonMatrix(corrMat, node->importCorrection);
        node->autoOrientApplied = obj[QStringLiteral("autoOrientApplied")].toBool(false);
        node->autoScaleApplied  = obj[QStringLiteral("autoScaleApplied")].toBool(false);
        addAutoScaleNotice(node);

        // Older MVF files simply lack these keys, correctly yielding
        // Unknown/false (the same fallback resolveEffectiveImportUnit() already
        // treats as "nothing set") - no heuristic recovery needed here, unlike
        // importCorrection above.
        node->importUnit = lengthUnitFromString(obj[QStringLiteral("importUnit")].toString(), LengthUnit::Unknown);
        node->importUnitUserOverridden = obj[QStringLiteral("importUnitUserOverridden")].toBool(false);

        const QJsonArray bindings = obj[QStringLiteral("meshBindings")].toArray();
        for (const QJsonValue& b : bindings)
        {
            const QString uuidStr = b.toObject()[QStringLiteral("uuid")].toString();
            if (!uuidStr.isEmpty())
            {
                const QUuid uuid = QUuid::fromString(uuidStr);
                node->meshUuids.append(uuid);
                _meshUuidToNode[uuid] = node;
            }
        }

        const QJsonArray children = obj[QStringLiteral("children")].toArray();
        for (const QJsonValue& c : children)
        {
            SceneNode* child = buildNode(c.toInt(-1), node);
            if (child)
                node->children.append(child);
        }

        return node;
    };

    for (const QJsonValue& rootIdx : sceneRootNodes)
    {
        SceneNode* child = buildNode(rootIdx.toInt(-1), _root);
        if (child)
            _root->children.append(child);
    }

    // --- Recover importCorrection from assimpRoot localTransform ---
    //
    // PRIMARY PATH (new MVF with flags):
    //   If autoOrientApplied || autoScaleApplied is set, the loader recorded that it applied a
    //   correction.  The matrix was pre-multiplied into assimpRoot->localTransform; when
    //   importCorrection is still identity (e.g. the matrix key was absent), recover it from there.
    //
    // LEGACY FALLBACK (old MVF without flags or importCorrection key):
    //   Old MVF files pre-date both keys.  We apply a narrow structural heuristic: if
    //   assimpRoot->localTransform matches one of the seven known auto-orient patterns
    //   (identity or +-90 degree cardinal-axis rotation with optional uniform scale), treat it
    //   as the correction.  User gizmo transforms live in RenderableMesh::_transformation and
    //   never reach SceneNode::localTransform, so there is no collision with user edits.
    auto looksLikeAutoOrientCorrection = [](const aiMatrix4x4& m) -> bool
    {
        // NOTE: Do NOT reject on translation (a4/b4/c4).  The globalSceneTransform that is
        // stored in assimpRoot->localTransform includes a centering translation in addition
        // to the autoOrient rotation and autoScale.  Old MVF files carry the full combined
        // matrix there, so we must accept translations when checking for auto-orient patterns.
        const float sx = std::sqrt(m.a1*m.a1 + m.b1*m.b1 + m.c1*m.c1);
        const float sy = std::sqrt(m.a2*m.a2 + m.b2*m.b2 + m.c2*m.c2);
        const float sz = std::sqrt(m.a3*m.a3 + m.b3*m.b3 + m.c3*m.c3);
        if (sx < 1e-6f || sy < 1e-6f || sz < 1e-6f) return false;
        if (std::abs(sx - sy) > sx * 0.01f || std::abs(sx - sz) > sx * 0.01f) return false;
        const float r11 = m.a1/sx, r21 = m.b1/sx, r31 = m.c1/sx;
        const float r12 = m.a2/sy, r22 = m.b2/sy, r32 = m.c2/sy;
        const float r13 = m.a3/sz, r23 = m.b3/sz, r33 = m.c3/sz;
        auto near = [](float v, float t) { return std::abs(v - t) < 0.02f; };
        // identity
        if (near(r11,1) && near(r22,1) && near(r33,1) && near(r12,0) && near(r13,0) && near(r21,0) && near(r23,0) && near(r31,0) && near(r32,0)) return true;
        // Rx(+90): [1,0,0 / 0,0,-1 / 0,1,0]
        if (near(r11,1) && near(r12,0) && near(r13, 0) && near(r21,0) && near(r22,0) && near(r23,-1) && near(r31,0) && near(r32,1) && near(r33, 0)) return true;
        // Rx(-90): [1,0,0 / 0,0,1 / 0,-1,0]
        if (near(r11,1) && near(r12,0) && near(r13,0) && near(r21,0) && near(r22,0) && near(r23,1) && near(r31,0) && near(r32,-1) && near(r33,0)) return true;
        // Ry(+90): [0,0,1 / 0,1,0 / -1,0,0]
        if (near(r11,0) && near(r12,0) && near(r13, 1) && near(r21,0) && near(r22,1) && near(r23, 0) && near(r31,-1) && near(r32,0) && near(r33,0)) return true;
        // Ry(-90): [0,0,-1 / 0,1,0 / 1,0,0]
        if (near(r11,0) && near(r12,0) && near(r13,-1) && near(r21,0) && near(r22,1) && near(r23, 0) && near(r31,1) && near(r32,0) && near(r33, 0)) return true;
        // Rz(+90): [0,-1,0 / 1,0,0 / 0,0,1]
        if (near(r11,0) && near(r12,-1) && near(r13,0) && near(r21,1) && near(r22, 0) && near(r23,0) && near(r31,0) && near(r32, 0) && near(r33,1)) return true;
        // Rz(-90): [0,1,0 / -1,0,0 / 0,0,1]
        if (near(r11, 0) && near(r12,1) && near(r13,0) && near(r21,-1) && near(r22,0) && near(r23,0) && near(r31, 0) && near(r32,0) && near(r33,1)) return true;
        return false;
    };

    for (SceneNode* fileNode : _root->children)
    {
        if (!fileNode->isSynthetic)
            continue;
        // If importCorrection is already populated (new MVF with matrix key), nothing to do.
        if (!fileNode->importCorrection.IsIdentity())
            continue;

        SceneNode* assimpRoot = fileNode->children.isEmpty()
                                ? nullptr : fileNode->children.first();
        if (!assimpRoot)
            continue;

        if (fileNode->autoOrientApplied || fileNode->autoScaleApplied)
        {
            // Flags confirm a correction was applied at load time.
            // Copy the correction into importCorrection so the exporter can factor it out.
            // Do NOT zero assimpRoot->localTransform — the renderer needs it for correct
            // display, and the exporter already handles it with a save/restore around the
            // hierarchy build (corrInv * localTransform = identity temporarily during export).
            fileNode->importCorrection = assimpRoot->localTransform;
        }
        else
        {
            // Legacy fallback for old MVF files that have neither flags nor the correction key.
            if (looksLikeAutoOrientCorrection(assimpRoot->localTransform))
                fileNode->importCorrection = assimpRoot->localTransform;
            // Same principle: do not zero localTransform — leave it for the renderer and
            // let the exporter's save/restore mechanism handle the temporary removal.
        }
    }

    notifyStructureChanged();
}

void SceneGraph::serialize(QDataStream& out) const
{
    out << SCENEGRAPH_SESSION_VERSION;

    std::function<void(const SceneNode*)> writeNode = [&](const SceneNode* node) {
        out << node->nodeUuid
            << node->name
            << node->isSynthetic
            << node->sourceFile;
        writeMatrix(out, node->localTransform);
        writeMatrix(out, node->importCorrection);  // v2: persists autoOrient+autoScale correction
        out << node->autoOrientApplied << node->autoScaleApplied;  // v3
        out << static_cast<int>(node->importUnit) << node->importUnitUserOverridden;  // v4
        out << static_cast<int>(node->importIssue.severity) << node->importIssue.message;  // v5

        out << static_cast<quint32>(node->meshUuids.size());
        for (const QUuid& uuid : node->meshUuids)
            out << uuid;

        out << static_cast<quint32>(node->children.size());
        for (const SceneNode* child : node->children)
            writeNode(child);
    };

    out << static_cast<quint32>(_root->children.size());
    for (const SceneNode* child : _root->children)
        writeNode(child);
}

bool SceneGraph::deserialize(QDataStream& in)
{
    quint32 version = 0;
    in >> version;
    if (in.status() != QDataStream::Ok || (version != SCENEGRAPH_SESSION_VERSION && version != 4))
        return false;

    _meshUuidToNode.clear();
    _variantDataByFile.clear();
    _activeVariantByFile.clear();
    _animationDataByFile.clear();
    _activeAnimationClipByFile.clear();
    freeSubtree(_root);

    _root           = new SceneNode();
    _root->nodeUuid = QUuid::createUuid();
    _root->name     = QStringLiteral("__SceneRoot__");

    std::function<SceneNode*(SceneNode*)> readNode = [&](SceneNode* parent) -> SceneNode* {
        auto* node = new SceneNode();
        node->parent = parent;

        quint32 meshCount = 0;
        quint32 childCount = 0;
        in >> node->nodeUuid
           >> node->name
           >> node->isSynthetic
           >> node->sourceFile;
        if (!readMatrix(in, node->localTransform))
        {
            delete node;
            return nullptr;
        }
        if (!readMatrix(in, node->importCorrection))  // v2
        {
            delete node;
            return nullptr;
        }
        in >> node->autoOrientApplied >> node->autoScaleApplied;  // v3

        int importUnitInt = 0;
        in >> importUnitInt >> node->importUnitUserOverridden;  // v4
        node->importUnit = static_cast<LengthUnit>(importUnitInt);

        if (version >= 5)  // v5
        {
            int severityInt = 0;
            in >> severityInt >> node->importIssue.message;
            if (severityInt >= static_cast<int>(ImportIssue::Severity::None) &&
                severityInt <= static_cast<int>(ImportIssue::Severity::Error))
                node->importIssue.severity = static_cast<ImportIssue::Severity>(severityInt);
        }
        addAutoScaleNotice(node);

        in >> meshCount;
        for (quint32 i = 0; i < meshCount; ++i)
        {
            QUuid uuid;
            in >> uuid;
            node->meshUuids.append(uuid);
            _meshUuidToNode[uuid] = node;
        }

        in >> childCount;
        for (quint32 i = 0; i < childCount; ++i)
        {
            SceneNode* child = readNode(node);
            if (!child)
            {
                delete node;
                return nullptr;
            }
            node->children.append(child);
        }

        return node;
    };

    quint32 topLevelCount = 0;
    in >> topLevelCount;
    for (quint32 i = 0; i < topLevelCount; ++i)
    {
        SceneNode* child = readNode(_root);
        if (!child)
        {
            clear();
            return false;
        }
        _root->children.append(child);
    }

    notifyStructureChanged();
    return in.status() == QDataStream::Ok;
}

// ---------------------------------------------------------------------------
// Query
// ---------------------------------------------------------------------------

SceneNode* SceneGraph::findNodeForMesh(const QUuid& meshUuid) const
{
    return _meshUuidToNode.value(meshUuid, nullptr);
}

SceneNode* SceneGraph::findFileNode(const QString& sourceFile) const
{
    for (SceneNode* child : _root->children)
    {
        if (child && child->sourceFile == sourceFile)
            return child;
    }
    return nullptr;
}

QStringList SceneGraph::allSourceFiles() const
{
    QStringList files;
    if (!_root)
        return files;

    for (SceneNode* child : _root->children)
    {
        if (child && child->isSynthetic && !child->sourceFile.isEmpty())
            files.append(child->sourceFile);
    }
    return files;
}

QList<QUuid> SceneGraph::collectMeshUuids(const SceneNode* node) const
{
    QList<QUuid> result;
    collectUuidsRecursive(node, result);
    return result;
}

SceneGraphWorldTransforms SceneGraph::evaluateWorldTransforms(const SceneNode* subtreeRoot) const
{
    SceneGraphWorldTransforms result;

    const SceneNode* traversalRoot = subtreeRoot ? subtreeRoot : _root;
    if (!traversalRoot)
        return result;

    std::function<void(const SceneNode*, const QMatrix4x4&)> eval =
        [&](const SceneNode* node, const QMatrix4x4& parentWorld)
    {
        if (!node)
            return;

        const QMatrix4x4 local = aiToQMatrix(node->localTransform);
        const QMatrix4x4 world = parentWorld * local;
        result.nodeWorldByUuid.insert(node->nodeUuid, world);
        for (const QUuid& meshUuid : node->meshUuids)
            result.meshWorldByUuid.insert(meshUuid, world);

        for (const SceneNode* child : node->children)
            eval(child, world);
    };

    eval(traversalRoot, QMatrix4x4());
    return result;
}

SceneGraphWorldTransforms SceneGraph::evaluateWorldTransformsForFile(const QString& sourceFile) const
{
    SceneGraphWorldTransforms result;

    const SceneNode* fileNode = findFileNode(sourceFile);
    if (!fileNode)
        return result;

    std::function<void(const SceneNode*, const QMatrix4x4&)> eval =
        [&](const SceneNode* node, const QMatrix4x4& parentWorld)
    {
        if (!node)
            return;

        const QMatrix4x4 local = aiToQMatrix(node->localTransform);
        const QMatrix4x4 world = parentWorld * local;
        result.nodeWorldByUuid.insert(node->nodeUuid, world);
        for (const QUuid& meshUuid : node->meshUuids)
            result.meshWorldByUuid.insert(meshUuid, world);

        for (const SceneNode* child : node->children)
            eval(child, world);
    };

    const QMatrix4x4 identity;
    result.nodeWorldByUuid.insert(fileNode->nodeUuid, identity);
    for (const QUuid& meshUuid : fileNode->meshUuids)
        result.meshWorldByUuid.insert(meshUuid, identity);
    for (const SceneNode* child : fileNode->children)
        eval(child, identity);

    return result;
}

void SceneGraph::collectUuidsRecursive(const SceneNode* node,
                                       QList<QUuid>&    out) const
{
    out.append(node->meshUuids);
    for (const SceneNode* child : node->children)
        collectUuidsRecursive(child, out);
}

// ---------------------------------------------------------------------------
// Mutation
// ---------------------------------------------------------------------------

void SceneGraph::notifyStructureChanged()
{
    if (_structureBatchDepth > 0)
        _structureDirty = true;
    else
        emit structureChanged();
}

void SceneGraph::endStructureBatch()
{
    if (_structureBatchDepth > 0 && --_structureBatchDepth == 0 && _structureDirty)
    {
        _structureDirty = false;
        emit structureChanged();
    }
}

SceneNode* SceneGraph::removeMeshUuid(const QUuid& meshUuid, int& outPosition)
{
    SceneNode* node = _meshUuidToNode.value(meshUuid, nullptr);
    if (!node)
    {
        outPosition = -1;
        return nullptr;
    }

    outPosition = node->meshUuids.indexOf(meshUuid);
    node->meshUuids.removeAll(meshUuid);
    _meshUuidToNode.remove(meshUuid);

    notifyStructureChanged();
    return node;
}

void SceneGraph::restoreMeshUuid(SceneNode*   node,
                                 const QUuid& meshUuid,
                                 int          position)
{
    if (!node)
        return;

    // Clamp to valid range in case concurrent removes shifted the list.
    position = qBound(0, position, static_cast<int>(node->meshUuids.size()));
    node->meshUuids.insert(position, meshUuid);
    _meshUuidToNode[meshUuid] = node;

    notifyStructureChanged();
}

SceneNode* SceneGraph::detachEmptyFileNode(const QString& sourceFile, int& outPosition)
{
    outPosition = -1;

    SceneNode* fileNode = findFileNode(sourceFile);
    if (!fileNode)
        return nullptr;

    // Only detach when the whole subtree is mesh-less; a partially deleted
    // file must keep its node so the remaining meshes stay anchored.
    if (!collectMeshUuids(fileNode).isEmpty())
        return nullptr;

    outPosition = _root->children.indexOf(fileNode);
    if (outPosition < 0)
        return nullptr;

    _root->children.removeAt(outPosition);
    fileNode->parent = nullptr;
    // Mesh UUIDs were already deregistered by removeMeshUuid(), so no lookup
    // table work is needed here.

    notifyStructureChanged();
    return fileNode;
}

void SceneGraph::reattachFileNode(SceneNode* fileNode, int position)
{
    if (!fileNode)
        return;

    fileNode->parent = _root;
    position = qBound(0, position, static_cast<int>(_root->children.size()));
    _root->children.insert(position, fileNode);

    notifyStructureChanged();
}

void SceneGraph::insertChildNode(SceneNode* parent, SceneNode* newChild, int position)
{
    if (!parent || !newChild)
        return;

    newChild->parent = parent;
    if (position < 0 || position >= parent->children.size())
        parent->children.append(newChild);
    else
        parent->children.insert(position, newChild);

    registerSubtreeUuids(newChild);

    notifyStructureChanged();
}

void SceneGraph::removeChildNode(SceneNode* parent, SceneNode* child, int& outPosition)
{
    if (!parent || !child)
    {
        outPosition = -1;
        return;
    }

    outPosition = parent->children.indexOf(child);
    if (outPosition < 0)
        return;

    parent->children.removeAt(outPosition);
    child->parent = nullptr;

    deregisterSubtreeUuids(child);

    notifyStructureChanged();
}

SceneNode* SceneGraph::findNodeByUuid(const QUuid& nodeUuid) const
{
    std::function<SceneNode*(SceneNode*)> search = [&](SceneNode* n) -> SceneNode*
    {
        if (n->nodeUuid == nodeUuid)
            return n;
        for (SceneNode* child : n->children)
        {
            if (SceneNode* found = search(child))
                return found;
        }
        return nullptr;
    };
    return search(_root);
}

void SceneGraph::deleteDetachedSubtree(SceneNode* root)
{
    if (!root)
        return;
    for (SceneNode* child : root->children)
        deleteDetachedSubtree(child);
    delete root;
}

// ---------------------------------------------------------------------------
// Private helpers
// ---------------------------------------------------------------------------

void SceneGraph::registerSubtreeUuids(SceneNode* node)
{
    for (const QUuid& uuid : node->meshUuids)
        _meshUuidToNode[uuid] = node;
    for (SceneNode* child : node->children)
        registerSubtreeUuids(child);
}

void SceneGraph::deregisterSubtreeUuids(SceneNode* node)
{
    for (const QUuid& uuid : node->meshUuids)
        _meshUuidToNode.remove(uuid);
    for (SceneNode* child : node->children)
        deregisterSubtreeUuids(child);
}

void SceneGraph::freeSubtree(SceneNode* node)
{
    if (!node)
        return;
    for (SceneNode* child : node->children)
        freeSubtree(child);
    delete node;
}

// ---------------------------------------------------------------------------
// KHR_materials_variants
// ---------------------------------------------------------------------------

void SceneGraph::setVariantData(const QString& sourceFile, const GltfVariantData& data)
{
    _variantDataByFile[sourceFile] = data;
    _activeVariantByFile.insert(sourceFile, -1);
    _activeVariantBySet.remove(sourceFile);
    // A variant the file selects itself starts as the chosen one of its set (its delta is empty: the model is as built).
    for (int s = 0; s < data.sets.size(); ++s)
        if (data.sets[s].selected >= 0)
            _activeVariantBySet[sourceFile][s] = data.sets[s].selected;
    // One set alone is shown as the flat list, which reads the file's single active variant.
    if (data.sets.size() == 1 && data.sets[0].selected >= 0)
        _activeVariantByFile[sourceFile] = data.sets[0].selected;
    emit variantDataChanged();
}

void SceneGraph::clearVariantData(const QString& sourceFile)
{
    if (_variantDataByFile.remove(sourceFile) != 0)
    {
        _activeVariantByFile.remove(sourceFile);
        _activeVariantBySet.remove(sourceFile);
        emit variantDataChanged();
    }
}

GltfVariantData SceneGraph::variantDataForFile(const QString& sourceFile) const
{
    return _variantDataByFile.value(sourceFile, GltfVariantData{});
}

QStringList SceneGraph::filesWithVariants() const
{
    return _variantDataByFile.keys();
}

void SceneGraph::setActiveVariant(const QString& sourceFile, int variantIndex)
{
    _activeVariantByFile[sourceFile] = variantIndex;
}

int SceneGraph::activeVariantForFile(const QString& sourceFile) const
{
    return _activeVariantByFile.value(sourceFile, -1);
}

void SceneGraph::setActiveVariantInSet(const QString& sourceFile, int setIndex, int variantIndex)
{
    _activeVariantBySet[sourceFile][setIndex] = variantIndex;
    _activeVariantByFile[sourceFile] = variantIndex;
    emit activeVariantsChanged();
}

int SceneGraph::activeVariantInSet(const QString& sourceFile, int setIndex) const
{
    return _activeVariantBySet.value(sourceFile).value(setIndex, -1);
}

void SceneGraph::setAnimationData(const QString& sourceFile, const GltfAnimationData& data)
{
    _animationDataByFile[sourceFile] = data;
    _activeAnimationClipByFile.insert(sourceFile, data.clips.isEmpty() ? -1 : 0);
    emit animationDataChanged();
}

void SceneGraph::clearAnimationData(const QString& sourceFile)
{
    if (_animationDataByFile.remove(sourceFile) != 0)
    {
        _activeAnimationClipByFile.remove(sourceFile);
        emit animationDataChanged();
    }
}

GltfAnimationData SceneGraph::animationDataForFile(const QString& sourceFile) const
{
    return _animationDataByFile.value(sourceFile, GltfAnimationData{});
}

QStringList SceneGraph::filesWithAnimations() const
{
    QStringList files;
    for (auto it = _animationDataByFile.cbegin(); it != _animationDataByFile.cend(); ++it)
    {
        if (!it.value().clips.isEmpty())
            files.append(it.key());
    }
    return files;
}

void SceneGraph::setActiveAnimationClip(const QString& sourceFile, int clipIndex)
{
    _activeAnimationClipByFile[sourceFile] = clipIndex;
}

int SceneGraph::activeAnimationClipForFile(const QString& sourceFile) const
{
    return _activeAnimationClipByFile.value(sourceFile, -1);
}

// ---------------------------------------------------------------------------
// glTF cameras
// ---------------------------------------------------------------------------

void SceneGraph::setGltfCameraData(const QString& sourceFile, const GltfCameraData& data)
{
    _gltfCameraDataByFile[sourceFile] = data;
    emit gltfCameraDataChanged();
}

void SceneGraph::clearGltfCameraData(const QString& sourceFile)
{
    if (_gltfCameraDataByFile.remove(sourceFile) != 0)
        emit gltfCameraDataChanged();
}

GltfCameraData SceneGraph::gltfCameraDataForFile(const QString& sourceFile) const
{
    return _gltfCameraDataByFile.value(sourceFile, GltfCameraData{});
}

QStringList SceneGraph::filesWithGltfCameras() const
{
    QStringList files;
    for (auto it = _gltfCameraDataByFile.cbegin(); it != _gltfCameraDataByFile.cend(); ++it)
    {
        if (!it.value().isEmpty())
            files.append(it.key());
    }
    return files;
}

// ---------------------------------------------------------------------------
// Measurements
// ---------------------------------------------------------------------------

void SceneGraph::addMeasurement(const Measurement& measurement)
{
    _measurements.append(measurement);
    emit measurementsChanged();
}

void SceneGraph::insertMeasurementAt(int index, const Measurement& measurement)
{
    _measurements.insert(qBound(0, index, _measurements.size()), measurement);
    emit measurementsChanged();
}

void SceneGraph::removeMeasurementAt(int index)
{
    if (index < 0 || index >= _measurements.size())
        return;
    _measurements.removeAt(index);
    emit measurementsChanged();
}

void SceneGraph::clearMeasurements()
{
    if (_measurements.isEmpty())
        return;
    _measurements.clear();
    emit measurementsChanged();
}

void SceneGraph::applyViewOverlayVisibility(const ViewOverlayVisibility& visibility)
{
    bool measurementsChangedByView = false;
    for (Measurement& measurement : _measurements)
    {
        const bool visible = visibility.measurements.contains(measurement.id);
        measurementsChangedByView |= measurement.visible != visible;
        measurement.visible = visible;
    }
    bool annotationsChangedByView = false;
    for (Annotation& annotation : _annotations)
    {
        const bool visible = visibility.annotations.contains(annotation.id);
        annotationsChangedByView |= annotation.visible != visible;
        annotation.visible = visible;
    }
    if (measurementsChangedByView)
        emit measurementsChanged();
    if (annotationsChangedByView)
        emit annotationsChanged();
}

void SceneGraph::setMeasurementVisible(const QUuid& id, bool visible)
{
    const int index = measurementIndexById(id);
    if (index < 0 || _measurements.at(index).visible == visible)
        return;
    _measurements[index].visible = visible;
    emit measurementsChanged();
}

void SceneGraph::setMeasurementOffsetDistance(const QUuid& id, float offsetDistance)
{
    const int index = measurementIndexById(id);
    if (index < 0 || _measurements.at(index).offsetDistance == offsetDistance)
        return;
    _measurements[index].offsetDistance = offsetDistance;
    // Deliberately NOT emitting measurementsChanged() - offsetDistance is a
    // purely cosmetic/geometric property that measurementSummaryText() never
    // reads, so the Measurement dialog's results list has nothing to refresh
    // for it. This setter is called on every mouse-move during a dimension-
    // line drag (see ViewportWidget::updateDimensionLineDrag()), which
    // already calls its own update() directly for the viewport repaint -
    // emitting here too would mean the dialog's list rebuilds itself dozens
    // of times per second for no visible change, for no reason.
}

void SceneGraph::setMeasurementReflexAngle(const QUuid& id, bool reflex)
{
    const int index = measurementIndexById(id);
    if (index < 0 || _measurements.at(index).reflexAngle == reflex)
        return;
    _measurements[index].reflexAngle = reflex;
    emit measurementsChanged();
}

void SceneGraph::setMeasurementOffsetVector(const QUuid& id, const QVector3D& offsetVector)
{
    const int index = measurementIndexById(id);
    if (index < 0 || _measurements.at(index).offsetVector == offsetVector)
        return;
    _measurements[index].offsetVector = offsetVector;
    // Same reasoning as setMeasurementOffsetDistance() above for not
    // emitting measurementsChanged().
}

int SceneGraph::measurementIndexById(const QUuid& id) const
{
    for (int i = 0; i < _measurements.size(); ++i)
    {
        if (_measurements.at(i).id == id)
            return i;
    }
    return -1;
}

// ---------------------------------------------------------------------------
// Named selection sets
// ---------------------------------------------------------------------------

void SceneGraph::addSelectionSet(const SelectionSet& set)
{
    _selectionSets.append(set);
    emit selectionSetsChanged();
}

void SceneGraph::insertSelectionSetAt(int index, const SelectionSet& set)
{
    _selectionSets.insert(qBound(0, index, _selectionSets.size()), set);
    emit selectionSetsChanged();
}

void SceneGraph::removeSelectionSetById(const QUuid& id)
{
    const int index = selectionSetIndexById(id);
    if (index < 0)
        return;
    _selectionSets.removeAt(index);
    emit selectionSetsChanged();
}

void SceneGraph::renameSelectionSet(const QUuid& id, const QString& newName)
{
    const int index = selectionSetIndexById(id);
    if (index < 0 || _selectionSets.at(index).name == newName)
        return;
    _selectionSets[index].name = newName;
    emit selectionSetsChanged();
}

void SceneGraph::clearSelectionSets()
{
    if (_selectionSets.isEmpty())
        return;
    _selectionSets.clear();
    emit selectionSetsChanged();
}

int SceneGraph::selectionSetIndexById(const QUuid& id) const
{
    for (int i = 0; i < _selectionSets.size(); ++i)
    {
        if (_selectionSets.at(i).id == id)
            return i;
    }
    return -1;
}

// ---------------------------------------------------------------------------
// Named scene states - identical shape to the selection-set block above.
// ---------------------------------------------------------------------------
void SceneGraph::addSceneState(const SceneState& state)
{
    _sceneStates.append(state);
    emit sceneStatesChanged();
}

void SceneGraph::insertSceneStateAt(int index, const SceneState& state)
{
    _sceneStates.insert(qBound(0, index, _sceneStates.size()), state);
    emit sceneStatesChanged();
}

void SceneGraph::removeSceneStateById(const QUuid& id)
{
    const int index = sceneStateIndexById(id);
    if (index < 0)
        return;
    _sceneStates.removeAt(index);
    emit sceneStatesChanged();
}

void SceneGraph::renameSceneState(const QUuid& id, const QString& newName)
{
    const int index = sceneStateIndexById(id);
    if (index < 0 || _sceneStates.at(index).name == newName)
        return;
    _sceneStates[index].name = newName;
    emit sceneStatesChanged();
}

void SceneGraph::clearSceneStates()
{
    if (_sceneStates.isEmpty())
        return;
    _sceneStates.clear();
    emit sceneStatesChanged();
}

int SceneGraph::sceneStateIndexById(const QUuid& id) const
{
    for (int i = 0; i < _sceneStates.size(); ++i)
    {
        if (_sceneStates.at(i).id == id)
            return i;
    }
    return -1;
}

// ---------------------------------------------------------------------------
// Annotations
// ---------------------------------------------------------------------------

void SceneGraph::addAnnotation(const Annotation& annotation)
{
    _annotations.append(annotation);
    emit annotationsChanged();
}

void SceneGraph::insertAnnotationAt(int index, const Annotation& annotation)
{
    _annotations.insert(qBound(0, index, _annotations.size()), annotation);
    emit annotationsChanged();
}

void SceneGraph::removeAnnotationAt(int index)
{
    if (index < 0 || index >= _annotations.size())
        return;
    _annotations.removeAt(index);
    emit annotationsChanged();
}

void SceneGraph::clearAnnotations()
{
    if (_annotations.isEmpty())
        return;
    _annotations.clear();
    emit annotationsChanged();
}

void SceneGraph::setAnnotationVisible(const QUuid& id, bool visible)
{
    const int index = annotationIndexById(id);
    if (index < 0 || _annotations.at(index).visible == visible)
        return;
    _annotations[index].visible = visible;
    emit annotationsChanged();
}

void SceneGraph::setAnnotationText(const QUuid& id, const QString& text)
{
    const int index = annotationIndexById(id);
    if (index < 0 || _annotations.at(index).text == text)
        return;
    _annotations[index].text = text;
    emit annotationsChanged();
}

void SceneGraph::setMeasurementOrientation(const QUuid& id, LabelOrientation orientation)
{
    const int index = measurementIndexById(id);
    if (index < 0 || _measurements.at(index).orientation == orientation)
        return;
    _measurements[index].orientation = orientation;
    // A frame placed in a plane has no stored offset, but one the user already dragged does: leave it, so switching modes never
    // moves a placed dimension.
    emit measurementsChanged();
}

void SceneGraph::setAnnotationOrientation(const QUuid& id, LabelOrientation orientation)
{
    const int index = annotationIndexById(id);
    if (index < 0 || _annotations.at(index).orientation == orientation)
        return;
    _annotations[index].orientation = orientation;
    emit annotationsChanged();
}

void SceneGraph::setAnnotationLeaderOffset(const QUuid& id, const QVector3D& leaderOffset)
{
    const int index = annotationIndexById(id);
    if (index < 0 || _annotations.at(index).leaderOffset == leaderOffset)
        return;
    _annotations[index].leaderOffset = leaderOffset;
    // Deliberately NOT emitting annotationsChanged() - same reasoning as
    // SceneGraph::setMeasurementOffsetVector(): called on every mouse-move
    // during a leader-line drag, and the row label doesn't depend on this
    // field, so emitting here would rebuild the dialog's list dozens of
    // times per second for no visible change.
}

int SceneGraph::annotationIndexById(const QUuid& id) const
{
    for (int i = 0; i < _annotations.size(); ++i)
    {
        if (_annotations.at(i).id == id)
            return i;
    }
    return -1;
}

// ---------------------------------------------------------------------------
// KHR_lights_punctual
// ---------------------------------------------------------------------------

void SceneGraph::setLightData(const QString& sourceFile, const GltfLightData& data)
{
    _lightDataByFile[sourceFile] = data;
    emit lightDataChanged();
}

void SceneGraph::clearLightData(const QString& sourceFile)
{
    if (_lightDataByFile.remove(sourceFile) != 0)
        emit lightDataChanged();
}

GltfLightData SceneGraph::lightDataForFile(const QString& sourceFile) const
{
    return _lightDataByFile.value(sourceFile, GltfLightData{});
}

QStringList SceneGraph::filesWithLights() const
{
    QStringList files;
    for (auto it = _lightDataByFile.cbegin(); it != _lightDataByFile.cend(); ++it)
    {
        if (!it.value().isEmpty())
            files.append(it.key());
    }
    return files;
}

void SceneGraph::setLightEnabled(const QString& sourceFile, int lightIndex, bool enabled)
{
    auto it = _lightDataByFile.find(sourceFile);
    if (it == _lightDataByFile.end())
        return;
    if (lightIndex < 0 || lightIndex >= it->lights.size())
        return;
    it->lights[lightIndex].enabled = enabled;
    emit lightDataChanged();
}

int SceneGraph::totalLightCount() const
{
    int count = 0;
    for (auto it = _lightDataByFile.cbegin(); it != _lightDataByFile.cend(); ++it)
        count += static_cast<int>(it->lights.size());
    return count;
}

void SceneGraph::insertUserLight(int index, const GltfLightEntry& entry)
{
    GltfLightData& data = _lightDataByFile[userLightsKey()];
    data.sourceFile = userLightsKey();
    if (index < 0 || index > data.lights.size())
        index = static_cast<int>(data.lights.size());
    data.lights.insert(index, entry);
    emit lightDataChanged();
}

void SceneGraph::removeUserLight(int index)
{
    auto it = _lightDataByFile.find(userLightsKey());
    if (it == _lightDataByFile.end() || index < 0 || index >= it->lights.size())
        return;
    it->lights.remove(index);
    if (it->lights.isEmpty())
        _lightDataByFile.erase(it);
    emit lightDataChanged();
}

void SceneGraph::replaceUserLight(int index, const GltfLightEntry& entry)
{
    auto it = _lightDataByFile.find(userLightsKey());
    if (it == _lightDataByFile.end() || index < 0 || index >= it->lights.size())
        return;
    it->lights[index] = entry;
    emit lightDataChanged();
}

std::vector<GPULight> SceneGraph::buildEnabledLightList() const
{
    std::vector<GPULight> result;
    // Iterate in source-file insertion order so the GPU list is deterministic.
    for (auto it = _lightDataByFile.cbegin(); it != _lightDataByFile.cend(); ++it)
    {
        for (const GltfLightEntry& entry : it->lights)
        {
            if (entry.enabled)
                result.push_back(entry.gpuLight);
        }
    }
    return result;
}
