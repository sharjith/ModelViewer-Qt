#include "SelectionManager.h"
#include "ViewportWidget.h"
#include "Camera.h"
#include "PickingHelper.h"
#include "RenderableMesh.h"
#include "MeasurementGeometry.h"
#include "Logger.h"
#include <QElapsedTimer>
#include <QOpenGLFunctions_4_5_Core>
#include <QOpenGLContext>
#include <QOpenGLVersionFunctionsFactory>
#include <QApplication>
#include <QLineF>
#include <QRect>
#include <QMatrix4x4>
#include <QVariant>
#include <QVector2D>
#include <QVector4D>
#include <algorithm>
#include <iostream>
#include <limits>
#include <map>
#include <vector>

SelectionManager::SelectionManager(
    ViewportWidget* viewportWidget,
    Camera* primaryCamera,
    std::vector<SceneMeshRecord>& meshStore,
    const std::vector<int>& displayedObjectsIds,
    const std::vector<int>& hiddenObjectsIds,
    bool& visibleSwapped,
    QObject* parent)
    : QObject(parent),
      _viewportWidget(viewportWidget),
      _primaryCamera(primaryCamera),
      _meshStore(meshStore),
      _displayedObjectsIds(displayedObjectsIds),
      _hiddenObjectsIds(hiddenObjectsIds),
      _visibleSwapped(visibleSwapped)
{
    // Constructor body - initialization handled in member initializer list
}

SelectionManager::~SelectionManager()
{
    cleanupFBOResources();
}

// ============================================================================
// Public Methods - Selection Operations
// ============================================================================

namespace
{
bool isPointOrLineMode(unsigned int mode)
{
    return mode == GL_POINTS || mode == GL_LINES || mode == GL_LINE_STRIP || mode == GL_LINE_LOOP;
}

// Box and lasso selection of point and line meshes. The usual tests use the mesh's bounding sphere, which says nothing useful for
// a single point (radius 0) or a thin polyline, so these meshes are tested on their own vertices and segments instead.
struct ProjectedWire
{
    std::vector<QPointF> screen;
    std::vector<char> valid;
    std::vector<std::pair<int, int>> segments; // vertex pairs; (v, -1) for a point
};

ProjectedWire projectWireMesh(const SceneMesh& mesh, const QMatrix4x4& projMatrix, const QMatrix4x4& viewMatrix, const QRect& viewport)
{
    ProjectedWire wire;
    const std::vector<float> points = mesh.getPoints();
    const size_t vertexCount = points.size() / 3;
    wire.screen.resize(vertexCount);
    wire.valid.assign(vertexCount, 0);
    const QMatrix4x4 mvp = projMatrix * viewMatrix * mesh.combinedRenderTransform();
    for (size_t i = 0; i < vertexCount; ++i)
    {
        const QVector4D clip = mvp * QVector4D(points[i * 3], points[i * 3 + 1], points[i * 3 + 2], 1.0f);
        if (clip.w() <= 0.0f)
            continue;
        const QVector3D ndc = clip.toVector3DAffine();
        wire.screen[i] = QPointF((ndc.x() * 0.5f + 0.5f) * viewport.width(), (1.0f - (ndc.y() * 0.5f + 0.5f)) * viewport.height());
        wire.valid[i] = 1;
    }

    const std::vector<unsigned int>& indices = mesh.getIndices();
    const size_t count = indices.empty() ? vertexCount : indices.size();
    const auto vertexAt = [&](size_t k) { return static_cast<int>(indices.empty() ? k : indices[k]); };
    const unsigned int mode = mesh.getPrimitiveMode();
    if (mode == GL_POINTS)
    {
        for (size_t k = 0; k < count; ++k)
            wire.segments.emplace_back(vertexAt(k), -1);
    }
    else if (mode == GL_LINES)
    {
        for (size_t k = 0; k + 1 < count; k += 2)
            wire.segments.emplace_back(vertexAt(k), vertexAt(k + 1));
    }
    else // GL_LINE_STRIP, GL_LINE_LOOP
    {
        for (size_t k = 0; k + 1 < count; ++k)
            wire.segments.emplace_back(vertexAt(k), vertexAt(k + 1));
        if (mode == GL_LINE_LOOP && count > 2)
            wire.segments.emplace_back(vertexAt(count - 1), vertexAt(0));
    }
    return wire;
}

bool segmentCrossesRect(const QLineF& line, const QRectF& rect)
{
    // Liang-Barsky clipping: true when any part of the segment lies inside the rectangle.
    double t0 = 0.0, t1 = 1.0;
    const double dx = line.dx(), dy = line.dy();
    const double p[4] = { -dx, dx, -dy, dy };
    const double q[4] = { line.x1() - rect.left(), rect.right() - line.x1(), line.y1() - rect.top(), rect.bottom() - line.y1() };
    for (int k = 0; k < 4; ++k)
    {
        if (p[k] == 0.0)
        {
            if (q[k] < 0.0)
                return false;
        }
        else
        {
            const double t = q[k] / p[k];
            if (p[k] < 0.0)
                t0 = std::max(t0, t);
            else
                t1 = std::min(t1, t);
            if (t0 > t1)
                return false;
        }
    }
    return true;
}

bool wireTouchesRect(const SceneMesh& mesh, const QMatrix4x4& projMatrix, const QMatrix4x4& viewMatrix, const QRect& viewport,
                     const QRectF& rect)
{
    const ProjectedWire wire = projectWireMesh(mesh, projMatrix, viewMatrix, viewport);
    const auto inRange = [&](int v) { return v >= 0 && static_cast<size_t>(v) < wire.valid.size() && wire.valid[static_cast<size_t>(v)]; };
    for (const auto& segment : wire.segments)
    {
        const bool aOk = inRange(segment.first);
        if (segment.second < 0)
        {
            if (aOk && rect.contains(wire.screen[static_cast<size_t>(segment.first)]))
                return true;
            continue;
        }
        const bool bOk = inRange(segment.second);
        if (aOk && rect.contains(wire.screen[static_cast<size_t>(segment.first)]))
            return true;
        if (bOk && rect.contains(wire.screen[static_cast<size_t>(segment.second)]))
            return true;
        if (aOk && bOk && segmentCrossesRect(QLineF(wire.screen[static_cast<size_t>(segment.first)], wire.screen[static_cast<size_t>(segment.second)]), rect))
            return true;
    }
    return false;
}

bool wireTouchesPolygon(const SceneMesh& mesh, const QMatrix4x4& projMatrix, const QMatrix4x4& viewMatrix, const QRect& viewport,
                        const QPolygon& polygon)
{
    const ProjectedWire wire = projectWireMesh(mesh, projMatrix, viewMatrix, viewport);
    const auto inRange = [&](int v) { return v >= 0 && static_cast<size_t>(v) < wire.valid.size() && wire.valid[static_cast<size_t>(v)]; };
    // Segment/edge crossing is only worth its cost for moderate sizes; beyond that the vertices alone decide.
    const bool testCrossings = wire.segments.size() * static_cast<size_t>(polygon.size()) <= 4000000u;
    for (const auto& segment : wire.segments)
    {
        const bool aOk = inRange(segment.first);
        if (aOk && polygon.containsPoint(wire.screen[static_cast<size_t>(segment.first)].toPoint(), Qt::OddEvenFill))
            return true;
        if (segment.second < 0)
            continue;
        const bool bOk = inRange(segment.second);
        if (bOk && polygon.containsPoint(wire.screen[static_cast<size_t>(segment.second)].toPoint(), Qt::OddEvenFill))
            return true;
        if (testCrossings && aOk && bOk)
        {
            const QLineF line(wire.screen[static_cast<size_t>(segment.first)], wire.screen[static_cast<size_t>(segment.second)]);
            for (int e = 0; e < polygon.size(); ++e)
            {
                const QLineF edge(polygon.at(e), polygon.at((e + 1) % polygon.size()));
                if (line.intersects(edge, nullptr) == QLineF::BoundedIntersection)
                    return true;
            }
        }
    }
    return false;
}
}

