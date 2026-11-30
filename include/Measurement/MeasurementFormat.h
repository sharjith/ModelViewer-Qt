#pragma once

#include <QString>

namespace MeasurementFormat
{
// A length (or an area) for a label. Three decimals as before for anything of 0.001 or more, so labels of ordinary models do not change;
// below that, four significant digits (a very small model showed every length as 0.000).
inline QString number(double value)
{
    const double magnitude = value < 0.0 ? -value : value;
    if (magnitude == 0.0 || magnitude >= 0.001)
        return QString::number(value, 'f', 3);
    return QString::number(value, 'g', 4);
}
}
