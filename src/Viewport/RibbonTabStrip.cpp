#include "RibbonTabStrip.h"
#include "RibbonState.h"
#include "LanguageManager.h"
#include <QFrame>
#include <QIcon>
#include <QHBoxLayout>
#include <QSignalBlocker>
#include <QStyle>
#include <QTabBar>
#include <QToolButton>

RibbonTabStrip::RibbonTabStrip(QWidget* parent) : QWidget(parent)
{
    setObjectName(QStringLiteral("ribbonTabStrip"));
    setStyleSheet(QStringLiteral(
        "QFrame#toolbarSegment { background: rgba(128, 128, 128, 40); border: none; border-radius: 6px; }"
        "QTabBar#toolbarTabs { background: transparent; }"
        "QTabBar#toolbarTabs::tab { color: palette(window-text); background: transparent; border: 1px solid transparent; border-radius: 4px; padding: 4px 16px; margin: 0; font-size: 13px; font-weight: 600; }"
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
    // Keep the band open (pinned) or let it close after use; the View menu item does the same.
    _pin = new QToolButton(this);
    _pin->setCheckable(true);
    _pin->setAutoRaise(true);
    _pin->setIconSize(QSize(16, 16));
    _pin->setFixedSize(26, 26);
    row->addWidget(_pin);
    connect(_pin, &QToolButton::toggled, this, [](bool pinned) { RibbonState::instance().setPinned(pinned); });
    connect(&RibbonState::instance(), &RibbonState::pinnedChanged, this, &RibbonTabStrip::syncPin);
    syncPin();
    auto* divider = new QFrame(this);
    divider->setFrameShape(QFrame::VLine);
    divider->setFrameShadow(QFrame::Plain);
    divider->setStyleSheet(QStringLiteral("color: rgba(128, 128, 128, 120);"));
    row->addSpacing(4);
    row->addWidget(divider);
    row->addSpacing(4);    RibbonState& state = RibbonState::instance();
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

void RibbonTabStrip::syncPin()
{
    const bool pinned = RibbonState::instance().isPinned();
    const QSignalBlocker blocker(_pin);
    _pin->setChecked(pinned);
    _pin->setIcon(QIcon(pinned ? QStringLiteral(":/icons/res/pin.png") : QStringLiteral(":/icons/res/unpin.png")));
    const QString text = pinned ? tr("The ribbon stays open - click to let it close after use") : tr("Keep the ribbon open");
    _pin->setToolTip(text);
    _pin->setAccessibleName(text);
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
    if (_pin) syncPin(); // the constructor translates the tabs before the pin exists
}
