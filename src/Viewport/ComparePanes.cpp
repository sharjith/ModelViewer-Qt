#include "ComparePanes.h"
#include <QMatrix4x4>
#include <QVector2D>
#include <QVector3D>
#include <algorithm>
#include <cmath>

void ComparePanes::setResults(const QVector<QUuid>& meshes, CompareArrangement arrangement, const QSize& window)
{
	_meshes = meshes;
	_arrangement = arrangement;
	_active = _meshes.size() >= 2;
	resetViews();
	layout(window);
}

void ComparePanes::clear()
{
	_active = false;
	_meshes.clear();
	_panes.clear();
	_views.clear();
	_cameras.clear();
	_nav = Navigation();
}

void ComparePanes::resetViews()
{
	_views.assign(_active ? static_cast<std::size_t>(_meshes.size()) : 0u, PaneView());
	_nav = Navigation();
}

void ComparePanes::layout(const QSize& window)
{
	_panes = computeComparePanes(window.width(), window.height(), static_cast<int>(_meshes.size()), _arrangement);
}

std::vector<ComparePane> ComparePanes::panesFor(const QSize& window) const
{
	return _panes.size() == static_cast<std::size_t>(_meshes.size())
		? _panes : computeComparePanes(window.width(), window.height(), static_cast<int>(_meshes.size()), _arrangement);
}

QRect ComparePanes::paneRect(const QSize& window, int paneIndex) const
{
	if (!_active || paneIndex < 0 || paneIndex >= _meshes.size())
		return QRect();
	return computeComparePanes(window.width(), window.height(), static_cast<int>(_meshes.size()), _arrangement)[static_cast<std::size_t>(paneIndex)].rect;
}

// The pane geometry itself stays the plain shifted full-window view (ComparePaneLayout.h): only the camera differs per pane.
void ComparePanes::updateViews(const Camera& base, const QSize& window, const SamplePoints& samplePoints)
{
	_cameras.clear();
	const std::size_t count = _panes.size();
	if (count < 2 || static_cast<std::size_t>(_meshes.size()) < count || base.getMode() != Camera::CameraMode::Orbit)
		return;
	if (_views.size() != count)
		_views.assign(count, PaneView());

	const QVector3D ex = base.getRightVector().normalized();
	const QVector3D ey = base.getUpVector().normalized();
	const QVector3D ez = -base.getViewDir().normalized();
	const double w = window.width(), h = window.height();
	const QRect windowRect(0, 0, window.width(), window.height());

	std::vector<Camera> cameras;
	cameras.reserve(count);
	for (std::size_t i = 0; i < count; ++i)
	{
		const std::vector<QVector3D> points = samplePoints(_meshes[static_cast<int>(i)]);
		if (points.empty())
			return; // a result that is gone: the shared camera draws
		QVector3D lo = points.front(), hi = points.front();
		for (const QVector3D& p : points)
		{
			lo = QVector3D(std::min(lo.x(), p.x()), std::min(lo.y(), p.y()), std::min(lo.z(), p.z()));
			hi = QVector3D(std::max(hi.x(), p.x()), std::max(hi.y(), p.y()), std::max(hi.z(), p.z()));
		}
		const QVector3D pivot = (lo + hi) * 0.5f;

		PaneView& view = _views[i];
		// The pane's axes in the world: the scene is turned by `rotation` in view space, so the camera axes turn the other way.
		const QQuaternion inverse = view.rotation.inverted();
		auto axisOf = [&](float ux, float uy, float uz) {
			const QVector3D u = inverse.rotatedVector(QVector3D(ux, uy, uz));
			return (ex * u.x() + ey * u.y() + ez * u.z()).normalized();
		};
		const QVector3D nx = axisOf(1, 0, 0), ny = axisOf(0, 1, 0), nz = axisOf(0, 0, 1);

		// The camera at zoom 1 looking at the centre: what the fit and the pixel scale are measured on.
		Camera camera = base;
		camera.setView(pivot, -nz, ny, nx);
		const QMatrix4x4 view1 = camera.getViewMatrix(), projection1 = camera.getProjectionMatrix();
		const QVector3D origin = pivot.project(view1, projection1, windowRect);
		const QVector3D unitX = (pivot + nx).project(view1, projection1, windowRect);
		view.pixelsPerUnit = std::max(1.0e-6f, QVector2D(unitX.x() - origin.x(), unitX.y() - origin.y()).length());

		const ComparePane& pane = _panes[i];
		if (view.zoom <= 0.0f || view.fittedPaneSize != pane.rect.size())
		{
			double minX = 1.0e30, maxX = -1.0e30, minY = 1.0e30, maxY = -1.0e30;
			for (const QVector3D& p : points)
			{
				const QVector3D s = p.project(view1, projection1, windowRect);
				if (!std::isfinite(s.x()) || !std::isfinite(s.y()))
					continue;
				minX = std::min(minX, static_cast<double>(s.x()));
				maxX = std::max(maxX, static_cast<double>(s.x()));
				minY = std::min(minY, h - s.y());
				maxY = std::max(maxY, h - s.y());
			}
			if (maxX >= minX && maxY >= minY)
			{
				const double fitX = pane.rect.width() / (std::max(maxX - minX, 1.0) * 1.05);
				const double fitY = pane.rect.height() / (std::max(maxY - minY, 1.0) * 1.05);
				view.zoom = static_cast<float>(std::clamp(std::min(fitX, fitY), 1.0e-3, 1.0e4));
				// Put the middle of what is seen (not just the box centre) on the pane's centre.
				const double dx = (minX + maxX) * 0.5 - w * 0.5, dy = (minY + maxY) * 0.5 - h * 0.5;
				view.offset = QPointF(dx / view.pixelsPerUnit, -dy / view.pixelsPerUnit);
			}
			else
				view.zoom = 1.0f;
			view.fittedPaneSize = pane.rect.size();
		}

		camera.setView(pivot + nx * static_cast<float>(view.offset.x()) + ny * static_cast<float>(view.offset.y()), -nz, ny, nx);
		camera.setViewRange(base.getViewRange() / std::max(view.zoom, 1.0e-6f));
		cameras.push_back(camera);
	}
	_cameras = std::move(cameras);
}

