#include "TransformGizmoDragController.h"
#include "ExplodedViewRuntimeController.h"
#include "ViewportInteractionController.h"
#include "TransformCommand.h"
#include "MeshMathUtils.h"
#include "BoundingSphere.h"
#include "SceneMesh.h"
#include "Camera.h"
#include <QCoreApplication>
#include <QMatrix4x4>
#include <QQuaternion>
#include <QVector2D>
#include <algorithm>
#include <cmath>

namespace
{
	// Same translation context as the viewport's own strings, so the existing catalogs keep working.
	QString tr(const char* text) { return QCoreApplication::translate("ViewportWidget", text); }
}

TransformGizmoDragController::TransformGizmoDragController(ITransformGizmoHost& host, ViewportInteractionController& view,
	ExplodedViewRuntimeController& exploded)
	: _host(host), _view(view), _exploded(exploded)
{
}

bool TransformGizmoDragController::begin(TransformGizmo::Handle handle, const QPoint& pixel)
{
	switch (handle)
	{
	case TransformGizmo::Handle::TranslateX:
	case TransformGizmo::Handle::TranslateY:
	case TransformGizmo::Handle::TranslateZ:
		return beginTranslation(handle, pixel);
	case TransformGizmo::Handle::UniformScale:
		return beginScale(handle, pixel, true);
	case TransformGizmo::Handle::ScaleX:
	case TransformGizmo::Handle::ScaleY:
	case TransformGizmo::Handle::ScaleZ:
		return beginScale(handle, pixel, false);
	case TransformGizmo::Handle::RotateXY:
	case TransformGizmo::Handle::RotateYZ:
	case TransformGizmo::Handle::RotateZX:
		return beginRotation(handle, pixel);
	default:
		return false;
	}
}

void TransformGizmoDragController::beginAxisDrag(const QPoint& pixel, const QVector3D& axis)
{
	_view.setTransformGizmoDragStartPixel(pixel);
	_view.setTransformGizmoDragAxis(axis);
	const BoundingSphere selectionSphere = _host.gizmoSelectionSphere();
	_view.setTransformGizmoStartPivot(selectionSphere.getCenter());
	const float selectionRadius = selectionSphere.getRadius() > 0.0f ? selectionSphere.getRadius() : _view.boundingSphere().getRadius();
	_view.setTransformGizmoDragScale((std::max)(selectionRadius * 0.9f, 0.01f));
	_view.resetTransformGizmoDragSession();
}

void TransformGizmoDragController::captureStartStates(bool exploded)
{
	for (int id : _host.gizmoSelectionIds())
	{
		if (id < 0 || id >= _host.gizmoMeshCount())
			continue;

		if (SceneMesh* mesh = _host.gizmoMeshAt(id))
		{
			_view.transformGizmoStartStates()[id] = exploded
				? ExplodedViewRuntimeController::explodedViewTransformState(mesh)
				: TransformState(mesh->getTranslation(), mesh->getRotation(), mesh->getScaling(), mesh->getRotationQuaternion());
			_view.transformGizmoStartCenters()[id] = mesh->getBoundingSphere().getCenter();
			_view.transformGizmoStartMatrices()[id] = exploded
				? ExplodedViewRuntimeController::explodedViewTransformMatrix(mesh)
				: mesh->getTransformation();
		}
	}
}

bool TransformGizmoDragController::projectedMouseMovement(const QPoint& pixel, float& projectedPixels, float& axisScreenLength)
{
	const QRect viewport = _host.gizmoViewportAt(pixel);
	const Camera* camera = _host.gizmoCameraAt(pixel);
	if (!camera)
		return false;

	const QMatrix4x4 viewMatrix = camera->getViewMatrix();
	const QMatrix4x4 projectionMatrix = camera->getProjectionMatrix();
	const QVector3D pivotScreen3 = _view.transformGizmoStartPivot().project(viewMatrix, projectionMatrix, viewport);
	const QVector3D axisEndWorld = _view.transformGizmoStartPivot() + (_view.transformGizmoDragAxis() * _view.transformGizmoDragScale());
	const QVector3D axisEndScreen3 = axisEndWorld.project(viewMatrix, projectionMatrix, viewport);

	const QVector2D pivotScreen(pivotScreen3.x(), pivotScreen3.y());
	const QVector2D axisScreen = QVector2D(axisEndScreen3.x(), axisEndScreen3.y()) - pivotScreen;
	axisScreenLength = axisScreen.length();
	if (axisScreenLength <= 1.0e-4f)
		return false;

	const QVector2D axisScreenDir = axisScreen / axisScreenLength;
	const QVector2D mouseDelta = QVector2D(pixel.x() - _view.transformGizmoDragStartPixel().x(), _view.transformGizmoDragStartPixel().y() - pixel.y());
	projectedPixels = QVector2D::dotProduct(mouseDelta, axisScreenDir);
	return true;
}