int SelectionManager::clickSelect(const QPoint& pixel)
{
    int id = -1;
    _selectedMeshIds.clear();  // Click select clears and selects ONE mesh

    const auto& ids = _viewportWidget->currentVisibleObjectIds();
    if (ids.empty()) {
        return -1;
    }

    QVector3D rayPos, rayDir, intersectionPoint;
    const QRect viewport = PickingHelper::viewportRectForPoint(
        pixel, _viewportWidget->width(), _viewportWidget->height(), _viewportWidget->isMultiViewActive());

    QApplication::setOverrideCursor(Qt::WaitCursor);
    convertClickToRay(pixel, viewport, _viewportWidget->getCameraForPoint(pixel), rayPos, rayDir);
    if (rayDir.isNull()) {
        QApplication::restoreOverrideCursor();
        return -1;
    }
    rayDir.normalize();

    // === Ray-based intersection test ===
    QElapsedTimer pickClock;
    pickClock.start();
    QMap<int, float> selectedIdsDist;
    for (int i : ids) {
        SceneMesh* mesh = _meshStore.at(i).mesh;
        if (!mesh)
            continue;
        if (mesh->getBoundingSphere().intersectsWithRay(rayPos, rayDir)) {
            if (mesh->intersectsWithRay(rayPos, rayDir, intersectionPoint)) {
                selectedIdsDist[i] = intersectionPoint.distanceToPoint(rayPos);
            }
        }
    }

    if (!selectedIdsDist.isEmpty()) {
        auto it = std::min_element(
            selectedIdsDist.constBegin(), selectedIdsDist.constEnd(),
            [](auto a, auto b) { return a < b; });
        id = it.key();
    }

    // === GPU color-picking ===
    // This is the authoritative path for animated meshes because it uses the
    // current render-time transforms / skinning state rather than cached CPU
    // triangle data.
    const qint64 rayMs = pickClock.elapsed();
    const int colId = processSelection(pixel);
    const qint64 totalMs = pickClock.elapsed();

    QApplication::restoreOverrideCursor();
    if (totalMs >= 150)
        Logger::instance().info(
            QStringLiteral("[SelectDiagnostics] click pick took %1 ms: CPU ray pass %2 ms (%3 hits), GPU colour pass %4 ms; %5 meshes")
                .arg(totalMs).arg(rayMs).arg(selectedIdsDist.size()).arg(totalMs - rayMs).arg(ids.size()),
            QStringLiteral("Performance"));

    int selectedId = -1;
    switch (_selectionMode) {
    case SelectionMode::RayOnly:
        selectedId = id;
        break;
    case SelectionMode::ColorOnly:
        selectedId = colId;
        break;
    case SelectionMode::Hybrid:
        selectedId = (colId != -1) ? colId : id;
        break;
    }

    if (selectedId >= 0)
        _selectedMeshIds.push_back(selectedId);

    // Always emit — an empty list notifies connected panels/views that
    // nothing is selected (e.g. the user clicked empty space in the viewport).
    emit selectionChanged(_selectedMeshIds);

    return selectedId;
}

MeshSurfaceAnchor SelectionManager::pickSurfaceAnchor(const QPoint& pixel, int snapPixelRadius)
{
    MeshSurfaceAnchor anchor;

    const auto& ids = _viewportWidget->currentVisibleObjectIds();
    if (ids.empty())
        return anchor;

    const QRect viewport = PickingHelper::viewportRectForPoint(
        pixel, _viewportWidget->width(), _viewportWidget->height(), _viewportWidget->isMultiViewActive());

    Camera* camera = _viewportWidget->getCameraForPoint(pixel);

    QVector3D rayPos, rayDir;
    convertClickToRay(pixel, viewport, camera, rayPos, rayDir);
    if (rayDir.isNull())
        return anchor;
    rayDir.normalize();

    // === Closest ray-triangle hit across all visible meshes ===
    float closestDist = std::numeric_limits<float>::max();
    SceneMesh* bestMesh = nullptr;
    QVector3D bestPoint;
    int bestTriangleIndex = -1;
    QVector3D bestBary;

    for (int i : ids)
    {
        SceneMesh* mesh = _meshStore.at(i).mesh;
        if (!mesh)
            continue;
        if (!_pickOnlyMesh.isNull() && mesh->uuid() != _pickOnlyMesh)
            continue;
        if (!mesh->getBoundingSphere().intersectsWithRay(rayPos, rayDir))
            continue;

        QVector3D hitPoint, bary;
        int triIndex = -1;
        if (mesh->intersectsWithRayDetailed(rayPos, rayDir, hitPoint, triIndex, bary))
        {
            const float dist = hitPoint.distanceToPoint(rayPos);
            if (dist < closestDist)
            {
                closestDist       = dist;
                bestMesh          = mesh;
                bestPoint         = hitPoint;
                bestTriangleIndex = triIndex;
                bestBary          = bary;
            }
        }
    }

    if (!bestMesh || bestTriangleIndex < 0)
        return anchor;

    anchor.meshUuid      = bestMesh->uuid();
    anchor.triangleIndex = bestTriangleIndex;
    anchor.barycentric   = bestBary;
    anchor.worldPosition = bestPoint;

    // === Vertex snapping: project the hit triangle's 3 vertices to screen
    // space and snap to the nearest one if within snapPixelRadius pixels. ===
    if (camera && snapPixelRadius > 0)
    {
        const std::vector<unsigned int> meshIndices = bestMesh->indices();
        const size_t base = static_cast<size_t>(bestTriangleIndex) * 3;
        if (base + 2 < meshIndices.size())
        {
            const unsigned int triVertexIndices[3] = {
                meshIndices[base], meshIndices[base + 1], meshIndices[base + 2] };
            const std::vector<float>& trsfPoints = bestMesh->getTrsfPoints();

            const QMatrix4x4 viewMatrix = camera->getViewMatrix();
            const QMatrix4x4 projMatrix = camera->getProjectionMatrix();
            const float snapRadiusPx = static_cast<float>(snapPixelRadius);
            float bestVertDistSq = snapRadiusPx * snapRadiusPx;

            for (unsigned int vIdx : triVertexIndices)
            {
                const size_t p = static_cast<size_t>(vIdx) * 3;
                if (p + 2 >= trsfPoints.size())
                    continue;

                const QVector3D worldVert(trsfPoints[p], trsfPoints[p + 1], trsfPoints[p + 2]);
                const QVector3D screenVert = worldVert.project(viewMatrix, projMatrix, viewport);
                // QVector3D::project() returns y measured from the bottom of
                // the viewport (OpenGL convention); pixel is measured from
                // the top (Qt convention) - flip before comparing, same fix
                // already applied to mouse deltas in the transform-gizmo
                // drag code (see updateTransformGizmoTranslationDrag()).
                const float screenY = static_cast<float>(viewport.height()) - screenVert.y();
                const float dx = screenVert.x() - static_cast<float>(pixel.x());
                const float dy = screenY - static_cast<float>(pixel.y());
                const float distSq = dx * dx + dy * dy;

                if (distSq < bestVertDistSq)
                {
                    bestVertDistSq = distSq;
                    anchor.snappedVertexIndex = static_cast<int>(vIdx);
                    anchor.worldPosition = worldVert;
                }
            }
        }
    }

    return anchor;
}

