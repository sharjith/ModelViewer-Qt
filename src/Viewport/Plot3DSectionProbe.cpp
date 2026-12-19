#include "Plot3DSectionProbe.h"
#include "MeshSurfaceAnchor.h"
#include "Plot3DSection.h"
#include "SceneMesh.h"

bool Plot3DSectionProbe::setEnabled(const QUuid& mesh, bool on)
{
	if (on)
	{
		_meshes.insert(mesh);
		return false;
	}
	_meshes.remove(mesh);
	_caches.remove(mesh);
	return _mesh == mesh && clear();
}

bool Plot3DSectionProbe::setAxes(const QUuid& mesh, const std::array<Plot3DAxisConfig, 3>& axes)
{
	_axes.insert(mesh, axes);
	return _mesh == mesh && clear(); // its text was made with the previous axes; the next hover rebuilds it
}

bool Plot3DSectionProbe::clear()
{
	if (_mesh.isNull() && _lines.empty())
		return false;
	_mesh = QUuid();
	_lines.clear();
	_text.clear();
	return true;
}

bool Plot3DSectionProbe::update(const MeshSurfaceAnchor& anchor, const SceneMesh* mesh, const QPoint& pixel)
{
	if (!mesh || !anchor.isValid() || !_meshes.contains(anchor.meshUuid))
		return clear();

	Cache& cache = _caches[anchor.meshUuid];
	if (cache.revision != mesh->geometryRevision())
	{
		const std::vector<Vertex> vertices = mesh->vertices();
		cache.positions.resize(vertices.size() * 3);
		for (std::size_t i = 0; i < vertices.size(); ++i)
		{
			cache.positions[i * 3] = vertices[i].Position.x;
			cache.positions[i * 3 + 1] = vertices[i].Position.y;
			cache.positions[i * 3 + 2] = vertices[i].Position.z;
		}
		cache.indices = mesh->indices();
		cache.neighbours = plot3DTriangleNeighbours(cache.indices);
		cache.revision = mesh->geometryRevision();
	}
	const std::size_t first = static_cast<std::size_t>(anchor.triangleIndex) * 3;
	if (first + 2 >= cache.indices.size())
		return clear();
	// The hovered point in the plot's own coordinates: the pick's barycentric weights over that triangle's vertices.
	QVector3D point;
	for (int c = 0; c < 3; ++c)
	{
		const std::size_t v = static_cast<std::size_t>(cache.indices[first + static_cast<std::size_t>(c)]) * 3;
		if (v + 2 >= cache.positions.size())
			return clear();
		const float weight = c == 0 ? anchor.barycentric.x() : (c == 1 ? anchor.barycentric.y() : anchor.barycentric.z());
		point += QVector3D(cache.positions[v], cache.positions[v + 1], cache.positions[v + 2]) * weight;
	}

	if (anchor.meshUuid == _mesh && (point - _point).lengthSquared() < 1.0e-12f && pixel == _pixel)
		return false;
	_mesh = anchor.meshUuid;
	_point = point;
	_pixel = pixel;
	// The readout is the DATA value: on a log / symlog axis the mesh holds scaled coordinates, taken back through that axis's inverse.
	double shown[3] = { static_cast<double>(point.x()), static_cast<double>(point.y()), static_cast<double>(point.z()) };
	const auto axesIt = _axes.constFind(anchor.meshUuid);
	if (axesIt != _axes.constEnd())
		for (std::size_t axis = 0; axis < 3; ++axis)
			shown[axis] = plot3DInverseAxisValue(shown[axis], axesIt.value()[axis]);
	_text = QStringLiteral("X %1   Y %2   Z %3").arg(shown[0], 0, 'g', 5).arg(shown[1], 0, 'g', 5).arg(shown[2], 0, 'g', 5);

	// One curve per axis, in that axis's own colour (the same red / green / blue as the axis labels).
	_lines.clear();
	const float colours[3][3] = { { 1.0f, 0.25f, 0.25f }, { 0.25f, 1.0f, 0.35f }, { 0.35f, 0.6f, 1.0f } };
	for (int axis = 0; axis < 3; ++axis)
	{
		std::vector<float> segments;
		// Only the connected curve through the hovered triangle, not the other branches / loops of the same cut.
		plot3DSectionCurveThrough(cache.positions, cache.indices, cache.neighbours, anchor.triangleIndex, axis, point[axis], segments);
		for (std::size_t i = 0; i + 2 < segments.size(); i += 3)
		{
			_lines.insert(_lines.end(), { segments[i], segments[i + 1], segments[i + 2] });
			_lines.insert(_lines.end(), { colours[axis][0], colours[axis][1], colours[axis][2] });
		}
	}
	return true;
}