void TransformGizmoDragController::collectStates(bool exploded, QMap<QUuid, TransformState>& before, QMap<QUuid, TransformState>& after)
{
	for (auto it = _view.transformGizmoStartStates().begin(); it != _view.transformGizmoStartStates().end(); ++it)
	{
		const int id = it.key();
		if (id < 0 || id >= _host.gizmoMeshCount())
			continue;

		SceneMesh* mesh = _host.gizmoMeshAt(id);
		if (!mesh)
			continue;

		const QUuid uuid = _host.gizmoMeshUuid(id);
		if (uuid.isNull())
			continue;

		before.insert(uuid, it.value());
		after.insert(uuid, exploded
			? ExplodedViewRuntimeController::explodedViewTransformState(mesh)
			: TransformState(mesh->getTranslation(), mesh->getRotation(), mesh->getScaling(), mesh->getRotationQuaternion()));
	}
}

void TransformGizmoDragController::restoreStartStates(bool exploded)
{
	for (auto it = _view.transformGizmoStartStates().begin(); it != _view.transformGizmoStartStates().end(); ++it)
	{
		const int id = it.key();
		if (id < 0 || id >= _host.gizmoMeshCount())
			continue;

		if (SceneMesh* mesh = _host.gizmoMeshAt(id))
		{
			const TransformState& startState = it.value();
			if (exploded)
				ExplodedViewRuntimeController::applyExplodedViewTransformState(mesh, startState, false);
			else
			{
				mesh->setTranslation(startState.translation);
				if (startState.hasExactRotation)
					mesh->setRotationQuaternion(startState.rotationQuat, startState.rotation);
				else
					mesh->setRotation(startState.rotation);
				mesh->setScaling(startState.scale);
			}
		}
	}
	_host.gizmoRedraw();
}

// --- translation -------------------------------------------------------------------------------------------------------------------

bool TransformGizmoDragController::beginTranslation(TransformGizmo::Handle handle, const QPoint& pixel)
{
	if (!_view.transformGizmoRequested() || !_host.hasGizmo() || !_host.hasDocument())
		return false;

	QVector3D axis;
	switch (handle)
	{
	case TransformGizmo::Handle::TranslateX: axis = QVector3D(1.0f, 0.0f, 0.0f); break;
	case TransformGizmo::Handle::TranslateY: axis = QVector3D(0.0f, 1.0f, 0.0f); break;
	case TransformGizmo::Handle::TranslateZ: axis = QVector3D(0.0f, 0.0f, 1.0f); break;
	default: return false;
	}

	_view.setTransformGizmoMode(true, false, false, false);
	beginAxisDrag(pixel, axis);
	if (_exploded.isManualPlacementActive())
		_exploded.setManualDragStartTranslationDelta(_exploded.manualSessionTranslationDelta());
	captureStartStates(_exploded.isManualPlacementActive());
	_host.gizmoShowTranslation(QVector3D(0.0f, 0.0f, 0.0f));
	return !_view.transformGizmoStartStates().isEmpty();
}