MeshEdgeCircleAnchor SelectionManager::pickEdgeCircleAnchor(const QPoint& pixel, int snapPixelRadius)
{
    MeshEdgeCircleAnchor result;

    const auto& ids = _viewportWidget->currentVisibleObjectIds();
    if (ids.empty())
        return result;

    Camera* camera = _viewportWidget->getCameraForPoint(pixel);
    if (!camera)
        return result;

    const QRect viewport = PickingHelper::viewportRectForPoint(
        pixel, _viewportWidget->width(), _viewportWidget->height(), _viewportWidget->isMultiViewActive());
    const QMatrix4x4 viewMatrix = camera->getViewMatrix();
    const QMatrix4x4 projMatrix = camera->getProjectionMatrix();

    auto toScreen = [&](const QVector3D& worldPos) -> QVector2D {
        const QVector3D projected = worldPos.project(viewMatrix, projMatrix, viewport);
        // Same y-flip as pickSurfaceAnchor()'s vertex-snap projection -
        // project() is OpenGL (bottom-up), pixel is Qt (top-down).
        return QVector2D(projected.x(), static_cast<float>(viewport.height()) - projected.y());
    };
    auto distPointToSegment = [](const QVector2D& p, const QVector2D& a, const QVector2D& b) -> float {
        const QVector2D ab = b - a;
        const float abLenSq = QVector2D::dotProduct(ab, ab);
        float t = abLenSq > 1.0e-6f ? QVector2D::dotProduct(p - a, ab) / abLenSq : 0.0f;
        t = std::clamp(t, 0.0f, 1.0f);
        return (p - (a + ab * t)).length();
    };

    const QVector2D clickPt(static_cast<float>(pixel.x()), static_cast<float>(pixel.y()));
    float bestDist = static_cast<float>(snapPixelRadius);

    for (int i : ids)
    {
        SceneMesh* mesh = _meshStore.at(i).mesh;
        if (!mesh)
            continue;

        const std::vector<OccEdgeCircleInfo>& circles = mesh->getOccEdgeCircles();
        if (!circles.empty())
        {
            const std::vector<float>& segments = mesh->getOccEdgeSegments();
            const std::vector<int>& bounds = mesh->getOccEdgeBoundaries();
            if (segments.empty() || bounds.size() < 2)
                continue;

            const QMatrix4x4 combined = mesh->combinedRenderTransform();
            const int numEdges = std::min(static_cast<int>(bounds.size()) - 1, static_cast<int>(circles.size()));

            for (int e = 0; e < numEdges; ++e)
            {
                if (!circles[e].isCircle)
                    continue;

                const int startVec3 = bounds[e];
                const int endVec3 = bounds[e + 1];
                // Segments are flat GL_LINES pairs (see OccEdgeData's doc
                // comment) - each pair of consecutive vec3 entries is one
                // independent segment, so step by 2, not 1.
                for (int v = startVec3; v + 1 < endVec3; v += 2)
                {
                    const size_t p0 = static_cast<size_t>(v) * 3;
                    const size_t p1 = static_cast<size_t>(v + 1) * 3;
                    if (p1 + 2 >= segments.size())
                        break;

                    const QVector3D worldA = combined.map(QVector3D(segments[p0], segments[p0 + 1], segments[p0 + 2]));
                    const QVector3D worldB = combined.map(QVector3D(segments[p1], segments[p1 + 1], segments[p1 + 2]));
                    const float d = distPointToSegment(clickPt, toScreen(worldA), toScreen(worldB));
                    if (d < bestDist)
                    {
                        bestDist = d;
                        result.meshUuid = mesh->uuid();
                        result.edgeIndex = e;
                    }
                }
            }
        }
        else
        {
            // Non-CAD mesh - fall back to the detected-circular-loop table
            // (SceneMesh::getDetectedCircularLoops(), built from the
            // heuristic feature-edge list) instead of OCC's analytic
            // circles. edgeIndex here indexes into THAT table instead -
            // same dual-meaning-depending-on-mesh-type convention
            // pickStraightEdgeAnchor()/resolveMeasurementEdgeGeometry()
            // already use for the "any edge" tools. getTrsfPoints() is
            // already world-space, so no transform is needed here (unlike
            // the OCC branch above).
            const std::vector<DetectedCircularLoop>& loops = mesh->getDetectedCircularLoops();
            if (loops.empty())
                continue;
            const std::vector<float>& trsfPoints = mesh->getTrsfPoints();

            for (int e = 0; e < static_cast<int>(loops.size()); ++e)
            {
                const std::vector<uint32_t>& loopVerts = loops[static_cast<size_t>(e)].vertexIndices;
                const size_t n = loopVerts.size();
                if (n < 3)
                    continue;

                for (size_t k = 0; k < n; ++k)
                {
                    const uint32_t vA = loopVerts[k];
                    const uint32_t vB = loopVerts[(k + 1) % n];  // wraps - it's a closed loop
                    const size_t p0 = static_cast<size_t>(vA) * 3;
                    const size_t p1 = static_cast<size_t>(vB) * 3;
                    if (p0 + 2 >= trsfPoints.size() || p1 + 2 >= trsfPoints.size())
                        continue;

                    const QVector3D worldA(trsfPoints[p0], trsfPoints[p0 + 1], trsfPoints[p0 + 2]);
                    const QVector3D worldB(trsfPoints[p1], trsfPoints[p1 + 1], trsfPoints[p1 + 2]);
                    const float d = distPointToSegment(clickPt, toScreen(worldA), toScreen(worldB));
                    if (d < bestDist)
                    {
                        bestDist = d;
                        result.meshUuid = mesh->uuid();
                        result.edgeIndex = e;
                    }
                }
            }
        }
    }

    return result;
}

MeshEdgeCircleAnchor SelectionManager::pickStraightEdgeAnchor(const QPoint& pixel, int snapPixelRadius)
{
    MeshEdgeCircleAnchor result;

    const auto& ids = _viewportWidget->currentVisibleObjectIds();
    if (ids.empty())
        return result;

    Camera* camera = _viewportWidget->getCameraForPoint(pixel);
    if (!camera)
        return result;

    const QRect viewport = PickingHelper::viewportRectForPoint(
        pixel, _viewportWidget->width(), _viewportWidget->height(), _viewportWidget->isMultiViewActive());
    const QMatrix4x4 viewMatrix = camera->getViewMatrix();
    const QMatrix4x4 projMatrix = camera->getProjectionMatrix();

    auto toScreen = [&](const QVector3D& worldPos) -> QVector2D {
        const QVector3D projected = worldPos.project(viewMatrix, projMatrix, viewport);
        return QVector2D(projected.x(), static_cast<float>(viewport.height()) - projected.y());
    };
    auto distPointToSegment = [](const QVector2D& p, const QVector2D& a, const QVector2D& b) -> float {
        const QVector2D ab = b - a;
        const float abLenSq = QVector2D::dotProduct(ab, ab);
        float t = abLenSq > 1.0e-6f ? QVector2D::dotProduct(p - a, ab) / abLenSq : 0.0f;
        t = std::clamp(t, 0.0f, 1.0f);
        return (p - (a + ab * t)).length();
    };

    const QVector2D clickPt(static_cast<float>(pixel.x()), static_cast<float>(pixel.y()));
    float bestDist = static_cast<float>(snapPixelRadius);

    for (int i : ids)
    {
        SceneMesh* mesh = _meshStore.at(i).mesh;
        if (!mesh)
            continue;

        const std::vector<int>& occBounds = mesh->getOccEdgeBoundaries();
        if (!occBounds.empty())
        {
            // CAD mesh - every OCC edge is a candidate (not just circles,
            // unlike pickEdgeCircleAnchor()).
            const std::vector<float>& segments = mesh->getOccEdgeSegments();
            if (segments.empty() || occBounds.size() < 2)
                continue;

            const QMatrix4x4 combined = mesh->combinedRenderTransform();
            const int numEdges = static_cast<int>(occBounds.size()) - 1;
            for (int e = 0; e < numEdges; ++e)
            {
                const int startVec3 = occBounds[e];
                const int endVec3 = occBounds[e + 1];
                // Segments are flat GL_LINES pairs - step by 2, not 1 (see
                // OccEdgeData's doc comment).
                for (int v = startVec3; v + 1 < endVec3; v += 2)
                {
                    const size_t p0 = static_cast<size_t>(v) * 3;
                    const size_t p1 = static_cast<size_t>(v + 1) * 3;
                    if (p1 + 2 >= segments.size())
                        break;

                    const QVector3D worldA = combined.map(QVector3D(segments[p0], segments[p0 + 1], segments[p0 + 2]));
                    const QVector3D worldB = combined.map(QVector3D(segments[p1], segments[p1 + 1], segments[p1 + 2]));
                    const float d = distPointToSegment(clickPt, toScreen(worldA), toScreen(worldB));
                    if (d < bestDist)
                    {
                        bestDist = d;
                        result.meshUuid = mesh->uuid();
                        result.edgeIndex = e;
                    }
                }
            }
        }
        else
        {
            // Non-CAD mesh - fall back to the heuristic feature-edge list.
            // Each pair of indices IS one discrete straight edge already
            // (real mesh vertices, not tessellated floats), so this is
            // actually simpler than the OCC path above - no boundary table,
            // no local-to-world transform needed (getTrsfPoints() is
            // already world-space).
            const std::vector<uint32_t>& featureEdges = mesh->getFeatureEdgeIndices();
            if (featureEdges.empty())
                continue;
            const std::vector<float>& trsfPoints = mesh->getTrsfPoints();

            const int numEdges = static_cast<int>(featureEdges.size()) / 2;
            for (int e = 0; e < numEdges; ++e)
            {
                const size_t p0 = static_cast<size_t>(featureEdges[e * 2]) * 3;
                const size_t p1 = static_cast<size_t>(featureEdges[e * 2 + 1]) * 3;
                if (p0 + 2 >= trsfPoints.size() || p1 + 2 >= trsfPoints.size())
                    continue;

                const QVector3D worldA(trsfPoints[p0], trsfPoints[p0 + 1], trsfPoints[p0 + 2]);
                const QVector3D worldB(trsfPoints[p1], trsfPoints[p1 + 1], trsfPoints[p1 + 2]);
                const float d = distPointToSegment(clickPt, toScreen(worldA), toScreen(worldB));
                if (d < bestDist)
                {
                    bestDist = d;
                    result.meshUuid = mesh->uuid();
                    result.edgeIndex = e;
                }
            }
        }
    }

    return result;
}

