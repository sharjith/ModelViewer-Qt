#include "Workbench/WorkbenchSettings.h"
#include "ViewportSettings.h"
#include "TabbedViewportToolbar.h"
#include "ViewToolbar.h"
#include "ToolsToolbar.h"
#include "FileToolbar.h"
#include "MainWindow.h"
#include "ModelViewer.h"
#include "RtRenderDialog.h"
#include "Plot3DPanel.h"
#include "FlyOutViewButton.h"
#include "LanguageManager.h"
#include <QAction>
#include <QApplication>
#include <QCursor>
#include <QEvent>
#include <QFrame>
#include <QHBoxLayout>
#include <QMenu>
#include <QPainter>
#include <QPropertyAnimation>
#include <QStackedWidget>
#include <QTabBar>
#include <QTimer>
#include <QToolButton>
#include <QSettings>
#include <QSignalBlocker>
#include <QVBoxLayout>
#include <algorithm>

static QIcon simulationFieldIcon()
{
    QPixmap image(40, 40);
    image.fill(Qt::transparent);
    QPainter painter(&image);
    painter.setRenderHint(QPainter::Antialiasing);
    const QPolygon field { QPoint(6, 12), QPoint(23, 5), QPoint(31, 13), QPoint(27, 29), QPoint(13, 35), QPoint(5, 25) };
    QLinearGradient colors(7, 30, 29, 7);
    colors.setColorAt(0, QColor("#2476cf"));
    colors.setColorAt(0.32, QColor("#40c4d4"));
    colors.setColorAt(0.6, QColor("#91cf67"));
    colors.setColorAt(0.8, QColor("#efc653"));
    colors.setColorAt(1, QColor("#e76a55"));
    painter.setPen(QPen(QColor("#d0dce5"), 1.2));
    painter.setBrush(colors);
    painter.drawPolygon(field);
    painter.setPen(QPen(QColor("#203e58"), 0.9));
    painter.drawLine(QPoint(6, 12), QPoint(17, 16));
    painter.drawLine(QPoint(17, 16), QPoint(23, 5));
    painter.drawLine(QPoint(17, 16), QPoint(31, 13));
    painter.drawLine(QPoint(17, 16), QPoint(27, 29));
    painter.drawLine(QPoint(17, 16), QPoint(13, 35));
    painter.drawLine(QPoint(17, 16), QPoint(5, 25));
    painter.drawLine(QPoint(5, 25), QPoint(27, 29));
    painter.setPen(QPen(QBrush(colors), 3.5, Qt::SolidLine, Qt::RoundCap));
    painter.drawLine(QPoint(35, 8), QPoint(35, 32));
    return QIcon(image);
}

