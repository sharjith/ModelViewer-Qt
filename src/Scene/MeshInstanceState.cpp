#include "MeshInstanceState.h"
#include "Point.h"

#include <QQuaternion>
#include <QVector3D>

#include <algorithm>
#include <atomic>
#include <limits>

// ---------------------------------------------------------------------------
// File-scope helpers
// ---------------------------------------------------------------------------
namespace
{
QQuaternion instanceEulerToQuaternion(const QVector3D& rotation)
{
    QMatrix4x4 matrix;
    matrix.setToIdentity();
    matrix.rotate(rotation.x(), QVector3D(1.0f, 0.0f, 0.0f));
    matrix.rotate(rotation.y(), QVector3D(0.0f, 1.0f, 0.0f));
    matrix.rotate(rotation.z(), QVector3D(0.0f, 0.0f, 1.0f));
    return QQuaternion::fromRotationMatrix(matrix.toGenericMatrix<3, 3>()).normalized();
}

bool indexedTriangle(const std::vector<float>& points,
                     const std::vector<unsigned int>& indices,
                     size_t indexOffset,
                     QVector3D& v0,
                     QVector3D& v1,
                     QVector3D& v2)
{
    if (indexOffset + 2 >= indices.size())
        return false;

    const size_t vertexCount = points.size() / 3;
    const size_t i0 = indices[indexOffset];
    const size_t i1 = indices[indexOffset + 1];
    const size_t i2 = indices[indexOffset + 2];
    if (i0 >= vertexCount || i1 >= vertexCount || i2 >= vertexCount)
        return false;

    const size_t p0 = i0 * 3;
    const size_t p1 = i1 * 3;
    const size_t p2 = i2 * 3;

    v0 = QVector3D(points[p0], points[p0 + 1], points[p0 + 2]);
    v1 = QVector3D(points[p1], points[p1 + 1], points[p1 + 2]);
    v2 = QVector3D(points[p2], points[p2 + 1], points[p2 + 2]);
    return true;
}

bool intersectTriangle(const QVector3D& rayPos,
                       const QVector3D& rayDir,
                       const QVector3D& v0,
                       const QVector3D& v1,
                       const QVector3D& v2,
                       float& outDistance,
                       QVector3D& outBarycentric)
{
    // Same double-sided Moller-Trumbore test previously used by each retained
    // TriangleMollerTrumbore object, now evaluated directly over indexed data.
    // The tolerances are relative to the triangle's own size. The determinant `a` grows with the triangle's area, so an absolute
    // 1e-7 rejected every triangle of a very small model (edges around 3e-4 or less) as "parallel to the ray" and the CPU pick
    // only hit the larger ones. `a` is compared with |edge1| * |edge2| (the sine of the angle between ray and triangle plane
    // times a constant), in double so that a tiny edge length squared does not underflow.
    constexpr float epsilon = 0.0000001f;
    const QVector3D edge1 = v1 - v0;
    const QVector3D edge2 = v2 - v0;
    const QVector3D h = QVector3D::crossProduct(rayDir, edge2);
    const float a = QVector3D::dotProduct(edge1, h);
    const double edgeProduct2 = static_cast<double>(edge1.lengthSquared()) * static_cast<double>(edge2.lengthSquared());
    if (static_cast<double>(a) * static_cast<double>(a) <= static_cast<double>(epsilon) * static_cast<double>(epsilon) * edgeProduct2)
        return false;

    const float f = 1.0f / a;
    const QVector3D s = rayPos - v0;
    const float v1Weight = f * QVector3D::dotProduct(s, h);
    if (v1Weight < 0.0f || v1Weight > 1.0f)
        return false;

    const QVector3D q = QVector3D::crossProduct(s, edge1);
    const float v2Weight = f * QVector3D::dotProduct(rayDir, q);
    if (v2Weight < 0.0f || v1Weight + v2Weight > 1.0f)
        return false;

    const float distance = f * QVector3D::dotProduct(edge2, q);
    // A hit has to be in front of the ray origin by more than round-off on the triangle's own scale.
    if (distance <= epsilon * (edge1.length() + edge2.length()))
        return false;

    outDistance = distance;
    outBarycentric = QVector3D(1.0f - v1Weight - v2Weight, v1Weight, v2Weight);
    return true;
}
} // namespace