bool ComparePanes::navigate(int pane, Navigation::Mode mode, const QPointF& delta, const QPointF& anchorInPane, double wheelFactor)
{
	if (pane < 0 || static_cast<std::size_t>(pane) >= _views.size())
		return false;
	auto step = [&](PaneView& view) {
		if (view.zoom <= 0.0f)
			return; // not fitted yet (no frame drawn since the reset)
		const double pixelsPerWorld = static_cast<double>(view.pixelsPerUnit) * view.zoom;
		switch (mode)
		{
		case Navigation::Mode::Rotate:
		{
			// Dragging right turns the front of the model right, dragging down turns it down.
			const QQuaternion turnY = QQuaternion::fromAxisAndAngle(0.0f, 1.0f, 0.0f, static_cast<float>(delta.x() * 0.5));
			const QQuaternion turnX = QQuaternion::fromAxisAndAngle(1.0f, 0.0f, 0.0f, static_cast<float>(delta.y() * 0.5));
			view.rotation = (turnY * turnX * view.rotation).normalized();
			break;
		}
		case Navigation::Mode::Pan:
			view.offset += QPointF(-delta.x() / pixelsPerWorld, delta.y() / pixelsPerWorld);
			break;
		case Navigation::Mode::Zoom:
		{
			const double newZoom = std::clamp(static_cast<double>(view.zoom) * wheelFactor, 1.0e-3, 1.0e5);
			// The point under the cursor stays under it.
			const double shrink = 1.0 - view.zoom / newZoom;
			view.offset += QPointF(anchorInPane.x() / pixelsPerWorld * shrink, -anchorInPane.y() / pixelsPerWorld * shrink);
			view.zoom = static_cast<float>(newZoom);
			break;
		}
		case Navigation::Mode::None:
			break;
		}
	};
	if (_linkCameras)
		for (PaneView& view : _views)
			step(view);
	else
		step(_views[static_cast<std::size_t>(pane)]);
	return true;
}