TabbedViewportToolbar::TabbedViewportToolbar(QWidget* viewport) : QWidget(viewport), _viewport(viewport)
{
    setObjectName(QStringLiteral("tabbedViewportToolbar"));
    setAttribute(Qt::WA_StyledBackground);
    // Paint the translucent backing once, at the shared container level.
    setAutoFillBackground(false);
    setStyleSheet(QStringLiteral(
        "QToolTip { color: #ffffff; background-color: #0f766e; border: 1px solid white; }"
        "QWidget#tabbedViewportToolbar { background: rgba(255, 255, 255, 100); border: 1px solid rgba(100, 100, 100, 160); border-radius: 5px; }"
        "QStackedWidget#toolbarPages { background: transparent; border: none; }"
        // The groups are one segmented control: a single soft track, the chosen segment raised in it.
        "QFrame#toolbarSegment { background: rgba(30, 41, 59, 28); border: none; border-radius: 13px; }"
        "QTabBar#toolbarTabs { background: transparent; }"
        "QTabBar#toolbarTabs::tab { color: #334155; background: transparent; border: 1px solid transparent; border-radius: 11px; padding: 3px 16px; margin: 0; font-size: 12px; font-weight: 500; }"
        "QTabBar#toolbarTabs::tab:hover { background: rgba(255, 255, 255, 130); }"
        "QTabBar#toolbarTabs::tab:selected { color: #0f766e; background: #ffffff; border-color: rgba(15, 118, 110, 120); }"
        "QToolButton#toolbarPin { background: transparent; border: 1px solid transparent; border-radius: 4px; }"
        "QToolButton#toolbarPin:hover { background: rgba(15, 118, 110, 50); }"
        "QToolButton#toolbarPin:checked { background: rgba(15, 118, 110, 70); border-color: rgba(15, 118, 110, 150); }"));    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(3, 2, 3, 2);
    layout->setSpacing(0);
    auto* tabsRow = new QHBoxLayout;
    _tabs = new QTabBar(this);
    _tabs->setObjectName(QStringLiteral("toolbarTabs"));
    _tabs->setAutoFillBackground(false);
    _tabs->setExpanding(false);
    _tabs->setDrawBase(false);
    // Named by what the person is doing, not by menu: Project (new, open, save, export, print), View (cameras, display, selection),
    // Model (analyse and edit meshes), Visualize (ray tracing, simulation, plots). The positions are unchanged, so the stored tab still fits.
    for (int i = 0; i < 4; ++i)
        _tabs->addTab(QString());
    retranslateTabs();
    _pinButton = new QToolButton(this);
    _pinButton->setObjectName(QStringLiteral("toolbarPin"));
    _pinButton->setCheckable(true);
    _pinButton->setAutoRaise(true);
    _pinButton->setFocusPolicy(Qt::TabFocus);
    _pinButton->setIconSize(QSize(18, 18));
    _pinButton->setFixedSize(26, 26);
    // Balance the pin's width so the tabs remain centred in the toolbar.
    tabsRow->addSpacing(26);
    tabsRow->addStretch();
    auto* segment = new QFrame(this);
    segment->setObjectName(QStringLiteral("toolbarSegment"));
    auto* segmentLayout = new QHBoxLayout(segment);
    segmentLayout->setContentsMargins(2, 2, 2, 2);
    segmentLayout->setSpacing(0);
    segmentLayout->addWidget(_tabs);
    tabsRow->addWidget(segment);
    tabsRow->addStretch();
    tabsRow->addWidget(_pinButton);
    layout->addLayout(tabsRow);
    _pages = new QStackedWidget(this);
    _pages->setObjectName(QStringLiteral("toolbarPages"));
    _pages->setAutoFillBackground(false);
    _file = new FileToolbar(_pages);
    _standard = new ViewToolbar(viewport, _pages);
    _tools = new ToolsToolbar(_pages);
    _visualization = new QWidget(_pages);
    _visualization->setFixedHeight(64);
    _visualization->setStyleSheet(_tools->styleSheet());
    _pages->addWidget(_file);
    _pages->addWidget(_standard);
    _pages->addWidget(_tools);
    _pages->addWidget(_visualization);
    populateVisualization();
    layout->addWidget(_pages);
    _animation = new QPropertyAnimation(this, "pos", this);
    _animation->setDuration(220);
    _animation->setEasingCurve(QEasingCurve::OutCubic);
    _hideTimer = new QTimer(this);
    _hideTimer->setSingleShot(true);
    // Same delay as the Workbench canvas bar (setting UI/workbenchCanvasHideMs, milliseconds).
    _hideTimer->setInterval(WorkbenchSettings::canvasHideMs());
    connect(_pinButton, &QToolButton::toggled, this, [](bool pinned) {
        setPinnedPreference(pinned);
    });
    connect(_hideTimer, &QTimer::timeout, this, &TabbedViewportToolbar::tryHide);
    connect(_tabs, &QTabBar::currentChanged, this, [this](int index) {
        _standard->stopScrolling();
        _pages->setCurrentIndex(index);
        if (index == kVisualizationTab) refreshVisualizationButtons();
        ViewportSettings::setToolbarTab(index);
        reveal();
    });
    connect(_file, &FileToolbar::contentSizeChanged, this, &TabbedViewportToolbar::reposition);
    connect(_tools, &ToolsToolbar::commandRequested, this, &TabbedViewportToolbar::commandRequested);
    connect(_tools, &ToolsToolbar::contentSizeChanged, this, &TabbedViewportToolbar::reposition);
    connect(&LanguageManager::instance(), &LanguageManager::languageChanged, this, [this]() {
        retranslateTabs();
        updatePinButton();
        reposition();
    });
    installEventFilter(this);
    connect(qApp, &QApplication::focusChanged, this, [this](QWidget*, QWidget* now) {
        if (now && (now == this || isAncestorOf(now))) reveal();
        else if (!_pinned && !_hideTimer->isActive()) _hideTimer->start();
    });
    // The tab last used (Standard on a first run); the stored value is the tab's position.
    {
        const int stored = ViewportSettings::toolbarTab(kStandardTab);
        const int tab = (stored >= 0 && stored < _tabs->count()) ? stored : kStandardTab;
        const QSignalBlocker blocker(_tabs);
        _tabs->setCurrentIndex(tab);
        _pages->setCurrentIndex(tab);
    }
    reposition();
    applyPinned(ViewportSettings::toolbarPinned());
}