// ---------------------------------------------------------------------------
// Static definition
// ---------------------------------------------------------------------------
std::atomic<quint64> MeshInstanceState::_runtimeBoundsRevision{1};

// ---------------------------------------------------------------------------
// Construction / destruction
// ---------------------------------------------------------------------------
MeshInstanceState::MeshInstanceState()
{
    _rotationQuat                = QQuaternion();
    _explodedViewRotationQuat    = QQuaternion(1.0f, 0.0f, 0.0f, 0.0f);
    _transformation.setToIdentity();
    _explodedViewTransformation.setToIdentity();
    _sceneRenderTransform.setToIdentity();
}

MeshInstanceState::~MeshInstanceState()
{
}

// ---------------------------------------------------------------------------
// Static bounds revision
// ---------------------------------------------------------------------------
quint64 MeshInstanceState::currentRuntimeBoundsRevision()
{
    return _runtimeBoundsRevision.load(std::memory_order_relaxed);
}

static std::atomic<quint64> g_renderStateEpoch{1};

quint64 MeshInstanceState::renderStateEpoch()
{
    return g_renderStateEpoch.load(std::memory_order_relaxed);
}

static std::atomic<quint64> g_renderStateEpochSites[MeshInstanceState::SiteCount];

void MeshInstanceState::bumpRenderStateEpoch(int site)
{
    g_renderStateEpoch.fetch_add(1, std::memory_order_relaxed);
    if (site >= 0 && site < SiteCount)
        g_renderStateEpochSites[site].fetch_add(1, std::memory_order_relaxed);
}

quint64 MeshInstanceState::renderStateEpochSiteCount(int site)
{
    return (site >= 0 && site < SiteCount) ? g_renderStateEpochSites[site].load(std::memory_order_relaxed) : 0;
}

void MeshInstanceState::markRuntimeBoundsChanged()
{
    _runtimeBoundsRevision.fetch_add(1, std::memory_order_relaxed);
}

// ---------------------------------------------------------------------------
// Combined render transform
// ---------------------------------------------------------------------------
QMatrix4x4 MeshInstanceState::combinedRenderTransform() const
{
    if (_combinedRenderTransformDirty)
    {
        _cachedCombinedRenderTransform =
            _explodedViewTransformation * _transformation * _sceneRenderTransform;
        if (!_explosionOffset.isNull())
        {
            QMatrix4x4 t;
            t.translate(_explosionOffset);
            _cachedCombinedRenderTransform = t * _cachedCombinedRenderTransform;
        }
        _combinedRenderTransformDirty = false;
    }
    return _cachedCombinedRenderTransform;
}

const QMatrix4x4& MeshInstanceState::combinedRenderTransformRef() const
{
    if (_combinedRenderTransformDirty)
        combinedRenderTransform(); // refreshes the cache
    return _cachedCombinedRenderTransform;
}

void MeshInstanceState::invalidateCombinedRenderTransformCache() const
{
    _combinedRenderTransformDirty = true;
    if (_affectsSceneRevision)
        bumpRenderStateEpoch(SiteTransform);
}

// ---------------------------------------------------------------------------
// Rebuild helpers
// ---------------------------------------------------------------------------
void MeshInstanceState::rebuildAbsoluteTransformation()
{
    _transformation.setToIdentity();
    _transformation.translate(_transX, _transY, _transZ);
    _transformation.rotate(_rotationQuat);
    _transformation.scale(_scaleX, _scaleY, _scaleZ);
    invalidateCombinedRenderTransformCache();
}

void MeshInstanceState::rebuildExplodedViewTransformation()
{
    _explodedViewTransformation.setToIdentity();
    _explodedViewTransformation.translate(
        _explodedViewTransX, _explodedViewTransY, _explodedViewTransZ);
    _explodedViewTransformation.rotate(_explodedViewRotationQuat);
    _explodedViewTransformation.scale(
        _explodedViewScaleX, _explodedViewScaleY, _explodedViewScaleZ);
    invalidateCombinedRenderTransformCache();
}

