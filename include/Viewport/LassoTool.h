#pragma once
#include <QPoint>
#include <QPolygon>
#include <QRect>

class LassoOverlayWidget;

// The freeform (lasso) selection tool of a viewport: whether it is armed, whether a drag is in progress, the screen-space path of that drag and
// the overlay widget that draws it. The viewport creates the overlay and hands it in, and keeps the cross-clearing with the other tools, the
// selection itself and the mouse events.
class LassoTool
{
public:
	void setOverlay(LassoOverlayWidget* overlay) { _overlay = overlay; }

	bool armed() const { return _armed; }
	// Disarming also abandons a drag in progress.
	void setArmed(bool armed);

	bool dragging() const { return _dragging; }
	const QPolygon& points() const { return _points; }

	// Starts a drag at `start`; the overlay covers `area`.
	void begin(const QPoint& start, const QRect& area);
	// Adds a point; `subtractPreview` draws the path in the subtract colour.
	void extend(const QPoint& point, bool subtractPreview);
	// Ends the drag and hides the path.
	void end();
	// Keeps the overlay as large as the viewport.
	void resizeOverlay(const QRect& area);

private:
	bool _armed = false;
	bool _dragging = false;
	QPolygon _points;
	LassoOverlayWidget* _overlay = nullptr;
};