void TabbedViewportToolbar::populateVisualization()
{
    auto* window = MainWindow::mainWindow();
    auto* row = new QHBoxLayout(_visualization);
    row->setContentsMargins(2, 2, 2, 2);
    row->setSpacing(3);
    row->addStretch();

    auto* rayMenuAction = window ? window->findChild<QAction*>(QStringLiteral("actionRayTracing")) : nullptr;
    auto* simulationAction = window ? window->findChild<QAction*>(QStringLiteral("actionOpenSimulationResult")) : nullptr;
    auto* compareAction = window ? window->findChild<QAction*>(QStringLiteral("actionSimulationCompare")) : nullptr;
    auto* plotMenuAction = window ? window->findChild<QAction*>(QStringLiteral("actionAdd3DPlot")) : nullptr;

    _rayButton = new QToolButton(_visualization);
    _rayAction = new QAction(rayMenuAction ? rayMenuAction->icon() : QIcon(), tr("Ray Tracing"), this);
    _rayAction->setCheckable(true);
    _rayButton->setDefaultAction(_rayAction);
    _rayButton->setIconSize(QSize(40, 40));
    _rayButton->setAutoRaise(true);
    row->addWidget(_rayButton);
    connect(_rayAction, &QAction::triggered, this, [this, rayMenuAction]() {
        auto* viewer = visualizationDocument();
        auto* dialog = viewer ? viewer->findChild<RtRenderDialog*>(QString(), Qt::FindDirectChildrenOnly) : nullptr;
        if (dialog && dialog->isVisible()) dialog->close();
        else if (rayMenuAction) rayMenuAction->trigger();
        refreshVisualizationButtons();
    });

    auto* simulationButton = new FlyOutViewButton(_visualization);
    auto* simulationPrimary = new QAction(simulationFieldIcon(), tr("Simulation"), this);
    simulationPrimary->setEnabled(simulationAction && simulationAction->isEnabled());
    simulationButton->setDefaultAction(simulationPrimary);
    simulationButton->setIconSize(QSize(40, 40));
    auto* simulationMenu = new QMenu(simulationButton);
    simulationMenu->setStyleSheet(FlyOutViewButton::menuStyleSheet());
    if (simulationAction) simulationMenu->addAction(simulationAction);
    auto* simulationControls = simulationMenu->addAction(tr("Simulation Results Controls"));
    if (compareAction) simulationMenu->addAction(compareAction);
    simulationButton->setMenu(simulationMenu);
    simulationButton->setPopupMode(QToolButton::DelayedPopup);
    row->addWidget(simulationButton);
    connect(simulationPrimary, &QAction::triggered, this, [simulationAction]() {
        if (simulationAction) simulationAction->trigger();
    });
    if (simulationAction)
        connect(simulationAction, &QAction::changed, simulationPrimary,
            [simulationPrimary, simulationAction]() { simulationPrimary->setEnabled(simulationAction->isEnabled()); });
    connect(simulationControls, &QAction::triggered, this, [window]() {
        if (window) window->showSimulationResultsControls();
    });

    _plotButton = new FlyOutViewButton(_visualization);
    _plotAction = new QAction(plotMenuAction ? plotMenuAction->icon() : QIcon(), tr("Plot 3D"), this);
    _plotAction->setCheckable(true);
    _plotButton->setDefaultAction(_plotAction);
    _plotButton->setIconSize(QSize(40, 40));
    auto* plotMenu = new QMenu(_plotButton);
    plotMenu->setStyleSheet(FlyOutViewButton::menuStyleSheet());
    if (plotMenuAction) plotMenu->addAction(plotMenuAction);
    auto* plotControls = plotMenu->addAction(tr("3D Plot Controls"));
    _plotButton->setMenu(plotMenu);
    _plotButton->setPopupMode(QToolButton::DelayedPopup);
    row->addWidget(_plotButton);
    row->addStretch();
    connect(_plotAction, &QAction::triggered, this, [this, plotMenuAction]() {
        auto* viewer = visualizationDocument();
        auto* dialog = viewer ? viewer->findChild<Plot3DPanel*>(QString(), Qt::FindDirectChildrenOnly) : nullptr;
        if (dialog && dialog->isVisible()) dialog->hide();
        else if (plotMenuAction) plotMenuAction->trigger();
        refreshVisualizationButtons();
    });
    connect(plotControls, &QAction::triggered, this, [window]() {
        if (window) window->showPlot3DControls();
    });
    for (QAction* action : { rayMenuAction, simulationAction, plotMenuAction })
        if (action) connect(action, &QAction::changed, this, &TabbedViewportToolbar::refreshVisualizationButtons);
    for (QAction* action : { rayMenuAction, plotMenuAction })
        if (action) connect(action, &QAction::triggered, this,
            [this]() { QTimer::singleShot(0, this, &TabbedViewportToolbar::refreshVisualizationButtons); });
    connect(&LanguageManager::instance(), &LanguageManager::languageChanged, this,
        [this, simulationPrimary, simulationControls, plotControls]() {
            _rayAction->setText(tr("Ray Tracing"));
            simulationPrimary->setText(tr("Simulation"));
            simulationControls->setText(tr("Simulation Results Controls"));
            _plotAction->setText(tr("Plot 3D"));
            plotControls->setText(tr("3D Plot Controls"));
        });
    refreshVisualizationButtons();
}

