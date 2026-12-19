#pragma once
#include "Material.h"
#include "SelectionManager.h"
#include <QUuid>
#include <QVector>
#include <QVector3D>
#include <algorithm>
#include <functional>

// The state of the viewport's "pick from the model" click tools. Each is armed by a command, takes over the next clicks, suppresses the
// whole-mesh hover highlight while armed (the previous hover mode is kept here to restore) and disarms when its job is done. The viewport
// owns the cross-clearing with the other click tools, the cursor and the events; these classes hold only what a tool remembers.

// Material eyedropper: sample a mesh's material, then brush it onto other meshes. Armed in two phases; a stroke accumulates its targets across
// one drag and is flushed on release.
class EyedropperTool
{
public:
	enum class Phase { Idle, AwaitingSample, Brushing };
	Phase phase() const { return _phase; }
	bool armed() const { return _phase != Phase::Idle; }
	void arm() { _phase = Phase::AwaitingSample; }
	// Back to idle with nothing left over from the stroke.
	void disarm()
	{
		_phase = Phase::Idle;
		_strokeTargets.clear();
		_sampleMesh = QUuid();
		_gestureActive = false;
	}
	// A sample was taken: from now on a press brushes. Painting starts on the NEXT press, not on the trailing motion of the sampling press.
	void startBrushing(const Material& material, const QUuid& sampleMesh)
	{
		_material = material;
		_sampleMesh = sampleMesh;
		_phase = Phase::Brushing;
		_strokeTargets.clear();
		_gestureActive = false;
	}
	const Material& material() const { return _material; }
	// The sampled mesh is never a target of its own stroke.
	const QUuid& sampleMesh() const { return _sampleMesh; }
	const QVector<QUuid>& strokeTargets() const { return _strokeTargets; }
	void addStrokeTarget(const QUuid& mesh) { if (!_strokeTargets.contains(mesh)) _strokeTargets.append(mesh); }
	void clearStroke() { _strokeTargets.clear(); }
	// True only for a press that genuinely brushes (not the sampling press's own transition), cleared on release.
	bool gestureActive() const { return _gestureActive; }
	void setGestureActive(bool active) { _gestureActive = active; }
	HoverHighlightMode savedHoverMode() const { return _savedHover; }
	void setSavedHoverMode(HoverHighlightMode mode) { _savedHover = mode; }

private:
	Phase _phase = Phase::Idle;
	Material _material; // meaningful once Brushing
	QUuid _sampleMesh;
	QVector<QUuid> _strokeTargets;
	bool _gestureActive = false;
	HoverHighlightMode _savedHover = HoverHighlightMode::RaycastOnly;
};

// Colour eyedropper (Filter by Color's "pick from mesh"): no brush step, so just armed or not.
class ColorPickTool
{
public:
	bool armed() const { return _armed; }
	void setArmed(bool armed) { _armed = armed; }
	HoverHighlightMode savedHoverMode() const { return _savedHover; }
	void setSavedHoverMode(HoverHighlightMode mode) { _savedHover = mode; }

private:
	bool _armed = false;
	HoverHighlightMode _savedHover = HoverHighlightMode::RaycastOnly;
};

// Picking of points on a simulation result for a chart: one point (value over time) or two (the field along a line). The points are in the
// mesh's own local space, not world space. Every point of one pick must land on the same mesh, and an optional filter says which meshes count.
class SimulationChartPick
{
public:
	bool armed() const { return _armed; }
	void setArmed(bool armed) { _armed = armed; }
	int pointsNeeded() const { return _pointsNeeded; }
	void setPointsNeeded(int count) { _pointsNeeded = std::max(1, count); }
	void setMeshFilter(std::function<bool(const QUuid&)> filter) { _meshFilter = std::move(filter); }
	// True when no filter is set or the filter accepts the mesh.
	bool accepts(const QUuid& mesh) const { return !_meshFilter || _meshFilter(mesh); }
	// A point on a mesh other than the one of the points already collected does not belong to this pick.
	bool continuesPick(const QUuid& mesh) const { return _points.isEmpty() || mesh == _mesh; }
	void addPoint(const QUuid& mesh, const QVector3D& localPoint) { _mesh = mesh; _points.append(localPoint); }
	bool complete() const { return _points.size() >= _pointsNeeded; }
	const QUuid& mesh() const { return _mesh; }
	const QVector<QVector3D>& points() const { return _points; }
	// A new request: nothing collected yet, whatever an earlier one left.
	void clearPoints() { _points.clear(); }
	void clearPick() { _points.clear(); _mesh = QUuid(); }
	// Disarmed: the request is forgotten, including its filter.
	void clearRequest() { clearPick(); _meshFilter = {}; }
	HoverHighlightMode savedHoverMode() const { return _savedHover; }
	void setSavedHoverMode(HoverHighlightMode mode) { _savedHover = mode; }

private:
	bool _armed = false;
	int _pointsNeeded = 1;
	std::function<bool(const QUuid&)> _meshFilter;
	QUuid _mesh;
	QVector<QVector3D> _points;
	HoverHighlightMode _savedHover = HoverHighlightMode::RaycastOnly;
};