void TransformGizmoDragController::updateTranslation(const QPoint& pixel)
{
	if (!_view.transformGizmoTranslating() || !_host.hasDocument() || _view.transformGizmoStartStates().isEmpty())
		return;

	float projectedPixels = 0.0f, axisScreenLength = 0.0f;
	if (!projectedMouseMovement(pixel, projectedPixels, axisScreenLength))
		return;
	const float worldDistance = (projectedPixels / axisScreenLength) * _view.transformGizmoDragScale();
	_view.setTransformGizmoCurrentTranslationDelta(_view.transformGizmoDragAxis() * worldDistance);

	for (auto it = _view.transformGizmoStartStates().begin(); it != _view.transformGizmoStartStates().end(); ++it)
	{
		const int id = it.key();
		if (id < 0 || id >= _host.gizmoMeshCount())
			continue;

		if (SceneMesh* mesh = _host.gizmoMeshAt(id))
		{
			const TransformState& startState = it.value();
			// Use fast setters during drag - only updates AABB from 8 corners (O(1))
			// instead of re-transforming all vertices (O(N)) for each mouse event.
			if (_exploded.isManualPlacementActive())
			{
				mesh->setExplodedViewTranslationFast(startState.translation + _view.transformGizmoCurrentTranslationDelta());
				if (startState.hasExactRotation)
					mesh->setExplodedViewRotationQuaternionFast(startState.rotationQuat, startState.rotation);
				else
					mesh->setExplodedViewRotationFast(startState.rotation);
				mesh->setExplodedViewScalingFast(startState.scale);
			}
			else
			{
				mesh->setTranslationFast(startState.translation + _view.transformGizmoCurrentTranslationDelta());
				mesh->setRotationFast(startState.rotation);
				mesh->setScalingFast(startState.scale);
			}
		}
	}

	_host.gizmoShowTranslation(_view.transformGizmoCurrentTranslationDelta());
	if (_exploded.isManualPlacementActive())
	{
		_exploded.setManualSessionTranslationDelta(_exploded.manualDragStartTranslationDelta() + _view.transformGizmoCurrentTranslationDelta());
		_host.gizmoManualPlacementChanged();
	}

	_host.gizmoInvalidateShadows();
	_host.gizmoRedraw();
}

void TransformGizmoDragController::finishTranslation(bool commit)
{
	if (!_view.transformGizmoTranslating())
		return;

	_view.setTransformGizmoTranslating(false);

	if (!_host.hasDocument() || _view.transformGizmoStartStates().isEmpty())
		return;

	QMap<QUuid, TransformState> before, after;
	collectStates(_exploded.isManualPlacementActive(), before, after);
	const bool moved = _view.transformGizmoCurrentTranslationDelta().lengthSquared() > 1.0e-8f;

	if (_exploded.isManualPlacementActive())
	{
		if (commit && moved && !before.isEmpty())
			_host.gizmoPushTransform(before, after, tr("Translate Exploded Placement"), true);
		else if (!commit)
			_exploded.setManualSessionTranslationDelta(_exploded.manualDragStartTranslationDelta());
		_host.gizmoManualPlacementChanged();
		_host.gizmoRedraw();
	}
	else if (commit && moved && !before.isEmpty())
		_host.gizmoPushTransform(before, after, tr("Translate Selection"), false);
	else
		restoreStartStates(false);

	_view.resetTransformGizmoDragSession();
	_host.gizmoTransformValuesChanged();
}

// --- scale -------------------------------------------------------------------------------------------------------------------------

bool TransformGizmoDragController::beginScale(TransformGizmo::Handle handle, const QPoint& pixel, bool uniformScale)
{
	if (!_view.transformGizmoRequested() || !_host.hasGizmo() || !_host.hasDocument())
		return false;
	if (_exploded.isManualPlacementActive())
		return false;

	QVector3D axis;
	switch (handle)
	{
	case TransformGizmo::Handle::TranslateX:
	case TransformGizmo::Handle::ScaleX:
		axis = QVector3D(1.0f, 0.0f, 0.0f);
		break;
	case TransformGizmo::Handle::TranslateY:
	case TransformGizmo::Handle::ScaleY:
		axis = QVector3D(0.0f, 1.0f, 0.0f);
		break;
	case TransformGizmo::Handle::TranslateZ:
	case TransformGizmo::Handle::ScaleZ:
		axis = QVector3D(0.0f, 0.0f, 1.0f);
		break;
	case TransformGizmo::Handle::UniformScale:
		axis = QVector3D(1.0f, 1.0f, 1.0f).normalized();
		break;
	default:
		return false;
	}

	_view.setTransformGizmoMode(false, true, uniformScale, false);
	beginAxisDrag(pixel, axis);
	captureStartStates(false);
	_host.gizmoShowScale(QVector3D(1.0f, 1.0f, 1.0f));
	return !_view.transformGizmoStartStates().isEmpty();
}

