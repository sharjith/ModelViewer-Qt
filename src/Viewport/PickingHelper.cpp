#include "PickingHelper.h"

#include <cmath>
#include <utility>

namespace PickingHelper
{
QMatrix4x4 invertedDouble(const QMatrix4x4& matrix, bool* ok)
{
    double a[4][8];
    for (int row = 0; row < 4; ++row)
    {
        for (int col = 0; col < 4; ++col)
        {
            a[row][col] = static_cast<double>(matrix(row, col));
            a[row][4 + col] = (row == col) ? 1.0 : 0.0;
        }
    }

    for (int col = 0; col < 4; ++col)
    {
        int pivot = col;
        for (int row = col + 1; row < 4; ++row)
            if (std::fabs(a[row][col]) > std::fabs(a[pivot][col]))
                pivot = row;
        if (a[pivot][col] == 0.0 || !std::isfinite(a[pivot][col]))
        {
            if (ok)
                *ok = false;
            return QMatrix4x4();
        }
        if (pivot != col)
            for (int k = 0; k < 8; ++k)
                std::swap(a[pivot][k], a[col][k]);

        const double inv = 1.0 / a[col][col];
        for (int k = 0; k < 8; ++k)
            a[col][k] *= inv;
        for (int row = 0; row < 4; ++row)
        {
            if (row == col)
                continue;
            const double factor = a[row][col];
            if (factor == 0.0)
                continue;
            for (int k = 0; k < 8; ++k)
                a[row][k] -= factor * a[col][k];
        }
    }

    float values[16];
    for (int row = 0; row < 4; ++row)
        for (int col = 0; col < 4; ++col)
            values[row * 4 + col] = static_cast<float>(a[row][4 + col]);
    if (ok)
        *ok = true;
    return QMatrix4x4(values); // row-major, the same layout this loop read
}

QVector2D normalizedExact(const QVector2D& v)
{
    const double x = v.x(), y = v.y();
    const double length = std::sqrt(x * x + y * y);
    if (!(length > 0.0) || !std::isfinite(length))
        return QVector2D(0.0f, 0.0f);
    return QVector2D(static_cast<float>(x / length), static_cast<float>(y / length));
}

QVector3D unproject(const QVector3D& window, const QMatrix4x4& modelView, const QMatrix4x4& projection, const QRect& viewport)
{
    const QMatrix4x4 inverse = invertedDouble(projection * modelView);
    QVector4D tmp(window, 1.0f);
    tmp.setX((tmp.x() - static_cast<float>(viewport.x())) / static_cast<float>(viewport.width()));
    tmp.setY((tmp.y() - static_cast<float>(viewport.y())) / static_cast<float>(viewport.height()));
    tmp = tmp * 2.0f - QVector4D(1.0f, 1.0f, 1.0f, 1.0f);
    tmp = inverse * tmp;
    if (tmp.w() == 0.0f)
        tmp.setW(1.0f);
    return tmp.toVector3D() / tmp.w();
}

QVector3D normalizedExact(const QVector3D& v)
{
    const double x = v.x(), y = v.y(), z = v.z();
    const double length = std::sqrt(x * x + y * y + z * z);
    if (!(length > 0.0) || !std::isfinite(length))
        return QVector3D(0.0f, 0.0f, 0.0f);
    return QVector3D(static_cast<float>(x / length), static_cast<float>(y / length), static_cast<float>(z / length));
}

unsigned int colorToIndex(const QColor& color)
{
    const int alpha = color.alpha();
    const int red = color.red();
    const int green = color.green();
    const int blue = color.blue();
    return ((alpha << 24) | (red << 16) | (green << 8) | blue);
}

QColor indexToColor(unsigned int index)
{
    const int red = ((index >> 16) & 0xFF);
    const int green = ((index >> 8) & 0xFF);
    const int blue = (index & 0xFF);
    const int alpha = ((index >> 24) & 0xFF);
    return QColor(red, green, blue, alpha);
}

QRect viewportRectForPoint(const QPoint& pixel,
    int widgetWidth,
    int widgetHeight,
    bool multiViewActive)
{
    if (!multiViewActive)
        return QRect(0, 0, widgetWidth, widgetHeight);

    if (pixel.x() < widgetWidth / 2 && pixel.y() > widgetHeight / 2)
        return QRect(0, 0, widgetWidth / 2, widgetHeight / 2);

    if (pixel.x() < widgetWidth / 2 && pixel.y() <= widgetHeight / 2)
        return QRect(0, widgetHeight / 2, widgetWidth / 2, widgetHeight / 2);

    if (pixel.x() >= widgetWidth / 2 && pixel.y() < widgetHeight / 2)
        return QRect(widgetWidth / 2, widgetHeight / 2, widgetWidth / 2, widgetHeight / 2);

    return QRect(widgetWidth / 2, 0, widgetWidth / 2, widgetHeight / 2);
}

QRect clientRectForPoint(const QPoint& pixel,
    int widgetWidth,
    int widgetHeight,
    bool multiViewActive)
{
    if (!multiViewActive)
        return QRect(0, 0, widgetWidth, widgetHeight);

    if (pixel.x() < widgetWidth / 2 && pixel.y() > widgetHeight / 2)
        return QRect(0, widgetHeight / 2, widgetWidth / 2, widgetHeight / 2);

    if (pixel.x() < widgetWidth / 2 && pixel.y() <= widgetHeight / 2)
        return QRect(0, 0, widgetWidth / 2, widgetHeight / 2);

    if (pixel.x() >= widgetWidth / 2 && pixel.y() < widgetHeight / 2)
        return QRect(widgetWidth / 2, 0, widgetWidth / 2, widgetHeight / 2);

    return QRect(widgetWidth / 2, widgetHeight / 2, widgetWidth / 2, widgetHeight / 2);
}
}
