#include "LightGizmoDragController.h"
#include "TransformGizmoDragController.h"
#include "ViewportInteractionController.h"
#include "Camera.h"
#include <QCoreApplication>
#include <QMatrix4x4>
#include <QQuaternion>
#include <QVector2D>
#include <algorithm>
#include <cmath>

LightGizmoDragController::LightGizmoDragController(ITransformGizmoHost& transformHost, ILightGizmoHost& lightHost)
	: _transform(transformHost), _light(lightHost)
{
}

bool LightGizmoDragController::isRotation(TransformGizmo::Handle handle)
{
	return handle == TransformGizmo::Handle::RotateXY || handle == TransformGizmo::Handle::RotateYZ || handle == TransformGizmo::Handle::RotateZX;
}

bool LightGizmoDragController::begin(TransformGizmo::Handle handle, const QPoint& pixel)
{
	GltfLightEntry entry;
	if (!_light.lightSelected(entry))
		return false;

	QVector3D axis;
	bool rotating = false;
	switch (handle)
	{
	case TransformGizmo::Handle::TranslateX: axis = QVector3D(1.0f, 0.0f, 0.0f); break;
	case TransformGizmo::Handle::TranslateY: axis = QVector3D(0.0f, 1.0f, 0.0f); break;
	case TransformGizmo::Handle::TranslateZ: axis = QVector3D(0.0f, 0.0f, 1.0f); break;
	case TransformGizmo::Handle::RotateXY:   axis = QVector3D(0.0f, 0.0f, 1.0f); rotating = true; break;
	case TransformGizmo::Handle::RotateYZ:   axis = QVector3D(1.0f, 0.0f, 0.0f); rotating = true; break;
	case TransformGizmo::Handle::RotateZX:   axis = QVector3D(0.0f, 1.0f, 0.0f); rotating = true; break;
	default:
		return false;
	}

	const QVector3D pivot = _light.lightFixturePosition(entry.gpuLight);
	QVector3D startVector;
	if (rotating)
	{
		// The aim turns by the angle the cursor sweeps around the pivot, measured in the plane of the handle's arc.
		const QRect viewport = _transform.gizmoViewportAt(pixel);
		const Camera* camera = _transform.gizmoCameraAt(pixel);
		if (!camera)
			return false;
		QVector3D rayOrigin, rayDir, hitPoint;
		if (!ViewportInteractionController::convertPixelToRay(pixel, viewport, _transform.gizmoViewportHeight(), camera->getViewMatrix(), camera->getProjectionMatrix(), rayOrigin, rayDir)
			|| !ViewportInteractionController::intersectRayPlane(rayOrigin, rayDir, pivot, axis, hitPoint))
			return false;
		startVector = hitPoint - pivot;
		if (startVector.lengthSquared() <= 1.0e-8f)
			return false;
		startVector.normalize();
	}

	_handle = handle;
	_startPixel = pixel;
	_axis = axis;
	_pivot = pivot;
	_dragScale = std::max(_light.lightSceneRadius() * 0.9f, 0.01f);
	_startVector = startVector;
	_startEntry = entry;
	_currentEntry = entry;
	_active = true;
	return true;
}

void LightGizmoDragController::update(const QPoint& pixel)
{
	if (!_active || !_transform.hasDocument())
		return;

	const QRect viewport = _transform.gizmoViewportAt(pixel);
	const Camera* camera = _transform.gizmoCameraAt(pixel);
	if (!camera)
		return;

	GltfLightEntry entry = _startEntry;
	if (!isRotation(_handle))
	{
		// The same mapping the mesh gizmo uses: mouse motion along the axis' on-screen direction, scaled to world distance.
		const QMatrix4x4 viewMatrix = camera->getViewMatrix();
		const QMatrix4x4 projectionMatrix = camera->getProjectionMatrix();
		const QVector3D pivotScreen3 = _pivot.project(viewMatrix, projectionMatrix, viewport);
		const QVector3D axisEndScreen3 = (_pivot + _axis * _dragScale).project(viewMatrix, projectionMatrix, viewport);
		const QVector2D axisScreen = QVector2D(axisEndScreen3.x(), axisEndScreen3.y()) - QVector2D(pivotScreen3.x(), pivotScreen3.y());
		const float axisScreenLength = axisScreen.length();
		if (axisScreenLength <= 1.0e-4f)
			return;
		const QVector2D mouseDelta(pixel.x() - _startPixel.x(), _startPixel.y() - pixel.y());
		const float projectedPixels = QVector2D::dotProduct(mouseDelta, axisScreen / axisScreenLength);
		const float worldDistance = (projectedPixels / axisScreenLength) * _dragScale;
		const QVector3D moved = QVector3D(entry.gpuLight.position.x, entry.gpuLight.position.y, entry.gpuLight.position.z) + _axis * worldDistance;
		entry.gpuLight.position = glm::vec3(moved.x(), moved.y(), moved.z());
	}
	else
	{
		QVector3D rayOrigin, rayDir, hitPoint;
		if (!ViewportInteractionController::convertPixelToRay(pixel, viewport, _transform.gizmoViewportHeight(), camera->getViewMatrix(), camera->getProjectionMatrix(), rayOrigin, rayDir)
			|| !ViewportInteractionController::intersectRayPlane(rayOrigin, rayDir, _pivot, _axis, hitPoint))
			return;
		QVector3D current = hitPoint - _pivot;
		if (current.lengthSquared() <= 1.0e-8f)
			return;
		current.normalize();
		const QVector3D crossVec = QVector3D::crossProduct(_startVector, current);
		const float angleDegrees = qRadiansToDegrees(std::atan2(QVector3D::dotProduct(_axis, crossVec), QVector3D::dotProduct(_startVector, current)));
		const QVector3D startDir(entry.gpuLight.direction.x, entry.gpuLight.direction.y, entry.gpuLight.direction.z);
		const QVector3D turned = QQuaternion::fromAxisAndAngle(_axis, angleDegrees).rotatedVector(startDir).normalized();
		entry.gpuLight.direction = glm::vec3(turned.x(), turned.y(), turned.z());
	}

	_currentEntry = entry;
	// Shown live without an undo step each mouse move; one command is pushed when the drag ends.
	_light.lightApply(entry);
}

void LightGizmoDragController::finish(bool commit)
{
	if (!_active)
		return;
	const bool rotating = isRotation(_handle);
	const GltfLightEntry start = _startEntry;
	const GltfLightEntry current = _currentEntry;
	_active = false;
	_handle = TransformGizmo::Handle::None;
	_light.lightClearGizmoInteraction();
	if (!_transform.hasDocument())
		return;

	const GPULight& a = start.gpuLight;
	const GPULight& b = current.gpuLight;
	const bool changed = rotating
		? (QVector3D(a.direction.x, a.direction.y, a.direction.z) - QVector3D(b.direction.x, b.direction.y, b.direction.z)).lengthSquared() > 1.0e-10f
		: (QVector3D(a.position.x, a.position.y, a.position.z) - QVector3D(b.position.x, b.position.y, b.position.z)).lengthSquared() > 1.0e-10f;

	if (!commit || !changed)
	{
		// Cancelled or not moved: put the light back exactly as it was.
		_light.lightApply(start);
		return;
	}

	_light.lightPushEdit(rotating, start, current,
		rotating ? QCoreApplication::translate("ViewportWidget", "Aim Light") : QCoreApplication::translate("ViewportWidget", "Move Light"));
}