// ---------------------------------------------------------------------------
// Fast O(1) AABB update from 8 local AABB corners
// ---------------------------------------------------------------------------
void MeshInstanceState::fastUpdateWorldBounds()
{
    const QMatrix4x4 combined = combinedRenderTransform();
    float xMin =  std::numeric_limits<float>::max();
    float yMin =  std::numeric_limits<float>::max();
    float zMin =  std::numeric_limits<float>::max();
    float xMax = -std::numeric_limits<float>::max();
    float yMax = -std::numeric_limits<float>::max();
    float zMax = -std::numeric_limits<float>::max();
    for (const QVector3D& corner : _localBoundingBox.getCorners())
    {
        const QVector3D tc = combined.map(corner);
        xMin = std::min(xMin, tc.x());
        yMin = std::min(yMin, tc.y());
        zMin = std::min(zMin, tc.z());
        xMax = std::max(xMax, tc.x());
        yMax = std::max(yMax, tc.y());
        zMax = std::max(zMax, tc.z());
    }
    _boundingBox.setLimits(
        static_cast<double>(xMin), static_cast<double>(xMax),
        static_cast<double>(yMin), static_cast<double>(yMax),
        static_cast<double>(zMin), static_cast<double>(zMax));
    if (_affectsSceneRevision)
        markRuntimeBoundsChanged();
}

// ---------------------------------------------------------------------------
// Full O(N) bounds update
// ---------------------------------------------------------------------------
void MeshInstanceState::computeBounds()
{
    if (_trsfPoints.empty())
        return;

    QVector3D xmin, xmax, ymin, ymax, zmin, zmax;
    xmin = ymin = zmin = QVector3D(1, 1, 1) *  std::numeric_limits<float>::infinity();
    xmax = ymax = zmax = QVector3D(1, 1, 1) * -std::numeric_limits<float>::infinity();

    for (size_t i = 0; i < _trsfPoints.size(); i += 3)
    {
        const QVector3D p(_trsfPoints[i], _trsfPoints[i + 1], _trsfPoints[i + 2]);
        if (p.x() < xmin.x()) xmin = p;
        if (p.x() > xmax.x()) xmax = p;
        if (p.y() < ymin.y()) ymin = p;
        if (p.y() > ymax.y()) ymax = p;
        if (p.z() < zmin.z()) zmin = p;
        if (p.z() > zmax.z()) zmax = p;
    }

    const QVector3D center(
        (xmin.x() + xmax.x()) * 0.5f,
        (ymin.y() + ymax.y()) * 0.5f,
        (zmin.z() + zmax.z()) * 0.5f);

    float sqRad = 0.0f;
    for (size_t i = 0; i < _trsfPoints.size(); i += 3)
    {
        const QVector3D p(_trsfPoints[i], _trsfPoints[i + 1], _trsfPoints[i + 2]);
        const float d = (p - center).lengthSquared();
        if (d > sqRad) sqRad = d;
    }

    _boundingSphere.setCenter(center);
    _boundingSphere.setRadius(std::sqrt(sqRad));

    _boundingBox.setLimits(
        xmin.x(), xmax.x(),
        ymin.y(), ymax.y(),
        zmin.z(), zmax.z());
}

// Rotation-only part of the combined render transform (translation column zeroed), used for directions.
static QMatrix4x4 instanceDirectionMatrix(const QMatrix4x4& combined)
{
    QMatrix4x4 rotMat = combined;
    rotMat.setColumn(3, QVector4D(0, 0, 0, 1));
    return rotMat;
}