ModelViewer* TabbedViewportToolbar::visualizationDocument() const
{
    for (QWidget* widget = _viewport; widget; widget = widget->parentWidget())
        if (auto* viewer = qobject_cast<ModelViewer*>(widget)) return viewer;
    return nullptr;
}

void TabbedViewportToolbar::refreshVisualizationButtons()
{
    auto* window = MainWindow::mainWindow();
    auto* viewer = visualizationDocument();
    const bool active = window && window->isActiveDocument(viewer);
    auto* ray = viewer ? viewer->findChild<RtRenderDialog*>(QString(), Qt::FindDirectChildrenOnly) : nullptr;
    auto* plot = viewer ? viewer->findChild<Plot3DPanel*>(QString(), Qt::FindDirectChildrenOnly) : nullptr;
    if (ray) ray->installEventFilter(this);
    if (plot) plot->installEventFilter(this);
    if (_rayAction) {
        _rayAction->setEnabled(active);
        _rayAction->setChecked(ray && ray->isVisible());
    }
    if (_plotAction) {
        _plotAction->setEnabled(active);
        _plotAction->setChecked(plot && plot->isVisible());
    }
}

void TabbedViewportToolbar::reposition()
{
    _animation->stop();
    _tabs->ensurePolished();
    const int desired = std::max({ _file->sizeHint().width(), _standard->sizeHint().width(), _tools->sizeHint().width(), _visualization->sizeHint().width() }) + 6;
    const int w = std::max(1, std::min(desired, _viewport->width() - 20));
    const QMargins margins = layout()->contentsMargins();
    const int pageHeight = std::max({ _file->sizeHint().height(), _standard->sizeHint().height(), _tools->sizeHint().height(), _visualization->sizeHint().height() });
    const int h = pageHeight + std::max(_tabs->sizeHint().height(), _pinButton->height())
        + margins.top() + margins.bottom();
    setFixedSize(w, h);
    move((_viewport->width() - w) / 2, _revealed ? _viewport->height() - h - 10 : _viewport->height() + 2);
}
void TabbedViewportToolbar::reveal()
{
    _hideTimer->stop();
    raise();
    if (_revealed) return;
    _revealed = true;
    _animation->stop();
    _animation->setStartValue(pos());
    _animation->setEndValue(QPoint(x(), _viewport->height() - height() - 10));
    _animation->start();
}
bool TabbedViewportToolbar::isInteracting() const
{
    QWidget* focus = QApplication::focusWidget();
    bool visualizationMenuVisible = false;
    for (QMenu* menu : _visualization->findChildren<QMenu*>())
        visualizationMenuVisible = visualizationMenuVisible || menu->isVisible();
    return underMouse() || (focus && (focus == this || isAncestorOf(focus)))
        || _standard->isFlyoutMenuVisible() || _tools->isFlyoutMenuVisible() || _file->isMenuVisible()
        || visualizationMenuVisible;
}
void TabbedViewportToolbar::tryHide()
{
    if (_pinned) {
        _hideTimer->stop();
        return;
    }
    const QPoint p = _viewport->mapFromGlobal(QCursor::pos());
    if (isInteracting() || (p.y() >= _viewport->height() - 30 && p.y() <= _viewport->height() && p.x() >= x() && p.x() <= x() + width())) {
        _hideTimer->start();
        return;
    }
    if (!_revealed) return;
    _revealed = false;
    _standard->stopScrolling();
    _animation->stop();
    _animation->setStartValue(pos());
    _animation->setEndValue(QPoint(x(), _viewport->height() + 2));
    _animation->start();
}
void TabbedViewportToolbar::trackPointer(const QPoint& p)
{
    if (_pinned || (p.y() >= _viewport->height() - 30 && p.x() >= x() && p.x() <= x() + width()) || isInteracting()) reveal();
    else if (!_hideTimer->isActive()) _hideTimer->start();
}
bool TabbedViewportToolbar::eventFilter(QObject* watched, QEvent* event)
{
    if (watched == this && event->type() == QEvent::Enter) reveal();
    if (watched == this && event->type() == QEvent::Leave && !_pinned) _hideTimer->start();
    if (watched != this && (event->type() == QEvent::Show || event->type() == QEvent::Hide))
        QTimer::singleShot(0, this, &TabbedViewportToolbar::refreshVisualizationButtons);
    return QWidget::eventFilter(watched, event);
}

