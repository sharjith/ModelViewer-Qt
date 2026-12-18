#pragma once
#include <QObject>

// The ribbon's state, shared by every document: which group (tab) is chosen, whether its band is open over the viewport, and whether the band
// is kept open (pinned). The tab strip in the window's top row drives it; each document's TabbedViewportToolbar follows it.
class RibbonState : public QObject
{
    Q_OBJECT
public:
    enum Tab { Project = 0, View = 1, Model = 2, Visualize = 3, TabCount = 4 };
    static RibbonState& instance();
    int tab() const { return _tab; }
    bool isOpen() const { return _open; }
    bool isPinned() const { return _pinned; }
    void setTab(int tab);     // remembered across sessions
    void setOpen(bool open);  // transient: the band starts closed
    void setPinned(bool pinned);
signals:
    void tabChanged(int tab);
    void openChanged(bool open);
    void pinnedChanged(bool pinned);
private:
    RibbonState();
    int _tab = View;
    bool _open = false;
    bool _pinned = false;
};