std::vector<float> MeshInstanceState::transformedNormals(const std::vector<float>& normals) const
{
    std::vector<float> out;
    out.reserve(normals.size());
    const QMatrix4x4 rotMat = instanceDirectionMatrix(combinedRenderTransform());
    for (size_t i = 0; i < normals.size(); i += 3)
    {
        const QVector3D tn = rotMat.map(QVector3D(normals[i], normals[i + 1], normals[i + 2]));
        out.push_back(tn.x());
        out.push_back(tn.y());
        out.push_back(tn.z());
    }
    return out;
}

std::vector<float> MeshInstanceState::transformedTangents(const std::vector<float>& tangents) const
{
    std::vector<float> out;
    out.reserve(tangents.size());
    const QMatrix4x4 rotMat = instanceDirectionMatrix(combinedRenderTransform());
    for (size_t i = 0; i < tangents.size(); i += 3)
    {
        QVector3D tt = rotMat.map(QVector3D(tangents[i], tangents[i + 1], tangents[i + 2]));
        const float len = tt.length();
        tt = (len > 0.001f) ? tt.normalized() : QVector3D(1.f, 0.f, 0.f);
        out.push_back(tt.x());
        out.push_back(tt.y());
        out.push_back(tt.z());
    }
    return out;
}

std::vector<float> MeshInstanceState::transformedBitangents(const std::vector<float>& bitangents) const
{
    std::vector<float> out;
    out.reserve(bitangents.size());
    const QMatrix4x4 rotMat = instanceDirectionMatrix(combinedRenderTransform());
    for (size_t i = 0; i < bitangents.size(); i += 3)
    {
        QVector3D tb = rotMat.map(QVector3D(bitangents[i], bitangents[i + 1], bitangents[i + 2]));
        const float len = tb.length();
        tb = (len > 0.001f) ? tb.normalized() : QVector3D(0.f, 1.f, 0.f);
        out.push_back(tb.x());
        out.push_back(tb.y());
        out.push_back(tb.z());
    }
    return out;
}

void MeshInstanceState::updateRuntimeBounds(
    const std::vector<float>& points,
    const std::vector<float>& normals,
    const std::vector<float>& tangents,
    const std::vector<float>& bitangents,
    const std::vector<unsigned int>& indices)
{
    // Recompute local-space AABB from untransformed points (used by fast paths)
    if (!points.empty())
    {
        float lxMin =  std::numeric_limits<float>::max();
        float lyMin =  std::numeric_limits<float>::max();
        float lzMin =  std::numeric_limits<float>::max();
        float lxMax = -std::numeric_limits<float>::max();
        float lyMax = -std::numeric_limits<float>::max();
        float lzMax = -std::numeric_limits<float>::max();
        for (size_t i = 0; i < points.size(); i += 3)
        {
            lxMin = std::min(lxMin, points[i]);
            lyMin = std::min(lyMin, points[i + 1]);
            lzMin = std::min(lzMin, points[i + 2]);
            lxMax = std::max(lxMax, points[i]);
            lyMax = std::max(lyMax, points[i + 1]);
            lzMax = std::max(lzMax, points[i + 2]);
        }
        _localBoundingBox.setLimits(
            static_cast<double>(lxMin), static_cast<double>(lxMax),
            static_cast<double>(lyMin), static_cast<double>(lyMax),
            static_cast<double>(lzMin), static_cast<double>(lzMax));
    }

    _trsfPoints.clear();
    _trsfPoints.reserve(points.size());

    const QMatrix4x4 combined = combinedRenderTransform();

    // Transform positions
    for (size_t i = 0; i < points.size(); i += 3)
    {
        const QVector3D p(points[i], points[i + 1], points[i + 2]);
        const QVector3D tp = combined.map(p);
        _trsfPoints.push_back(tp.x());
        _trsfPoints.push_back(tp.y());
        _trsfPoints.push_back(tp.z());
    }

    // Normals, tangents and bitangents are transformed on request - see transformedNormals().
    Q_UNUSED(normals)
    Q_UNUSED(tangents)
    Q_UNUSED(bitangents)
    Q_UNUSED(indices)
    computeBounds();
    if (_affectsSceneRevision)
        markRuntimeBoundsChanged();
}

