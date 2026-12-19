#pragma once
#include "Plot3DAxisController.h"
#include <QHash>
#include <QPoint>
#include <QSet>
#include <QString>
#include <QUuid>
#include <QVector3D>
#include <array>
#include <vector>

class SceneMesh;
struct MeshSurfaceAnchor;

// The hover probe of Plot3D surfaces: while the cursor is over an enabled plot's surface, the curves where the X, Y and Z planes through the
// hovered point cut that surface, and a readout of the point in data values. Owns which plots are enabled, their axes (for the readout), a
// compact per-mesh copy of the geometry (SceneMesh::vertices() copies the whole vertex array, far too heavy per mouse move) and the current
// result. It draws nothing: the viewport draws lines() and text() and reports the surface pick to update().
class Plot3DSectionProbe
{
public:
	bool enabled(const QUuid& mesh) const { return _meshes.contains(mesh); }
	bool anyEnabled() const { return !_meshes.isEmpty(); }
	// Turning a plot's probe off drops its cache and any result drawn for it. True when a drawn result went away.
	bool setEnabled(const QUuid& mesh, bool on);
	// The plot's axes, for the data-value readout; a result made with the previous axes goes away. True when it did.
	bool setAxes(const QUuid& mesh, const std::array<Plot3DAxisConfig, 3>& axes);
	// Forgets the current result. True when there was one.
	bool clear();
	// The probe for a surface pick (invalid anchor or a mesh that is not enabled: no result). `mesh` is the picked mesh or null. True when
	// the result changed and the view must be redrawn.
	bool update(const MeshSurfaceAnchor& anchor, const SceneMesh* mesh, const QPoint& pixel);

	// The current result: the mesh it belongs to (null = nothing to draw), the curves (position(3) + colour(3) per vertex, in the mesh's
	// own coordinates), the readout and where to draw it.
	const QUuid& mesh() const { return _mesh; }
	const std::vector<float>& lines() const { return _lines; }
	const QString& text() const { return _text; }
	const QPoint& pixel() const { return _pixel; }

private:
	struct Cache { std::vector<float> positions; std::vector<unsigned int> indices; std::vector<int> neighbours; quint64 revision = ~0ull; };
	QSet<QUuid> _meshes;
	QHash<QUuid, std::array<Plot3DAxisConfig, 3>> _axes;
	QHash<QUuid, Cache> _caches;
	QUuid _mesh;
	QVector3D _point; // hovered point in the mesh's own coordinates
	std::vector<float> _lines;
	QString _text;
	QPoint _pixel;
};

// Points drawn over Plot3D meshes in the mesh's own coordinates (position(3) + colour(3) per point, `size` pixels): the moving markers of
// plots that animate along a path.
class Plot3DPointOverlays
{
public:
	struct Overlay { std::vector<float> data; float size = 6.0f; };
	bool isEmpty() const { return _overlays.isEmpty(); }
	// Empty data removes the plot's overlay.
	void set(const QUuid& mesh, std::vector<float> positionsAndColours, float size)
	{
		if (positionsAndColours.empty())
			_overlays.remove(mesh);
		else
			_overlays.insert(mesh, Overlay{ std::move(positionsAndColours), size });
	}
	// True when there was one.
	bool clear(const QUuid& mesh) { return _overlays.remove(mesh) > 0; }
	const QHash<QUuid, Overlay>& overlays() const { return _overlays; }

private:
	QHash<QUuid, Overlay> _overlays;
};