void TabbedViewportToolbar::applyPinned(bool pinned)
{
    const bool changed = _pinned != pinned;
    _pinned = pinned;
    const QSignalBlocker blocker(_pinButton);
    _pinButton->setChecked(pinned);
    updatePinButton();
    if (pinned) reveal();
    else _hideTimer->start();
    if (changed) emit pinnedChanged(pinned);
}

void TabbedViewportToolbar::retranslateTabs()
{
    _tabs->setTabText(kFileTab, tr("Project"));
    _tabs->setTabText(kStandardTab, tr("View"));
    _tabs->setTabText(kToolsTab, tr("Model"));
    _tabs->setTabText(kVisualizationTab, tr("Visualize"));
    _tabs->setTabToolTip(kFileTab, tr("New, open, save, import, export and print"));
    _tabs->setTabToolTip(kStandardTab, tr("Cameras, views, display modes and selection"));
    _tabs->setTabToolTip(kToolsTab, tr("Analyse and edit meshes"));
    _tabs->setTabToolTip(kVisualizationTab, tr("Ray tracing, simulation and plots"));
}

void TabbedViewportToolbar::setPinnedPreference(bool pinned)
{
    ViewportSettings::setToolbarPinned(pinned);
    for (QWidget* widget : QApplication::allWidgets()) {
        if (auto* toolbar = qobject_cast<TabbedViewportToolbar*>(widget))
            toolbar->applyPinned(pinned);
    }
}

void TabbedViewportToolbar::updatePinButton()
{
    _pinButton->setIcon(QIcon(_pinned ? QStringLiteral(":/icons/res/pin.png")
                                   : QStringLiteral(":/icons/res/unpin.png")));
    const QString text = _pinned ? tr("Allow toolbar to hide automatically") : tr("Keep toolbar visible");
    _pinButton->setToolTip(text);
    _pinButton->setAccessibleName(text);
}