MeshEdgeCircleAnchor SelectionManager::pickCircularEdgeCenterAnchor(const QPoint& pixel, int snapPixelRadius)
{
    MeshEdgeCircleAnchor result;

    const auto& ids = _viewportWidget->currentVisibleObjectIds();
    if (ids.empty())
        return result;

    Camera* camera = _viewportWidget->getCameraForPoint(pixel);
    if (!camera)
        return result;

    const QRect viewport = PickingHelper::viewportRectForPoint(
        pixel, _viewportWidget->width(), _viewportWidget->height(), _viewportWidget->isMultiViewActive());
    const QMatrix4x4 viewMatrix = camera->getViewMatrix();
    const QMatrix4x4 projMatrix = camera->getProjectionMatrix();

    auto toScreen = [&](const QVector3D& worldPos) -> QVector2D {
        const QVector3D projected = worldPos.project(viewMatrix, projMatrix, viewport);
        return QVector2D(projected.x(), static_cast<float>(viewport.height()) - projected.y());
    };
    auto distPointToSegment = [](const QVector2D& p, const QVector2D& a, const QVector2D& b) -> float {
        const QVector2D ab = b - a;
        const float abLenSq = QVector2D::dotProduct(ab, ab);
        float t = abLenSq > 1.0e-6f ? QVector2D::dotProduct(p - a, ab) / abLenSq : 0.0f;
        t = std::clamp(t, 0.0f, 1.0f);
        return (p - (a + ab * t)).length();
    };

    const QVector2D clickPt(static_cast<float>(pixel.x()), static_cast<float>(pixel.y()));
    float bestDist = static_cast<float>(snapPixelRadius);

    for (int i : ids)
    {
        SceneMesh* mesh = _meshStore.at(i).mesh;
        if (!mesh)
            continue;

        const std::vector<OccEdgeCircleInfo>& circles = mesh->getOccEdgeCircles();
        if (!circles.empty())
        {
            const std::vector<float>& segments = mesh->getOccEdgeSegments();
            const std::vector<int>& bounds = mesh->getOccEdgeBoundaries();

            const QMatrix4x4 combined = mesh->combinedRenderTransform();
            const int numEdges = (segments.empty() || bounds.size() < 2)
                ? static_cast<int>(circles.size())
                : std::min(static_cast<int>(bounds.size()) - 1, static_cast<int>(circles.size()));

            for (int e = 0; e < numEdges; ++e)
            {
                if (!circles[e].isCircle)
                    continue;

                const QVector3D centerLocal(static_cast<float>(circles[e].centerX),
                                             static_cast<float>(circles[e].centerY),
                                             static_cast<float>(circles[e].centerZ));
                const QVector3D centerWorld = combined.map(centerLocal);

                // The natural click target for "this circle's center" is the
                // visible circular edge ITSELF (the rim), not the empty space
                // at its middle - a through-hole's center may not even be
                // visible (occluded by the far side of the bore), while the
                // rim always is. So a click near either the projected center
                // OR anywhere along the rim resolves to the same center anchor.
                float d = (clickPt - toScreen(centerWorld)).length();
                if (!segments.empty() && bounds.size() >= 2)
                {
                    const int startVec3 = bounds[e];
                    const int endVec3 = bounds[e + 1];
                    for (int v = startVec3; v + 1 < endVec3; v += 2)
                    {
                        const size_t p0 = static_cast<size_t>(v) * 3;
                        const size_t p1 = static_cast<size_t>(v + 1) * 3;
                        if (p1 + 2 >= segments.size())
                            break;

                        const QVector3D worldA = combined.map(QVector3D(segments[p0], segments[p0 + 1], segments[p0 + 2]));
                        const QVector3D worldB = combined.map(QVector3D(segments[p1], segments[p1 + 1], segments[p1 + 2]));
                        d = std::min(d, distPointToSegment(clickPt, toScreen(worldA), toScreen(worldB)));
                    }
                }

                if (d < bestDist)
                {
                    bestDist = d;
                    result.meshUuid = mesh->uuid();
                    result.edgeIndex = e;
                }
            }
        }
        else
        {
            // Non-CAD mesh - resolve against the detected-circular-loop
            // table instead (same dual-meaning edgeIndex convention as
            // pickEdgeCircleAnchor()'s own fallback just above). Each
            // candidate loop's circle is re-fit fresh from CURRENT world-
            // space positions right here (not cached) - same "live
            // geometry" convention MeasurementController::
            // resolveMeasurementEdgeCircle()'s fallback follows - there's
            // no baked center to reuse since getDetectedCircularLoops()
            // deliberately stores only the loop's topology.
            const std::vector<DetectedCircularLoop>& loops = mesh->getDetectedCircularLoops();
            if (loops.empty())
                continue;
            const std::vector<float>& trsfPoints = mesh->getTrsfPoints();

            for (int e = 0; e < static_cast<int>(loops.size()); ++e)
            {
                const std::vector<uint32_t>& loopVerts = loops[static_cast<size_t>(e)].vertexIndices;
                const size_t n = loopVerts.size();
                if (n < 3)
                    continue;

                QVector<QVector3D> worldPoints;
                worldPoints.reserve(static_cast<int>(n));
                for (uint32_t v : loopVerts)
                {
                    const size_t p = static_cast<size_t>(v) * 3;
                    if (p + 2 >= trsfPoints.size())
                        continue;
                    worldPoints.append(QVector3D(trsfPoints[p], trsfPoints[p + 1], trsfPoints[p + 2]));
                }
                if (worldPoints.size() < 3)
                    continue;

                const MeasurementGeometry::PitchCircleResult fit = MeasurementGeometry::fitPitchCircle(worldPoints);
                if (!fit.valid)
                    continue;

                // Same "center OR rim" click target as the OCC branch above.
                float d = (clickPt - toScreen(fit.center)).length();
                for (size_t k = 0; k < n; ++k)
                {
                    const uint32_t vA = loopVerts[k];
                    const uint32_t vB = loopVerts[(k + 1) % n];  // wraps - closed loop
                    const size_t p0 = static_cast<size_t>(vA) * 3;
                    const size_t p1 = static_cast<size_t>(vB) * 3;
                    if (p0 + 2 >= trsfPoints.size() || p1 + 2 >= trsfPoints.size())
                        continue;

                    const QVector3D worldA(trsfPoints[p0], trsfPoints[p0 + 1], trsfPoints[p0 + 2]);
                    const QVector3D worldB(trsfPoints[p1], trsfPoints[p1 + 1], trsfPoints[p1 + 2]);
                    d = std::min(d, distPointToSegment(clickPt, toScreen(worldA), toScreen(worldB)));
                }

                if (d < bestDist)
                {
                    bestDist = d;
                    result.meshUuid = mesh->uuid();
                    result.edgeIndex = e;
                }
            }
        }
    }

    return result;
}

