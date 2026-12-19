#pragma once
#include "Camera.h"
#include "ComparePaneLayout.h"
#include <QPoint>
#include <QPointF>
#include <QQuaternion>
#include <QRect>
#include <QSize>
#include <QUuid>
#include <QVector>
#include <functional>
#include <vector>

// Compare mode of a viewport (simulation results side by side): the window is divided into one pane per result, each drawing only its result.
// This owns what that needs and nothing that draws: which results are compared and how they are arranged, the panes of the last layout, one view
// per pane, the camera each pane is drawn with, and the navigation (orbit, pan, zoom) of the pane under the cursor. The viewport draws the panes
// and feeds mouse events in.
//
// A pane's camera looks at its result's centre with the shared camera's orientation turned by the view's `rotation` (in view space, about that
// centre) and the shared view range divided by `zoom`; `offset` moves the look-at point (view-frame world units), which is how a pane is panned.
// The shared camera then only supplies the starting orientation (the view buttons and Fit reset every pane to it).
class ComparePanes
{
public:
	struct PaneView
	{
		QQuaternion rotation;
		float zoom = 0.0f;          // 0 = not fitted yet: fitted to the pane on the next frame
		QPointF offset;             // look-at point relative to the result's centre along the pane's right / up axes
		float pixelsPerUnit = 1.0f; // window pixels per world unit at zoom 1 (measured each frame, used by navigation)
		QSize fittedPaneSize;       // the pane size the zoom was fitted for
	};
	// A navigation drag in progress.
	struct Navigation
	{
		enum class Mode { None, Rotate, Pan, Zoom };
		Mode mode = Mode::None;
		int pane = -1;
		QPoint last;
	};
	using SamplePoints = std::function<std::vector<QVector3D>(const QUuid& mesh)>;

	bool active() const { return _active; }
	const QVector<QUuid>& meshes() const { return _meshes; }
	CompareArrangement arrangement() const { return _arrangement; }
	// Two to four results in reading order; fewer than two is not a comparison. Every pane starts from the shared camera again.
	void setResults(const QVector<QUuid>& meshes, CompareArrangement arrangement, const QSize& window);
	void clear();
	// Back to the shared camera's orientation, every result fitted to its pane (done on the next frame: zoom 0 = not fitted).
	void resetViews();

	// The panes as of the last layout; layout() recomputes them for a window size.
	const std::vector<ComparePane>& panes() const { return _panes; }
	void layout(const QSize& window);
	// The panes for the window size now: the last layout when it still has one pane per result, else a fresh one.
	std::vector<ComparePane> panesFor(const QSize& window) const;
	// The pane under a point, from the last layout, or -1.
	int paneAt(const QPoint& point) const { return comparePaneAt(_panes, point); }
	int paneOfMesh(const QUuid& mesh) const { return _active ? static_cast<int>(_meshes.indexOf(mesh)) : -1; }
	// Always computed from the window size: the legends ask on a resize, before the next paint. Empty when there is no such pane.
	QRect paneRect(const QSize& window, int paneIndex) const;

	// Builds every pane's camera for this frame and fits the panes that have not been fitted yet. `base` is the shared camera,
	// `samplePoints` gives a result's points in scene space. The cameras stay empty (the shared camera draws) when the mode is not orbit or a
	// result is gone.
	void updateViews(const Camera& base, const QSize& window, const SamplePoints& samplePoints);
	// The camera each pane was drawn with (last frame).
	const std::vector<Camera>& cameras() const { return _cameras; }

	// Each result has its own camera (navigation acts on the pane under the cursor); linked, it moves all panes together.
	void setLinkCameras(bool linked) { _linkCameras = linked; }
	// One navigation step in a pane (or in every pane when linked). `delta` is in pixels; `anchorInPane` is the cursor relative to the pane's
	// centre (for zooming about the cursor). False when there is no such pane.
	bool navigate(int pane, Navigation::Mode mode, const QPointF& delta, const QPointF& anchorInPane, double wheelFactor);
	Navigation& nav() { return _nav; }
	const Navigation& nav() const { return _nav; }

private:
	bool _active = false;
	QVector<QUuid> _meshes;
	CompareArrangement _arrangement = CompareArrangement::SideBySide;
	std::vector<ComparePane> _panes;
	std::vector<PaneView> _views;
	std::vector<Camera> _cameras;
	bool _linkCameras = false;
	Navigation _nav;
};