void TransformGizmoDragController::updateScale(const QPoint& pixel)
{
	if (!_view.transformGizmoScaling() || !_host.hasDocument() || _view.transformGizmoStartStates().isEmpty())
		return;

	float projectedPixels = 0.0f, axisScreenLength = 0.0f;
	if (!projectedMouseMovement(pixel, projectedPixels, axisScreenLength))
		return;
	const float uniformFactor = (std::max)(0.01f, 1.0f + (projectedPixels / axisScreenLength));

	if (_view.transformGizmoUniformScaling())
		_view.setTransformGizmoCurrentScaleDelta(QVector3D(uniformFactor, uniformFactor, uniformFactor));
	else if (_view.transformGizmoDragAxis().x() > 0.5f)
		_view.setTransformGizmoCurrentScaleDelta(QVector3D(uniformFactor, 1.0f, 1.0f));
	else if (_view.transformGizmoDragAxis().y() > 0.5f)
		_view.setTransformGizmoCurrentScaleDelta(QVector3D(1.0f, uniformFactor, 1.0f));
	else
		_view.setTransformGizmoCurrentScaleDelta(QVector3D(1.0f, 1.0f, uniformFactor));

	for (auto it = _view.transformGizmoStartStates().begin(); it != _view.transformGizmoStartStates().end(); ++it)
	{
		const int id = it.key();
		if (id < 0 || id >= _host.gizmoMeshCount())
			continue;

		if (SceneMesh* mesh = _host.gizmoMeshAt(id))
		{
			const TransformState& startState = it.value();
			const QVector3D pivot = _view.transformGizmoStartPivot();
			QVector3D scaledTranslation = startState.translation;
			QVector3D scaledScale = startState.scale;

			if (_view.transformGizmoUniformScaling())
			{
				scaledTranslation = pivot + (startState.translation - pivot) * uniformFactor;
				scaledScale = startState.scale * uniformFactor;
			}
			else if (_view.transformGizmoDragAxis().x() > 0.5f)
			{
				scaledTranslation.setX(pivot.x() + (startState.translation.x() - pivot.x()) * uniformFactor);
				scaledScale.setX(startState.scale.x() * uniformFactor);
			}
			else if (_view.transformGizmoDragAxis().y() > 0.5f)
			{
				scaledTranslation.setY(pivot.y() + (startState.translation.y() - pivot.y()) * uniformFactor);
				scaledScale.setY(startState.scale.y() * uniformFactor);
			}
			else
			{
				scaledTranslation.setZ(pivot.z() + (startState.translation.z() - pivot.z()) * uniformFactor);
				scaledScale.setZ(startState.scale.z() * uniformFactor);
			}

			mesh->setTranslationFast(scaledTranslation);
			if (startState.hasExactRotation)
				mesh->setRotationQuaternionFast(startState.rotationQuat, startState.rotation);
			else
				mesh->setRotationFast(startState.rotation);
			mesh->setScalingFast(scaledScale);
		}
	}

	_host.gizmoShowScale(_view.transformGizmoCurrentScaleDelta());
	_host.gizmoInvalidateShadows();
	_host.gizmoRedraw();
}

void TransformGizmoDragController::finishScale(bool commit)
{
	if (!_view.transformGizmoScaling())
		return;

	_view.setTransformGizmoScaling(false);
	_view.setTransformGizmoUniformScaling(false);

	if (!_host.hasDocument() || _view.transformGizmoStartStates().isEmpty())
		return;

	QMap<QUuid, TransformState> before, after;
	collectStates(false, before, after);

	const QVector3D scaleDelta = _view.transformGizmoCurrentScaleDelta() - QVector3D(1.0f, 1.0f, 1.0f);
	const bool scaled = scaleDelta.lengthSquared() > 1.0e-8f;

	if (_exploded.isManualPlacementActive())
		_host.gizmoRedraw();
	else if (commit && scaled && !before.isEmpty())
		_host.gizmoPushTransform(before, after, tr("Scale Selection"), false);
	else
		restoreStartStates(false);

	_view.resetTransformGizmoDragSession();
	_host.gizmoTransformValuesChanged();
}

// --- rotation ----------------------------------------------------------------------------------------------------------------------