int SelectionManager::hoverSelect(const QPoint& pixel)
{
    int hoveredId = -1;

    const auto& ids = _viewportWidget->currentVisibleObjectIds();
    if (ids.empty())
        return -1;

    const bool animatedPoseActive = _viewportWidget
        && !_viewportWidget->activeAnimationFile().isEmpty()
        && _viewportWidget->activeAnimationClip() >= 0;

    if (_hoverHighlightMode == HoverHighlightMode::Accurate || animatedPoseActive)
    {
        hoveredId = processSelection(pixel);
    }
    else
    {
        QVector3D rayPos, rayDir, intersectionPoint;
        const QRect viewport = PickingHelper::viewportRectForPoint(
            pixel, _viewportWidget->width(), _viewportWidget->height(), _viewportWidget->isMultiViewActive());

        convertClickToRay(pixel, viewport, _viewportWidget->getCameraForPoint(pixel), rayPos, rayDir);
        if (rayDir.isNull())
            return -1;
        rayDir.normalize();

        // === Ray-based intersection test (performance-optimized) ===
        QMap<int, float> hitDistances;
        bool anyPointOrLineMesh = false;
        for (int i : ids) {
            SceneMesh* mesh = _meshStore.at(i).mesh;
            if (!mesh)
                continue;
            if (isPointOrLineMode(mesh->getPrimitiveMode()))
                anyPointOrLineMesh = true;
            if (mesh->getBoundingSphere().intersectsWithRay(rayPos, rayDir)) {
                if (mesh->intersectsWithRay(rayPos, rayDir, intersectionPoint)) {
                    hitDistances[i] = intersectionPoint.distanceToPoint(rayPos);
                }
            }
        }

        // Return the closest hit
        float nearestTriangleHit = std::numeric_limits<float>::max();
        if (!hitDistances.isEmpty()) {
            auto it = std::min_element(
                hitDistances.constBegin(), hitDistances.constEnd(),
                [](auto a, auto b) { return a < b; });
            hoveredId = it.key();
            nearestTriangleHit = it.value();
        }

        // The ray test only hits triangles, so point and line meshes (JT polylines and point sets, glTF points and lines) never
        // hover in this mode. Supplement it with a colour pass over just those meshes; it costs nothing when there are none. The
        // pass does not know about the surfaces in front, so a wire hit counts only when the nearest triangle hit is not clearly in
        // front of the wire mesh (compared with the near side of its bounding sphere).
        if (anyPointOrLineMesh) {
            const int wireId = processSelection(pixel, true);
            if (wireId >= 0 && wireId < static_cast<int>(_meshStore.size()) && _meshStore.at(wireId).mesh) {
                const BoundingSphere sphere = _meshStore.at(wireId).mesh->getBoundingSphere();
                const float nearSide = std::max(0.0f, sphere.getCenter().distanceToPoint(rayPos) - sphere.getRadius());
                if (hoveredId < 0 || nearestTriangleHit >= nearSide)
                    hoveredId = wireId;
            }
        }
    }

    // Update hover state and emit signal if changed
    if (hoveredId != _hoveredMeshId) {
        _hoveredMeshId = hoveredId;
        emit hoverChanged(hoveredId);
    }

    return hoveredId;
}

QList<int> SelectionManager::sweepSelect(const QPoint& p1, const QPoint& p2, SelectionCombineMode mode)
{
    const auto& ids = _viewportWidget->currentVisibleObjectIds();
    if (ids.empty())
        return _selectedMeshIds;

    const QRect rubberRect = QRect(p1, p2).normalized();
    if (rubberRect.isNull())
        return _selectedMeshIds;

    QList<int> selectedIds = mode == SelectionCombineMode::Replace ? QList<int>{} : _selectedMeshIds;

    const QRect viewport(0, 0, _viewportWidget->width(), _viewportWidget->height());
    const QMatrix4x4 projMatrix = _viewportWidget->getProjectionMatrix();
    const QMatrix4x4 viewMatrix = _viewportWidget->getModelViewMatrix();
    constexpr float SELECTION_THRESHOLD = 0.5f;

    QApplication::setOverrideCursor(Qt::WaitCursor);
    selectedIds.reserve(selectedIds.size() + static_cast<qsizetype>(ids.size()));

    // Applies one mesh's rubber-band coverage to the working set according to
    // `mode` - Add/Replace both grow it (Replace's seed already started
    // empty, so its net effect from here on is identical to Add), Subtract
    // removes instead, mirroring deselect()'s own _selectedMeshIds.removeAll()
    // idiom above rather than inventing a new removal pattern.
    // Membership by id, not selectedIds.contains()/removeAll() per mesh: those are linear, so selecting most of a 40,000-mesh
    // model was quadratic.
    std::vector<char> member(_meshStore.size(), 0);
    for (int id : selectedIds)
    {
        if (id >= 0 && id < static_cast<int>(member.size()))
            member[static_cast<size_t>(id)] = 1;
    }
    bool removedAny = false;
    auto applyCoverage = [&selectedIds, &member, &removedAny, mode](int i) {
        if (i < 0 || i >= static_cast<int>(member.size()))
            return;
        if (mode == SelectionCombineMode::Subtract)
        {
            if (member[static_cast<size_t>(i)])
            {
                member[static_cast<size_t>(i)] = 0;
                removedAny = true;
            }
        }
        else if (!member[static_cast<size_t>(i)])
        {
            member[static_cast<size_t>(i)] = 1;
            selectedIds.push_back(i);
        }
    };

    for (int i : ids)
    {
        SceneMesh* mesh = _meshStore.at(i).mesh;
        if (!mesh)
            continue;

        // Points and polylines: selected when a vertex or segment lies inside the rubber band (the sphere test below is useless for them).
        if (isPointOrLineMode(mesh->getPrimitiveMode()))
        {
            if (wireTouchesRect(*mesh, projMatrix, viewMatrix, viewport, QRectF(rubberRect)))
                applyCoverage(i);
            continue;
        }

        const BoundingSphere sphere = mesh->getBoundingSphere();
        const QVector3D center = sphere.getCenter();
        const float radius = sphere.getRadius();

        const QVector4D projectedCenter = projMatrix * viewMatrix * QVector4D(center, 1.0f);
        if (projectedCenter.w() <= 0.0f)
            continue;

        const QVector3D ndcCenter = projectedCenter.toVector3DAffine();
        const QPointF screenCenter(
            (ndcCenter.x() * 0.5f + 0.5f) * viewport.width(),
            (1.0f - (ndcCenter.y() * 0.5f + 0.5f)) * viewport.height());

        const QVector4D edge4 = projMatrix * viewMatrix * QVector4D(center + QVector3D(radius, 0, 0), 1.0f);
        if (edge4.w() <= 0.0f)
            continue;

        const QVector3D ndcEdge = edge4.toVector3DAffine();
        const QPointF screenEdge(
            (ndcEdge.x() * 0.5f + 0.5f) * viewport.width(),
            (1.0f - (ndcEdge.y() * 0.5f + 0.5f)) * viewport.height());

        const float radiusPixels = QLineF(screenCenter, screenEdge).length();
        const QRectF projectedRect(
            screenCenter.x() - radiusPixels,
            screenCenter.y() - radiusPixels,
            2 * radiusPixels,
            2 * radiusPixels);

        if (rubberRect.contains(projectedRect.toRect()))
        {
            applyCoverage(i);
        }
        else if (rubberRect.intersects(projectedRect.toRect()))
        {
            const QRectF intersected = rubberRect.intersected(projectedRect.toRect());
            const float intersectArea = intersected.width() * intersected.height();
            const float projectedArea = projectedRect.width() * projectedRect.height();

            if (projectedArea > 0 && (intersectArea / projectedArea) >= SELECTION_THRESHOLD)
            {
                applyCoverage(i);
            }
        }
    }

    if (removedAny)
    {
        selectedIds.removeIf([&member](int id) {
            return id < 0 || id >= static_cast<int>(member.size()) || !member[static_cast<size_t>(id)];
        });
    }

    QApplication::restoreOverrideCursor();

    _selectedMeshIds = selectedIds;
    return _selectedMeshIds;
}