void MeshInstanceState::fullUpdateRuntimeBounds(
    const std::vector<float>& points,
    const std::vector<float>& normals,
    const std::vector<float>& tangents,
    const std::vector<float>& bitangents,
    const std::vector<unsigned int>& indices)
{
    updateRuntimeBounds(points, normals, tangents, bitangents, indices);
}

// ---------------------------------------------------------------------------
// User TRS setters
// ---------------------------------------------------------------------------
QVector3D MeshInstanceState::getTranslation() const
{
    return QVector3D(_transX, _transY, _transZ);
}

void MeshInstanceState::setTranslation(const QVector3D& trans,
    const std::vector<float>& points, const std::vector<float>& normals,
    const std::vector<float>& tangents, const std::vector<float>& bitangents,
    const std::vector<unsigned int>& indices)
{
    _transX = trans.x(); _transY = trans.y(); _transZ = trans.z();
    rebuildAbsoluteTransformation();
    updateRuntimeBounds(points, normals, tangents, bitangents, indices);
}

QVector3D MeshInstanceState::getRotation() const
{
    return QVector3D(_rotateX, _rotateY, _rotateZ);
}

void MeshInstanceState::setRotation(const QVector3D& rota,
    const std::vector<float>& points, const std::vector<float>& normals,
    const std::vector<float>& tangents, const std::vector<float>& bitangents,
    const std::vector<unsigned int>& indices)
{
    _rotateX = rota.x(); _rotateY = rota.y(); _rotateZ = rota.z();
    _rotationQuat = instanceEulerToQuaternion(rota);
    rebuildAbsoluteTransformation();
    updateRuntimeBounds(points, normals, tangents, bitangents, indices);
}

QQuaternion MeshInstanceState::getRotationQuaternion() const
{
    return _rotationQuat;
}

void MeshInstanceState::setRotationQuaternion(const QQuaternion& quat, const QVector3D& displayEuler,
    const std::vector<float>& points, const std::vector<float>& normals,
    const std::vector<float>& tangents, const std::vector<float>& bitangents,
    const std::vector<unsigned int>& indices)
{
    _rotationQuat = quat.normalized();
    _rotateX = displayEuler.x(); _rotateY = displayEuler.y(); _rotateZ = displayEuler.z();
    rebuildAbsoluteTransformation();
    updateRuntimeBounds(points, normals, tangents, bitangents, indices);
}

QVector3D MeshInstanceState::getScaling() const
{
    return QVector3D(_scaleX, _scaleY, _scaleZ);
}

void MeshInstanceState::setScaling(const QVector3D& scale,
    const std::vector<float>& points, const std::vector<float>& normals,
    const std::vector<float>& tangents, const std::vector<float>& bitangents,
    const std::vector<unsigned int>& indices)
{
    _scaleX = scale.x(); _scaleY = scale.y(); _scaleZ = scale.z();
    rebuildAbsoluteTransformation();
    updateRuntimeBounds(points, normals, tangents, bitangents, indices);
}

void MeshInstanceState::resetTransformations(
    const std::vector<float>& points, const std::vector<float>& normals,
    const std::vector<float>& tangents, const std::vector<float>& bitangents,
    const std::vector<unsigned int>& indices)
{
    _transX = _transY = _transZ = 0.f;
    _rotateX = _rotateY = _rotateZ = 0.f;
    _scaleX = _scaleY = _scaleZ = 1.f;
    _rotationQuat = QQuaternion();
    rebuildAbsoluteTransformation();
    updateRuntimeBounds(points, normals, tangents, bitangents, indices);
}

// Fast TRS setters
void MeshInstanceState::setTranslationFast(const QVector3D& trans)
{
    _transX = trans.x(); _transY = trans.y(); _transZ = trans.z();
    rebuildAbsoluteTransformation();
    fastUpdateWorldBounds();
}

void MeshInstanceState::setRotationFast(const QVector3D& rota)
{
    _rotateX = rota.x(); _rotateY = rota.y(); _rotateZ = rota.z();
    _rotationQuat = instanceEulerToQuaternion(rota);
    rebuildAbsoluteTransformation();
    fastUpdateWorldBounds();
}