bool TransformGizmoDragController::beginRotation(TransformGizmo::Handle handle, const QPoint& pixel)
{
	if (!_view.transformGizmoRequested() || !_host.hasGizmo() || !_host.hasDocument())
		return false;

	QVector3D axis;
	switch (handle)
	{
	case TransformGizmo::Handle::RotateXY: axis = QVector3D(0.0f, 0.0f, 1.0f); break;
	case TransformGizmo::Handle::RotateYZ: axis = QVector3D(1.0f, 0.0f, 0.0f); break;
	case TransformGizmo::Handle::RotateZX: axis = QVector3D(0.0f, 1.0f, 0.0f); break;
	default: return false;
	}

	const QRect viewport = _host.gizmoViewportAt(pixel);
	const Camera* camera = _host.gizmoCameraAt(pixel);
	if (!camera)
		return false;

	QVector3D rayOrigin;
	QVector3D rayDir;
	if (!ViewportInteractionController::convertPixelToRay(pixel, viewport, _host.gizmoViewportHeight(), camera->getViewMatrix(), camera->getProjectionMatrix(), rayOrigin, rayDir))
		return false;

	const BoundingSphere selectionSphere = _host.gizmoSelectionSphere();
	const QVector3D pivot = selectionSphere.getCenter();
	QVector3D hitPoint;
	if (!ViewportInteractionController::intersectRayPlane(rayOrigin, rayDir, pivot, axis, hitPoint))
		return false;

	QVector3D startVector = hitPoint - pivot;
	if (startVector.lengthSquared() <= 1.0e-8f)
		return false;
	startVector.normalize();

	_view.setTransformGizmoMode(false, false, false, true);
	_view.setTransformGizmoDragStartPixel(pixel);
	_view.setTransformGizmoRotationPlaneNormal(axis);
	_view.setTransformGizmoRotationStartVector(startVector);
	_view.setTransformGizmoStartPivot(pivot);
	_view.resetTransformGizmoDragSession();
	if (_exploded.isManualPlacementActive())
	{
		_exploded.setManualDragStartRotationQuat(_exploded.manualSessionRotationQuat());
		_exploded.setManualDragStartRotationEuler(_exploded.manualSessionRotationEuler());
	}

	captureStartStates(false);
	_host.gizmoShowRotation(QVector3D(0.0f, 0.0f, 0.0f));
	return !_view.transformGizmoStartStates().isEmpty();
}