QList<int> SelectionManager::lassoSelect(const QPolygon& lassoPath, SelectionCombineMode mode)
{
    const auto& ids = _viewportWidget->currentVisibleObjectIds();
    if (ids.empty())
        return _selectedMeshIds;

    if (lassoPath.size() < 3)
        return _selectedMeshIds;

    QList<int> selectedIds = mode == SelectionCombineMode::Replace ? QList<int>{} : _selectedMeshIds;

    const QRect viewport(0, 0, _viewportWidget->width(), _viewportWidget->height());
    const QMatrix4x4 projMatrix = _viewportWidget->getProjectionMatrix();
    const QMatrix4x4 viewMatrix = _viewportWidget->getModelViewMatrix();

    QApplication::setOverrideCursor(Qt::WaitCursor);
    selectedIds.reserve(selectedIds.size() + static_cast<qsizetype>(ids.size()));

    std::vector<char> member(_meshStore.size(), 0);
    for (int id : selectedIds)
    {
        if (id >= 0 && id < static_cast<int>(member.size()))
            member[static_cast<size_t>(id)] = 1;
    }
    bool removedAny = false;

    const auto applyLassoCoverage = [&](int i) {
        if (i < 0 || i >= static_cast<int>(member.size()))
            return;
        if (mode == SelectionCombineMode::Subtract)
        {
            if (member[static_cast<size_t>(i)])
            {
                member[static_cast<size_t>(i)] = 0;
                removedAny = true;
            }
        }
        else if (!member[static_cast<size_t>(i)])
        {
            member[static_cast<size_t>(i)] = 1;
            selectedIds.push_back(i);
        }
    };

    for (int i : ids)
    {
        SceneMesh* mesh = _meshStore.at(i).mesh;
        if (!mesh)
            continue;

        // Points and polylines: selected when a vertex lies inside the lasso or a segment crosses it (a sphere centre says little).
        if (isPointOrLineMode(mesh->getPrimitiveMode()))
        {
            if (wireTouchesPolygon(*mesh, projMatrix, viewMatrix, viewport, lassoPath))
                applyLassoCoverage(i);
            continue;
        }

        const BoundingSphere sphere = mesh->getBoundingSphere();
        const QVector3D center = sphere.getCenter();

        const QVector4D projectedCenter = projMatrix * viewMatrix * QVector4D(center, 1.0f);
        if (projectedCenter.w() <= 0.0f)
            continue;

        const QVector3D ndcCenter = projectedCenter.toVector3DAffine();
        const QPointF screenCenter(
            (ndcCenter.x() * 0.5f + 0.5f) * viewport.width(),
            (1.0f - (ndcCenter.y() * 0.5f + 0.5f)) * viewport.height());

        if (lassoPath.containsPoint(screenCenter.toPoint(), Qt::OddEvenFill))
            applyLassoCoverage(i);
    }

    if (removedAny)
    {
        selectedIds.removeIf([&member](int id) {
            return id < 0 || id >= static_cast<int>(member.size()) || !member[static_cast<size_t>(id)];
        });
    }

    QApplication::restoreOverrideCursor();

    _selectedMeshIds = selectedIds;
    return _selectedMeshIds;
}

void SelectionManager::select(int id)
{
    try
    {
        if (id < 0 || id >= static_cast<int>(_meshStore.size()))
            return;

        SceneMesh* mesh = _meshStore.at(id).mesh;
        if (!mesh)
            return;

        mesh->select();
        if (!_selectedMeshIds.contains(id))
            _selectedMeshIds.append(id);
    }
    catch (const std::exception& ex)
    {
        std::cout << "Exception raised in SelectionManager::select\n" << ex.what() << std::endl;
    }
}

void SelectionManager::deselect(int id)
{
    try
    {
        if (id < 0 || id >= static_cast<int>(_meshStore.size()))
            return;

        SceneMesh* mesh = _meshStore.at(id).mesh;
        if (!mesh)
            return;

        mesh->deselect();
        _selectedMeshIds.removeAll(id);
    }
    catch (const std::exception& ex)
    {
        std::cout << "Exception raised in SelectionManager::deselect\n" << ex.what() << std::endl;
    }
}

void SelectionManager::syncMeshSelectionVisualState()
{
    // Only meshes whose state actually changes are touched: select()/deselect() dirty the
    // mesh's uniforms, which is wasted work for the thousands that stay as they were.
    std::vector<char> wanted(_meshStore.size(), 0);
    for (int id : _selectedMeshIds)
    {
        if (id >= 0 && id < static_cast<int>(_meshStore.size()))
            wanted[static_cast<size_t>(id)] = 1;
    }

    for (size_t i = 0; i < _meshStore.size(); ++i)
    {
        SceneMesh* mesh = _meshStore[i].mesh;
        if (!mesh || mesh->isSelected() == (wanted[i] != 0))
            continue;
        if (wanted[i])
            mesh->select();
        else
            mesh->deselect();
    }
}

// ============================================================================
// Settings Slots
// ============================================================================

void SelectionManager::setHoverHighlightMode(HoverHighlightMode mode)
{
    if (_hoverHighlightMode != mode)
    {
        _hoverHighlightMode = mode;
        if (mode == HoverHighlightMode::Disabled && _hoveredMeshId != -1)
        {
            _hoveredMeshId = -1;
            emit hoverChanged(-1);
        }
        emit hoverModeChanged(mode);
    }
}

void SelectionManager::setSelectionMode(SelectionMode mode)
{
    if (_selectionMode != mode)
    {
        _selectionMode = mode;
        emit selectionModeChanged(mode);
    }
}

// ============================================================================
// FBO Management
// ============================================================================

void SelectionManager::initializeFBOResources()
{
    // FBO resources are created on-demand in processSelection
    // This is called during initialization if needed in future
}

void SelectionManager::cleanupFBOResources()
{
    QOpenGLContext* context = QOpenGLContext::currentContext();
    if (context)
    {
        if (auto* f = QOpenGLVersionFunctionsFactory::get<QOpenGLFunctions_4_5_Core>(context))
        {
            if (_selectionFBO != 0)
                f->glDeleteFramebuffers(1, &_selectionFBO);
            if (_selectionRBO != 0)
                f->glDeleteRenderbuffers(1, &_selectionRBO);
            if (_selectionDBO != 0)
                f->glDeleteRenderbuffers(1, &_selectionDBO);
        }
    }

    _selectionFBO = 0;
    _selectionRBO = 0;
    _selectionDBO = 0;
}

void SelectionManager::resizeFBOResources(int width, int height)
{
    cleanupFBOResources();
    _fboWidth = width;
    _fboHeight = height;
}

// ============================================================================
// Helper Methods - Ray Conversion
// ============================================================================

void SelectionManager::getRayFromPixelCoords(const QPoint& pixel, QVector3D& rayPos, QVector3D& rayDir)
{
    // This is a placeholder - actual implementation uses convertClickToRay
    // Kept for API consistency
}

