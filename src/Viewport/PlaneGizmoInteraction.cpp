#include "PlaneGizmoInteraction.h"
#include "MeasurementFormat.h"
#include "PlaneGizmo.h"
#include <QGuiApplication>
#include <QVector2D>
#include <algorithm>
#include <cmath>
#include <limits>

PlaneGizmo* PlaneGizmoInteraction::closestHit(const Gizmos& gizmos, const QVector3D& rayOrigin, const QVector3D& rayDirection)
{
	PlaneGizmo* closest = nullptr;
	float closestDistance = std::numeric_limits<float>::max();
	for (PlaneGizmo* gizmo : gizmos)
	{
		float distance = 0.0f;
		if (gizmo && gizmo->isVisible() && gizmo->hitTestRay(rayOrigin, rayDirection, distance) && distance < closestDistance)
		{
			closestDistance = distance;
			closest = gizmo;
		}
	}
	return closest;
}

bool PlaneGizmoInteraction::anyVisible(const Gizmos& gizmos)
{
	return std::any_of(gizmos.begin(), gizmos.end(), [](PlaneGizmo* g) { return g && g->isVisible(); });
}

bool PlaneGizmoInteraction::beginDrag(PlaneGizmo* gizmo, const QPoint& pixel)
{
	if (!gizmo)
		return false;
	_active = gizmo;
	_startPixel = pixel;
	_startPosition = gizmo->position();
	gizmo->setDragging(true);
	if (gizmo->onDragStarted)
		gizmo->onDragStarted();
	return true;
}

bool PlaneGizmoInteraction::drag(const QPoint& pixel, const QMatrix4x4& view, const QMatrix4x4& projection, const QRect& viewport)
{
	if (!_active)
		return false;

	// Screen-space axis projection: project a pivot and a second point one drag scale further along the gizmo's own fixed axis, measure the
	// mouse movement as a scalar dot product along that projected 2D line and convert back to world units by the same projection ratio. The
	// pivot is the gizmo's actual centre (not just axisDirection() * position()) so a bounding-box face whose centre sits away from the
	// origin on its other two axes still projects correctly.
	const QVector3D axisDir = _active->axisDirection();
	const QVector3D pivotWorld = _active->worldCenter();
	const float dragScale = std::max(_active->dragScaleReference(), 1.0e-3f);
	const QVector3D axisEndWorld = pivotWorld + axisDir * dragScale;

	const QVector3D pivotScreen3 = pivotWorld.project(view, projection, viewport);
	const QVector3D axisEndScreen3 = axisEndWorld.project(view, projection, viewport);

	const QVector2D pivotScreen(pivotScreen3.x(), pivotScreen3.y());
	const QVector2D axisScreen = QVector2D(axisEndScreen3.x(), axisEndScreen3.y()) - pivotScreen;
	const float axisScreenLength = axisScreen.length();
	if (axisScreenLength <= 1.0e-4f)
		return false;

	const QVector2D axisScreenDir = axisScreen / axisScreenLength;
	const QVector2D mouseDelta = QVector2D(pixel.x() - _startPixel.x(), _startPixel.y() - pixel.y());
	const float projectedPixels = QVector2D::dotProduct(mouseDelta, axisScreenDir);
	const float worldDistance = (projectedPixels / axisScreenLength) * dragScale;

	float newPosition = _startPosition + worldDistance;

	// Shift snaps to exactly 0 (a quick re-centre) when already close, otherwise rounds to a fixed, scene-scale-independent precision.
	if (QGuiApplication::queryKeyboardModifiers() & Qt::ShiftModifier)
	{
		constexpr float kSnapZeroTolerance = 0.05f;
		constexpr float kSnapPrecision = 0.1f;
		if (std::abs(newPosition) <= kSnapZeroTolerance)
			newPosition = 0.0f;
		else
			newPosition = std::round(newPosition / kSnapPrecision) * kSnapPrecision;
	}

	if (_active->onDragged)
		_active->onDragged(newPosition);

	// The exact value just set, so the user need not look away to the spin box.
	const QString axisLetter = _active->axis() == PlaneGizmo::Axis::X ? QStringLiteral("X")
		: _active->axis() == PlaneGizmo::Axis::Y ? QStringLiteral("Y") : QStringLiteral("Z");
	_readoutText = QStringLiteral("%1: %2").arg(axisLetter).arg(MeasurementFormat::number(newPosition));
	_readoutPixel = pixel;
	return true;
}

void PlaneGizmoInteraction::finishDrag()
{
	if (_active)
	{
		_active->setDragging(false);
		if (_active->onDragFinished)
			_active->onDragFinished();
	}
	_active = nullptr;
}

bool PlaneGizmoInteraction::setHovered(PlaneGizmo* gizmo)
{
	if (gizmo == _hovered)
		return false;
	if (_hovered)
		_hovered->setHovered(false);
	if (gizmo)
		gizmo->setHovered(true);
	_hovered = gizmo;
	return true;
}