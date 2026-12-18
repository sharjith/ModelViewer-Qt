#include "RibbonState.h"
#include "ViewportSettings.h"

RibbonState& RibbonState::instance()
{
    static RibbonState state;
    return state;
}

RibbonState::RibbonState()
{
    const int stored = ViewportSettings::toolbarTab(View);
    _tab = (stored >= 0 && stored < TabCount) ? stored : View;
    _pinned = ViewportSettings::toolbarPinned();
}

void RibbonState::setTab(int tab)
{
    if (tab < 0 || tab >= TabCount || tab == _tab) return;
    _tab = tab;
    ViewportSettings::setToolbarTab(tab);
    emit tabChanged(tab);
}

void RibbonState::setOpen(bool open)
{
    if (open == _open) return;
    _open = open;
    emit openChanged(open);
}

void RibbonState::setPinned(bool pinned)
{
    if (pinned == _pinned) return;
    _pinned = pinned;
    ViewportSettings::setToolbarPinned(pinned);
    emit pinnedChanged(pinned);
}
