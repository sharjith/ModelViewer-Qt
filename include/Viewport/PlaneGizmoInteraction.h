#pragma once
#include <QMatrix4x4>
#include <QPoint>
#include <QRect>
#include <QString>
#include <QVector3D>
#include <array>

class PlaneGizmo;

// Mouse interaction with a viewport's plane gizmos (the three clipping planes, the six bounding-box faces and the six clip-box faces): which
// one is under the cursor, which one is being dragged, and the live numeric readout beside the cursor while dragging. It holds no gizmo, so the
// viewport keeps creating and owning them and hands the list in; it reads no widget, so the viewport supplies the camera matrices. The viewport
// keeps the cursor, the picking camera and the redraw.
class PlaneGizmoInteraction
{
public:
	static constexpr std::size_t kGizmoCount = 15;
	using Gizmos = std::array<PlaneGizmo*, kGizmoCount>;

	// The visible gizmo a ray hits first. Every gizmo is tested and the closest along the ray wins: a screen-space test cannot tell several large
	// translucent planes apart where they overlap.
	static PlaneGizmo* closestHit(const Gizmos& gizmos, const QVector3D& rayOrigin, const QVector3D& rayDirection);
	static bool anyVisible(const Gizmos& gizmos);

	// Dragging: one session at a time.
	bool dragging() const { return _active != nullptr; }
	bool beginDrag(PlaneGizmo* gizmo, const QPoint& pixel);
	// The gizmo follows the pointer along its own axis (the mouse movement measured along that axis' projection on screen); Shift snaps. True
	// when the position and readout changed and the view must be redrawn.
	bool drag(const QPoint& pixel, const QMatrix4x4& view, const QMatrix4x4& projection, const QRect& viewport);
	void finishDrag();
	// The readout drawn beside the cursor while dragging.
	const QString& readoutText() const { return _readoutText; }
	const QPoint& readoutPixel() const { return _readoutPixel; }

	// Hover: the gizmo under the cursor with no button held. True when it changed (the old one is un-hovered, the new one hovered).
	PlaneGizmo* hovered() const { return _hovered; }
	bool setHovered(PlaneGizmo* gizmo);

private:
	PlaneGizmo* _active = nullptr;
	QPoint _startPixel;
	float _startPosition = 0.0f;
	QString _readoutText;
	QPoint _readoutPixel;
	PlaneGizmo* _hovered = nullptr;
};