#pragma once
#include <QStringList>
#include <functional>

class QHBoxLayout;

// Ribbon look for a row of toolbar buttons: the buttons between two vertical dividers become one group with a small caption under it.
// The pages of the viewport ribbon fill their layout as before (buttons and VLine dividers), then call apply() once. Runs beyond the
// captions given, or with an empty caption, are left as they were (the conditional diagnostic buttons, for example).
namespace RibbonGroups
{
    // The button icons, and the height the pages reserve: those icons plus the button padding, and the caption row.
    constexpr int kIconSize = 32;
    constexpr int kPageHeight = 72;
    // captions() is called now and again whenever the language changes, so the captions follow the language: write the tr() calls inside it.
    void apply(QHBoxLayout* layout, const std::function<QStringList()>& captions);
}