void MeshInstanceState::setRotationQuaternionFast(const QQuaternion& quat, const QVector3D& displayEuler)
{
    _rotationQuat = quat.normalized();
    _rotateX = displayEuler.x(); _rotateY = displayEuler.y(); _rotateZ = displayEuler.z();
    rebuildAbsoluteTransformation();
    fastUpdateWorldBounds();
}

void MeshInstanceState::setScalingFast(const QVector3D& scale)
{
    _scaleX = scale.x(); _scaleY = scale.y(); _scaleZ = scale.z();
    rebuildAbsoluteTransformation();
    fastUpdateWorldBounds();
}

// ---------------------------------------------------------------------------
// Exploded-view TRS setters
// ---------------------------------------------------------------------------
QVector3D MeshInstanceState::getExplodedViewTranslation() const
{
    return QVector3D(_explodedViewTransX, _explodedViewTransY, _explodedViewTransZ);
}

void MeshInstanceState::setExplodedViewTranslation(const QVector3D& trans,
    const std::vector<float>& points, const std::vector<float>& normals,
    const std::vector<float>& tangents, const std::vector<float>& bitangents,
    const std::vector<unsigned int>& indices)
{
    _explodedViewTransX = trans.x(); _explodedViewTransY = trans.y(); _explodedViewTransZ = trans.z();
    rebuildExplodedViewTransformation();
    updateRuntimeBounds(points, normals, tangents, bitangents, indices);
}

QVector3D MeshInstanceState::getExplodedViewRotation() const
{
    return QVector3D(_explodedViewRotateX, _explodedViewRotateY, _explodedViewRotateZ);
}

void MeshInstanceState::setExplodedViewRotation(const QVector3D& rota,
    const std::vector<float>& points, const std::vector<float>& normals,
    const std::vector<float>& tangents, const std::vector<float>& bitangents,
    const std::vector<unsigned int>& indices)
{
    _explodedViewRotateX = rota.x(); _explodedViewRotateY = rota.y(); _explodedViewRotateZ = rota.z();
    _explodedViewRotationQuat = instanceEulerToQuaternion(rota);
    rebuildExplodedViewTransformation();
    updateRuntimeBounds(points, normals, tangents, bitangents, indices);
}

QQuaternion MeshInstanceState::getExplodedViewRotationQuaternion() const
{
    return _explodedViewRotationQuat;
}

void MeshInstanceState::setExplodedViewRotationQuaternion(const QQuaternion& quat,
    const QVector3D& displayEuler,
    const std::vector<float>& points, const std::vector<float>& normals,
    const std::vector<float>& tangents, const std::vector<float>& bitangents,
    const std::vector<unsigned int>& indices)
{
    _explodedViewRotationQuat = quat.normalized();
    _explodedViewRotateX = displayEuler.x(); _explodedViewRotateY = displayEuler.y(); _explodedViewRotateZ = displayEuler.z();
    rebuildExplodedViewTransformation();
    updateRuntimeBounds(points, normals, tangents, bitangents, indices);
}

QVector3D MeshInstanceState::getExplodedViewScaling() const
{
    return QVector3D(_explodedViewScaleX, _explodedViewScaleY, _explodedViewScaleZ);
}

void MeshInstanceState::setExplodedViewScaling(const QVector3D& scale,
    const std::vector<float>& points, const std::vector<float>& normals,
    const std::vector<float>& tangents, const std::vector<float>& bitangents,
    const std::vector<unsigned int>& indices)
{
    _explodedViewScaleX = scale.x(); _explodedViewScaleY = scale.y(); _explodedViewScaleZ = scale.z();
    rebuildExplodedViewTransformation();
    updateRuntimeBounds(points, normals, tangents, bitangents, indices);
}

