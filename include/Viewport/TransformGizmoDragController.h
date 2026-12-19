#pragma once
#include "TransformGizmo.h"
#include <QMap>
#include <QPoint>
#include <QRect>
#include <QUuid>
#include <QVector3D>
#include <vector>

class BoundingSphere;
class Camera;
class ExplodedViewRuntimeController;
class SceneMesh;
class ViewportInteractionController;
struct TransformState;

// What the transform-gizmo drags need from the viewport that owns them: the meshes and the selection, the camera under a pixel, the transform
// panel, the undo stack and the redraw. The viewport implements it, so the drag logic holds no widget.
class ITransformGizmoHost
{
public:
	virtual ~ITransformGizmoHost() = default;
	virtual bool hasDocument() const = 0;
	virtual bool hasGizmo() const = 0;
	virtual int gizmoMeshCount() const = 0;
	virtual SceneMesh* gizmoMeshAt(int id) = 0;
	virtual QUuid gizmoMeshUuid(int id) const = 0;
	virtual BoundingSphere gizmoSelectionSphere() const = 0;
	virtual std::vector<int> gizmoSelectionIds() const = 0;
	virtual const Camera* gizmoCameraAt(const QPoint& pixel) = 0;
	virtual QRect gizmoViewportAt(const QPoint& pixel) const = 0;
	virtual int gizmoViewportHeight() const = 0;
	// The numbers shown in the object transform panel while a drag runs (only when that panel is the visible tab).
	virtual void gizmoShowTranslation(const QVector3D& value) = 0;
	virtual void gizmoShowScale(const QVector3D& value) = 0;
	virtual void gizmoShowRotation(const QVector3D& value) = 0;
	virtual void gizmoPushTransform(const QMap<QUuid, TransformState>& before, const QMap<QUuid, TransformState>& after,
		const QString& text, bool exploded) = 0;
	virtual void gizmoTransformValuesChanged() = 0;
	virtual void gizmoInvalidateShadows() = 0;
	virtual void gizmoRedraw() = 0;
	virtual void gizmoManualPlacementChanged() = 0;
};

// The mouse drags of the transform gizmo on the selected meshes: translate along an axis, scale (one axis or uniform) and rotate about an axis,
// each with begin / update / finish. A drag works on the selection (or the exploded-view manual placement set), changes the meshes live with the
// fast setters and, on release, either pushes one undo command or puts everything back. The drag state itself lives in the interaction
// controller; the exploded-view session in its controller.
class TransformGizmoDragController
{
public:
	TransformGizmoDragController(ITransformGizmoHost& host, ViewportInteractionController& view, ExplodedViewRuntimeController& exploded);

	bool begin(TransformGizmo::Handle handle, const QPoint& pixel);

	bool beginTranslation(TransformGizmo::Handle handle, const QPoint& pixel);
	void updateTranslation(const QPoint& pixel);
	void finishTranslation(bool commit);

	bool beginScale(TransformGizmo::Handle handle, const QPoint& pixel, bool uniformScale);
	void updateScale(const QPoint& pixel);
	void finishScale(bool commit);

	bool beginRotation(TransformGizmo::Handle handle, const QPoint& pixel);
	void updateRotation(const QPoint& pixel);
	void finishRotation(bool commit);

private:
	// Common start of an axis drag: remembers the pixel, axis, pivot (the selection's centre) and the drag scale.
	void beginAxisDrag(const QPoint& pixel, const QVector3D& axis);
	// Remembers the start state, centre and matrix of every selected mesh; `exploded` reads the exploded-view pose instead of the model pose.
	void captureStartStates(bool exploded);
	// The mouse movement measured along the projected drag axis: pixels along it and the axis' length on screen. False if the axis is edge-on.
	bool projectedMouseMovement(const QPoint& pixel, float& projectedPixels, float& axisScreenLength);
	// Old and new states keyed by mesh uuid, for the undo command.
	void collectStates(bool exploded, QMap<QUuid, TransformState>& before, QMap<QUuid, TransformState>& after);
	// Puts every dragged mesh back to its start state.
	void restoreStartStates(bool exploded);

	ITransformGizmoHost& _host;
	ViewportInteractionController& _view;
	ExplodedViewRuntimeController& _exploded;
};