void SelectionManager::convertClickToRay(const QPoint& pixel, const QRect& viewport,
                                        Camera* camera, QVector3D& orig, QVector3D& dir)
{
    if (viewport.width() <= 0 || viewport.height() <= 0) {
        orig = QVector3D(0, 0, 0);
        dir  = QVector3D(0, 0, 0);
        return;
    }

    int yInverted = _viewportWidget->height() - pixel.y() - 1;

    QMatrix4x4 view = camera->getViewMatrix();
    QMatrix4x4 projection = camera->getProjectionMatrix();

    // Convert to Normalized Device Coordinates [-1, 1]
    float ndcX = (2.0f * (pixel.x() - viewport.x())) / viewport.width() - 1.0f;
    float ndcY = (2.0f * (yInverted - viewport.y())) / viewport.height() - 1.0f;

    QVector4D nearNDC(ndcX, ndcY, -1.0f, 1.0f); // Near plane
    QVector4D farNDC(ndcX, ndcY, 1.0f, 1.0f);   // Far plane

    // Not QMatrix4x4::inverted(): it returns the identity for a determinant below 1e-5, i.e. for a very small scene.
    QMatrix4x4 inv = PickingHelper::invertedDouble(projection * view);

    QVector4D nearWorld = inv * nearNDC;
    QVector4D farWorld = inv * farNDC;

    // Homogeneous divide
    nearWorld /= nearWorld.w();
    farWorld /= farWorld.w();

    orig = nearWorld.toVector3D();
    QVector3D rawDir = farWorld.toVector3D() - orig;
    dir = PickingHelper::normalizedExact(rawDir);
}

// ============================================================================
// Helper Methods - Color Picking
// ============================================================================

