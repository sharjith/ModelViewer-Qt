#include "LassoTool.h"
#include "LassoOverlayWidget.h"

void LassoTool::setArmed(bool armed)
{
	if (!armed)
		end();
	_armed = armed;
}

void LassoTool::begin(const QPoint& start, const QRect& area)
{
	_points.clear();
	_points << start;
	_dragging = true;
	if (_overlay)
	{
		_overlay->setGeometry(area);
		_overlay->setPoints(_points);
		_overlay->show();
		_overlay->raise();
	}
}

void LassoTool::extend(const QPoint& point, bool subtractPreview)
{
	_points << point;
	if (_overlay)
	{
		_overlay->setSubtractMode(subtractPreview);
		_overlay->setPoints(_points);
	}
}

void LassoTool::end()
{
	_dragging = false;
	_points.clear();
	if (_overlay)
	{
		_overlay->setPoints(_points);
		_overlay->hide();
	}
}

void LassoTool::resizeOverlay(const QRect& area)
{
	if (_overlay)
		_overlay->setGeometry(area);
}