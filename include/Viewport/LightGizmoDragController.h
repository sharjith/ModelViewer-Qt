#pragma once
#include "TransformGizmo.h"
#include "GltfLightData.h"
#include <QPoint>
#include <QVector3D>

class ITransformGizmoHost;

// What the scene-light gizmo drag needs from the viewport besides the camera lookups of ITransformGizmoHost: the selected light, where its
// fixture sits, the scene size, and how to show, restore and record an edit of the light.
class ILightGizmoHost
{
public:
	virtual ~ILightGizmoHost() = default;
	// The selected light, when it is a scene light that exists; false otherwise.
	virtual bool lightSelected(GltfLightEntry& entry) const = 0;
	virtual QVector3D lightFixturePosition(const GPULight& light) const = 0;
	virtual float lightSceneRadius() const = 0;
	// Shows the light live (no undo step) or puts it back.
	virtual void lightApply(const GltfLightEntry& entry) = 0;
	virtual void lightClearGizmoInteraction() = 0;
	virtual void lightPushEdit(bool aim, const GltfLightEntry& before, const GltfLightEntry& after, const QString& text) = 0;
};

// The mouse drag of a handle of the transform gizmo on the selected scene light: move along an axis, or turn the aim about an axis. The light
// is shown live while dragging and one undo command is recorded on release; cancelling puts it back exactly as it was.
class LightGizmoDragController
{
public:
	LightGizmoDragController(ITransformGizmoHost& transformHost, ILightGizmoHost& lightHost);

	bool active() const { return _active; }
	// The aim handles turn the light about its pivot; the pivot stays where it was when the drag began.
	bool aiming() const { return _active && isRotation(_handle); }
	const QVector3D& pivot() const { return _pivot; }

	bool begin(TransformGizmo::Handle handle, const QPoint& pixel);
	void update(const QPoint& pixel);
	void finish(bool commit);

private:
	static bool isRotation(TransformGizmo::Handle handle);

	ITransformGizmoHost& _transform;
	ILightGizmoHost& _light;

	bool _active = false;
	TransformGizmo::Handle _handle = TransformGizmo::Handle::None;
	QPoint _startPixel;
	QVector3D _axis;          // translation axis, or the rotation plane's normal
	QVector3D _pivot;         // gizmo pivot when the drag began
	float _dragScale = 1.0f;  // world length of the axis used to turn mouse motion into distance
	QVector3D _startVector;   // rotation: start direction in the plane, from the pivot
	GltfLightEntry _startEntry;
	GltfLightEntry _currentEntry;
};