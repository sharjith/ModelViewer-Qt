#include "RibbonTabStrip.h"
#include "RibbonState.h"
#include "LanguageManager.h"
#include <QFrame>
#include <QHBoxLayout>
#include <QSignalBlocker>
#include <QStyle>
#include <QTabBar>

RibbonTabStrip::RibbonTabStrip(QWidget* parent) : QWidget(parent)
{
    setObjectName(QStringLiteral("ribbonTabStrip"));
    setStyleSheet(QStringLiteral(
        "QFrame#toolbarSegment { background: rgba(128, 128, 128, 40); border: none; border-radius: 13px; }"
        "QTabBar#toolbarTabs { background: transparent; }"
        "QTabBar#toolbarTabs::tab { color: palette(window-text); background: transparent; border: 1px solid transparent; border-radius: 11px; padding: 3px 16px; margin: 0; font-size: 12px; font-weight: 500; }"
        "QTabBar#toolbarTabs::tab:hover { background: rgba(128, 128, 128, 45); }"
        // The chosen group is blue; while its band is open it is also raised.
        "QTabBar#toolbarTabs::tab:selected { color: #2a82da; background: transparent; }"
        "QTabBar#toolbarTabs[bandOpen=\"true\"]::tab:selected { background: palette(base); border-color: rgba(42, 130, 218, 120); }"));
    auto* row = new QHBoxLayout(this);
    row->setContentsMargins(0, 0, 0, 0);
    auto* segment = new QFrame(this);
    segment->setObjectName(QStringLiteral("toolbarSegment"));
    auto* segmentLayout = new QHBoxLayout(segment);
    segmentLayout->setContentsMargins(2, 2, 2, 2);
    segmentLayout->setSpacing(0);
    _tabs = new QTabBar(segment);
    _tabs->setObjectName(QStringLiteral("toolbarTabs"));
    _tabs->setAutoFillBackground(false);
    _tabs->setExpanding(false);
    _tabs->setDrawBase(false);
    for (int i = 0; i < RibbonState::TabCount; ++i)
        _tabs->addTab(QString());
    retranslate();
    segmentLayout->addWidget(_tabs);
    row->addWidget(segment);

    RibbonState& state = RibbonState::instance();
    _tabs->setCurrentIndex(state.tab());
    syncOpenLook();
    // A click, also on the chosen group: another group opens its band, the open group closes it again.
    connect(_tabs, &QTabBar::tabBarClicked, this, [](int index) {
        RibbonState& s = RibbonState::instance();
        if (s.isOpen() && s.tab() == index) {
            s.setOpen(false);
        }
        else {
            s.setTab(index);
            s.setOpen(true);
        }
    });
    connect(&state, &RibbonState::tabChanged, this, [this](int tab) {
        const QSignalBlocker blocker(_tabs);
        _tabs->setCurrentIndex(tab);
    });
    connect(&state, &RibbonState::openChanged, this, &RibbonTabStrip::syncOpenLook);
    connect(&LanguageManager::instance(), &LanguageManager::languageChanged, this, &RibbonTabStrip::retranslate);
}

void RibbonTabStrip::syncOpenLook()
{
    _tabs->setProperty("bandOpen", RibbonState::instance().isOpen());
    _tabs->style()->unpolish(_tabs);
    _tabs->style()->polish(_tabs);
    _tabs->update();
}

// Named by what the person is doing, not by menu.
void RibbonTabStrip::retranslate()
{
    _tabs->setTabText(RibbonState::Project, tr("Project"));
    _tabs->setTabText(RibbonState::View, tr("View"));
    _tabs->setTabText(RibbonState::Model, tr("Model"));
    _tabs->setTabText(RibbonState::Visualize, tr("Visualize"));
    _tabs->setTabToolTip(RibbonState::Project, tr("New, open, save, import, export and print"));
    _tabs->setTabToolTip(RibbonState::View, tr("Cameras, views, display modes and selection"));
    _tabs->setTabToolTip(RibbonState::Model, tr("Analyse and edit meshes"));
    _tabs->setTabToolTip(RibbonState::Visualize, tr("Ray tracing, simulation and plots"));
}
