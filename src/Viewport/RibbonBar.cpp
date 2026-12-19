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
#include "RibbonGroups.h"
#include "RibbonState.h"
#include "LanguageManager.h"
#include <QAction>
#include <QApplication>
#include <QCursor>
#include <QElapsedTimer>
#include <QEvent>
#include <QFrame>
#include <QHBoxLayout>
#include <QMenu>
#include <QPainter>
#include <QShortcut>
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
    setAutoFillBackground(false);
    // The band of the ribbon: one group's buttons in captioned clusters, laid over the top of the viewport while a group is open. The
    // groups themselves are chosen in the window's top row (RibbonTabStrip); the shared choice lives in RibbonState.
    setStyleSheet(QStringLiteral(
        "QToolTip { color: #ffffff; background-color: #2a82da; border: 1px solid white; }"
        "QStackedWidget#toolbarPages { background: transparent; border: none; }"));
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(6, 4, 6, 4);
    layout->setSpacing(0);
    _pages = new QStackedWidget(this);
    _pages->setObjectName(QStringLiteral("toolbarPages"));
    _pages->setAutoFillBackground(false);
    _file = new FileToolbar(_pages);
    _standard = new ViewToolbar(viewport, _pages);
    _tools = new ToolsToolbar(_pages);
    _visualization = new QWidget(_pages);
    _visualization->setFixedHeight(RibbonGroups::kPageHeight);
    _visualization->setStyleSheet(_tools->styleSheet());
    _pages->addWidget(_file);
    _pages->addWidget(_standard);
    _pages->addWidget(_tools);
    _pages->addWidget(_visualization);
    populateVisualization();
    layout->addWidget(_pages);
    RibbonState& state = RibbonState::instance();
    connect(&state, &RibbonState::tabChanged, this, &TabbedViewportToolbar::applyTab);
    connect(&state, &RibbonState::openChanged, this, &TabbedViewportToolbar::applyOpen);
    connect(&state, &RibbonState::pinnedChanged, this, [this]() { update(); });
    connect(_file, &FileToolbar::contentSizeChanged, this, &TabbedViewportToolbar::reposition);
    connect(_tools, &ToolsToolbar::commandRequested, this, &TabbedViewportToolbar::commandRequested);
    connect(_tools, &ToolsToolbar::contentSizeChanged, this, &TabbedViewportToolbar::reposition);
    connect(&LanguageManager::instance(), &LanguageManager::languageChanged, this, &TabbedViewportToolbar::reposition);
    // A click in the viewport (outside the band) or Escape closes the band, unless it is pinned open.
    _viewport->installEventFilter(this);
    auto* escape = new QShortcut(QKeySequence(Qt::Key_Escape), this);
    escape->setContext(Qt::WidgetWithChildrenShortcut);
    connect(escape, &QShortcut::activated, this, []() {
        if (!RibbonState::instance().isPinned()) RibbonState::instance().setOpen(false);
    });
    applyTab(state.tab());
    reposition();
    applyOpen(state.isOpen());
}
void TabbedViewportToolbar::populateVisualization()
{
    auto* window = MainWindow::mainWindow();
    auto* row = new QHBoxLayout(_visualization);
    row->setContentsMargins(2, 2, 2, 2);
    row->setSpacing(3);
    const auto divider = [this, row]() {
        auto* line = new QFrame(_visualization);
        line->setFrameShape(QFrame::VLine);
        row->addWidget(line);
    };

    auto* rayMenuAction = window ? window->findChild<QAction*>(QStringLiteral("actionRayTracing")) : nullptr;
    auto* simulationAction = window ? window->findChild<QAction*>(QStringLiteral("actionOpenSimulationResult")) : nullptr;
    auto* compareAction = window ? window->findChild<QAction*>(QStringLiteral("actionSimulationCompare")) : nullptr;
    auto* plotMenuAction = window ? window->findChild<QAction*>(QStringLiteral("actionAdd3DPlot")) : nullptr;

    _rayButton = new QToolButton(_visualization);
    _rayAction = new QAction(rayMenuAction ? rayMenuAction->icon() : QIcon(), tr("Ray Tracing"), this);
    _rayAction->setCheckable(true);
    _rayButton->setDefaultAction(_rayAction);
    _rayButton->setIconSize(QSize(RibbonGroups::kIconSize, RibbonGroups::kIconSize));
    _rayButton->setAutoRaise(true);
    row->addWidget(_rayButton);
    divider();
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
    simulationButton->setIconSize(QSize(RibbonGroups::kIconSize, RibbonGroups::kIconSize));
    auto* simulationMenu = new QMenu(simulationButton);
    simulationMenu->setStyleSheet(FlyOutViewButton::menuStyleSheet());
    if (simulationAction) simulationMenu->addAction(simulationAction);
    auto* simulationControls = simulationMenu->addAction(tr("Simulation Results Controls"));
    if (compareAction) simulationMenu->addAction(compareAction);
    simulationButton->setMenu(simulationMenu);
    simulationButton->setPopupMode(QToolButton::DelayedPopup);
    row->addWidget(simulationButton);
    divider();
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
    _plotButton->setIconSize(QSize(RibbonGroups::kIconSize, RibbonGroups::kIconSize));
    auto* plotMenu = new QMenu(_plotButton);
    plotMenu->setStyleSheet(FlyOutViewButton::menuStyleSheet());
    if (plotMenuAction) plotMenu->addAction(plotMenuAction);
    auto* plotControls = plotMenu->addAction(tr("3D Plot Controls"));
    _plotButton->setMenu(plotMenu);
    _plotButton->setPopupMode(QToolButton::DelayedPopup);
    row->addWidget(_plotButton);
    row->addStretch();
    RibbonGroups::apply(row, { tr("Render"), tr("Simulation"), tr("Plot") });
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

// Over the top of the viewport, the full width, as tall as the chosen page.
void TabbedViewportToolbar::reposition()
{
    const QMargins margins = layout()->contentsMargins();
    const int pageHeight = std::max({ _file->sizeHint().height(), _standard->sizeHint().height(), _tools->sizeHint().height(), _visualization->sizeHint().height() });
    QWidget* host = parentWidget() ? parentWidget() : _viewport;
    setGeometry(0, 0, host->width(), pageHeight + margins.top() + margins.bottom());
}

void TabbedViewportToolbar::applyTab(int tab)
{
    _standard->stopScrolling();
    _pages->setCurrentIndex(tab);
    if (tab == RibbonState::Visualize) refreshVisualizationButtons();
}

void TabbedViewportToolbar::applyOpen(bool open)
{
    if (open && !_suppressed) {
        reposition();
        show();
        raise();
        if (_pages->currentIndex() == RibbonState::Visualize) refreshVisualizationButtons();
    }
    else {
        _standard->stopScrolling();
        hide();
    }
    emit shownChanged();
}

void TabbedViewportToolbar::attachTo(QWidget* host)
{
    setParent(host);
    applyOpen(RibbonState::instance().isOpen());
}

// The Workbench layout has no ribbon: the band stays away there whatever the shared state says.
void TabbedViewportToolbar::setSuppressed(bool suppressed)
{
    _suppressed = suppressed;
    applyOpen(RibbonState::instance().isOpen());
}

void TabbedViewportToolbar::paintEvent(QPaintEvent*)
{
    QPainter painter(this);
    QColor panel = palette().color(QPalette::Window);
    // Floating over the model it is nearly clear; pinned open it sits above the viewport, where there is nothing to see through to (and a clear
    // panel would leave remnants of what was drawn there before), so it is solid.
    panel.setAlpha(RibbonState::instance().isPinned() ? 255 : 28);
    painter.fillRect(rect(), panel);
    painter.setPen(QColor(128, 128, 128, 120));
    painter.drawLine(0, height() - 1, width(), height() - 1);
}

bool TabbedViewportToolbar::eventFilter(QObject* watched, QEvent* event)
{
    if (watched == _viewport && event->type() == QEvent::MouseButtonPress && isVisible()
        && !RibbonState::instance().isPinned())
        RibbonState::instance().setOpen(false);
    if (watched != this && watched != _viewport && (event->type() == QEvent::Show || event->type() == QEvent::Hide))
        QTimer::singleShot(0, this, &TabbedViewportToolbar::refreshVisualizationButtons);
    return QWidget::eventFilter(watched, event);
}