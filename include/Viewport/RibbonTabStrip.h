#pragma once
#include <QWidget>

class QTabBar;

// The ribbon's groups (Project, View, Model, Visualize) as one segmented control, in the window's top row beside the document tabs.
// Clicking a group opens its band over the viewport, clicking the open group again closes it. The state lives in RibbonState.
class RibbonTabStrip : public QWidget
{
    Q_OBJECT
public:
    explicit RibbonTabStrip(QWidget* parent = nullptr);
private:
    void retranslate();
    void syncOpenLook();
    void syncPin();
    QTabBar* _tabs;
    class QToolButton* _pin = nullptr;
};