void TransformGizmoDragController::updateRotation(const QPoint& pixel)
{
	if (!_view.transformGizmoRotating() || !_host.hasDocument() || _view.transformGizmoStartStates().isEmpty())
		return;

	const QRect viewport = _host.gizmoViewportAt(pixel);
	const Camera* camera = _host.gizmoCameraAt(pixel);
	if (!camera)
		return;

	QVector3D rayOrigin;
	QVector3D rayDir;
	if (!ViewportInteractionController::convertPixelToRay(pixel, viewport, _host.gizmoViewportHeight(), camera->getViewMatrix(), camera->getProjectionMatrix(), rayOrigin, rayDir))
		return;

	QVector3D hitPoint;
	if (!ViewportInteractionController::intersectRayPlane(rayOrigin, rayDir, _view.transformGizmoStartPivot(), _view.transformGizmoRotationPlaneNormal(), hitPoint))
		return;

	QVector3D currentVector = hitPoint - _view.transformGizmoStartPivot();
	if (currentVector.lengthSquared() <= 1.0e-8f)
		return;
	currentVector.normalize();

	const QVector3D crossVec = QVector3D::crossProduct(_view.transformGizmoRotationStartVector(), currentVector);
	const float sinAngle = QVector3D::dotProduct(_view.transformGizmoRotationPlaneNormal(), crossVec);
	const float cosAngle = QVector3D::dotProduct(_view.transformGizmoRotationStartVector(), currentVector);
	const float angleDegrees = qRadiansToDegrees(std::atan2(sinAngle, cosAngle));

	if (_view.transformGizmoRotationPlaneNormal().x() > 0.5f)
		_view.setTransformGizmoCurrentRotationDelta(QVector3D(angleDegrees, 0.0f, 0.0f));
	else if (_view.transformGizmoRotationPlaneNormal().y() > 0.5f)
		_view.setTransformGizmoCurrentRotationDelta(QVector3D(0.0f, angleDegrees, 0.0f));
	else
		_view.setTransformGizmoCurrentRotationDelta(QVector3D(0.0f, 0.0f, angleDegrees));

	for (auto it = _view.transformGizmoStartStates().begin(); it != _view.transformGizmoStartStates().end(); ++it)
	{
		const int id = it.key();
		if (id < 0 || id >= _host.gizmoMeshCount())
			continue;

		if (SceneMesh* mesh = _host.gizmoMeshAt(id))
		{
			const TransformState& startState = it.value();
			QMatrix4x4 deltaMatrix;
			deltaMatrix.setToIdentity();
			deltaMatrix.translate(_view.transformGizmoStartPivot());
			deltaMatrix.rotate(angleDegrees, _view.transformGizmoRotationPlaneNormal());
			deltaMatrix.translate(-_view.transformGizmoStartPivot());

			QMatrix4x4 rotationOnlyMatrix;
			rotationOnlyMatrix.setToIdentity();
			rotationOnlyMatrix.rotate(angleDegrees, _view.transformGizmoRotationPlaneNormal());
			const QMatrix4x4 startMatrix = _view.transformGizmoStartMatrices().value(
				id, _exploded.isManualPlacementActive() ? mesh->getExplodedViewTransformation() : mesh->getTransformation());
			const QMatrix4x4 combinedMatrix = deltaMatrix * startMatrix;
			const QVector3D exactTranslation(combinedMatrix(0, 3), combinedMatrix(1, 3), combinedMatrix(2, 3));

			const QQuaternion deltaQuat = QQuaternion::fromRotationMatrix(rotationOnlyMatrix.toGenericMatrix<3, 3>()).normalized();
			const QQuaternion exactRotationQuat = startState.hasExactRotation ? (deltaQuat * startState.rotationQuat).normalized() : deltaQuat;
			QMatrix4x4 displayRotationMatrix;
			displayRotationMatrix.setToIdentity();
			displayRotationMatrix.rotate(exactRotationQuat);
			const QVector3D displayRotation = MeshMathUtils::extractMeshRotationFromMatrix(displayRotationMatrix);
			if (_exploded.isManualPlacementActive())
			{
				mesh->setExplodedViewTranslationFast(exactTranslation);
				mesh->setExplodedViewRotationQuaternionFast(exactRotationQuat, displayRotation);
				mesh->setExplodedViewScalingFast(startState.scale);
			}
			else
			{
				mesh->setTranslationFast(exactTranslation);
				mesh->setRotationQuaternionFast(exactRotationQuat, displayRotation);
				mesh->setScalingFast(startState.scale);
			}
		}
	}

	_host.gizmoShowRotation(_view.transformGizmoCurrentRotationDelta());
	if (_exploded.isManualPlacementActive())
	{
		QMatrix4x4 rotationOnlyMatrix;
		rotationOnlyMatrix.setToIdentity();
		rotationOnlyMatrix.rotate(angleDegrees, _view.transformGizmoRotationPlaneNormal());
		const QQuaternion deltaQuat = QQuaternion::fromRotationMatrix(rotationOnlyMatrix.toGenericMatrix<3, 3>()).normalized();
		_exploded.setManualSessionRotationQuat((deltaQuat * _exploded.manualDragStartRotationQuat()).normalized());

		QMatrix4x4 sessionRotationMatrix;
		sessionRotationMatrix.setToIdentity();
		sessionRotationMatrix.rotate(_exploded.manualSessionRotationQuat());
		_exploded.setManualSessionRotationEuler(MeshMathUtils::extractMeshRotationFromMatrix(sessionRotationMatrix));
		_host.gizmoManualPlacementChanged();
	}

	_host.gizmoInvalidateShadows();
	_host.gizmoRedraw();
}

void TransformGizmoDragController::finishRotation(bool commit)
{
	if (!_view.transformGizmoRotating())
		return;

	_view.setTransformGizmoRotating(false);

	if (!_host.hasDocument() || _view.transformGizmoStartStates().isEmpty())
		return;

	QMap<QUuid, TransformState> before, after;
	collectStates(_exploded.isManualPlacementActive(), before, after);
	const bool moved = _view.transformGizmoCurrentRotationDelta().lengthSquared() > 1.0e-8f;

	if (_exploded.isManualPlacementActive())
	{
		if (commit && moved && !before.isEmpty())
			_host.gizmoPushTransform(before, after, tr("Rotate Exploded Placement"), true);
		else if (!commit)
		{
			_exploded.setManualSessionRotationQuat(_exploded.manualDragStartRotationQuat());
			_exploded.setManualSessionRotationEuler(_exploded.manualDragStartRotationEuler());
		}
		_host.gizmoManualPlacementChanged();
		_host.gizmoRedraw();
	}
	else if (commit && moved && !before.isEmpty())
		_host.gizmoPushTransform(before, after, tr("Rotate Selection"), false);
	else
		restoreStartStates(false);

	_view.resetTransformGizmoDragSession();
	_host.gizmoTransformValuesChanged();
}