void MeshInstanceState::resetExplodedViewTransformations(
    const std::vector<float>& points, const std::vector<float>& normals,
    const std::vector<float>& tangents, const std::vector<float>& bitangents,
    const std::vector<unsigned int>& indices)
{
    _explodedViewTransX = _explodedViewTransY = _explodedViewTransZ = 0.f;
    _explodedViewRotateX = _explodedViewRotateY = _explodedViewRotateZ = 0.f;
    _explodedViewScaleX = _explodedViewScaleY = _explodedViewScaleZ = 1.f;
    _explodedViewRotationQuat = QQuaternion(1.0f, 0.0f, 0.0f, 0.0f);
    rebuildExplodedViewTransformation();
    updateRuntimeBounds(points, normals, tangents, bitangents, indices);
}

// Fast exploded-view TRS setters
void MeshInstanceState::setExplodedViewTranslationFast(const QVector3D& trans)
{
    _explodedViewTransX = trans.x(); _explodedViewTransY = trans.y(); _explodedViewTransZ = trans.z();
    rebuildExplodedViewTransformation();
    fastUpdateWorldBounds();
}

void MeshInstanceState::setExplodedViewRotationFast(const QVector3D& rota)
{
    _explodedViewRotateX = rota.x(); _explodedViewRotateY = rota.y(); _explodedViewRotateZ = rota.z();
    _explodedViewRotationQuat = instanceEulerToQuaternion(rota);
    rebuildExplodedViewTransformation();
    fastUpdateWorldBounds();
}

void MeshInstanceState::setExplodedViewRotationQuaternionFast(const QQuaternion& quat,
    const QVector3D& displayEuler)
{
    _explodedViewRotationQuat = quat.normalized();
    _explodedViewRotateX = displayEuler.x(); _explodedViewRotateY = displayEuler.y(); _explodedViewRotateZ = displayEuler.z();
    rebuildExplodedViewTransformation();
    fastUpdateWorldBounds();
}

void MeshInstanceState::setExplodedViewScalingFast(const QVector3D& scale)
{
    _explodedViewScaleX = scale.x(); _explodedViewScaleY = scale.y(); _explodedViewScaleZ = scale.z();
    rebuildExplodedViewTransformation();
    fastUpdateWorldBounds();
}

// ---------------------------------------------------------------------------
// Scene render transform
// ---------------------------------------------------------------------------
void MeshInstanceState::setSceneRenderTransform(const QMatrix4x4& trsf,
    const std::vector<float>& points, const std::vector<float>& normals,
    const std::vector<float>& tangents, const std::vector<float>& bitangents,
    const std::vector<unsigned int>& indices)
{
    _sceneRenderTransform = trsf;
    invalidateCombinedRenderTransformCache();
    updateRuntimeBounds(points, normals, tangents, bitangents, indices);
}

void MeshInstanceState::setSceneRenderTransformFast(const QMatrix4x4& trsf)
{
    _sceneRenderTransform = trsf;
    invalidateCombinedRenderTransformCache();
    if (!_localBoundingBox.getCorners().empty())
        fastUpdateWorldBounds();
}

// ---------------------------------------------------------------------------
// Explosion offset
// ---------------------------------------------------------------------------
void MeshInstanceState::setExplosionOffset(const QVector3D& offset)
{
    _explosionOffset = offset;
    invalidateCombinedRenderTransformCache();
}

// ---------------------------------------------------------------------------
// Bounds accessors
// ---------------------------------------------------------------------------
BoundingSphere MeshInstanceState::getBoundingSphere() const
{
    if (_explosionOffset.isNull())
        return _boundingSphere;
    BoundingSphere s = _boundingSphere;
    s.setCenter(_boundingSphere.getCenter() + _explosionOffset);
    return s;
}

QVector3D MeshInstanceState::getStableTransformCenter() const
{
    const Point localCenter = _localBoundingBox.center();
    const QVector3D center(
        static_cast<float>(localCenter.getX()),
        static_cast<float>(localCenter.getY()),
        static_cast<float>(localCenter.getZ()));
    return combinedRenderTransform().map(center);
}

