#pragma once
#include <QStringList>

class QHBoxLayout;

// Ribbon look for a row of toolbar buttons: the buttons between two vertical dividers become one group with a small caption under it.
// The pages of the viewport ribbon fill their layout as before (buttons and VLine dividers), then call apply() once. Runs beyond the
// captions given, or with an empty caption, are left as they were (the conditional diagnostic buttons, for example).
namespace RibbonGroups
{
    // Height the pages reserve: the 40 px icon buttons plus their padding, and the caption row.
    constexpr int kPageHeight = 82;
    void apply(QHBoxLayout* layout, const QStringList& captions);
}