int SelectionManager::processSelection(const QPoint& pixel, bool onlyPointsAndLines, float* outRawDepth)
{
    if (outRawDepth)
        *outRawDepth = 1.0f;
    if (!_viewportWidget)
        return -1;

    const auto& visibleIds = _viewportWidget->currentVisibleObjectIds();
    if (visibleIds.empty())
        return -1;

    _viewportWidget->makeCurrent();

    const int widgetWidth = _viewportWidget->width();
    const int widgetHeight = _viewportWidget->height();
    if (widgetWidth <= 0 || widgetHeight <= 0)
        return -1;

    QOpenGLContext* context = QOpenGLContext::currentContext();
    if (!context)
        return -1;

    auto* f = QOpenGLVersionFunctionsFactory::get<QOpenGLFunctions_4_5_Core>(context);
    if (!f)
        return -1;

    int id = -1;

    if (_selectionFBO == 0)
        f->glGenFramebuffers(1, &_selectionFBO);
    f->glBindFramebuffer(GL_FRAMEBUFFER, _selectionFBO);
#ifdef GL_FRAMEBUFFER_DEFAULT_SAMPLES
    f->glFramebufferParameteri(GL_FRAMEBUFFER, GL_FRAMEBUFFER_DEFAULT_SAMPLES, 0);
#else
    f->glFramebufferParameteri(GL_FRAMEBUFFER, 0, 0);
#endif

    if (_selectionRBO == 0)
        f->glGenRenderbuffers(1, &_selectionRBO);
    f->glBindRenderbuffer(GL_RENDERBUFFER, _selectionRBO);
    f->glRenderbufferStorage(GL_RENDERBUFFER, GL_RGBA, widgetWidth, widgetHeight);
    f->glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, _selectionRBO);
    GLenum drawBuffers[1] = { GL_COLOR_ATTACHMENT0 };
    f->glDrawBuffers(1, drawBuffers);

    if (_selectionDBO == 0)
        f->glGenRenderbuffers(1, &_selectionDBO);
    f->glBindRenderbuffer(GL_RENDERBUFFER, _selectionDBO);
    f->glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH_COMPONENT, widgetWidth, widgetHeight);
    f->glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, _selectionDBO);

    const GLenum status = f->glCheckFramebufferStatus(GL_FRAMEBUFFER);
    if (status != GL_FRAMEBUFFER_COMPLETE)
    {
        std::cout << "Failed to create selection framebuffer: " << status << std::endl;
        f->glBindFramebuffer(GL_DRAW_FRAMEBUFFER, _viewportWidget->defaultFramebufferObject());
        return -1;
    }

    GLint viewport[4];
    f->glGetIntegerv(GL_VIEWPORT, viewport);

    Camera* selCamera = _viewportWidget->getCameraForPoint(pixel);
    int selVpX = 0, selVpY = 0, selVpW = widgetWidth, selVpH = widgetHeight;
    if (_viewportWidget->isMultiViewActive())
    {
        const int hw = widgetWidth / 2;
        const int hh = widgetHeight / 2;
        if (pixel.x() < widgetWidth / 2 && pixel.y() > widgetHeight / 2)
            { selVpX = 0;  selVpY = 0;  selVpW = hw; selVpH = hh; }
        else if (pixel.x() < widgetWidth / 2 && pixel.y() <= widgetHeight / 2)
            { selVpX = 0;  selVpY = hh; selVpW = hw; selVpH = hh; }
        else if (pixel.x() >= widgetWidth / 2 && pixel.y() < widgetHeight / 2)
            { selVpX = hw; selVpY = hh; selVpW = hw; selVpH = hh; }
        else
            { selVpX = hw; selVpY = 0;  selVpW = hw; selVpH = hh; }
    }

    f->glClearColor(0.0f, 0.0f, 0.0f, 1.0f);
    f->glViewport(0, 0, widgetWidth, widgetHeight);
    f->glBindFramebuffer(GL_FRAMEBUFFER, _selectionFBO);
    f->glDrawBuffer(GL_COLOR_ATTACHMENT0);
    f->glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    f->glViewport(selVpX, selVpY, selVpW, selVpH);
    f->glEnable(GL_DEPTH_TEST);
    f->glDisable(GL_BLEND);

    ShaderProgram* selectionShader = _viewportWidget->getSelectionShader();
    selectionShader->bind();
    selectionShader->setUniformValue("projectionMatrix", selCamera->getProjectionMatrix());
    selectionShader->setProperty("globalModelMatrix", QVariant::fromValue(_viewportWidget->getModelMatrix()));
    selectionShader->setUniformValue("viewMatrix", selCamera->getViewMatrix());

    // The pass only has to decide ONE pixel. Drawing all 40,000 meshes at full resolution for that took 4-12 s on a very
    // large assembly, so skip every mesh whose bounding sphere cannot reach the pixel (plus a margin for the 2x2 read window
    // and for the sphere's projection being larger than its centre-plus-radius estimate off-axis). Meshes whose bounds do not
    // follow their drawn pose (skinned, morphing, or any animation pose being active) are always drawn.
    const bool poseDriven = !_viewportWidget->activeAnimationFile().isEmpty() && _viewportWidget->activeAnimationClip() >= 0;
    const QMatrix4x4 pickViewProj = selCamera->getProjectionMatrix() * selCamera->getViewMatrix();
    const QMatrix4x4 pickView = selCamera->getViewMatrix();
    const QVector3D camRight(pickView(0, 0), pickView(0, 1), pickView(0, 2));
    const QRect pickViewport = PickingHelper::viewportRectForPoint(
        pixel, widgetWidth, widgetHeight, _viewportWidget->isMultiViewActive());
    const float pickGlX = static_cast<float>(pixel.x());
    const float pickGlY = static_cast<float>(widgetHeight - pixel.y() - 1);
    auto mayCoverPixel = [&](const SceneMesh* mesh) -> bool
    {
        if (poseDriven || mesh->hasSkinning() || mesh->hasMorphTargets())
            return true;
        const BoundingSphere sphere = mesh->getBoundingSphere();
        const QVector3D center = sphere.getCenter();
        const float radius = sphere.getRadius();
        const QVector4D c = pickViewProj * QVector4D(center, 1.0f);
        const QVector4D e = pickViewProj * QVector4D(center + camRight * radius, 1.0f);
        if (c.w() <= 1.0e-6f || e.w() <= 1.0e-6f)
            return true; // behind or crossing the camera plane: not worth reasoning about
        const float cx = pickViewport.x() + (c.x() / c.w() * 0.5f + 0.5f) * pickViewport.width();
        const float cy = pickViewport.y() + (c.y() / c.w() * 0.5f + 0.5f) * pickViewport.height();
        const float ex = pickViewport.x() + (e.x() / e.w() * 0.5f + 0.5f) * pickViewport.width();
        const float ey = pickViewport.y() + (e.y() / e.w() * 0.5f + 0.5f) * pickViewport.height();
        const float radiusPx = std::hypot(ex - cx, ey - cy) * 1.5f + 8.0f;
        return std::hypot(cx - pickGlX, cy - pickGlY) <= radiusPx;
    };

    // Point and line meshes (JT polylines and point sets, glTF points/lines, plots) have no area, so the pick pass would draw them
    // one pixel wide, while the display draws them 3 and 1.5 pixels wide: a click or hover had to land on the exact pixel. Draw them
    // at least kPickPointPixels / kPickLinePixels wide here (within what the driver supports); the pick image is never shown.
    constexpr float kPickPointPixels = 12.0f;
    constexpr float kPickLinePixels = 8.0f;
    GLfloat pointSizeRange[2] = { 1.0f, 1.0f };
    GLfloat lineWidthRange[2] = { 1.0f, 1.0f };
    f->glGetFloatv(GL_POINT_SIZE_RANGE, pointSizeRange);
    f->glGetFloatv(GL_ALIASED_LINE_WIDTH_RANGE, lineWidthRange);
    const GLboolean programPointSizeWasOn = f->glIsEnabled(GL_PROGRAM_POINT_SIZE);
    f->glDisable(GL_PROGRAM_POINT_SIZE); // the selection shader writes no gl_PointSize, so the fixed-function size applies

    unsigned int drawnSinceFlush = 0;
    int culledForPick = 0;
    QElapsedTimer passClock;
    passClock.start();
    for (int i : visibleIds)
    {
        try
        {
            SceneMesh* mesh = _meshStore.at(i).mesh;
            if (mesh && onlyPointsAndLines && !isPointOrLineMode(mesh->getPrimitiveMode()))
                continue;
            if (mesh && !mayCoverPixel(mesh))
            {
                ++culledForPick;
                continue;
            }
            if (mesh && _viewportWidget->isMeshAnimationVisibleForSelection(mesh))
            {
                const QColor pickColor = PickingHelper::indexToColor(i + 1);
                selectionShader->bind();
                selectionShader->setUniformValue("pickingColor", QVector4D(
                    pickColor.redF(), pickColor.greenF(), pickColor.blueF(), pickColor.alphaF()));
                selectionShader->setUniformValue("modelMatrix", mesh->combinedRenderTransform());
                selectionShader->setUniformValue("hasSkinning", mesh->hasSkinning());
                selectionShader->setUniformValue("jointCount", static_cast<int>(mesh->jointPalette().size()));
                if (mesh->hasSkinning() && !mesh->jointPalette().isEmpty())
                {
                    const int maxJoints = std::min(static_cast<int>(mesh->jointPalette().size()), 128);
                    for (int jointIndex = 0; jointIndex < maxJoints; ++jointIndex)
                    {
                        const QString uniformName = QStringLiteral("jointMatrices[%1]").arg(jointIndex);
                        selectionShader->setUniformValue(uniformName.toUtf8().constData(), mesh->jointPalette()[jointIndex]);
                    }
                }
                mesh->setProg(selectionShader);
                mesh->getVAO().bind();
                const GLenum primitiveMode = mesh->getPrimitiveMode();
                if (primitiveMode == GL_POINTS)
                    f->glPointSize(std::clamp(std::max(mesh->primitivePointSize(), kPickPointPixels), pointSizeRange[0], pointSizeRange[1]));
                else if (primitiveMode == GL_LINES || primitiveMode == GL_LINE_STRIP || primitiveMode == GL_LINE_LOOP)
                    f->glLineWidth(std::clamp(std::max(mesh->primitiveLineWidth(), kPickLinePixels), lineWidthRange[0], lineWidthRange[1]));
                if (mesh->getIndices().empty())
                    f->glDrawArrays(mesh->getPrimitiveMode(), 0, static_cast<int>(mesh->getPoints().size() / 3));
                else
                {
                    // The colour pick draws every index of the mesh. The VAO's element buffer may still be the coarse LOD one from an
                    // interaction frame (or the mesh may only be drawn from a merged batch), which would make the mesh unpickable.
                    mesh->bindFullIndexBuffer();
                    f->glDrawElements(mesh->getPrimitiveMode(), static_cast<int>(mesh->getIndices().size()), GL_UNSIGNED_INT, nullptr);
                }
                mesh->getVAO().release();
                // Not a glFinish() per mesh: that made one click a CPU/GPU round trip per mesh (40,000 of them on a big
                // assembly, seconds per click). glReadPixels below waits for the pass; a periodic flush just keeps the
                // driver's command buffer from growing without bound.
                if ((++drawnSinceFlush & 0x1FF) == 0)
                    f->glFlush();
            }
        }
        catch (const std::exception& ex)
        {
            std::cout << "Exception raised in SelectionManager::processSelection\n" << ex.what() << std::endl;
        }
    }

    f->glPointSize(1.0f);
    f->glLineWidth(1.0f);
    if (programPointSizeWasOn)
        f->glEnable(GL_PROGRAM_POINT_SIZE);

    const qint64 drawLoopMs = passClock.elapsed();
    f->glReadBuffer(GL_COLOR_ATTACHMENT0);
    f->glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    const int pixelWinSize = 2;
    int readX = pixel.x() - pixelWinSize / 2;
    int readY = widgetHeight - pixel.y() - 1 + pixelWinSize / 2;
    if (readX < 0) readX = 0;
    if (readY < 0) readY = 0;
    if (readX + pixelWinSize > widgetWidth)  readX = widgetWidth - pixelWinSize;
    if (readY + pixelWinSize > widgetHeight) readY = widgetHeight - pixelWinSize;

    int readWidth = pixelWinSize;
    int readHeight = pixelWinSize;
    if (readX + readWidth > widgetWidth)   readWidth  = widgetWidth  - readX;
    if (readY + readHeight > widgetHeight) readHeight = widgetHeight - readY;

    if (readWidth <= 0 || readHeight <= 0)
    {
        f->glBindFramebuffer(GL_DRAW_FRAMEBUFFER, _viewportWidget->defaultFramebufferObject());
        f->glViewport(viewport[0], viewport[1], viewport[2], viewport[3]);
        return -1;
    }

    std::vector<float> res(static_cast<size_t>(readWidth) * static_cast<size_t>(readHeight) * 4u);
    f->glReadPixels(readX, readY, readWidth, readHeight, GL_RGBA, GL_FLOAT, res.data());
    if (outRawDepth)
    {
        std::vector<float> depthWindow(static_cast<size_t>(readWidth) * static_cast<size_t>(readHeight), 1.0f);
        f->glReadPixels(readX, readY, readWidth, readHeight, GL_DEPTH_COMPONENT, GL_FLOAT, depthWindow.data());
        float nearest = 1.0f;
        for (float d : depthWindow)
            nearest = std::min(nearest, d);
        *outRawDepth = nearest;
    }
    const qint64 readMs = passClock.elapsed() - drawLoopMs;
    if (drawLoopMs + readMs >= 150)
        Logger::instance().info(
            QStringLiteral("[SelectDiagnostics] colour pass: %1 of %4 meshes drawn (%5 culled) took %2 ms on the CPU, waiting for the GPU at readback %3 ms")
                .arg(static_cast<int>(visibleIds.size()) - culledForPick).arg(drawLoopMs).arg(readMs).arg(visibleIds.size()).arg(culledForPick),
            QStringLiteral("Performance"));
    std::map<int, int> voteCount;
    for (size_t i = 0; i < res.size(); i += 4)
    {
        const QColor col = QColor::fromRgbF(res[i + 0], res[i + 1], res[i + 2], res[i + 3]);
        const unsigned int colId = PickingHelper::colorToIndex(col);
        if (colId != 0)
            voteCount[static_cast<int>(colId - 1)]++;
    }
    if (!voteCount.empty())
        id = std::max_element(voteCount.begin(), voteCount.end(), voteCount.value_comp())->first;

    f->glBindFramebuffer(GL_DRAW_FRAMEBUFFER, _viewportWidget->defaultFramebufferObject());
    f->glViewport(viewport[0], viewport[1], viewport[2], viewport[3]);
    return id;
}
