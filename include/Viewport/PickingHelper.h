#pragma once


#include <QColor>
#include <QMatrix4x4>
#include <QVector2D>
#include <QVector3D>
#include <QPoint>
#include <QRect>

namespace PickingHelper
{
unsigned int colorToIndex(const QColor& color);
QColor indexToColor(unsigned int index);

// Inverse of a 4x4 matrix computed in double precision (Gauss-Jordan with pivoting). QMatrix4x4::inverted() gives up on a matrix
// whose determinant is below an absolute 1e-5 and then returns the identity matrix; the determinant of a perspective projection is
// about its near-plane distance, so for a very small model (near plane around 1e-6) every unprojection was garbage. Only an exactly
// singular matrix fails (ok = false, identity returned).
QMatrix4x4 invertedDouble(const QMatrix4x4& matrix, bool* ok = nullptr);

// v / |v| computed in double; the zero vector when |v| is exactly zero or not finite. QVector3D::isNull() and normalized() treat
// components below 1e-5 (a squared length below 1e-12) as zero, which a ray direction in a very small scene is.
QVector3D normalizedExact(const QVector3D& v);

// QVector3D::unproject() with the inverse taken by invertedDouble(): the window-space point `window` (x, y in pixels of `viewport`,
// z the depth 0..1) to world space.
QVector3D unproject(const QVector3D& window, const QMatrix4x4& modelView, const QMatrix4x4& projection, const QRect& viewport);
QVector2D normalizedExact(const QVector2D& v);

QRect viewportRectForPoint(const QPoint& pixel,
    int widgetWidth,
    int widgetHeight,
    bool multiViewActive);

QRect clientRectForPoint(const QPoint& pixel,
    int widgetWidth,
    int widgetHeight,
    bool multiViewActive);
}