float MeshInstanceState::getStableTransformRadius(const std::vector<float>& points) const
{
    const Point localCenterPoint = _localBoundingBox.center();
    const QVector3D localCenter(
        static_cast<float>(localCenterPoint.getX()),
        static_cast<float>(localCenterPoint.getY()),
        static_cast<float>(localCenterPoint.getZ()));

    float localRadius = 0.0f;
    for (size_t i = 0; i < points.size(); i += 3)
    {
        const QVector3D p(points[i], points[i + 1], points[i + 2]);
        localRadius = std::max(localRadius, (p - localCenter).length());
    }

    const QMatrix4x4 combined = combinedRenderTransform();
    const QVector3D col0(combined(0, 0), combined(1, 0), combined(2, 0));
    const QVector3D col1(combined(0, 1), combined(1, 1), combined(2, 1));
    const QVector3D col2(combined(0, 2), combined(1, 2), combined(2, 2));
    const float maxScale = std::max(col0.length(), std::max(col1.length(), col2.length()));

    return localRadius * maxScale;
}

QRect MeshInstanceState::projectedRect(const QMatrix4x4& modelView,
    const QMatrix4x4& projection,
    const QRect& viewport,
    const QRect& window) const
{
    float xMin = std::numeric_limits<float>::max();
    float xMax = std::numeric_limits<float>::lowest();
    float yMin = std::numeric_limits<float>::max();
    float yMax = std::numeric_limits<float>::lowest();

    for (size_t i = 0; i < _trsfPoints.size(); i += 3)
    {
        const QVector3D point(_trsfPoints[i], _trsfPoints[i + 1], _trsfPoints[i + 2]);
        const QVector3D projPoint = point.project(modelView, projection, viewport);
        xMin = std::min(xMin, projPoint.x());
        xMax = std::max(xMax, projPoint.x());
        yMin = std::min(yMin, projPoint.y());
        yMax = std::max(yMax, projPoint.y());
    }
    return QRect(static_cast<int>(xMin),
                 static_cast<int>(window.height() - yMax),
                 static_cast<int>(xMax - xMin),
                 static_cast<int>(yMax - yMin));
}

// ---------------------------------------------------------------------------
// Ray intersection
// ---------------------------------------------------------------------------
bool MeshInstanceState::intersectsWithRay(const QVector3D& rayPos,
    const QVector3D& rayDir,
    const std::vector<unsigned int>& indices,
    QVector3D& outIntersectionPoint)
{
    int triangleIndex = -1;
    QVector3D barycentric;
    return intersectsWithRayDetailed(
        rayPos, rayDir, indices, outIntersectionPoint, triangleIndex, barycentric);
}

bool MeshInstanceState::intersectsWithRayDetailed(const QVector3D& rayPos,
    const QVector3D& rayDir,
    const std::vector<unsigned int>& indices,
    QVector3D& outIntersectionPoint,
    int& outTriangleIndex,
    QVector3D& outBarycentric)
{
    if (!_buildPickingTriangles)
        return false;

    // Bring the ray into non-exploded space for triangle testing. The
    // transformed point cache contains base world positions without the
    // separately applied explosion offset.
    const QVector3D adjustedRayPos = _explosionOffset.isNull()
        ? rayPos : rayPos - _explosionOffset;

    float closestDistance = std::numeric_limits<float>::max();
    bool  found            = false;
    QVector3D bestBarycentric;
    int bestIndex = -1;

    for (size_t i = 0; i + 2 < indices.size(); i += 3)
    {
        QVector3D v0, v1, v2;
        if (!indexedTriangle(_trsfPoints, indices, i, v0, v1, v2))
            continue;

        float distance = 0.0f;
        QVector3D barycentric;
        if (intersectTriangle(adjustedRayPos, rayDir, v0, v1, v2, distance, barycentric)
            && distance < closestDistance)
        {
            closestDistance = distance;
            bestBarycentric = barycentric;
            bestIndex = static_cast<int>(i / 3);
            found = true;
        }
    }

    if (!found)
        return false;

    outIntersectionPoint = adjustedRayPos + rayDir * closestDistance + _explosionOffset;
    outTriangleIndex = bestIndex;
    outBarycentric = bestBarycentric;
    return true;
}
