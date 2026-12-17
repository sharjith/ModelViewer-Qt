
#include <QApplication>
#include <QCoreApplication>
#include <QCursor>
#include <QEventLoop>
#include <QMessageBox>
#include <QFileDialog>
#include <QFileInfo>
#include <QDir>
#include <QSettings>
#include <QSignalBlocker>
#include <QResizeEvent>
#include <QInputDialog>
#include <QLineEdit>
#include <QFontMetrics>
#include <QFont>
#include <QMouseEvent>
#include <QPainterPath>
#include <QComboBox>
#include <QDialog>
#include <QFontInfo>
#include <QGridLayout>
#include <QGroupBox>
#include <QDialogButtonBox>
#include <QPlainTextEdit>
#include <QListWidget>

#ifdef _WIN32
#include <windows.h>
#endif

#include "ModelViewerApplication.h"
#include "MainWindow.h"
#include "StatusBalloon.h"
#include "AboutDialog.h"
#include "QuickHelpDialog.h"
#include "StartPageWidget.h"
#include "WhatsNew.h"
#include <QTimer>
#include "TutorialDialog.h"
#include "Logger.h"
#include "ui_MainWindow.h"
#include "ModelViewer.h"
#include "UnsavedChangesDialog.h"
#include "ThemeManager.h"
#include "LanguageManager.h"
#include "StartupSplash.h"
#include "TextShrink.h"
#include "ViewportWidget.h"
#include "ToolsToolbar.h"
#include <QtOpenGL>
#include <QProgressBar>
#include <QPushButton>
#include <QUuid>
#include <utility>

#include "PathUtils.h"
#include "ReportExportDialog.h"
#include "BatchRenderViewsDialog.h"
#include "MassPropertiesDialog.h"
#include "RtRenderDialog.h"
#include "MeasurementDialog.h"
#include "AnnotationDialog.h"
#include "SurfaceAnalysisDialog.h"

#include <QMdiArea>
#include <QMdiSubWindow>
#include <QScopedValueRollback>
#include <QDockWidget>
#include <QAbstractScrollArea>
#include <QBrush>
#include <QLabel>
#include <QCheckBox>
#include <QVBoxLayout>
#include <QHBoxLayout>
#include <QTabWidget>
#include <QSplitter>
#include <QTabBar>
#include <QToolBar>
#include <QActionGroup>
#include <QStackedWidget>
#include <QToolButton>
#include <QMenu>
#include <memory>
#include <iterator>
#include <QPainter>
#include <QWidgetAction>
#include <QProxyStyle>
#include <QFrame>
#include <QHelpEvent>
#include <QToolTip>
#include <QSet>
#include <algorithm>
#include <cmath>
#include <QStyle>
#include <type_traits>
#include <QScrollArea>
#include <QScrollBar>
#include <QShortcut>
#include <functional>
#include <QPointer>
#include "MaterialPropertiesPanel.h"
#include "ObjectTransformPanel.h"
#include "VisualizationEnvironmentPanel.h"
#include "InspectorDensity.h"
#include "Plot3DPanel.h"
#include "Plot3DControlsPanel.h"
#include "MaterialPreviewWidget.h"
#include "MaterialVariantsPanel.h"
#include "AnimationsPanel.h"
#include "CamerasPanel.h"
#include "SelectionSetsPanel.h"
#include "SceneStatesPanel.h"
#include "SimulationPanel.h"
#include "SceneTreeWidget.h"

#if defined _WIN32 && QT_VERSION_MAJOR == 5
#include <QWinTaskbarProgress>
#include <QWinTaskbarButton>
#endif

int MainWindow::_viewerCount = 1;
MainWindow* MainWindow::_mainWindow = nullptr;
QuickHelpDialog* MainWindow::_helpDialog = nullptr;
std::atomic_bool MainWindow::_fileLoadCancelRequested{false};

MainWindow::MainWindow(QWidget* parent)
	: QMainWindow(parent)
{
	ui = new Ui::MainWindow();
	ui->setupUi(this);
    setupViewMenus();

	// Importer warnings are reported here after a load; the action stays disabled until there is something to show.
	_importWarningsAction = new QAction(QIcon(":/icons/res/import_warnings.png"), tr("Last Import Warnings..."), this);
	_importWarningsAction->setEnabled(false);
	_importWarningsAction->setToolTip(tr("Show the warnings the importer reported for the most recently loaded file."));
	connect(_importWarningsAction, &QAction::triggered, this, [this] { showImportWarningsDialog(); });
	ui->menuHelp->insertAction(ui->actionAbout, _importWarningsAction);

	// Explicit, rather than relying purely on Windows extracting the icon from the exe's embedded
	// .rc resource ("A", res/ModelViewer.ico - same file, bundled into the qrc under this path
	// specifically for this) as it did previously. That static, startup-time extraction looked
	// fine initially, but Windows can later re-query the LIVE window's icon via WM_GETICON - e.g.
	// after resuming from screen lock/idle, a display/DPI reconfiguration, or an Explorer restart -
	// and a QWidget that never had setWindowIcon() called has nothing to answer with, so Windows
	// falls back to its own generic default EXE icon in the taskbar. Setting it explicitly here
	// means Qt always has a real icon on hand regardless of when/why it gets re-queried.
	setWindowIcon(QIcon(":/icons/res/ModelViewer.ico"));

	// Set the application theme based on user settings - deliberately done
	// here, before any dock/panel below is constructed (rather than its
	// original spot much later in this constructor). Those panels are now
	// single shared instances built directly in this constructor (see the
	// "Properties dock" comment below) rather than per-document, unlike
	// ModelViewer's own widgets (e.g. its Scene Tree search box), which are
	// only ever constructed later via main.cpp's createMdiChild() - i.e.
	// always after this whole constructor, and thus always after the theme
	// is applied. A shared panel built before setTheme() forces
	// qApp->setStyle(QStyleFactory::create("Fusion")) constructs any native
	// controls with private, style-dependent sub-widgets (confirmed via
	// investigation: QLineEdit's built-in clear button specifically) against
	// the pre-Fusion default style, and they don't necessarily repaint
	// correctly once the style is swapped out from under them afterward -
	// exactly the "MaterialPropertiesPanel's search box clear icon never
	// appears, the per-document Scene Tree one does" symptom that traced
	// back to this ordering difference.
	QSettings themeSettings(QCoreApplication::organizationName(), QCoreApplication::applicationName());
	int themeSettingValue = themeSettings.value("comboBoxTheme", 0).toInt();

	StartupSplash::report(tr("Applying theme..."), 20);
	ThemeManager* themeManager = new ThemeManager(this);
	themeManager->setTheme(static_cast<ThemeManager::Theme>(themeSettingValue));

#if QT_VERSION >= QT_VERSION_CHECK(6, 5, 0)
	connect(qApp->styleHints(), &QStyleHints::colorSchemeChanged,
			themeManager, [themeManager](Qt::ColorScheme scheme) {
		themeManager->applyThemeForColorScheme(scheme == Qt::ColorScheme::Dark);
	});
#else
	// Use polling timer fallback for older Qt versions
	QTimer* themeCheckTimer = new QTimer(qApp);
	connect(themeCheckTimer, &QTimer::timeout, [themeManager]() {
		static bool lastDarkMode = themeManager->isSystemInDarkMode();
		bool currentDarkMode = themeManager->isSystemInDarkMode();

		if (currentDarkMode != lastDarkMode) {
			themeManager->applyThemeForColorScheme(currentDarkMode);
			lastDarkMode = currentDarkMode;
		}
	});
	themeCheckTimer->start(1000);
#endif

	StartupSplash::report(tr("Creating panels and docks..."), 30);

	// Documents live in a native QMdiArea (tabbed, with tiling/cascading/
	// restoring and most-recently-used Next/Previous via
	// ActivationHistoryOrder, all built in) - built programmatically here
	// rather than via the .ui file, matching this constructor's existing
	// style for everything below. Most properties mirror the pre-Qt-ADS
	// .ui definition of this widget (viewMode is the one deliberate
	// departure - see below).
	{
		_mdiArea = new QMdiArea();
		_mdiArea->setAutoFillBackground(false);
		_mdiArea->setVerticalScrollBarPolicy(Qt::ScrollBarAsNeeded);
		_mdiArea->setHorizontalScrollBarPolicy(Qt::ScrollBarAsNeeded);
		_mdiArea->setSizeAdjustPolicy(QAbstractScrollArea::AdjustToContents);
		_mdiArea->setBackground(QBrush(QColor(35, 35, 35)));
		_mdiArea->setActivationOrder(QMdiArea::ActivationHistoryOrder);
		// TabbedView, not the pre-Qt-ADS default of SubWindowView - gives a
		// real tab bar across the top of the document area. tileSubWindows()/
		// cascadeSubWindows() (see on_actionTile*/on_actionCascade_triggered())
		// still work in this mode - confirmed via Qt's own source
		// (qmdiarea.cpp): neither function nor the QMdiAreaPrivate::rearrange()
		// they both funnel through checks viewMode at all.
		_mdiArea->setViewMode(QMdiArea::TabbedView);
		// Document mode for a cleaner/flatter tab bar, closable (per-tab close
		// button, handled internally by QMdiArea - closes the underlying
		// QMdiSubWindow the same as the existing Close action) and movable
		// (drag-to-reorder) tabs, and North to match every other tab widget
		// in this app (_documentTabWidget/_propertiesTabWidget above).
		_mdiArea->setDocumentMode(true);
		_mdiArea->setTabsClosable(true);
		_mdiArea->setTabsMovable(true);
		_mdiArea->setTabPosition(QTabWidget::North);
		if (auto* tabBar = _mdiArea->findChild<QTabBar*>())
			tabBar->installEventFilter(this);

		// _rightPanelWindow hosts the Document/Properties/Environment docks (added further below) instead of this
		// outer MainWindow - see _rightPanelWindow's own doc comment (header) for why. Qt::Widget clears the Window
		// flag QMainWindow's constructor sets unconditionally, regardless of parent - without it, this would try to
		// render as a second top-level window instead of embedding into _rightPanelSplitter below.
		_rightPanelWindow = new QMainWindow();
		_rightPanelWindow->setWindowFlags(Qt::Widget);

		_rightPanelSplitter = new QSplitter(Qt::Horizontal);
		// Default true, kept explicit: this is the whole point of routing the dock column through a splitter pane
		// instead of relying on QMainWindow's own (non-collapsible) dock-area resize - see the header comment.
		_rightPanelSplitter->setChildrenCollapsible(true);
		_mdiClip = new QWidget();
		_mdiArea->setParent(_mdiClip);
		_mdiClip->installEventFilter(this);
		if (_rightPanelWindow) _rightPanelWindow->installEventFilter(this);
		_rightPanelSplitter->addWidget(_mdiClip);
		_rightPanelSplitter->addWidget(_rightPanelWindow);
		// The viewport is what should absorb extra space on a window resize; the panel column keeps whatever width
		// the user last dragged it to (restoreState() below overrides this on every run after the first).
		_rightPanelSplitter->setStretchFactor(0, 1);
		_rightPanelSplitter->setStretchFactor(1, 0);
		_rightPanelSplitter->setSizes({ 1000, 320 });
		_workbenchShell = new QWidget(this);
		auto* shellLayout = new QHBoxLayout(_workbenchShell);
		shellLayout->setContentsMargins(0, 0, 0, 0);
		shellLayout->setSpacing(0);
		_workbenchRail = new QWidget(_workbenchShell);
		// Rail buttons for tools with a window or panel show "on" while it is open, like the Web's on state.
		auto* panelStateTimer = new QTimer(this);
		panelStateTimer->setInterval(300);
		connect(panelStateTimer, &QTimer::timeout, this, &MainWindow::updateWorkbenchPanelStates);
		panelStateTimer->start();
		_workbenchRail->setObjectName(QStringLiteral("workbenchRail"));
		_workbenchRail->setFixedWidth(70);
		auto* railShell = new QVBoxLayout(_workbenchRail);
		railShell->setContentsMargins(0, 0, 0, 0);
		auto* railScroll = new QScrollArea(_workbenchRail);
		railScroll->setFrameShape(QFrame::NoFrame);
		railScroll->setWidgetResizable(true);
		railScroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
		// A hairline scroll bar: it only shows when the rail is taller than the window and takes 3 px.
		railScroll->verticalScrollBar()->setStyleSheet(QStringLiteral(
			"QScrollBar:vertical { background: transparent; width: 3px; margin: 0; }"
			"QScrollBar::handle:vertical { background: rgba(128, 128, 128, 150); min-height: 24px; border-radius: 1px; }"
			"QScrollBar::handle:vertical:hover { background: rgba(128, 128, 128, 220); }"
			"QScrollBar::add-line:vertical, QScrollBar::sub-line:vertical { height: 0; }"
			"QScrollBar::add-page:vertical, QScrollBar::sub-page:vertical { background: transparent; }"));
		auto* railContent = new QWidget(railScroll);
		_workbenchRailLayout = new QVBoxLayout(railContent);
		_workbenchRailLayout->setContentsMargins(3, 5, 3, 5);
		_workbenchRailLayout->setSpacing(3);
		railScroll->setWidget(railContent);
		railShell->addWidget(railScroll);
		_workbenchRail->hide();
		shellLayout->addWidget(_workbenchRail);
		shellLayout->addWidget(_rightPanelSplitter, 1);
		setCentralWidget(_workbenchShell);

		// Single activation source, unlike Qt-ADS's multi-area document
		// splitting - one connection covers every document-switch case.
		connect(_mdiArea, &QMdiArea::subWindowActivated, this, &MainWindow::handleActiveDocumentChanged);

		// --- Document dock: Variants + Animations + Cameras sub-tabs, single
		// shared instances - used to be built on demand inside each
		// document's own navigation area (_innerTabWidget), duplicated per
		// MDI child, and only shown when that document's model actually had
		// the relevant data. All three tabs stay visible always now (dimmed
		// via setDocumentTabDimmed() when the active document has none of
		// that data) rather than appearing/disappearing, since this dock is
		// a permanent MainWindow fixture rather than something built fresh
		// per document.
		_documentTabWidget = new QTabWidget();
		_documentTabWidget->setTabPosition(QTabWidget::North);
		_documentTabWidget->setTabShape(QTabWidget::Rounded);
		_documentTabWidget->setIconSize(QSize(32, 32));
		_documentTabWidget->setDocumentMode(false);
		_documentTabWidget->setMovable(true);

		_materialVariantsPanel = new MaterialVariantsPanel();
		_documentTabWidget->addTab(_materialVariantsPanel, QIcon(":/icons/res/material_variants.png"), tr("Variants"));

		_animationsPanel = new AnimationsPanel();
		_documentTabWidget->addTab(_animationsPanel, QIcon(":/icons/res/animations.png"), tr("Animations"));

		_camerasPanel = new CamerasPanel();
		_documentTabWidget->addTab(_camerasPanel, QIcon(":/icons/res/camera.png"), tr("Cameras"));

		// Second, independently-tabbed group stacked below the one above (see
		// documentTabSplitter further down) - saved configurations (Selections/
		// States) rather than live document content (Variants/Animations/
		// Cameras). A 4th/5th tab on _documentTabWidget was the original
		// design, but five tabs at 32px icons didn't fit one row (forcing
		// scroll arrows - see the screenshot this layout replaced), and with
		// only one tab's content visible at a time, most of the dock's
		// vertical height went unused whenever the active tab's content (e.g.
		// an empty States list) didn't need it. Two independently-sized,
		// always-visible regions use that space instead of hiding one group
		// behind tab-switching.
		_documentSecondaryTabWidget = new QTabWidget();
		_documentSecondaryTabWidget->setTabPosition(QTabWidget::North);
		_documentSecondaryTabWidget->setTabShape(QTabWidget::Rounded);
		_documentSecondaryTabWidget->setIconSize(QSize(32, 32));
		_documentSecondaryTabWidget->setDocumentMode(false);
		_documentSecondaryTabWidget->setMovable(true);

		_selectionSetsPanel = new SelectionSetsPanel();
		_documentSecondaryTabWidget->addTab(_selectionSetsPanel, QIcon(":/icons/res/select.png"), tr("Selections"));

		_sceneStatesPanel = new SceneStatesPanel();
		_documentSecondaryTabWidget->addTab(_sceneStatesPanel, QIcon(":/icons/res/save_scene_state.png"), tr("States"));

		// Simulation results: field/range/colormap/contour controls for the active document's result, plus an
		// "Open Result..." button (see docs/simulation_results_design.md section 9). Its signals go to whichever
		// document is active, like the toolbar/menu actions do.
		_simulationPanel = new SimulationPanel();
		_documentSecondaryTabWidget->addTab(_simulationPanel, QIcon(":/icons/res/surface_analysis.png"), tr("Simulation Results"));
		connect(_simulationPanel, &SimulationPanel::openRequested, this, [this]() {
			if (auto* child = activeMdiChild())
				child->openSimulationResult();
		});
		connect(_simulationPanel, &SimulationPanel::resultActivated, this, [this](const QUuid& uuid) {
			if (auto* child = activeMdiChild())
				child->activateSimulationResult(uuid);
		});
		connect(_simulationPanel, &SimulationPanel::resultVisibilityChanged, this, [this](const QUuid& uuid, bool visible) {
			if (auto* child = activeMdiChild())
				child->setSimulationResultVisible(uuid, visible);
		});
		connect(_simulationPanel, &SimulationPanel::compareStartRequested, this, [this](const QUuid& uuid, bool stacked, bool shared) {
			if (auto* child = activeMdiChild())
				child->startSimulationCompare(uuid, stacked, shared);
		});
		connect(_simulationPanel, &SimulationPanel::compareStopRequested, this, [this]() {
			if (auto* child = activeMdiChild())
				child->stopSimulationCompare();
		});
		connect(_simulationPanel, &SimulationPanel::compareOptionsChanged, this, [this](bool stacked, bool shared) {
			if (auto* child = activeMdiChild())
				child->setSimulationCompareOptions(stacked, shared);
		});
		connect(_simulationPanel, &SimulationPanel::resultCloseRequested, this, [this](const QUuid& uuid) {
			if (auto* child = activeMdiChild())
				child->closeSimulationResult(uuid);
		});
		connect(_simulationPanel, &SimulationPanel::viewStateChanged, this, [this](const SimulationViewState& state) {
			if (auto* child = activeMdiChild())
				child->applySimulationViewState(state);
		});
		connect(_simulationPanel, &SimulationPanel::lengthUnitChanged, this, [this](const QString& unit) {
			if (auto* child = activeMdiChild())
				child->applySimulationLengthUnit(unit);
		});
		connect(_simulationPanel, &SimulationPanel::unitsChanged, this,
			[this](int fieldIndex, const QString& kindId, const QString& fileUnit, const QString& displayUnit) {
				if (auto* child = activeMdiChild())
					child->applySimulationUnits(fieldIndex, kindId, fileUnit, displayUnit);
			});
		connect(_simulationPanel, &SimulationPanel::plotOverTimeRequested, this, [this]() {
			if (auto* child = activeMdiChild())
				child->requestSimulationPlotOverTime();
		});
		connect(_simulationPanel, &SimulationPanel::plotOverLineRequested, this, [this]() {
			if (auto* child = activeMdiChild())
				child->requestSimulationPlotOverLine();
		});
		connect(_simulationPanel, &SimulationPanel::histogramRequested, this, [this]() {
			if (auto* child = activeMdiChild())
				child->requestSimulationHistogram();
		});

		// Persistent controls for plots after the roomy import dialog has closed. This shared panel is rebound to
		// the active document in rebindSharedPanelsTo(), matching the Simulation tab immediately beside it.
		_plot3DControlsPanel = new Plot3DControlsPanel();
		_documentSecondaryTabWidget->addTab(_plot3DControlsPanel, QIcon(":/icons/res/plot3d.png"), tr("3D Plot"));
		connect(_plot3DControlsPanel, &Plot3DControlsPanel::addPlotRequested,
			this, &MainWindow::showAdd3DPlotDialog);
		connect(_plot3DControlsPanel, &Plot3DControlsPanel::editPlotRequested, this, [this](const QUuid& meshUuid) {
			ModelViewer* child = activeMdiChild();
			if (!child)
				return;
			Plot3DPanel* panel = child->findChild<Plot3DPanel*>(QString(), Qt::FindDirectChildrenOnly);
			if (!panel)
				panel = new Plot3DPanel(child, child);
			panel->loadPlotForEditing(meshUuid);
			panel->show();
			panel->raise();
			panel->activateWindow();
		});

		// Auto Fit View / Selection Highlighting: moved here from the
		// per-document nav overlay, above the Variants/Animations/Cameras
		// tabs - single shared instances rebound to whichever document is
		// active (see rebindSharedPanelsTo()), matching every other panel
		// in this dock instead of being duplicated per document.
		_checkBoxAutoFitView = new QCheckBox(tr("Auto Fit View"));
		_checkBoxAutoFitView->setToolTip(tr("Auto Fit View On Hide/Show"));
		_checkBoxSelectionHighlight = new QCheckBox(tr("Selection Highlighting"));
		_checkBoxSelectionHighlight->setToolTip(tr("Selection Highlighting in Viewer"));
		connect(_checkBoxAutoFitView, &QCheckBox::toggled, this, [this](bool checked) {
			if (ModelViewer* child = activeMdiChild())
				child->getViewportWidget()->setAutoFitViewOnUpdate(checked);
		});
		connect(_checkBoxSelectionHighlight, &QCheckBox::toggled, this, [this](bool checked) {
			if (ModelViewer* child = activeMdiChild())
				child->getViewportWidget()->setSelectionHighlighting(checked);
		});
		auto* documentControlsRow = new QWidget();
		documentControlsRow->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
		// One row: the Auto Fit label is short (its tooltip has the full name) so both fit the Inspector's 450 px minimum width.
		auto* documentControlsLayout = new QHBoxLayout(documentControlsRow);
		documentControlsLayout->setContentsMargins(6, 2, 4, 2);
		documentControlsLayout->setSpacing(14);
		documentControlsLayout->addWidget(_checkBoxAutoFitView);
		documentControlsLayout->addWidget(_checkBoxSelectionHighlight);
		documentControlsLayout->addStretch(1);

		// Vertical splitter, not a fixed ratio - lets the user reclaim space
		// for whichever group they're using more (e.g. widen Selections/States
		// while pruning a long list), with the split remembered across
		// sessions (see readSettings()/writeSettings()). setChildrenCollapsible(false)
		// keeps a stray drag from hiding either group entirely - both are
		// always meant to be reachable, not just resizable to zero.
		_documentTabSplitter = new QSplitter(Qt::Vertical);
		_documentTabSplitter->setChildrenCollapsible(false);
		_documentTabSplitter->addWidget(_documentTabWidget);
		_documentTabSplitter->addWidget(_documentSecondaryTabWidget);
		// Initial (pre-restoreState) even 1:1 split - only matters the very
		// first run, before any saved splitter state exists to restore.
		// Stretch factors alone only govern how EXTRA space redistributes on
		// a later resize, not the initial split, so setSizes() with two equal
		// values is also needed here (QSplitter normalizes them proportionally
		// against the widget's actual height, so the exact number doesn't
		// matter as long as both halves match).
		_documentTabSplitter->setStretchFactor(0, 1);
		_documentTabSplitter->setStretchFactor(1, 1);
		_documentTabSplitter->setSizes({ 1000, 1000 });

		// Each group folds to just its tab row (chevron at the tab row's right end) so an unused group - no variants, no saved
		// selections - gives its height to the other one.
		for (QTabWidget* tabs : { _documentTabWidget, _documentSecondaryTabWidget }) {
			auto* fold = new QToolButton(tabs);
			fold->setAutoRaise(true);
			fold->setArrowType(Qt::DownArrow);
			fold->setToolTip(tr("Fold or unfold this group"));
			tabs->setCornerWidget(fold, Qt::TopRightCorner);
			// Driven by clicks only (not a checkable button), so nothing else touching tool buttons can fold a group.
			connect(fold, &QToolButton::clicked, tabs, [tabs, fold]() {
				const bool open = fold->property("folded").toBool();
				fold->setProperty("folded", !open);
				fold->setArrowType(open ? Qt::DownArrow : Qt::RightArrow);
				if (auto* stack = tabs->findChild<QStackedWidget*>(QStringLiteral("qt_tabwidget_stackedwidget")))
					stack->setVisible(open);
				tabs->setMaximumHeight(open ? QWIDGETSIZE_MAX : tabs->tabBar()->sizeHint().height() + 6);
			});
		}

		auto* documentTabContainer = new QWidget();
		auto* documentTabContainerLayout = new QVBoxLayout(documentTabContainer);
		documentTabContainerLayout->setContentsMargins(0, 0, 0, 0);
		documentTabContainerLayout->setSpacing(0);
		documentTabContainerLayout->addWidget(documentControlsRow);
		documentTabContainerLayout->addWidget(_documentTabSplitter, 1);

		// North, not Qt's own default (South) for a tabified dock group's
		// tab bar - matches every other QTabWidget in this app
		// (_documentTabWidget/_propertiesTabWidget above both explicitly
		// set North too).
		_rightPanelWindow->setTabPosition(Qt::RightDockWidgetArea, QTabWidget::North);

		auto* documentDock = new QDockWidget(tr("Document"), this);
		documentDock->setObjectName(QStringLiteral("documentDock"));
		// A tabified QDockWidget group's tab icon comes from windowIcon(),
		// not any dock-specific API.
		documentDock->setWindowIcon(QIcon(":/icons/res/document-root.png"));
		documentDock->setWidget(documentTabContainer);
		// Not wrapped in a scroll area like the other docks, so without this a long translation of any label,
		// button or check box in here sets the dock's minimum width and pushes it into the viewport.
		allowTextToShrink(documentTabContainer);
		_rightPanelWindow->addDockWidget(Qt::RightDockWidgetArea, documentDock);
		_documentDock = documentDock;

		// --- Properties dock: Materials + Transformations sub-tabs, single
		// shared instances (used to be one MaterialPropertiesPanel/
		// ObjectTransformPanel per open document, duplicated per MDI child).
		_propertiesTabWidget = new QTabWidget();
		_propertiesTabWidget->setTabPosition(QTabWidget::North);
		_propertiesTabWidget->setTabShape(QTabWidget::Rounded);
		_propertiesTabWidget->setIconSize(QSize(32, 32));
		_propertiesTabWidget->setDocumentMode(false);
		_propertiesTabWidget->setMovable(true);

		_materialPropertiesPanel = new MaterialPropertiesPanel();
		auto* scrollAreaMaterial = new QScrollArea();
		scrollAreaMaterial->setWidgetResizable(true);
		scrollAreaMaterial->setWidget(_materialPropertiesPanel);
		_propertiesTabWidget->addTab(scrollAreaMaterial, QIcon(":/icons/res/material.png"), tr("Materials"));

		_objectTransformPanel = new ObjectTransformPanel();
		auto* scrollAreaTransform = new QScrollArea();
		scrollAreaTransform->setWidgetResizable(true);
		scrollAreaTransform->setWidget(_objectTransformPanel);
		_propertiesTabWidget->addTab(scrollAreaTransform, QIcon(":/icons/res/transformations.png"), tr("Transformations"));

		_propertiesTabWidget->setCurrentIndex(0);

		_propertiesDock = new QDockWidget(tr("Properties"), this);
		_propertiesDock->setObjectName(QStringLiteral("propertiesDock"));
		_propertiesDock->setWindowIcon(QIcon(":/icons/res/properties.png"));
		_propertiesDock->setWidget(_propertiesTabWidget);
		_rightPanelWindow->addDockWidget(Qt::RightDockWidgetArea, _propertiesDock);
		_rightPanelWindow->tabifyDockWidget(documentDock, _propertiesDock);

		// --- Environment dock: single shared VisualizationEnvironmentPanel.
		_visualizationEnvironmentPanel = new VisualizationEnvironmentPanel();
		auto* scrollAreaEnv = new QScrollArea();
		scrollAreaEnv->setWidgetResizable(true);
		scrollAreaEnv->setWidget(_visualizationEnvironmentPanel);

		_environmentDock = new QDockWidget(tr("Environment"), this);
		_environmentDock->setObjectName(QStringLiteral("environmentDock"));
		_environmentDock->setWindowIcon(QIcon(":/icons/res/environment.png"));
		_environmentDock->setWidget(scrollAreaEnv);
		_rightPanelWindow->addDockWidget(Qt::RightDockWidgetArea, _environmentDock);
		_rightPanelWindow->tabifyDockWidget(_propertiesDock, _environmentDock);

		// Default to the Document tab up front, matching the tab order
		// documents were tabbed in above.
		documentDock->raise();

		// Qt's default per-dock title bar redundantly repeats the active
		// tab's label above the tab strip while docked/tabbed. Two custom-
		// title-bar-widget suppression attempts (bare QWidget, then one
		// with an explicit fixed height) both broke drag-to-redock
		// regardless of the widget's size - Qt's built-in drag-to-redock is
		// gated on whether a custom title bar widget is set AT ALL, not on
		// its geometry, so that whole avenue is abandoned; the default
		// title bar widget itself is never touched below.
		//
		// This is a color-only attempt instead: QSS `color: transparent`
		// on ::title previously had no visible effect - that may be
		// because it relies on alpha blending the style's paint path
		// doesn't honor for this sub-control's text specifically, not
		// because the selector/property itself is ignored. Retrying with
		// an OPAQUE color matched to the title bar's own background
		// (palette(window), same value the background rule below uses)
		// instead of true transparency - a different rendering mechanism
		// that may succeed where alpha failed. Safe for dockability either
		// way: this never calls setTitleBarWidget(), so the real,
		// fully-functional default title bar is what's still there
		// underneath - only its rendered pixels are being asked to change.
		this->setStyleSheet(this->styleSheet() + QStringLiteral(
			"QDockWidget[dockTitleHidden=\"true\"]::title {"
			"  background: palette(window);"
			"  color: palette(window);"
			"}"));
		for (QDockWidget* dock : { documentDock, _propertiesDock, _environmentDock })
		{
			dock->setProperty("dockTitleHidden", true);
			// The three Inspector panels stay one tabbed group: they cannot be dragged out, floated or rearranged.
			dock->setFeatures(QDockWidget::DockWidgetClosable);
			connect(dock, &QDockWidget::topLevelChanged, dock, [dock](bool floating) {
				dock->setProperty("dockTitleHidden", !floating);
				dock->style()->unpolish(dock);
				dock->style()->polish(dock);
			});
		}

		// Every connection below is made ONCE, for the shared panels'
		// lifetime, rather than per-document as before. Where a handler used
		// to touch the emitting ModelViewer directly (`this`), it now
		// dispatches to activeMdiChild() instead - safe because these panels
		// only ever receive input while docked/floating and visible, which
		// requires their host document to be the active one.
		connect(_objectTransformPanel, &ObjectTransformPanel::applyTransformationsRequested, this, [this]() {
			if (ModelViewer* child = activeMdiChild())
				child->setTransformation();
		});
		connect(_objectTransformPanel, &ObjectTransformPanel::resetTransformationsRequested, this, [this]() {
			if (ModelViewer* child = activeMdiChild())
				child->resetTransformation();
			_objectTransformPanel->resetAllValues();
		});

		connect(_materialPropertiesPanel, &MaterialPropertiesPanel::materialApplied, this, [this](const Material& mat) {
			if (ModelViewer* child = activeMdiChild())
				child->onCustomMaterialApplied(mat);
		});
		connect(_materialPropertiesPanel, &MaterialPropertiesPanel::meshMaterialApplied, this,
			[this](const QUuid& meshUuid, const Material& material) {
				if (ModelViewer* child = activeMdiChild())
					child->applyMeshMaterial(meshUuid, material);
			});
		connect(_materialPropertiesPanel, &MaterialPropertiesPanel::textureSamplerChanged, this,
			[this](Material* material, Material::TextureType type) {
				if (ModelViewer* child = activeMdiChild())
					child->setTextureSamplersToSelectedItems(material, type);
			});
		connect(_materialPropertiesPanel, &MaterialPropertiesPanel::textureCacheClearRequested, this, [this]() {
			if (ModelViewer* child = activeMdiChild())
				child->onTextureCacheCleared();
		});
		connect(_materialPropertiesPanel, &MaterialPropertiesPanel::eyedropperArmed, this, [this](bool armed) {
			if (ModelViewer* child = activeMdiChild())
				child->setEyedropperArmed(armed);
		});

		connect(_selectionSetsPanel, &SelectionSetsPanel::selectionSetSaveRequested, this, [this](const QString& name) {
			if (ModelViewer* child = activeMdiChild())
				child->saveCurrentSelectionAsSet(name);
		});
		connect(_selectionSetsPanel, &SelectionSetsPanel::selectionSetRecallRequested, this, [this](const QUuid& setId) {
			if (ModelViewer* child = activeMdiChild())
				child->recallSelectionSet(setId);
		});
		connect(_selectionSetsPanel, &SelectionSetsPanel::selectionSetDeleteRequested, this, [this](const QUuid& setId) {
			if (ModelViewer* child = activeMdiChild())
				child->deleteSelectionSet(setId);
		});
		connect(_selectionSetsPanel, &SelectionSetsPanel::selectionSetDeselectRequested, this, [this]() {
			if (ModelViewer* child = activeMdiChild())
				child->deselectAllWithUndo();
		});

		connect(_sceneStatesPanel, &SceneStatesPanel::sceneStateSaveRequested, this, [this](const QString& name) {
			if (ModelViewer* child = activeMdiChild())
				child->saveCurrentSceneState(name);
		});
		connect(_sceneStatesPanel, &SceneStatesPanel::sceneStateRecallRequested, this, [this](const QUuid& stateId) {
			if (ModelViewer* child = activeMdiChild())
				child->recallSceneState(stateId);
		});
		connect(_sceneStatesPanel, &SceneStatesPanel::sceneStateDeleteRequested, this, [this](const QUuid& stateId) {
			if (ModelViewer* child = activeMdiChild())
				child->deleteSceneState(stateId);
		});

		// Mirrors the old on_tabWidgetVizAttribs_currentChanged: the
		// Transformations sub-tab shows the viewport's transform gizmo for
		// the active document's current selection while it's frontmost.
		connect(_propertiesTabWidget, &QTabWidget::currentChanged, this, [this](int index) {
			ModelViewer* child = activeMdiChild();
			if (!child)
				return;
			if (index == 1)
			{
				child->getViewportWidget()->showTransformGizmoForSelection(true);
				child->updateTransformationValues();
			}
			else
			{
				child->getViewportWidget()->showTransformGizmoForSelection(false);
			}
		});

		// Variants/Animations/Cameras: same one-time-connect, dispatch-via-
		// activeMdiChild() pattern as the Properties/Environment panels
		// above. The panel->viewport forwards (clipActivated etc.) go
		// straight to the active document's ViewportWidget with no
		// ModelViewer-level method needed, since they're 1:1 forwards with
		// matching signatures; the *DeleteRequested ones need the new
		// ModelViewer::deleteVariant()/deleteAnimationClip()/
		// deleteGltfCamera() methods since they also touch this document's
		// own SceneGraph/undo stack, not just its viewport.
		connect(_materialVariantsPanel, &MaterialVariantsPanel::variantActivatedInSet, this,
			[this](const QString& file, int setIndex, int index) {
				if (ModelViewer* child = activeMdiChild())
				{
					child->applyVariantInSet(file, setIndex, index);
					// the variant changes the meshes' materials and the active variant is saved: not undoable, so mark by hand (only
					// here: applyVariant() also runs while an MVF loads and from undo/redo)
					child->markNonUndoDocumentModified();
				}
			});
		connect(_materialVariantsPanel, &MaterialVariantsPanel::variantDeleteRequested, this,
			[this](const QString& file, int index) {
				if (ModelViewer* child = activeMdiChild())
					child->deleteVariant(file, index);
			});
		connect(_materialVariantsPanel, &MaterialVariantsPanel::captureVariantRequested, this,
			[this](const QString& file, const QString& name) {
				if (ModelViewer* child = activeMdiChild())
					child->captureVariant(file, name);
			});
		connect(_materialVariantsPanel, &MaterialVariantsPanel::setDefaultVariantRequested, this,
			[this](const QString& file, int index) {
				if (ModelViewer* child = activeMdiChild())
					child->setVariantAsDefault(file, index);
			});

		connect(_animationsPanel, &AnimationsPanel::clipActivated, this,
			[this](const QString& file, int clip) {
				if (ModelViewer* child = activeMdiChild())
					child->getViewportWidget()->setActiveAnimation(file, clip);
			});
		connect(_animationsPanel, &AnimationsPanel::playbackToggled, this,
			[this](bool playing) {
				if (ModelViewer* child = activeMdiChild())
					child->getViewportWidget()->setAnimationPlaying(playing);
			});
		connect(_animationsPanel, &AnimationsPanel::loopToggled, this,
			[this](bool looping) {
				if (ModelViewer* child = activeMdiChild())
					child->getViewportWidget()->setAnimationLooping(looping);
			});
		connect(_animationsPanel, &AnimationsPanel::seekRequested, this,
			[this](double seconds) {
				if (ModelViewer* child = activeMdiChild())
					child->getViewportWidget()->seekAnimation(seconds);
			});
		connect(_animationsPanel, &AnimationsPanel::playbackSpeedChanged, this,
			[this](double speed) {
				if (ModelViewer* child = activeMdiChild())
					child->getViewportWidget()->setAnimationPlaybackSpeed(speed);
			});
		connect(_animationsPanel, &AnimationsPanel::clipDeleteRequested, this,
			[this](const QString& file, int clip) {
				if (ModelViewer* child = activeMdiChild())
					child->deleteAnimationClip(file, clip);
			});

		connect(_camerasPanel, &CamerasPanel::gltfCameraActivated, this,
			[this](const QString& file, int index) {
				if (ModelViewer* child = activeMdiChild())
					child->getViewportWidget()->activateGltfCamera(file, index);
			});
		connect(_camerasPanel, &CamerasPanel::systemCameraRequested, this,
			[this]() {
				if (ModelViewer* child = activeMdiChild())
					child->getViewportWidget()->resetToSystemCamera();
			});
		connect(_camerasPanel, &CamerasPanel::gltfCameraDeleteRequested, this,
			[this](const QString& file, int index) {
				if (ModelViewer* child = activeMdiChild())
					child->deleteGltfCamera(file, index);
			});
		connect(_camerasPanel, &CamerasPanel::captureViewRequested, this,
			[this](const QString& name) {
				if (ModelViewer* child = activeMdiChild())
					child->captureCameraView(name);
			});

		// Closing a QDockWidget only hides it, but with nothing wired to its
		// toggleViewAction() there was no way back in from the UI - a closed
		// dock looked permanently gone.
        ui->menuViewPanels->addAction(documentDock->toggleViewAction());
        ui->menuViewPanels->addAction(_propertiesDock->toggleViewAction());
        ui->menuViewPanels->addAction(_environmentDock->toggleViewAction());
	}

	QMenu* fileMenu = ui->menuFile;
	QAction* exitAct = ui->actionExit;
	recentFileSeparator = fileMenu->insertSeparator(exitAct);

	recentFileSubMenuAct = fileMenu->insertMenu(recentFileSeparator, new QMenu(tr("Recent...")));
	QMenu* recentMenu = recentFileSubMenuAct->menu();
	connect(recentMenu, &QMenu::aboutToShow, this, &MainWindow::updateRecentFileActions);

	for (int i = 0; i < MaxRecentFiles; ++i) {
		recentFileActs[i] = recentMenu->addAction(QString(), this, &MainWindow::openRecentFile);
		recentFileActs[i]->setVisible(false);
	}

	// Clear entry at the bottom of the submenu (shown only while there is something to clear)
	recentFileClearSeparator = recentMenu->addSeparator();
	recentFileClearAct = recentMenu->addAction(tr("Clear Recent Files"), this, &MainWindow::clearRecentFiles);
	recentFileClearSeparator->setVisible(false);
	recentFileClearAct->setVisible(false);

	setRecentFilesVisible(MainWindow::hasRecentFiles());

	connect(ui->menuWindows, &QMenu::aboutToShow, this, &MainWindow::updateWindowMenu);

	QAction* closeAct = ui->actionClose;
	closeAct->setStatusTip(tr("Close the active window"));
	connect(closeAct, &QAction::triggered,
		this, &MainWindow::closeSubWindow);

	closeAct = ui->actionFileClose;
	closeAct->setStatusTip(tr("Close the active document"));
	connect(closeAct, &QAction::triggered,
		this, &MainWindow::closeSubWindow);

	QAction* closeAllAct = ui->actionClose_All;
	closeAllAct->setStatusTip(tr("Close all the windows"));
	connect(closeAllAct, &QAction::triggered, this, &MainWindow::closeAllSubWindows);

	QAction* nextAct = ui->actionNext;
	nextAct->setShortcuts(QKeySequence::NextChild);
	nextAct->setStatusTip(tr("Move the focus to the next window"));
	connect(nextAct, &QAction::triggered, _mdiArea, &QMdiArea::activateNextSubWindow);

	QAction* previousAct = ui->actionPrevious;
	previousAct->setShortcuts(QKeySequence::PreviousChild);
	previousAct->setStatusTip(tr("Move the focus to the previous "
		"window"));
	connect(previousAct, &QAction::triggered, _mdiArea, &QMdiArea::activatePreviousSubWindow);

	// Document-scoped shortcuts (Delete, and the rendering-mode/import/
	// export ones below) - single MainWindow-owned instances dispatching to
	// activeMdiChild(), same pattern as Undo/Redo/Ray Tracing right below.
	// A single instance per shortcut, scoped to MainWindow, can never be
	// ambiguous with itself regardless of how many documents are open or
	// how they're arranged - an improvement kept from when documents were
	// briefly Qt-ADS dock widgets (which had no per-document shortcut-scope
	// flag), even though QMdiSubWindow's Qt::SubWindow flag would make the
	// old per-document-QShortcut pattern viable again too.
	connect(new QShortcut(QKeySequence(Qt::Key_Delete), this), &QShortcut::activated, this, [this]() {
		ModelViewer* child = activeMdiChild();
		if (!child)
			return;
		// Narrower than the other document shortcuts below: only fires while
		// the active document's own navigation tree OR its 3D viewport has
		// keyboard focus - Delete must not also fire while, say, typing into
		// a search box or a property field. deleteSelectedItems() itself is
		// selection-state-based, not focus-based (both a tree click and a
		// viewport click update the same underlying selection), so either
		// widget having focus is equally valid - this used to check the tree
		// only, which silently broke Delete for viewport-made selections
		// (ViewportWidget::keyPressEvent() has its own now-dead Key_Delete
		// branch for exactly that case - this shortcut, having WindowShortcut
		// context, always intercepts the key first).
		QWidget* focusWidget = QApplication::focusWidget();
		QWidget* tree = child->treeWidgetModel;
		QWidget* viewport = child->getViewportWidget();
		if (focusWidget && ((tree && (focusWidget == tree || tree->isAncestorOf(focusWidget))) ||
		                     focusWidget == viewport))
		{
			// A selected measurement (see ViewportWidget::selectedMeasurementIds(),
			// set by clicking one in the viewport or multi/shift-selecting in
			// the Measurement dialog's list) is independent of mesh selection
			// and takes priority - the user just selected it specifically, so
			// Delete should act on that, not on whatever mesh selection
			// happens to still be sitting around from before. A selected
			// annotation (see ViewportWidget::selectedAnnotationIds()) is
			// checked first among the two, same reasoning, arbitrary order
			// since a measurement and an annotation can't both be selected
			// at once in practice (arming either tool disarms the other -
			// see AnnotationController.h's doc comment - though their
			// SELECTION sets, unlike their TOOL-armed state, aren't actually
			// mutually exclusive by construction, this ordering is still a
			// reasonable tie-break).
			if (child->getViewportWidget()->hasSelectedAnnotations())
				child->deleteSelectedAnnotations();
			else if (child->getViewportWidget()->hasSelectedMeasurements())
				child->deleteSelectedMeasurements();
			else
				child->deleteSelectedItems();
		}
		});
	// Copy / Cut / Paste. Like Delete, they fire only while the active document's tree or 3D viewport has the focus, so
	// Ctrl+C/X/V keep their normal text meaning in a search box or a property field.
	const auto documentEditShortcut = [this](const QKeySequence& sequence, const std::function<void(ModelViewer*)>& action) {
		connect(new QShortcut(sequence, this), &QShortcut::activated, this, [this, action]() {
			ModelViewer* child = activeMdiChild();
			if (!child)
				return;
			QWidget* focusWidget = QApplication::focusWidget();
			QWidget* tree = child->treeWidgetModel;
			QWidget* viewport = child->getViewportWidget();
			if (focusWidget && ((tree && (focusWidget == tree || tree->isAncestorOf(focusWidget))) || focusWidget == viewport))
				action(child);
			});
	};
	documentEditShortcut(QKeySequence(QKeySequence::Copy),  [](ModelViewer* child) { child->copySelectedItems(); });
	documentEditShortcut(QKeySequence(QKeySequence::Cut),   [](ModelViewer* child) { child->cutSelectedItems(); });
	documentEditShortcut(QKeySequence(QKeySequence::Paste), [](ModelViewer* child) { child->pasteFromShortcut(); });
	connect(new QShortcut(QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_I), this), &QShortcut::activated, this, [this]() {
		if (ModelViewer* child = activeMdiChild())
			child->importModel();
		});
	connect(new QShortcut(QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_E), this), &QShortcut::activated, this, [this]() {
		if (ModelViewer* child = activeMdiChild())
			child->exportModel();
		});
	connect(new QShortcut(QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_A), this), &QShortcut::activated, this, [this]() {
		if (ModelViewer* child = activeMdiChild())
			child->requestRenderingMode("ADS");
		});
	connect(new QShortcut(QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_P), this), &QShortcut::activated, this, [this]() {
		if (ModelViewer* child = activeMdiChild())
			child->requestRenderingMode("PBR");
		});
	connect(new QShortcut(QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_R), this), &QShortcut::activated, this, [this]() {
		if (ModelViewer* child = activeMdiChild())
			child->requestRenderingMode("RayTraced");
		});

	// Connect undo/redo actions
	connect(ui->actionUndo, &QAction::triggered, this, [this]() {
		if (activeMdiChild())
			activeMdiChild()->undo();
		});

	connect(ui->actionRedo, &QAction::triggered, this, [this]() {
		if (activeMdiChild())
			activeMdiChild()->redo();
		});

	// Visualization → Texture Debugger
	connect(ui->actionTextureDebugger, &QAction::triggered, this, [this]() {
		if (activeMdiChild())
			activeMdiChild()->showTextureDebugPanel();
		});

	// Visualization → Ray Tracing - non-modal, at most one instance per document
	// (mirrors SettingsDialog's WA_DeleteOnClose pattern for auto-cleanup,
	// but reuses/raises an already-open dialog instead of stacking a new one
	// on each click - repeatedly triggering the menu/shortcut used to spawn
	// a fresh dialog every time, leaving several identical windows open on
	// top of each other with no way to tell them apart).
	connect(ui->actionRayTracing, &QAction::triggered, this, [this]() {
		if (!activeMdiChild())
			return;
		// Opening the dialog does NOT switch rendering mode by itself - it
		// stays whatever it currently is (ADS/PBR/already-RayTraced) until
		// the user actually presses Render inside the dialog (see
		// RtRenderDialog::onRenderClicked()), which is the single place
		// that switches to Ray Traced mode.
		//
		// Parented to the ModelViewer (the document's own content widget,
		// wrapped in its QMdiSubWindow - see createDocumentSubWindow()), NOT to
		// MainWindow (`this`) - a QDialog still floats as an independent
		// top-level window regardless of which widget is passed as its
		// parent, but the parent IS what Qt uses to auto-destroy child
		// widgets when it's destroyed. Parenting to MainWindow meant the
		// dialog outlived every document, including all of them being
		// closed - this way it closes along with the document it belongs to
		// instead.
		//
		// findChild() (direct children only - the dialog parents its own
		// widgets under itself too, but none of THOSE are RtRenderDialogs)
		// doubles as the "is one already open for this document" check:
		// WA_DeleteOnClose means a closed dialog stops being findable here,
		// so this naturally reduces to "create one" the first time and
		// "bring the existing one forward" on every repeat click after.
		ModelViewer* child = activeMdiChild();
		if (RtRenderDialog* existing = child->findChild<RtRenderDialog*>(QString(), Qt::FindDirectChildrenOnly))
		{
			existing->show();
			existing->raise();
			existing->activateWindow();
			return;
		}
		RtRenderDialog* dialog = new RtRenderDialog(child, child);
		dialog->setAttribute(Qt::WA_DeleteOnClose);
		dialog->show();
		});

	connect(ui->actionAdd3DPlot, &QAction::triggered, this, [this]() {
		showAdd3DPlotDialog();
		});

	// Tools → Measure... - opens the non-modal Measurement dialog (combo box
	// covering every MeasurementTool - Point, Distance, and the arc-radius
	// tools, with room for Face/Edge/Edge-radius tools later - see
	// MeasurementData.h). The findChild-reuse-or-create logic itself now
	// lives in ModelViewer::openMeasurementDialog() - shared with
	// ViewportWidget::mouseDoubleClickEvent()'s double-click-a-measurement
	// gesture, so the two can't drift apart.
	connect(ui->actionMeasure, &QAction::triggered, this, [this]() {
        if (auto* child = activeMdiChild()) child->executeToolCommand(QStringLiteral("measure"));
    });

	// Selection -> Filter by Material.../Filter by Color... - modal, one-shot
	// dialogs (same reasoning as actionExportReport below: no persistent tool
	// state to keep in sync with the viewport, so no findChild-reuse needed).
	connect(ui->actionFilterByMaterial, &QAction::triggered, this, [this]() {
		if (activeMdiChild())
			activeMdiChild()->filterSelectionByMaterial();
		});
	connect(ui->actionFilterByColor, &QAction::triggered, this, [this]() {
		if (activeMdiChild())
			activeMdiChild()->filterSelectionByColor();
		});
	connect(ui->actionFilterByBoundingBox, &QAction::triggered, this, [this]() {
		if (activeMdiChild())
			activeMdiChild()->filterSelectionByBoundingBox();
		});
	// Selection -> Save Selection Set... - a quick way to save without
	// opening the Selections panel first; same name-prompt shape as that
	// panel's own Save button.
	connect(ui->actionSaveSelectionSet, &QAction::triggered, this, [this]() {
		ModelViewer* child = activeMdiChild();
		if (!child)
			return;
		bool ok = false;
		const QString name = QInputDialog::getText(this, tr("Save Selection Set"),
			tr("Name for this selection:"), QLineEdit::Normal, QString(), &ok);
		if (ok && !name.trimmed().isEmpty())
			child->saveCurrentSelectionAsSet(name.trimmed());
		});
	// Selection -> Save Scene State... - a quick way to save without opening
	// the States panel first; same name-prompt shape as
	// actionSaveSelectionSet above and that panel's own Save button. Not
	// gated on hasSelection (see the enable/disable block below) - an empty
	// selection is a meaningful part of a scene state, not "nothing to save."
	connect(ui->actionSaveSceneState, &QAction::triggered, this, [this]() {
		ModelViewer* child = activeMdiChild();
		if (!child)
			return;
		bool ok = false;
		const QString name = QInputDialog::getText(this, tr("Save Scene State"),
			tr("Name for this state:"), QLineEdit::Normal, QString(), &ok);
		if (ok && !name.trimmed().isEmpty())
			child->saveCurrentSceneState(name.trimmed());
		});

	// Tools → Annotate... - opens the non-modal Annotation dialog. Same
	// shared-implementation reasoning as actionMeasure above.
	connect(ui->actionAnnotate, &QAction::triggered, this, [this]() {
        if (auto* child = activeMdiChild()) child->executeToolCommand(QStringLiteral("annotate"));
    });

	// Tools → Export Report... - modal (unlike Measure/Annotate above), since
	// it's a one-shot batch action with no persistent tool state to keep in
	// sync with the viewport - no findChild-reuse needed, modality already
	// prevents stacking a second instance.
	connect(ui->actionExportReport, &QAction::triggered, this, [this]() {
        if (auto* child = activeMdiChild()) child->executeToolCommand(QStringLiteral("report"));
    });

	// File → Save as 3D PDF... - one-shot export of the visible parts, no persistent tool state
	connect(ui->actionExport3DPdf, &QAction::triggered, this, [this]() {
		if (auto* child = activeMdiChild()) child->exportAs3DPdf();
	});

	// File → Print... - the view on a sheet template, to a printer
	connect(ui->actionPrint, &QAction::triggered, this, [this]() {
		if (auto* child = activeMdiChild()) child->printView();
	});

	connect(ui->actionPublishSheets, &QAction::triggered, this, [this]() {
		if (auto* child = activeMdiChild()) child->printView(true);
	});

	// Tools → Batch Render Views... - same "modal, one-shot batch action"
	// reasoning as actionExportReport above, just producing individual
	// offline path-traced image files instead of one PDF.
	connect(ui->actionBatchRenderViews, &QAction::triggered, this, [this]() {
        if (auto* child = activeMdiChild()) child->executeToolCommand(QStringLiteral("batch"));
    });

	// Tools → Mass Properties... - same modal, one-shot, re-derive-from-
	// scratch-every-open shape as the dialogs above.
	connect(ui->actionMassProperties, &QAction::triggered, this, [this]() {
        if (auto* child = activeMdiChild()) child->executeToolCommand(QStringLiteral("mass"));
    });

	// Tools → Surface Analysis... - opens the non-modal SurfaceAnalysisDialog,
	// same wiring shape as actionShrinkWrap above (an ongoing interactive
	// tool, not a one-shot report like Mass Properties just above).
	connect(ui->actionSurfaceAnalysis, &QAction::triggered, this, [this]() {
        if (auto* child = activeMdiChild()) child->executeToolCommand(QStringLiteral("analysis"));
    });

	// Tools → Shrink Wrap... - opens the non-modal ShrinkWrapDialog, same
	// wiring shape as actionMeasure/actionAnnotate above.
	connect(ui->actionShrinkWrap, &QAction::triggered, this, [this]() {
        if (auto* child = activeMdiChild()) child->executeToolCommand(QStringLiteral("shrink"));
    });

	// Tools → Subdivide Surface... - opens the non-modal SubdivisionDialog,
	// same wiring shape as actionShrinkWrap above.
	connect(ui->actionSubdivideSurface, &QAction::triggered, this, [this]() {
        if (auto* child = activeMdiChild()) child->executeToolCommand(QStringLiteral("subdivide"));
    });

	// Tools → Reconstruct Surface... - opens the non-modal
	// ReconstructSurfaceDialog, same wiring shape as actionShrinkWrap above.
	connect(ui->actionReconstructSurface, &QAction::triggered, this, [this]() {
        if (auto* child = activeMdiChild()) child->executeToolCommand(QStringLiteral("reconstruct"));
    });

	// Tools → Repair Mesh... - opens the non-modal RepairMeshDialog, same wiring shape as
	// actionShrinkWrap above.
	connect(ui->actionRepairMesh, &QAction::triggered, this, [this]() {
        if (auto* child = activeMdiChild()) child->executeToolCommand(QStringLiteral("repair"));
    });

	// Visualization → Simulation → Open Result... - file dialog + load, same wiring shape as the Tools actions above.
	connect(ui->actionOpenSimulationResult, &QAction::triggered, this, [this]() {
        if (auto* child = activeMdiChild()) child->executeToolCommand(QStringLiteral("simulation_open"));
    });

	// Visualization → Simulation → Compare Results... - starts compare mode (asking for the second result when there are several) or
	// exits it; the text and enabled state follow the document in refreshSimulationPanel().
	connect(ui->actionSimulationCompare, &QAction::triggered, this, [this]() {
        if (auto* child = activeMdiChild()) child->toggleSimulationCompare();
    });

	// Tools → Fill Holes... - opens the non-modal FillHolesDialog, same wiring shape as
	// actionRepairMesh above.
	connect(ui->actionFillHoles, &QAction::triggered, this, [this]() {
        if (auto* child = activeMdiChild()) child->executeToolCommand(QStringLiteral("fill"));
    });

	// Tools → Generate UVs... - opens the non-modal UVGenerationDialog, same
	// wiring shape as actionShrinkWrap above. Moved here from the scene-tree
	// context menu now that the dialog owns its own working mesh list
	// instead of requiring a pre-existing selection.
	connect(ui->actionGenerateUVs, &QAction::triggered, this, [this]() {
        if (auto* child = activeMdiChild()) child->executeToolCommand(QStringLiteral("uv"));
    });

	// Tools → Purge Redundant Nodes - sweeps the whole active document's scene tree (nullptr = SceneGraph's own
	// root); the scene tree's own context menu offers the same operation scoped to just one right-clicked
	// assembly node, see ModelViewer::purgeRedundantAssemblyNodes()'s own doc comment.
	connect(ui->actionPurgeRedundantNodes, &QAction::triggered, this, [this]() {
		if (auto* child = activeMdiChild()) child->purgeRedundantAssemblyNodes(nullptr);
	});

	updateMenus();

	// Coming back to the application: a file deleted or changed by another program while it was away is reported (the active document's).
	connect(qApp, &QGuiApplication::applicationStateChanged, this, [this](Qt::ApplicationState state) {
		if (state == Qt::ApplicationActive && !_shuttingDown)
			if (ModelViewer* child = activeMdiChild())
				child->checkFileOnDisk();
	});

	StartupSplash::report(tr("Restoring window layout..."), 55);
	readSettings();
	setupWorkbenchUi();

	setAttribute(Qt::WA_DeleteOnClose);

	_cancelTaskButton = new QPushButton(tr("Cancel Loading"), ui->statusBar);
	ui->statusBar->addPermanentWidget(_cancelTaskButton);
	connect(_cancelTaskButton, SIGNAL(clicked()), this, SLOT(cancelFileLoading()));
	_cancelTaskButton->hide();

	_progressBar = new QProgressBar(ui->statusBar);
	ui->statusBar->addPermanentWidget(_progressBar);
	_progressBar->hide();
	//createMdiChild();

	_bFirstTime = true;

	connect(&LanguageManager::instance(), &LanguageManager::languageChanged, this, [this]() {
		ui->retranslateUi(this);
		retranslateUI();  // if needed
		});

}

QMenu* MainWindow::recentFilesMenu() const
{
	return recentFileSubMenuAct ? recentFileSubMenuAct->menu() : nullptr;
}

void MainWindow::setupWorkbenchUi()
{
	_workbenchLayoutAction = new QAction(tr("Workbench Layout"), this);
	_workbenchLayoutAction->setCheckable(true);
	ui->menuView->addSeparator();
	ui->menuView->addAction(_workbenchLayoutAction);
	connect(_workbenchLayoutAction, &QAction::toggled, this, &MainWindow::applyWorkbenchLayout);

	_workbenchTabsRow = new QToolBar(tr("Documents"), this);
	_workbenchTabsRow->setObjectName(QStringLiteral("workbenchTabsRow"));
	_workbenchTabsRow->setMovable(false);
	_workbenchTabsRow->setFloatable(false);
	_workbenchTabsRow->setStyleSheet(QStringLiteral(
		"QToolBar#workbenchTabsRow { border: 0; spacing: 6px; padding: 2px 7px 0 7px; }"
		"QToolBar#workbenchTabsRow QToolButton { padding: 1px 4px; border-radius: 5px; }"
		"QToolBar#workbenchTabsRow QToolButton:hover { background: palette(midlight); }"));
	// Single-row header (restart to apply): the menu button and the document tabs move into the header row, so the
	// separate tab row - about 36 px - is not used at all.
	const bool singleRow = QSettings().value(QStringLiteral("UI/workbenchSingleRow"), false).toBool();
	_workbenchTabsRow->setProperty("unused", singleRow);
	if (singleRow) _workbenchTabsRow->hide();
	else {
		addToolBar(Qt::TopToolBarArea, _workbenchTabsRow);
		addToolBarBreak(Qt::TopToolBarArea);
	}
	_workbenchHeader = new QToolBar(tr("Workbench"), this);
	_workbenchHeader->setObjectName(QStringLiteral("workbenchHeader"));
	_workbenchHeader->setMovable(false);
	_workbenchHeader->setFloatable(false);
	_workbenchHeader->setIconSize(QSize(22, 22));
	_workbenchHeader->setStyleSheet(QStringLiteral(
		"QToolBar#workbenchHeader { border: 0; border-bottom: 1px solid palette(mid); spacing: 6px; padding: 2px 7px; }"
		"QToolBar#workbenchHeader QToolButton { padding: 4px; border-radius: 5px; }"
		"QToolBar#workbenchHeader QToolButton:hover { background: palette(midlight); }"
		"QToolBar#workbenchHeader QToolButton#workbenchHomeButton { padding: 0; }"));
	addToolBar(Qt::TopToolBarArea, _workbenchHeader);
	auto* menuButton = new QToolButton(_workbenchHeader);
	menuButton->setObjectName(QStringLiteral("workbenchMenuButton"));
	menuButton->setText(QString(QChar(0x2630)));
	menuButton->setFont(QFont(menuButton->font().family(), 14));
	menuButton->setAccessibleName(tr("Application menu"));
	menuButton->setToolTip(tr("Application menu"));
	menuButton->setPopupMode(QToolButton::InstantPopup);
	auto* applicationMenu = new QMenu(menuButton);
	for (QMenu* menu : { ui->menuFile, ui->menuEdit, ui->menuView, ui->menuSelection,
		ui->menuTools, ui->menuVisualization, ui->menuWindows, ui->menuHelp }) applicationMenu->addMenu(menu);
	// One interface-density switch instead of separate options: Compact = icons-only rail, Inspector as a card over the
	// viewport, document tabs in the header row (after a restart) and tighter Model Tree rows.
	applicationMenu->addSeparator();
	auto* densityMenu = applicationMenu->addMenu(tr("Interface density"));
	auto* densityGroup = new QActionGroup(densityMenu);
	auto* comfortable = densityMenu->addAction(tr("Comfortable"));
	auto* compactMode = densityMenu->addAction(tr("Compact (more room for the model)"));
	for (QAction* mode : { comfortable, compactMode }) {
		mode->setCheckable(true);
		densityGroup->addAction(mode);
	}
	(QSettings().value(QStringLiteral("UI/workbenchCompactRail"), false).toBool() ? compactMode : comfortable)->setChecked(true);
	connect(compactMode, &QAction::toggled, this, [this](bool compact) {
		QSettings settings;
		const bool headerChanges = settings.value(QStringLiteral("UI/workbenchSingleRow"), false).toBool() != compact;
		settings.setValue(QStringLiteral("UI/workbenchCompactRail"), compact);
		settings.setValue(QStringLiteral("UI/workbenchInspectorOverlay"), compact);
		settings.setValue(QStringLiteral("UI/workbenchSingleRow"), compact);
		settings.setValue(QStringLiteral("UI/compactTree"), compact);
		applyWorkbenchRailCompact();
		if (_workbenchInspectorHeader)
			if (auto* pinAction = _workbenchInspectorHeader->findChild<QAction*>(QStringLiteral("workbenchPinAction"))) pinAction->setVisible(compact);
		for (ModelViewer* viewer : _viewers)
			if (viewer) viewer->applyTreeDensity(compact);
		// Re-open the Inspector in the new mode if it is open now.
		if (_workbenchInspectorToggle && _workbenchInspectorToggle->isChecked()) {
			if (_workbenchExpandAction) _workbenchExpandAction->setChecked(workbenchInspectorFloatsOnOpen());
			if (!workbenchInspectorFloatsOnOpen() && _rightPanelSplitter)
				_rightPanelSplitter->setSizes({ std::max(1, _rightPanelSplitter->width() - _workbenchInspectorWidth), _workbenchInspectorWidth });
		}
		if (headerChanges)
			statusBar()->showMessage(tr("The single-row header applies after restarting the viewer"), 8000);
	});	menuButton->setMenu(applicationMenu);
	(singleRow ? _workbenchHeader : _workbenchTabsRow)->addWidget(menuButton);
	_documentTabs = new QTabBar(singleRow ? static_cast<QWidget*>(_workbenchHeader) : _workbenchTabsRow);
	_documentTabs->setObjectName(QStringLiteral("workbenchDocumentTabs"));
	_documentTabs->setDocumentMode(true);
	_documentTabs->setExpanding(false);
	_documentTabs->setAutoHide(false);
	_documentTabs->setTabsClosable(true);
	_documentTabs->setMovable(true);
	_documentTabs->setUsesScrollButtons(true);
	_documentTabs->setIconSize(QSize(20, 20));
	_documentTabs->setElideMode(Qt::ElideRight);
	_documentTabs->installEventFilter(this);
	_documentTabs->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
	if (!singleRow) _workbenchTabsRow->addWidget(_documentTabs); // single-row: added to the header, before its spacer
	connect(_documentTabs, &QTabBar::currentChanged, this, [this](int index) {
		if (_syncingDocumentTabs || index < 0) return;
		if (auto* real = _mdiArea->findChild<QTabBar*>()) real->setCurrentIndex(index);
	});
	connect(_documentTabs, &QTabBar::tabCloseRequested, this, [this](int index) {
		if (auto* real = _mdiArea->findChild<QTabBar*>()) emit real->tabCloseRequested(index);
	});
	connect(_documentTabs, &QTabBar::tabMoved, this, [this](int from, int to) {
		if (_syncingDocumentTabs) return;
		if (auto* real = _mdiArea->findChild<QTabBar*>()) {
			QScopedValueRollback<bool> guard(_syncingDocumentTabs, true);
			real->moveTab(from, to);
		}
	});
	if (auto* real = _mdiArea->findChild<QTabBar*>()) {
		connect(real, &QTabBar::currentChanged, this, [this]() { syncDocumentTabs(); });
		connect(real, &QTabBar::tabMoved, this, [this]() { syncDocumentTabs(); });
	}
	// New or destroyed document windows show up as child events of the MDI viewport.
	_mdiArea->viewport()->installEventFilter(this);
	// A plain label, not a tool button: the toolbar's tool-button styling kept shrinking the icon, whatever size was set.
	auto* homeButton = new QLabel(_workbenchHeader);
	homeButton->setObjectName(QStringLiteral("workbenchHomeButton"));
	{
		constexpr int kLogoSize = 30;
		const qreal ratio = devicePixelRatioF();
		QPixmap logo = QPixmap(QStringLiteral(":/icons/res/logo.png"))
			.scaled(QSize(kLogoSize, kLogoSize) * ratio, Qt::KeepAspectRatio, Qt::SmoothTransformation);
		logo.setDevicePixelRatio(ratio);
		homeButton->setPixmap(logo);
	}
	// Same width as the tool rail's button column so the logo is centred above the rail icons (as in the Web).
	homeButton->setFixedSize(64, 38);
	homeButton->setAlignment(Qt::AlignCenter);
	homeButton->setCursor(Qt::PointingHandCursor);
	homeButton->setToolTip(tr("Start Page"));
	homeButton->setAccessibleName(tr("Start Page"));
	homeButton->installEventFilter(this);
	_workbenchHeader->addWidget(homeButton);
	// The active document is named by its tab in the row above; the label stays for the header update code only.
	_workbenchDocumentName = new QLabel(tr("Home"), this);
	_workbenchDocumentName->hide();
	// Collapse/show chevron for the tool rail, directly above the rail like the Web's.
	auto* railCollapse = new QToolButton(_workbenchHeader);
	railCollapse->setObjectName(QStringLiteral("workbenchRailCollapse"));
	railCollapse->setAutoRaise(true);
	railCollapse->setFixedSize(34, 34);
	railCollapse->setIconSize(QSize(24, 24));
	_workbenchHeader->addWidget(railCollapse);

	_workbenchWorkspaces = new QTabBar(_workbenchHeader);
	_workbenchWorkspaces->setObjectName(QStringLiteral("workbenchWorkspaces"));
	_workbenchWorkspaces->setExpanding(false);
	_workbenchWorkspaces->setDrawBase(false);
	for (const QString& name : { tr("View"), tr("Inspect"), tr("Edit"), tr("Visualize"), tr("Recent") })
		_workbenchWorkspaces->addTab(name);
	_workbenchWorkspaces->setStyleSheet(QStringLiteral(
		"QTabBar#workbenchWorkspaces { border: 1px solid rgba(150, 150, 150, 190); border-radius: 10px; padding: 2px; background: rgba(128, 128, 128, 28); }"
		"QTabBar#workbenchWorkspaces::tab { padding: 4px 14px; margin: 1px; border: 1px solid transparent; border-radius: 7px; }"
		"QTabBar#workbenchWorkspaces::tab:selected { background: rgba(42, 130, 218, 80); border-color: rgba(42, 130, 218, 170); }"
		"QTabBar#workbenchWorkspaces::tab:hover:!selected { background: palette(midlight); }"));
	_workbenchWorkspacesAction = _workbenchHeader->addWidget(_workbenchWorkspaces);
	// Narrow windows: the same four workspaces as a selector, and the rail's tools as one menu (Web: workspace select + Tools).
	_workbenchWorkspaceSelect = new QComboBox(_workbenchHeader);
	for (int i = 0; i < _workbenchWorkspaces->count(); ++i) _workbenchWorkspaceSelect->addItem(_workbenchWorkspaces->tabText(i));
	_workbenchWorkspaceSelect->setToolTip(tr("Workspace"));
	_workbenchWorkspaceSelectAction = _workbenchHeader->addWidget(_workbenchWorkspaceSelect);
	_workbenchWorkspaceSelectAction->setVisible(false);
	connect(_workbenchWorkspaceSelect, &QComboBox::activated, _workbenchWorkspaces, &QTabBar::setCurrentIndex);
	connect(_workbenchWorkspaces, &QTabBar::currentChanged, _workbenchWorkspaceSelect, [this](int index) {
		const QSignalBlocker blocker(_workbenchWorkspaceSelect);
		_workbenchWorkspaceSelect->setCurrentIndex(index);
	});
	auto* toolsLauncher = new QToolButton(_workbenchHeader);
	toolsLauncher->setText(tr("Tools"));
	toolsLauncher->setIcon(QIcon(QStringLiteral(":/icons/res/workbench_search.svg")));
	toolsLauncher->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
	toolsLauncher->setPopupMode(QToolButton::InstantPopup);
	auto* toolsMenu = new QMenu(toolsLauncher);
	toolsLauncher->setMenu(toolsMenu);
	connect(toolsMenu, &QMenu::aboutToShow, toolsMenu, [this, toolsMenu]() {
		toolsMenu->clear();
		const int workspace = _workbenchWorkspaces->currentIndex();
		const QString prefix = QString::number(workspace) + QLatin1Char('|');
		for (const QString& id : std::as_const(_workbenchToolOrder)) {
			if (!id.startsWith(prefix)) continue;
			const auto found = _workbenchTools.constFind(id);
			if (found == _workbenchTools.constEnd()) continue;
			const WorkbenchTool entry = found.value();
			toolsMenu->addAction(entry.icon, entry.label, this, [this, id, run = entry.run]() { recordWorkbenchTool(id); run(); });
		}
		toolsMenu->addSeparator();
		toolsMenu->addAction(tr("All tools..."), this, [this, workspace]() { showCommandPalette(workspace <= 3 ? workspace : -1); });
	});
	_workbenchToolsLauncherAction = _workbenchHeader->addWidget(toolsLauncher);
	_workbenchToolsLauncherAction->setVisible(false);
	connect(_workbenchWorkspaces, &QTabBar::currentChanged, this, &MainWindow::populateWorkbenchRail);

	if (singleRow) {
		_workbenchHeader->addWidget(_documentTabs);
		// Window list at the right end of the tab strip: every open document, the current one ticked.
		auto* windowList = new QToolButton(_workbenchHeader);
		{
			// Two overlapping windows drawn in the text colour (the menu indicator supplies the drop-down arrow).
			const qreal ratio = devicePixelRatioF();
			QPixmap glyph(QSize(18, 18) * ratio);
			glyph.setDevicePixelRatio(ratio);
			glyph.fill(Qt::transparent);
			QPainter painter(&glyph);
			painter.setRenderHint(QPainter::Antialiasing);
			QPen pen(palette().color(QPalette::ButtonText), 1.4);
			painter.setPen(pen);
			painter.drawRoundedRect(QRectF(5.5, 2.5, 10, 8), 1.5, 1.5);
			painter.setBrush(palette().color(QPalette::Button));
			painter.drawRoundedRect(QRectF(2.5, 6.5, 10, 8), 1.5, 1.5);
			painter.drawLine(QPointF(2.5, 9.0), QPointF(12.5, 9.0));
			painter.end();
			windowList->setIcon(QIcon(glyph));
			windowList->setIconSize(QSize(18, 18));
		}
		windowList->setToolTip(tr("Open documents"));
		windowList->setPopupMode(QToolButton::InstantPopup);
		auto* windowMenu = new QMenu(windowList);
		windowList->setMenu(windowMenu);
		connect(windowMenu, &QMenu::aboutToShow, windowMenu, [this, windowMenu]() {
			windowMenu->clear();
			for (int i = 0; i < _documentTabs->count(); ++i) {
				QAction* entry = windowMenu->addAction(_documentTabs->tabIcon(i), _documentTabs->tabText(i));
				entry->setCheckable(true);
				entry->setChecked(i == _documentTabs->currentIndex());
				connect(entry, &QAction::triggered, this, [this, i]() { _documentTabs->setCurrentIndex(i); });
			}
		});
		_workbenchHeader->addWidget(windowList);
		_workbenchHeader->installEventFilter(this);
		_workbenchWorkspaces->setUsesScrollButtons(false);
	}
	auto* spacer = new QWidget(_workbenchHeader);
	spacer->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
	_workbenchHeader->addWidget(spacer);
	_workbenchHeader->addAction(ui->actionUndo);
	_workbenchHeader->addAction(ui->actionRedo);
	auto* search = _workbenchHeader->addAction(tr("Search commands"));
	search->setObjectName(QStringLiteral("workbenchSearchAction"));
	search->setIcon(QIcon(QStringLiteral(":/icons/res/workbench_search.svg")));
	search->setToolTip(tr("Search commands"));
	connect(search, &QAction::triggered, this, &MainWindow::showWorkbenchCommandPalette);
	_workbenchRailToggle = new QToolButton(_workbenchHeader);
	_workbenchRailToggle->setCheckable(true);
	_workbenchRailToggle->setText(tr("Sidebar"));
	_workbenchRailToggle->setIcon(QIcon(QStringLiteral(":/icons/res/layout.svg")));
	_workbenchRailToggle->setIconSize(QSize(20, 20));
	_workbenchRailToggle->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
	_workbenchRailToggle->setChecked(!QSettings().value(QStringLiteral("UI/workbenchRailCollapsed"), false).toBool());
	// The header chevron drives this state; the button itself is not shown (a second control for the same thing).
	_workbenchRailToggle->hide();
	_workbenchHeader->addAction(ui->actionNew); // a new empty document, next to Open
	_workbenchHeader->addAction(ui->actionOpen);
	// A thin drawn chevron (like the Web's), in the theme's text colour, so it centres on the row exactly.
	const auto chevron = [this](bool pointLeft) {
		QPixmap pixmap(96, 96);
		pixmap.fill(Qt::transparent);
		QPainter painter(&pixmap);
		painter.setRenderHint(QPainter::Antialiasing);
		QPen pen(palette().color(QPalette::WindowText), 7, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin);
		painter.setPen(pen);
		const int x1 = pointLeft ? 58 : 38, x2 = pointLeft ? 36 : 60;
		painter.drawPolyline(QPolygon({ QPoint(x1, 22), QPoint(x2, 48), QPoint(x1, 74) }));
		return QIcon(pixmap);
	};
	const auto syncRailCollapse = [this, railCollapse, chevron](bool shown) {
		railCollapse->setIcon(chevron(shown));
		railCollapse->setToolTip(shown ? tr("Collapse tool rail") : tr("Show tool rail"));
	};
	syncRailCollapse(_workbenchRailToggle->isChecked());
	connect(_workbenchRailToggle, &QToolButton::toggled, railCollapse, syncRailCollapse);
	connect(railCollapse, &QToolButton::clicked, _workbenchRailToggle, &QToolButton::toggle);
	connect(_workbenchRailToggle, &QToolButton::toggled, this, [this](bool shown) {
		QSettings().setValue(QStringLiteral("UI/workbenchRailCollapsed"), !shown);
		updateWorkbenchRailVisibility();
	});
	_workbenchInspectorToggle = new QToolButton(_workbenchHeader);
	_workbenchInspectorToggle->setCheckable(true);
	_workbenchInspectorToggle->setIcon(QIcon(":/icons/res/properties.png"));
	_workbenchInspectorToggle->setText(tr("Inspector"));
	_workbenchInspectorToggle->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
	// Highlighted while the Inspector is open, like the rail's "on" tools.
	_workbenchInspectorToggle->setStyleSheet(QStringLiteral(
		"QToolButton:checked { background: palette(highlight); color: palette(highlighted-text); border-radius: 5px; }"));
	_workbenchHeader->addWidget(_workbenchInspectorToggle);
	if (_rightPanelSplitter)
		connect(_rightPanelSplitter, &QSplitter::splitterMoved, _workbenchInspectorToggle, [this]() {
			_workbenchInspectorToggle->setChecked(_workbenchInspectorFloating || _rightPanelSplitter->sizes().value(1) > 0);
		});
	connect(_workbenchInspectorToggle, &QToolButton::clicked, this, [this](bool checked) {
		if (!_rightPanelSplitter) return;
		if (checked && workbenchInspectorFloatsOnOpen() && _workbenchExpandAction) {
			_workbenchExpandAction->setChecked(true); // opens the card over the viewport
			return;
		}
		if (_workbenchInspectorFloating && _workbenchExpandAction) _workbenchExpandAction->setChecked(false);
		const QList<int> sizes = _rightPanelSplitter->sizes();
		if (checked) _rightPanelSplitter->setSizes({ std::max(1, _rightPanelSplitter->width() - _workbenchInspectorWidth), _workbenchInspectorWidth });
		else {
			if (sizes.size() > 1 && sizes[1] > 0) _workbenchInspectorWidth = sizes[1];
			_rightPanelSplitter->setSizes({ 1, 0 });
		}
	});
	_workbenchRail->setStyleSheet(QStringLiteral(
		"QWidget#workbenchRail { background: palette(window); border-right: 1px solid palette(mid); }"
		"QToolButton#workbenchTool { border: 0; border-radius: 6px; padding: 2px; font-size: 11px; font-weight: 500; }"
		"QToolButton#workbenchTool:hover { background: palette(midlight); }"
		"QToolButton#workbenchTool::menu-indicator { image: none; }"
		"QToolButton#workbenchTool:checked, QToolButton#workbenchTool[panelOn=\"true\"] { background: palette(highlight); color: palette(highlighted-text); }"));

	_workbenchInspectorHeader = new QToolBar(tr("Inspector"), _rightPanelWindow);
	_workbenchInspectorHeader->setObjectName(QStringLiteral("workbenchInspectorHeader"));
	_workbenchInspectorHeader->setMovable(false);
	_workbenchInspectorHeader->setFloatable(false);
	_workbenchInspectorHeader->setStyleSheet(QStringLiteral("QToolBar#workbenchInspectorHeader { border: 0; border-bottom: 1px solid palette(mid); padding: 1px 3px; } QToolBar#workbenchInspectorHeader QToolButton:checked { background: palette(highlight); color: palette(highlighted-text); border-radius: 5px; }"));
	_rightPanelWindow->addToolBar(Qt::TopToolBarArea, _workbenchInspectorHeader);
	_workbenchInspectorRoutes = new QTabBar(_workbenchInspectorHeader);
	_workbenchInspectorRoutes->setExpanding(false);
	_workbenchInspectorRoutes->setDrawBase(false);
	for (const QString& name : { tr("Document"), tr("Materials"), tr("Transform"), tr("Environment") })
		_workbenchInspectorRoutes->addTab(name);
	_workbenchInspectorRoutes->setStyleSheet(QStringLiteral(
		"QTabBar::tab { padding: 5px 8px; border-radius: 5px; }"
		"QTabBar::tab:selected { background: palette(highlight); color: palette(highlighted-text); }"));
	_workbenchInspectorHeader->addWidget(_workbenchInspectorRoutes);
	connect(_workbenchInspectorRoutes, &QTabBar::currentChanged, this, &MainWindow::showWorkbenchInspectorRoute);
	// Pushes Expand/Close to the panel's right edge at any width (inline and expanded card).
	auto* inspectorSpacer = new QWidget(_workbenchInspectorHeader);
	inspectorSpacer->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
	_workbenchInspectorHeader->addWidget(inspectorSpacer);
	auto* expand = _workbenchInspectorHeader->addAction(tr("Expand"));
	expand->setObjectName(QStringLiteral("workbenchExpandAction"));
	expand->setIcon(QIcon(QStringLiteral(":/icons/res/inspector_expand.svg")));
	expand->setToolTip(tr("Expand Inspector"));
	expand->setCheckable(true);
	_workbenchExpandAction = expand;
	expand->setVisible(false); // Web Classic's Inspector heading has only Close
	connect(expand, &QAction::toggled, this, [this, expand](bool expanded) {
		expand->setIcon(QIcon(expanded ? QStringLiteral(":/icons/res/inspector_restore.svg") : QStringLiteral(":/icons/res/inspector_expand.svg")));
		expand->setToolTip(expanded ? tr("Restore Inspector") : tr("Expand Inspector"));
		setWorkbenchInspectorExpanded(expanded);
		if (expanded) _workbenchInspectorToggle->setChecked(true);
	});
	_workbenchCardEscape = new QShortcut(QKeySequence(Qt::Key_Escape), _rightPanelWindow);
	_workbenchCardEscape->setContext(Qt::WidgetWithChildrenShortcut);
	_workbenchCardEscape->setEnabled(false);
	connect(_workbenchCardEscape, &QShortcut::activated, expand, [this, expand]() {
		// An auto-hide card closes; the (Classic) expanded card goes back to docked.
		if (workbenchInspectorFloatsOnOpen()) _workbenchInspectorToggle->click();
		else expand->setChecked(false);
	});
	// Pin: docked (the viewport shrinks) instead of an auto-hide card over the viewport. Only in Compact mode.
	auto* pin = _workbenchInspectorHeader->addAction(QString(QChar(0xD83D)) + QChar(0xDCCC));
	pin->setObjectName(QStringLiteral("workbenchPinAction"));
	pin->setCheckable(true);
	pin->setChecked(QSettings().value(QStringLiteral("UI/workbenchInspectorPinned"), false).toBool());
	pin->setVisible(QSettings().value(QStringLiteral("UI/workbenchInspectorOverlay"), false).toBool());
	pin->setToolTip(tr("Pin the Inspector: dock it beside the model. Unpinned, it floats over the viewport and hides on a click in the viewport or Esc"));
	connect(pin, &QAction::toggled, this, [this](bool pinned) {
		QSettings().setValue(QStringLiteral("UI/workbenchInspectorPinned"), pinned);
		if (!_workbenchExpandAction || !_workbenchInspectorToggle || !_workbenchInspectorToggle->isChecked()) return;
		_workbenchExpandAction->setChecked(!pinned);
		if (pinned && _rightPanelSplitter)
			_rightPanelSplitter->setSizes({ std::max(1, _rightPanelSplitter->width() - _workbenchInspectorWidth), _workbenchInspectorWidth });
	});
	auto* closeInspector = _workbenchInspectorHeader->addAction(tr("Close"));
	closeInspector->setObjectName(QStringLiteral("workbenchCloseAction"));
	closeInspector->setIcon(QIcon(QStringLiteral(":/icons/res/inspector_close.svg")));
	closeInspector->setToolTip(tr("Close Inspector"));
	connect(closeInspector, &QAction::triggered, _workbenchInspectorToggle, &QToolButton::click);

	if (ui->actionOpenSimulationResult->icon().isNull())
		ui->actionOpenSimulationResult->setIcon(QIcon(QStringLiteral(":/icons/res/simulation.svg")));
	if (ui->actionSimulationCompare->icon().isNull())
		ui->actionSimulationCompare->setIcon(QIcon(QStringLiteral(":/icons/res/compare_results.svg")));
	const int savedWorkspace = QSettings().value(QStringLiteral("UI/workbenchWorkspace"), 1).toInt();
	_workbenchWorkspaces->setCurrentIndex(qBound(0, savedWorkspace, _workbenchWorkspaces->count() - 1));
	populateWorkbenchRail(_workbenchWorkspaces->currentIndex());
	applyWorkbenchLayout(QSettings().value(QStringLiteral("UI/workbenchLayout"), true).toBool());
}

void MainWindow::applyWorkbenchLayout(bool enabled)
{
	if (!enabled && _workbenchInspectorFloating && _workbenchExpandAction) _workbenchExpandAction->setChecked(false);
	_workbenchEnabled = enabled;
	QSettings().setValue(QStringLiteral("UI/workbenchLayout"), enabled);
	if (_workbenchLayoutAction) {
		const QSignalBlocker blocker(_workbenchLayoutAction);
		_workbenchLayoutAction->setChecked(enabled);
	}
	if (_workbenchHeader) _workbenchHeader->setVisible(enabled);
	// A slim status bar in the Workbench: it only carries short messages.
	statusBar()->setMaximumHeight(enabled ? 20 : QWIDGETSIZE_MAX);
	statusBar()->setSizeGripEnabled(!enabled);
	statusBar()->setStyleSheet(enabled ? QStringLiteral("QStatusBar { min-height: 0; } QStatusBar QLabel { padding: 0 6px; font-size: 11px; }") : QString());
	if (_workbenchTabsRow) _workbenchTabsRow->setVisible(enabled && !_workbenchTabsRow->property("unused").toBool());
	updateMdiClip();
	updateWorkbenchRailVisibility();
	updateWorkbenchCompactness();
	// The Inspector header has the one Close button, so the individual panels drop their own title-bar close button.
	for (QDockWidget* dock : { _documentDock, _propertiesDock, _environmentDock })
		if (dock) {
			dock->setFeatures(enabled ? QDockWidget::NoDockWidgetFeatures : QDockWidget::DockWidgetClosable);
			// The Inspector route tabs already name the panel, so the dock's own title row (a repeat of the name) goes too.
			QWidget* current = dock->titleBarWidget();
			if (enabled && !current) {
				auto* none = new QWidget(dock);
				none->setObjectName(QStringLiteral("workbenchNoTitle"));
				dock->setTitleBarWidget(none);
			}
			else if (!enabled && current && current->objectName() == QLatin1String("workbenchNoTitle")) {
				dock->setTitleBarWidget(nullptr);
				delete current;
			}
		}
	if (_workbenchInspectorHeader) _workbenchInspectorHeader->setVisible(enabled);
	ui->menuBar->setVisible(!enabled);
	if (_propertiesTabWidget) _propertiesTabWidget->tabBar()->setVisible(!enabled);
	updateWorkbenchDockTabs();
	// Inspector text uses the default Qt/application font; only the expanded card carries a style sheet.
	if (_rightPanelWindow) _rightPanelWindow->setStyleSheet(workbenchInspectorStyle());
	// The Inspector cannot be narrowed below 450 px (dragging it narrower collapses it, as the header
	// button does); making it wider is fine. Classic keeps its own limits.
	if (_rightPanelWindow) _rightPanelWindow->setMinimumWidth(enabled ? 450 : 0);
	if (_visualizationEnvironmentPanel) _visualizationEnvironmentPanel->setCompactLayout(enabled);
	if (enabled && !_workbenchInspectorWidthFitted && isVisible())
		QTimer::singleShot(0, this, [this]() { fitWorkbenchInspectorWidth(); });
	InspectorDensity::setCompactFields(_objectTransformPanel, enabled);
	if (_plot3DControlsPanel) _plot3DControlsPanel->setCompactLayout(enabled);
	InspectorDensity::setCompactFields(_simulationPanel, enabled);
	if (_simulationPanel)
		for (QGroupBox* section : _simulationPanel->findChildren<QGroupBox*>())
			InspectorDensity::setCollapsingEnabled(section, enabled);
	if (_materialPropertiesPanel) _materialPropertiesPanel->setCompactLayout(enabled);
	for (ModelViewer* viewer : _viewers)
		if (viewer && viewer->getViewportWidget()) {
			auto* viewport = viewer->getViewportWidget();
			if (auto* toolbar = viewport->findChild<TabbedViewportToolbar*>()) toolbar->setVisible(!enabled);
			if (auto* controls = viewport->findChild<QWidget*>(QStringLiteral("workbenchCanvasControls"))) {
				controls->setVisible(enabled);
				if (enabled) controls->raise();
				if (auto* timer = controls->findChild<QTimer*>(QStringLiteral("workbenchCanvasHideTimer"))) {
					timer->stop();
					if (enabled && !QSettings().value(QStringLiteral("UI/workbenchCanvasPinned"), false).toBool()) timer->start();
				}
			}
			if (auto* actions = viewport->findChild<QWidget*>(QStringLiteral("workbenchSelectionActions"))) {
				actions->setVisible(enabled && viewer->hasSelection());
				if (enabled && actions->isVisible()) actions->raise();
			}
		}
	if (enabled) {
		showWorkbenchInspectorRoute(_workbenchInspectorRoutes->currentIndex());
		updateWorkbenchHeader();
	}
}

void MainWindow::updateMdiClip()
{
	if (!_mdiClip || !_mdiArea) return;
	// In Workbench the document tabs live in the header row, so the MDI area is moved up by the height of its own
	// tab strip; that strip is then clipped by _mdiClip and the document fills the pane.
	int shift = 0;
	if (_workbenchEnabled)
		if (auto* real = _mdiArea->findChild<QTabBar*>())
			shift = std::max(0, real->height() > 0 ? real->height() : real->sizeHint().height());
	_mdiArea->setGeometry(0, -shift, _mdiClip->width(), _mdiClip->height() + shift);
}

void MainWindow::syncDocumentTabs()
{
	if (!_documentTabs || !_mdiArea || _documentTabSyncQueued) return;
	_documentTabSyncQueued = true;
	QTimer::singleShot(0, this, [this]() {
		_documentTabSyncQueued = false;
		auto* real = _mdiArea ? _mdiArea->findChild<QTabBar*>() : nullptr;
		if (!real || !_documentTabs) return;
		QScopedValueRollback<bool> guard(_syncingDocumentTabs, true);
		while (_documentTabs->count() > real->count()) _documentTabs->removeTab(_documentTabs->count() - 1);
		while (_documentTabs->count() < real->count()) _documentTabs->addTab(QString());
		for (int i = 0; i < real->count(); ++i) {
			_documentTabs->setTabText(i, real->tabText(i));
			_documentTabs->setTabIcon(i, real->tabIcon(i));
		}
		_documentTabs->setCurrentIndex(real->currentIndex());
		updateMdiClip();
	});
}

// Compact mode, not pinned: the Inspector opens as an auto-hide card over the viewport.
bool MainWindow::workbenchInspectorFloatsOnOpen() const
{
	return workbenchInspectorOverlay() && !QSettings().value(QStringLiteral("UI/workbenchInspectorPinned"), false).toBool();
}

bool MainWindow::workbenchInspectorOverlay() const
{
	return _workbenchEnabled && QSettings().value(QStringLiteral("UI/workbenchInspectorOverlay"), false).toBool();
}

// Icons-only rail: 46 px wide instead of 70, names stay in the tooltips.
void MainWindow::applyWorkbenchRailCompact()
{
	if (!_workbenchRail) return;
	const bool compact = QSettings().value(QStringLiteral("UI/workbenchCompactRail"), false).toBool();
	const int railWidth = compact ? 46 : 70;
	_workbenchRail->setFixedWidth(railWidth);
	for (QToolButton* tool : _workbenchRail->findChildren<QToolButton*>(QStringLiteral("workbenchTool"))) {
		tool->setFixedSize(compact ? 40 : 66, compact ? 42 : 68);
		tool->setIconSize(compact ? QSize(28, 28) : QSize(34, 34));
		tool->setToolButtonStyle(compact ? Qt::ToolButtonIconOnly : Qt::ToolButtonTextUnderIcon);
		if (compact && tool->toolTip().isEmpty()) tool->setToolTip(tool->text());
	}
	for (QLabel* note : _workbenchRail->findChildren<QLabel*>()) note->setVisible(!compact);
	if (auto* home = _workbenchHeader ? _workbenchHeader->findChild<QLabel*>(QStringLiteral("workbenchHomeButton")) : nullptr)
		home->setFixedWidth(railWidth - (compact ? 0 : 6));
}
void MainWindow::placeWorkbenchInspectorCard()
{
	if (!_workbenchInspectorFloating || !_workbenchShell || !_rightPanelWindow) return;
	if (workbenchInspectorOverlay()) {
		// Overlay mode: a card on the right edge, as wide as the docked Inspector would be, over the viewport.
		const int width = std::min(_workbenchInspectorWidth, _workbenchShell->width() - 40);
		_rightPanelWindow->setGeometry(_workbenchShell->width() - width - 8, 8, width, _workbenchShell->height() - 16);
		_rightPanelWindow->raise();
		return;
	}
	// Cover the canvas area (everything right of the rail) with a margin, like the Web card.
	const QRect area(_workbenchRail && _workbenchRail->isVisible() ? _workbenchRail->width() : 0, 0,
		_workbenchShell->width() - (_workbenchRail && _workbenchRail->isVisible() ? _workbenchRail->width() : 0),
		_workbenchShell->height());
	_rightPanelWindow->setGeometry(area.adjusted(24, 14, -24, -14));
	_rightPanelWindow->raise();
}

// The Inspector's own style sheet: only the card frame while it is expanded (text keeps the default font).
QString MainWindow::workbenchInspectorStyle() const
{
	if (!_workbenchEnabled) return QString();
	QString sheet;
	if (_workbenchInspectorFloating)
		sheet += QStringLiteral("QMainWindow#rightPanelWindow { background: palette(window); border: 1px solid palette(mid); }");
	return sheet;
}

namespace {
// Application-wide watcher for presses, installed only while an auto-hide Inspector card is open.
class PressWatcher : public QObject {
public:
	std::function<void(QObject*)> onPress;
	using QObject::QObject;
protected:
	bool eventFilter(QObject* watched, QEvent* event) override {
		if (event->type() == QEvent::MouseButtonPress && onPress) onPress(watched);
		return false;
	}
};
}

void MainWindow::setWorkbenchInspectorExpanded(bool expanded)
{
	if (!_rightPanelWindow || !_rightPanelSplitter || !_workbenchShell || expanded == _workbenchInspectorFloating) return;
	if (expanded) {
		const QList<int> sizes = _rightPanelSplitter->sizes();
		if (sizes.size() > 1 && sizes[1] > 0) _workbenchInspectorWidth = sizes[1];
		_workbenchInspectorFloating = true;
		_rightPanelWindow->setParent(_workbenchShell);
		_rightPanelWindow->setObjectName(QStringLiteral("rightPanelWindow"));
		_rightPanelWindow->setAttribute(Qt::WA_StyledBackground);
		_rightPanelWindow->setStyleSheet(workbenchInspectorStyle());
		_rightPanelSplitter->installEventFilter(this);
		placeWorkbenchInspectorCard();
		_rightPanelWindow->show();
		_rightPanelWindow->raise();
		if (_workbenchCardEscape) _workbenchCardEscape->setEnabled(true);
		if (workbenchInspectorFloatsOnOpen()) {
			// Auto-hide: a press in the viewport (the document area), not in the card, rail or a popup, closes the card.
			auto* watcher = new PressWatcher(this);
			watcher->setObjectName(QStringLiteral("workbenchPressWatcher"));
			watcher->onPress = [this](QObject* target) {
				auto* widget = qobject_cast<QWidget*>(target);
				if (!widget || !_workbenchInspectorFloating || !_mdiArea) return;
				if ((widget == _mdiArea || _mdiArea->isAncestorOf(widget)) && !_rightPanelWindow->isAncestorOf(widget))
					QTimer::singleShot(0, this, [this]() { if (_workbenchInspectorFloating && _workbenchInspectorToggle->isChecked()) _workbenchInspectorToggle->click(); });
			};
			qApp->installEventFilter(watcher);
		}
	} else {
		_workbenchInspectorFloating = false;
		if (_workbenchCardEscape) _workbenchCardEscape->setEnabled(false);
		if (auto* watcher = findChild<QObject*>(QStringLiteral("workbenchPressWatcher"), Qt::FindDirectChildrenOnly)) {
			qApp->removeEventFilter(watcher);
			watcher->deleteLater();
		}
		_rightPanelSplitter->removeEventFilter(this);
		_rightPanelWindow->setStyleSheet(workbenchInspectorStyle());
		_rightPanelSplitter->addWidget(_rightPanelWindow);
		_rightPanelSplitter->setStretchFactor(0, 1);
		_rightPanelSplitter->setStretchFactor(1, 0);
		_rightPanelWindow->show();
		const int total = std::max(1, _rightPanelSplitter->width());
		_rightPanelSplitter->setSizes({ std::max(1, total - _workbenchInspectorWidth), _workbenchInspectorWidth });
	}
}

void MainWindow::showWorkbenchInspectorRoute(int route)
{
	if (!_workbenchEnabled || !_documentDock || !_propertiesDock || !_environmentDock) return;
	if (workbenchInspectorFloatsOnOpen() && !_workbenchInspectorFloating && _workbenchExpandAction)
		_workbenchExpandAction->setChecked(true);
	else if (_rightPanelSplitter && _rightPanelSplitter->sizes().value(1) == 0 && !_workbenchInspectorFloating)
		_rightPanelSplitter->setSizes({ std::max(1, _rightPanelSplitter->width() - _workbenchInspectorWidth), _workbenchInspectorWidth });
	if (_workbenchInspectorToggle) _workbenchInspectorToggle->setChecked(true);
	if (route == 0) { _documentDock->show(); _documentDock->raise(); }
	else if (route == 1 || route == 2) {
		_propertiesDock->show(); _propertiesDock->raise();
		_propertiesTabWidget->setCurrentIndex(route - 1);
	} else { _environmentDock->show(); _environmentDock->raise(); }
	updateWorkbenchDockTabs();
}

void MainWindow::updateWorkbenchDockTabs()
{
	if (!_rightPanelWindow || !_documentDock || !_propertiesDock || !_environmentDock) return;
	// Qt may place the tabified-dock strip under an internal child widget,
	// so a direct-child lookup misses it. Match the three dock titles and
	// leave the Document content's Variants/Animations/Cameras tabs intact.
	const QStringList dockTitles {
		_documentDock->windowTitle(), _propertiesDock->windowTitle(), _environmentDock->windowTitle()
	};
	for (QTabBar* tabs : _rightPanelWindow->findChildren<QTabBar*>()) {
		if (tabs->count() != dockTitles.size()) continue;
		bool isDockStrip = true;
		for (int i = 0; i < tabs->count(); ++i)
			if (!dockTitles.contains(tabs->tabText(i))) { isDockStrip = false; break; }
		if (!isDockStrip) continue;
		tabs->setMaximumHeight(_workbenchEnabled ? 0 : QWIDGETSIZE_MAX);
		tabs->setVisible(!_workbenchEnabled);
	}
}

void MainWindow::updateWorkbenchPanelStates()
{
	if (!_workbenchRail || !_workbenchEnabled || !_workbenchRail->isVisible()) return;
	ModelViewer* doc = _activeDocument;
	const auto open = [doc](auto* tag) {
		using Panel = std::remove_pointer_t<decltype(tag)>;
		const Panel* panel = doc ? doc->findChild<Panel*>(QString(), Qt::FindDirectChildrenOnly) : nullptr;
		return panel && panel->isVisible();
	};
	const struct { QString label; bool on; } states[] = {
		{ tr("Model Tree"), doc && doc->isNavigationRevealed() },
		{ tr("Measure"), open(static_cast<MeasurementDialog*>(nullptr)) },
		{ tr("Annotate"), open(static_cast<AnnotationDialog*>(nullptr)) },
		{ tr("Analysis"), open(static_cast<SurfaceAnalysisDialog*>(nullptr)) },
		{ tr("Ray Trace"), open(static_cast<RtRenderDialog*>(nullptr)) },
		{ tr("Plot 3D"), open(static_cast<Plot3DPanel*>(nullptr)) },
		{ tr("Section"), ui->actionViewClipping->isChecked() },
	};
	for (QToolButton* tool : _workbenchRail->findChildren<QToolButton*>(QStringLiteral("workbenchTool"))) {
		for (const auto& state : states) {
			if (tool->text() != state.label) continue;
			if (tool->property("panelOn").toBool() == state.on) break;
			tool->setProperty("panelOn", state.on);
			tool->style()->unpolish(tool);
			tool->style()->polish(tool);
			break;
		}
	}
}

// Web Classic enables Transform and UVs only while something is selected.
void MainWindow::updateWorkbenchSelectionTools()
{
	if (!_workbenchRail) return;
	const bool selected = _activeDocument && !_activeDocument->getSelectedUuids().isEmpty();
	for (QToolButton* tool : _workbenchRail->findChildren<QToolButton*>())
		if (tool->text() == tr("Transform") || tool->text() == tr("UVs")) tool->setEnabled(selected);
}

void MainWindow::updateWorkbenchHeader()
{
	if (!_workbenchDocumentName) return;
	syncDocumentTabs();
	updateSectionRailIcon();
	const QString name = _activeDocument ? _activeDocument->windowTitle() : tr("Home");
	// The tools act on a document; with only the Start Page open the rail is
	// disabled, except in Recent (Start Page, Open, recent files).
	if (_workbenchRail && _workbenchWorkspaces)
	{
		updateWorkbenchRailVisibility();
		_workbenchRail->setEnabled(_activeDocument || _workbenchWorkspaces->currentIndex() == 4);
		updateWorkbenchSelectionTools();
		// In Recent only the file buttons work without a document; the pinned and recent tools need one.
		for (QToolButton* tool : _workbenchRail->findChildren<QToolButton*>())
			if (tool->property("recentTool").toBool()) tool->setEnabled(_activeDocument != nullptr);
	}
	if (_workbenchInspectorToggle && _rightPanelSplitter)
		_workbenchInspectorToggle->setChecked(_workbenchInspectorFloating || _rightPanelSplitter->sizes().value(1) > 0);
	_workbenchDocumentName->setText(_workbenchDocumentName->fontMetrics().elidedText(name, Qt::ElideMiddle, 200));
	_workbenchDocumentName->setToolTip(name);
}

void MainWindow::showWorkbenchCommandPalette()
{
	showCommandPalette(-1);
}

void MainWindow::showWorkbenchToolBox()
{
	QDialog dialog(this);
	dialog.setWindowTitle(tr("Mesh, measurement and analysis tools"));
	auto* grid = new QGridLayout(&dialog);
	grid->setSpacing(6);
	int index = 0;
	const auto addTool = [&](const QIcon& icon, const QString& label, bool enabled, std::function<void()> run) {
		auto* tool = new QToolButton(&dialog);
		tool->setIcon(icon);
		tool->setIconSize(QSize(40, 40));
		tool->setText(label);
		tool->setToolTip(label);
		tool->setToolButtonStyle(Qt::ToolButtonTextUnderIcon);
		tool->setFixedSize(112, 86);
		tool->setEnabled(enabled);
		connect(tool, &QToolButton::clicked, &dialog, [&dialog, run = std::move(run)]() {
			dialog.accept();
			QTimer::singleShot(0, [run]() { run(); }); // after the dialog has closed
		});
		grid->addWidget(tool, index / 4, index % 4);
		++index;
	};
	const auto fromAction = [&](QAction* action) {
		if (!action) return;
		addTool(action->icon(), QString(action->text()).remove(QLatin1Char('&')).remove(QStringLiteral("...")).trimmed(),
			action->isEnabled(), [action]() { action->trigger(); });
	};
	const auto icon = [](const char* name) { return QIcon(QStringLiteral(":/icons/res/") + QLatin1String(name) + QStringLiteral(".png")); };
	const auto analysis = [this](const char* command) {
		return [this, command]() { if (auto* child = activeMdiChild()) child->executeToolCommand(QLatin1String(command)); };
	};
	const bool haveModel = activeMdiChild() != nullptr;
	fromAction(ui->actionMeasure);
	fromAction(ui->actionAnnotate);
	addTool(icon("merge_selected"), tr("Merge Selected"), haveModel, [this]() { if (auto* child = activeMdiChild()) child->mergeSelectedMeshes(); });
	addTool(icon("merge_by_adjacency"), tr("Merge by Adjacency"), haveModel, [this]() { if (auto* child = activeMdiChild()) child->mergeSelectedMeshesByAdjacency(); });
	addTool(icon("mesh_union"), tr("Mesh Union"), haveModel, [this]() { if (auto* child = activeMdiChild()) child->unionSelectedMeshes(); });
	addTool(icon("group_meshes"), tr("Group"), haveModel, [this]() { if (auto* child = activeMdiChild()) child->groupSelectedMeshes(); });
	addTool(icon("duplicate_meshes"), tr("Duplicate"), haveModel, [this]() { if (auto* child = activeMdiChild()) child->duplicateSelectedItems(); });
	addTool(icon("split_by_connectivity"), tr("Split by Connectivity"), haveModel, [this]() { if (auto* child = activeMdiChild()) child->splitSelectedMeshesByConnectivity(); });
	for (QAction* action : { ui->actionShrinkWrap, ui->actionSubdivideSurface, ui->actionReconstructSurface,
		ui->actionRepairMesh, ui->actionFillHoles, ui->actionPurgeRedundantNodes, ui->actionGenerateUVs })
		fromAction(action);
	addTool(icon("surface_analysis"), tr("Surface Analysis"), haveModel, analysis("analysis"));
	addTool(icon("curvature_analysis"), tr("Curvature / Zebra"), haveModel, analysis("curvature"));
	addTool(icon("wall_thickness"), tr("Wall Thickness"), haveModel, analysis("thickness"));
	addTool(icon("deviation_analysis"), tr("Deviation"), haveModel, analysis("deviation"));
	fromAction(ui->actionMassProperties);
	dialog.exec();
}

void MainWindow::showCommandPalette(int workspace)
{
	// The Web scopes each workspace's "All tools" to its own menu groups plus the individual tools that belong to it.
	static const QStringList scopeTitles { tr("All view tools"), tr("All inspect tools"), tr("All edit tools"), tr("All visualize tools") };
	static const QStringList inspectWords { QStringLiteral("Measure"), QStringLiteral("Annotate"), QStringLiteral("Report"),
		QStringLiteral("Mass Properties"), QStringLiteral("Surface Analysis"), QStringLiteral("Mesh Info"), QStringLiteral("Curvature"),
		QStringLiteral("Wall Thickness"), QStringLiteral("Deviation"), QStringLiteral("Clipping"), QStringLiteral("Exploded"),
		QStringLiteral("Select All") };
	static const QStringList editWords { QStringLiteral("Shrink Wrap"), QStringLiteral("Subdivide"), QStringLiteral("Reconstruct"),
		QStringLiteral("Repair"), QStringLiteral("Fill Holes"), QStringLiteral("UV"), QStringLiteral("Purge"), QStringLiteral("Split by"),
		QStringLiteral("Merge"), QStringLiteral("Union"), QStringLiteral("Group"), QStringLiteral("Duplicate"), QStringLiteral("Batch Render") };
	static const QStringList visualizeWords { QStringLiteral("Realistic"), QStringLiteral("Ray Trac"), QStringLiteral("Rendering Mode") };
	const auto inScope = [workspace](const QString& topMenu, const QString& text) {
		const auto hasWord = [&text](const QStringList& words) {
			for (const QString& word : words) if (text.contains(word, Qt::CaseInsensitive)) return true;
			return false;
		};
		switch (workspace) {
		case 0: return topMenu == tr("View");
		case 1: return topMenu == tr("Selection") || hasWord(inspectWords);
		case 2: return topMenu == tr("Edit") || hasWord(editWords);
		case 3: return topMenu == tr("Visualization") || hasWord(visualizeWords);
		default: return true;
		}
	};
	QDialog dialog(this);
	dialog.setWindowTitle(workspace >= 0 && workspace < scopeTitles.size() ? scopeTitles[workspace] : tr("All Tools"));
	dialog.resize(560, 520);
	auto* layout = new QVBoxLayout(&dialog);
	auto* search = new QLineEdit(&dialog);
	search->setPlaceholderText(tr("Search all commands"));
	search->setClearButtonEnabled(true);
	layout->addWidget(search);
	auto* results = new QListWidget(&dialog);
	results->setIconSize(QSize(23, 23));
	layout->addWidget(results, 1);
	auto* buttons = new QDialogButtonBox(QDialogButtonBox::Close, &dialog);
	layout->addWidget(buttons);
	connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
	QList<QAction*> commands;
	QSet<QAction*> seen;
	QSet<QMenu*> visited;
	std::function<void(QMenu*, QString)> collect = [&](QMenu* menu, QString group) {
		if (!menu || visited.contains(menu)) return;
		visited.insert(menu);
		for (QAction* action : menu->actions()) {
			if (action->isSeparator()) continue;
			const QString label = QString(action->text()).remove(QLatin1Char('&')).trimmed();
			if (action->menu()) { collect(action->menu(), group + label + QStringLiteral(" / ")); continue; }
			if (label.isEmpty() || seen.contains(action)) continue;
			if (!inScope(group.section(QStringLiteral(" / "), 0, 0), group + label)) continue;
			seen.insert(action);
			commands.append(action);
			auto* item = new QListWidgetItem(action->icon(), group + label, results);
			item->setData(Qt::UserRole, commands.size() - 1);
			if (!action->isEnabled()) item->setFlags(item->flags() & ~Qt::ItemIsEnabled);
		}
	};
	for (QMenu* menu : { ui->menuFile, ui->menuEdit, ui->menuView, ui->menuSelection,
		ui->menuTools, ui->menuVisualization, ui->menuWindows, ui->menuHelp })
		collect(menu, QString(menu->title()).remove(QLatin1Char('&')) + QStringLiteral(" / "));
	const auto filter = [results](const QString& query) {
		QListWidgetItem* first = nullptr;
		for (int i = 0; i < results->count(); ++i) {
			auto* item = results->item(i);
			const bool match = item->text().contains(query, Qt::CaseInsensitive);
			item->setHidden(!match);
			if (match && !first && (item->flags() & Qt::ItemIsEnabled)) first = item;
		}
		results->setCurrentItem(first);
	};
	connect(search, &QLineEdit::textChanged, &dialog, filter);
	connect(search, &QLineEdit::returnPressed, &dialog, [&dialog, results]() {
		if (results->currentItem()) dialog.accept();
	});
	connect(results, &QListWidget::itemActivated, &dialog, [&dialog](QListWidgetItem*) { dialog.accept(); });
	filter(QString());
	search->setFocus();
	if (dialog.exec() != QDialog::Accepted || !results->currentItem()) return;
	const int index = results->currentItem()->data(Qt::UserRole).toInt();
	if (index >= 0 && index < commands.size() && commands[index]->isEnabled()) commands[index]->trigger();
}

namespace {
// Rail button: a click runs the default action, a press-and-hold (or right-click) opens the choices popup,
// like the Web's press-and-hold buttons. A hold does not also fire the click.
class HoldToolButton : public QToolButton
{
public:
	using QToolButton::QToolButton;
	std::function<void()> onHold;
protected:
	void mousePressEvent(QMouseEvent* event) override
	{
		_held = false;
		if (event->button() == Qt::LeftButton) {
			if (!_timer) {
				_timer = new QTimer(this);
				_timer->setSingleShot(true);
				connect(_timer, &QTimer::timeout, this, [this]() {
					_held = true;
					setDown(false);
					if (onHold) onHold();
				});
			}
			_timer->start(450);
		}
		QToolButton::mousePressEvent(event);
	}
	void mouseReleaseEvent(QMouseEvent* event) override
	{
		if (_timer) _timer->stop();
		if (_held) { _held = false; setDown(false); return; }
		QToolButton::mouseReleaseEvent(event);
	}
	void nextCheckState() override {} // the highlight mirrors the tool's real state, set from outside
	void contextMenuEvent(QContextMenuEvent* event) override
	{
		if (_timer) _timer->stop();
		_held = true;
		if (onHold) onHold();
		event->accept();
	}
private:
	QTimer* _timer = nullptr;
	bool _held = false;
};

// The "n selected" strip sits at the top centre of the viewport unless the user dragged it; the dragged position is
// stored as a fraction of the free space so it survives resizing.
void placeSelectionStrip(const QWidget* viewport, QWidget* bar)
{
	const int freeX = std::max(0, viewport->width() - bar->width());
	const int freeY = std::max(0, viewport->height() - bar->height());
	int x = freeX / 2, y = 12;
	const QVariant stored = QSettings().value(QStringLiteral("UI/workbenchSelectionStrip"));
	if (stored.isValid()) {
		const QPointF fraction = stored.toPointF();
		x = int(std::lround(fraction.x() * freeX));
		y = int(std::lround(fraction.y() * freeY));
	}
	bar->move(std::clamp(x, 0, freeX), std::clamp(y, 0, freeY));
}

// The Clipping Planes presets, in the order of the classic toolbar flyout (see ViewToolbar.cpp).
struct SectionPreset { const char* icon; const char* name; bool xy, yz, zx, box; };
const SectionPreset kSectionPresets[] = {
	{ "clip_none", QT_TR_NOOP("No Clipping"), false, false, false, false },
	{ "clip_xy", QT_TR_NOOP("XY Plane"), true, false, false, false },
	{ "clip_yz", QT_TR_NOOP("YZ Plane"), false, true, false, false },
	{ "clip_zx", QT_TR_NOOP("XZ Plane"), false, false, true, false },
	{ "clip_yz_zx", QT_TR_NOOP("YZ + XZ"), false, true, true, false },
	{ "clip_xy_zx", QT_TR_NOOP("XY + XZ"), true, false, true, false },
	{ "clip_xy_yz", QT_TR_NOOP("XY + YZ"), true, true, false, false },
	{ "clip_xy_yz_zx", QT_TR_NOOP("XY + YZ + XZ"), true, true, true, false },
	{ "clip_box", QT_TR_NOOP("Box"), false, false, false, true },
};
// Index of the preset matching a viewport's current clipping state, or 0 ("No Clipping").
int activeSectionPreset(const ViewportWidget* viewport)
{
	if (!viewport) return 0;
	for (int i = 0; i < int(std::size(kSectionPresets)); ++i) {
		const SectionPreset& p = kSectionPresets[i];
		if (p.xy == viewport->xyClippingEnabled() && p.yz == viewport->yzClippingEnabled()
			&& p.zx == viewport->zxClippingEnabled() && p.box == viewport->boxClippingEnabled()) return i;
	}
	return 0;
}
}

namespace {
// Larger icons for the Workbench choice popups (the Web popup uses 28 px).
class WorkbenchPopupStyle : public QProxyStyle
{
public:
	using QProxyStyle::QProxyStyle;
	int pixelMetric(PixelMetric metric, const QStyleOption* option, const QWidget* widget) const override
	{
		if (metric == PM_SmallIconSize) return 28;
		return QProxyStyle::pixelMetric(metric, option, widget);
	}
};

// Styles a rail group popup like the Web "choices" card: rounded panel,
// title row with a close button, roomy rows, checked rows highlighted.
void styleWorkbenchPopup(QMenu* menu, const QString& title)
{
	menu->setWindowFlags(menu->windowFlags() | Qt::FramelessWindowHint | Qt::NoDropShadowWindowHint);
	menu->setAttribute(Qt::WA_TranslucentBackground);
	auto* popupStyle = new WorkbenchPopupStyle(menu->style()->name());
	popupStyle->setParent(menu);
	menu->setStyle(popupStyle);
	menu->setMinimumWidth(300);
	menu->setStyleSheet(QStringLiteral(
		"QMenu { background: palette(window); border: 1px solid palette(mid); border-radius: 10px; padding: 6px; }"
		"QMenu::item { padding: 6px 14px 6px 44px; min-height: 28px; border: 1px solid transparent; border-radius: 6px; margin: 2px 2px; }"
		"QMenu::item:selected { background: palette(midlight); border-color: palette(highlight); }"
		"QMenu::item:checked { background: palette(highlight); color: palette(highlighted-text); }"
		"QMenu::item:disabled { color: palette(placeholder-text); }"
		"QMenu::icon { left: 8px; }"
		"QMenu::indicator { width: 0; height: 0; }"
		"QMenu::separator { height: 1px; background: palette(mid); margin: 5px 4px; }"));
	auto* row = new QWidget(menu);
	auto* layout = new QHBoxLayout(row);
	layout->setContentsMargins(10, 4, 4, 6);
	auto* label = new QLabel(title, row);
	label->setStyleSheet(QStringLiteral("font-weight: 600; font-size: 13px; background: transparent;"));
	auto* close = new QToolButton(row);
	close->setText(QString(QChar(0x2715)));
	close->setAutoRaise(true);
	close->setToolTip(QObject::tr("Close"));
	QObject::connect(close, &QToolButton::clicked, menu, &QMenu::close);
	layout->addWidget(label, 1);
	layout->addWidget(close);
	auto* heading = new QWidgetAction(menu);
	heading->setDefaultWidget(row);
	menu->addAction(heading);
	menu->addSeparator();
}

// A small dim group heading between rows (Web .ux-view-menu-heading).
void addWorkbenchHeading(QMenu* menu, const QString& text)
{
	auto* label = new QLabel(text, menu);
	label->setStyleSheet(QStringLiteral("color: palette(placeholder-text); font-weight: 600; font-size: 11px; margin: 7px 10px 3px; background: transparent;"));
	auto* action = new QWidgetAction(menu);
	action->setDefaultWidget(label);
	menu->addAction(action);
}
}

void MainWindow::updateSectionRailIcon()
{
	if (!_workbenchRail) return;
	const ViewportWidget* viewport = activeMdiChild() ? activeMdiChild()->getViewportWidget() : nullptr;
	const QString name = QLatin1String(kSectionPresets[activeSectionPreset(viewport)].icon);
	for (QToolButton* button : _workbenchRail->findChildren<QToolButton*>()) {
		if (!button->property("sectionTool").toBool() || button->property("clipIcon").toString() == name) continue;
		button->setProperty("clipIcon", name);
		button->setIcon(QIcon(QStringLiteral(":/icons/res/") + name + QStringLiteral(".png")));
	}
}

// A click on a rail group repeats what is already selected (the Web's "click: set the current value again").
static void repeatCheckedAction(const QList<QAction*>& actions)
{
	QAction* first = nullptr;
	for (QAction* action : actions) {
		if (!action->isEnabled() || action->isSeparator() || action->menu()) continue;
		if (!first) first = action;
		if (action->isChecked()) { action->trigger(); return; }
	}
	if (first) first->trigger();
}

void MainWindow::populateWorkbenchRail(int workspace)
{
	if (!_workbenchRailLayout) return;
	QSettings().setValue(QStringLiteral("UI/workbenchWorkspace"), workspace);
	while (QLayoutItem* item = _workbenchRailLayout->takeAt(0)) {
		delete item->widget();
		delete item;
	}
	const auto icon = [](const char* name) {
		QString file = QLatin1String(name);
		if (!file.endsWith(QLatin1String(".svg"))) file += QStringLiteral(".png");
		return QIcon(QStringLiteral(":/icons/res/") + file);
	};
	// Tools of the four workspaces are indexed for the Recent workspace; the Model Tree toggle and All Tools are not.
	const auto track = [this, workspace](const QString& label, const QIcon& art, std::function<void()> run) {
		if (workspace > 3) return QString();
		const QString id = QString::number(workspace) + QLatin1Char('|') + label;
		_workbenchTools.insert(id, { label, art, std::move(run) });
		if (!_workbenchToolOrder.contains(id)) _workbenchToolOrder.append(id);
		return id;
	};
	const auto trackedTool = [this](QToolButton* tool, const QString& id) {
		if (id.isEmpty()) return;
		connect(tool, &QToolButton::clicked, tool, [this, id]() { recordWorkbenchTool(id); });
		tool->setContextMenuPolicy(Qt::CustomContextMenu);
		connect(tool, &QToolButton::customContextMenuRequested, tool, [this, id]() { toggleWorkbenchPin(id); });
		tool->setToolTip(tool->toolTip() + tr("\nRight-click to pin it to the Recent tab"));
	};
	const auto button = [this, &track, &trackedTool](QAction* action, const QString& label, const QIcon& fallback = QIcon()) {
		if (!action) return;
		auto* tool = new QToolButton(_workbenchRail);
		tool->setObjectName(QStringLiteral("workbenchTool"));
		tool->setFixedSize(66, 68);
		tool->setIconSize(QSize(34, 34));
		tool->setToolButtonStyle(Qt::ToolButtonTextUnderIcon);
		tool->setToolTip(action->text());
		auto* entry = new QAction(action->icon().isNull() ? fallback : action->icon(), label, tool);
		entry->setCheckable(action->isCheckable());
		entry->setChecked(action->isChecked());
		entry->setEnabled(action->isEnabled());
		connect(entry, &QAction::triggered, action, &QAction::trigger);
		connect(action, &QAction::changed, entry, [action, entry]() {
			entry->setEnabled(action->isEnabled());
			entry->setCheckable(action->isCheckable());
			entry->setChecked(action->isChecked());
			entry->setIcon(action->icon());
		});
		tool->setDefaultAction(entry);
		trackedTool(tool, track(label, entry->icon(), [action]() { if (action->isEnabled()) action->trigger(); }));
		_workbenchRailLayout->addWidget(tool);
	};
	const auto custom = [this, workspace, &track, &trackedTool](const QString& label, const QIcon& art, std::function<void()> run) {
		auto* tool = new QToolButton(_workbenchRail);
		tool->setObjectName(QStringLiteral("workbenchTool"));
		tool->setFixedSize(66, 68);
		tool->setIconSize(QSize(34, 34));
		tool->setToolButtonStyle(Qt::ToolButtonTextUnderIcon);
		tool->setIcon(art);
		tool->setText(label);
		tool->setToolTip(label);
		if (label != tr("Model Tree") && label != tr("All Tools") && workspace <= 3) trackedTool(tool, track(label, art, run));
		connect(tool, &QToolButton::clicked, this, std::move(run));
		_workbenchRailLayout->addWidget(tool);
	};
	const auto fromName = [this, &button](const char* name, const QString& label, const QIcon& fallback = QIcon()) {
		button(findChild<QAction*>(QLatin1String(name)), label, fallback);
	};
	// Runs a ModelViewer command on whichever document is active when the entry is chosen.
	const auto onViewer = [this](void (ModelViewer::*command)()) {
		return [this, command]() { if (auto* child = activeMdiChild()) (child->*command)(); };
	};
	const auto separator = [this]() {
		auto* line = new QFrame(_workbenchRail);
		line->setFrameShape(QFrame::HLine);
		_workbenchRailLayout->addWidget(line);
	};
	const auto group = [this, &track](const QString& label, const QIcon& art, std::function<void(QMenu*)> fill, std::function<void()> click = {}, std::function<void()> firstClick = {}) -> QToolButton* {
		const std::function<void()> recentRun = click ? click : firstClick;
		auto* tool = new HoldToolButton(_workbenchRail);
		tool->setObjectName(QStringLiteral("workbenchTool"));
		tool->setFixedSize(66, 68);
		tool->setIconSize(QSize(34, 34));
		tool->setToolButtonStyle(Qt::ToolButtonTextUnderIcon);
		tool->setIcon(art);
		tool->setText(label);
		tool->setToolTip(label);
		auto* menu = new QMenu(tool);
		styleWorkbenchPopup(menu, tr("%1 choices").arg(label));
		fill(menu);
		// Pops out to the right of the rail button (Web placement "right"), with a chevron marking the group.
		const auto openChoices = [tool, menu]() { menu->popup(tool->mapToGlobal(QPoint(tool->width() + 4, 0))); };
		static_cast<HoldToolButton*>(tool)->onHold = openChoices;
		tool->setToolTip(tr("%1: click for the current action; hold for choices").arg(label));
		if (!click) {
			// Default action = the last choice made from the popup; the first click opens the popup.
			auto last = std::make_shared<QPointer<QAction>>();
			// The button takes the icon and tip of the last choice, as the Web's remembered-choice tools do.
			connect(menu, &QMenu::triggered, tool, [last, tool, label](QAction* action) {
				*last = action;
				if (!action->icon().isNull()) tool->setIcon(action->icon());
				tool->setToolTip(QCoreApplication::translate("MainWindow", "%1: click for the current action; hold for choices").arg(action->text().remove(QLatin1Char('&'))));
				Q_UNUSED(label);
			});
			click = [last, openChoices, firstClick]() {
				if (*last && (*last)->isEnabled()) (*last)->trigger();
				else if (firstClick) firstClick();
				else openChoices();
			};
		}
		// Run after the press has been painted released, so a long operation cannot leave the button looking pressed.
		// Recent shows this tool's fixed action (not the popup, which belongs to a button that no longer exists there).
		if (const QString id = recentRun ? track(label, art, recentRun) : QString(); !id.isEmpty()) {
			connect(tool, &QToolButton::clicked, tool, [this, id]() { recordWorkbenchTool(id); });
			static_cast<HoldToolButton*>(tool)->onHold = [this, id, openChoices]() { recordWorkbenchTool(id); openChoices(); };
		}
		connect(tool, &QToolButton::clicked, tool, [tool, click]() {
			QTimer::singleShot(0, tool, [click]() { click(); });
		});
		auto* chevron = new QLabel(QString(QChar(0x203A)), tool);
		chevron->setAttribute(Qt::WA_TransparentForMouseEvents);
		chevron->setStyleSheet(QStringLiteral("background: transparent; font-size: 26px; font-weight: 700;"));
		chevron->setAlignment(Qt::AlignCenter);
		chevron->setGeometry(tool->width() - 20, 0, 18, 28);
		_workbenchRailLayout->addWidget(tool);
		return tool;
	};
	custom(tr("Model Tree"), icon("navigation"), [this]() {
		if (auto* child = activeMdiChild()) child->toggleNavigationPanel();
	});
	if (workspace == 0) {
		// Grouped tools: each opens the existing View-menu actions, so
		// checked state and enablement stay shared with the menus.
		// Web Classic: one "Views" group (standard views, separator, axonometric views and corners); its icon never changes.
		group(tr("Views"), icon("isometric"), [this](QMenu* menu) {
			menu->addActions(ui->menuViewStandardViews->actions());
			menu->addSeparator();
			menu->addActions(ui->menuViewAxonometricViews->actions());
		}, [this]() { ui->actionViewIso->trigger(); }); // Web Classic: a fixed icon, and a click always goes to the Home (isometric) view
		// Web Classic Camera: just the three camera modes; a click repeats the one in use.
		group(tr("Camera"), icon("camera_orbit"), [this](QMenu* menu) {
			menu->addAction(ui->actionViewOrbit);
			menu->addAction(ui->actionViewFly);
			menu->addAction(ui->actionViewFirstPerson);
		}, [this]() { repeatCheckedAction({ ui->actionViewOrbit, ui->actionViewFly, ui->actionViewFirstPerson }); });
		// Web Classic Projection: Cavalier, Cabinet, separator, Perspective, Orthographic. A click switches between
		// Perspective and the parallel projection used last; the icon follows the projection in use.
		{
			const QList<QAction*> projections = { ui->actionViewCavalier, ui->actionViewCabinet, ui->actionViewPerspective, ui->actionViewOrtho };
			auto lastParallel = std::make_shared<QPointer<QAction>>(ui->actionViewOrtho);
			QToolButton* projectionTool = group(tr("Projection"), icon("Perspective"), [this](QMenu* menu) {
				menu->addAction(ui->actionViewCavalier);
				menu->addAction(ui->actionViewCabinet);
				menu->addSeparator();
				menu->addAction(ui->actionViewPerspective);
				menu->addAction(ui->actionViewOrtho);
			}, [this, lastParallel]() {
				if (!ui->actionViewPerspective->isChecked()) ui->actionViewPerspective->trigger();
				else if (*lastParallel) (*lastParallel)->trigger();
			});
			const auto follow = [this, projectionTool, projections, lastParallel]() {
				for (QAction* action : projections) {
					if (!action->isChecked()) continue;
					if (action != ui->actionViewPerspective) *lastParallel = action;
					if (!action->icon().isNull()) projectionTool->setIcon(action->icon());
				}
			};
			for (QAction* action : projections) connect(action, &QAction::toggled, projectionTool, follow);
			follow();
		}
		// Web Classic Display: the five display styles; a click repeats the one in use, and the icon follows it.
		if (QToolButton* displayTool = group(tr("Display"), icon("shaded"), [this](QMenu* menu) {
			menu->addActions(ui->menuViewDisplayMode->actions());
		}, [this]() { repeatCheckedAction(ui->menuViewDisplayMode->actions()); })) {
			const auto follow = [this, displayTool]() {
				for (QAction* action : ui->menuViewDisplayMode->actions())
					if (action->isChecked() && !action->icon().isNull()) displayTool->setIcon(action->icon());
			};
			for (QAction* action : ui->menuViewDisplayMode->actions()) connect(action, &QAction::toggled, displayTool, follow);
			follow();
		}
		fromName("actionViewMulti", tr("Multi-view"));
		fromName("actionViewTurntable", tr("Turntable"));
	} else if (workspace == 1) {
		// Mirrors the Web's Inspect group: Select, Measure, Section, Exploded view, Analysis.
		QToolButton* selectTool = group(tr("Select"), icon("lasso_select"), [this](QMenu* menu) {
			// The Web's choices: Lasso Select and the three filters (Swap Visible and the saved sets stay in All Tools).
			menu->addAction(ui->actionViewLasso);
			menu->addSeparator();
			menu->addAction(ui->actionFilterByMaterial);
			menu->addAction(ui->actionFilterByColor);
			menu->addAction(ui->actionFilterByBoundingBox);
		}, {}, [this]() { ui->actionViewLasso->trigger(); });
		// Highlighted while lasso selection is armed (the Web's "on" state for this tool).
		selectTool->setCheckable(true);
		selectTool->setChecked(ui->actionViewLasso->isChecked());
		connect(ui->actionViewLasso, &QAction::toggled, selectTool, &QToolButton::setChecked);
		fromName("actionMeasure", tr("Measure"));
		// Section: the clipping panel toggle plus the presets of the classic flyout; the icon follows the active planes.
		if (QToolButton* sectionTool = group(tr("Section"), icon("clip_none"), [this](QMenu* menu) {
			// The Web's "Section presets": only the presets; a click on the button shows or hides the panel.
			auto presetActions = std::make_shared<QList<QAction*>>();
			for (int i = 0; i < int(std::size(kSectionPresets)); ++i) {
				const SectionPreset preset = kSectionPresets[i];
				QAction* action = menu->addAction(QIcon(QStringLiteral(":/icons/res/") + QLatin1String(preset.icon) + QStringLiteral(".png")),
					tr(preset.name));
				action->setCheckable(true);
				presetActions->append(action);
				connect(action, &QAction::triggered, this, [this, preset]() {
					if (auto* child = activeMdiChild())
						if (auto* viewport = child->getViewportWidget())
							viewport->applyClippingPreset(preset.xy, preset.yz, preset.zx, preset.box);
				});
				if (i == 0) menu->addSeparator();
			}
			connect(menu, &QMenu::aboutToShow, menu, [this, presetActions]() {
				const ViewportWidget* viewport = activeMdiChild() ? activeMdiChild()->getViewportWidget() : nullptr;
				const int active = activeSectionPreset(viewport);
				for (int i = 0; i < presetActions->size(); ++i) (*presetActions)[i]->setChecked(i == active);
			});
		}, [this]() { ui->actionViewClipping->trigger(); }))
			sectionTool->setProperty("sectionTool", true);
		fromName("actionViewExploded", tr("Exploded view"));
		group(tr("Analysis"), icon("surface_analysis"), [this, &icon, &onViewer](QMenu* menu) {
			const auto analysis = [this](const char* command) {
				return [this, command]() { if (auto* child = activeMdiChild()) child->executeToolCommand(QLatin1String(command)); };
			};
			menu->addAction(icon("surface_analysis"), tr("Surface Analysis"), this, analysis("analysis"));
			menu->addAction(icon("curvature_analysis"), tr("Curvature / Zebra Stripe"), this, analysis("curvature"));
			menu->addAction(icon("wall_thickness"), tr("Wall Thickness / Draft Angle"), this, analysis("thickness"));
			menu->addAction(icon("deviation_analysis"), tr("Deviation"), this, analysis("deviation"));
		}, {}, [this]() { if (auto* child = activeMdiChild()) child->executeToolCommand(QStringLiteral("analysis")); });
	} else if (workspace == 2) {
		custom(tr("Transform"), icon("transformations"), [this]() { showTransformationsPropertiesPage(); });
		custom(tr("Materials"), icon("material"), [this]() { showMaterialsPropertiesPage(); });
		// A plain button like the Web's: it opens the tool launcher (no hold popup).
		custom(tr("Mesh tools"), icon("mesh"), [this]() { showCommandPalette(2); }); // Web Classic: the search scoped to the tools
		group(tr("Merge"), icon("merge_selected"), [this, &icon, &onViewer](QMenu* menu) {
			// The Web's two choices; Duplicate, Group, Mesh Union and Split live in the Mesh tools launcher.
			menu->addAction(icon("merge_selected"), tr("Merge Selected"), this, onViewer(&ModelViewer::mergeSelectedMeshes));
			menu->addAction(icon("merge_by_adjacency"), tr("Merge by Adjacency"), this, onViewer(&ModelViewer::mergeSelectedMeshesByAdjacency));
		}, {}, onViewer(&ModelViewer::mergeSelectedMeshes));
		fromName("actionGenerateUVs", tr("UVs"));
		fromName("actionAnnotate", tr("Annotate"));
	} else if (workspace == 3) {
		custom(tr("Lighting"), icon("environment"), [this]() { showEnvironmentDockPage(); });
		// Web Rendering group: exactly the three modes; a click repeats the mode in use and the icon follows it.
		if (QToolButton* renderingTool = group(tr("Rendering"), icon("pbr_mode"), [this](QMenu* menu) {
			menu->addActions(ui->menuViewRenderingMode->actions());
		}, [this]() { repeatCheckedAction(ui->menuViewRenderingMode->actions()); })) {
			const auto follow = [this, renderingTool]() {
				for (QAction* action : ui->menuViewRenderingMode->actions())
					if (action->isChecked() && !action->icon().isNull()) renderingTool->setIcon(action->icon());
			};
			for (QAction* action : ui->menuViewRenderingMode->actions()) connect(action, &QAction::toggled, renderingTool, follow);
			follow();
		}
		fromName("actionRayTracing", tr("Ray Trace"));
		// Same items, order and labels as the Web's Simulation and Plot 3D choices.
		group(tr("Simulation"), icon("simulation.svg"), [this](QMenu* menu) {
			menu->addAction(ui->actionOpenSimulationResult);
			menu->addAction(QIcon(QStringLiteral(":/icons/res/simulation.svg")), tr("Simulation Results Controls"), this,
				[this]() { showSimulationResultsControls(); });
			menu->addSeparator();
			menu->addAction(ui->actionSimulationCompare);
		}, [this]() { ui->actionOpenSimulationResult->trigger(); });
		group(tr("Plot 3D"), icon("plot3d"), [this](QMenu* menu) {
			menu->addAction(ui->actionAdd3DPlot);
			menu->addAction(QIcon(QStringLiteral(":/icons/res/plot3d.png")), tr("3D Plot Controls"), this,
				[this]() { showPlot3DControls(); });
		}, [this]() { showPlot3DControls(); });
	} else {
		// Static entries on top, below the Model Tree: Start Page, Open and Recent files (not recently used commands).
		custom(tr("Start Page"), icon("logo"), [this]() { ui->actionStartPage->trigger(); });
		fromName("actionOpen", tr("Open"));
		auto* recent = new QToolButton(_workbenchRail);
		recent->setObjectName(QStringLiteral("workbenchTool"));
		recent->setFixedSize(66, 68);
		recent->setIcon(icon("recent_files"));
		recent->setIconSize(QSize(34, 34));
		recent->setText(tr("Recent files"));
		recent->setToolButtonStyle(Qt::ToolButtonTextUnderIcon);
		recent->setPopupMode(QToolButton::InstantPopup);
		recent->setMenu(recentFilesMenu());
		_workbenchRailLayout->addWidget(recent);
		separator();
		// Then the pinned tools first, then the tools used last (right-click a tool in any workspace to pin it).
		const QStringList pins = QSettings().value(QStringLiteral("UI/workbenchPinnedTools")).toStringList();
		QStringList shown = pins;
		for (const QString& id : QSettings().value(QStringLiteral("UI/workbenchRecentTools")).toStringList().mid(0, 8))
			if (!shown.contains(id)) shown.append(id);
		int added = 0;
		for (const QString& id : std::as_const(shown)) {
			const auto found = _workbenchTools.constFind(id);
			if (found == _workbenchTools.constEnd()) continue;
			const WorkbenchTool entry = found.value();
			custom(entry.label, entry.icon, [this, id, run = entry.run]() { recordWorkbenchTool(id); run(); });
			auto* tool = qobject_cast<QToolButton*>(_workbenchRailLayout->itemAt(_workbenchRailLayout->count() - 1)->widget());
			if (!tool) continue;
			tool->setProperty("recentTool", true); // needs a document, unlike Start Page / Open / Recent files
			tool->setContextMenuPolicy(Qt::CustomContextMenu);
			connect(tool, &QToolButton::customContextMenuRequested, tool, [this, id]() { toggleWorkbenchPin(id); });
			tool->setToolTip(entry.label + (pins.contains(id) ? tr(" (pinned) - right-click to unpin") : tr(" - right-click to pin")));
			++added;
		}
		if (!added) {
			auto* note = new QLabel(tr("Tools you use appear here"), _workbenchRail);
			note->setWordWrap(true);
			note->setAlignment(Qt::AlignCenter);
			note->setFixedWidth(66);
			_workbenchRailLayout->addWidget(note);
		}
	}
	_workbenchRailLayout->addStretch();
	if (workspace <= 3) // Web Classic has no "All tools" in Recent
		custom(tr("All Tools"), QIcon(QStringLiteral(":/icons/res/workbench_search.svg")),
			[this, workspace]() { showCommandPalette(workspace); });
	applyWorkbenchRailCompact();
	updateSectionRailIcon();
	updateWorkbenchHeader();
	if (!_workbenchToolsReady) {
		// Index the tools of every workspace once, so Recent can show tools used in any of them.
		_workbenchToolsReady = true;
		for (int other = 0; other <= 3; ++other)
			if (other != workspace) populateWorkbenchRail(other);
		populateWorkbenchRail(workspace);
	}
}

void MainWindow::recordWorkbenchTool(const QString& id)
{
	QSettings settings;
	QStringList recents = settings.value(QStringLiteral("UI/workbenchRecentTools")).toStringList();
	recents.removeAll(id);
	recents.prepend(id);
	settings.setValue(QStringLiteral("UI/workbenchRecentTools"), recents.mid(0, 12));
}

void MainWindow::toggleWorkbenchPin(const QString& id)
{
	QSettings settings;
	QStringList pins = settings.value(QStringLiteral("UI/workbenchPinnedTools")).toStringList();
	if (!pins.removeOne(id)) pins.append(id);
	settings.setValue(QStringLiteral("UI/workbenchPinnedTools"), pins);
	if (_workbenchWorkspaces && _workbenchWorkspaces->currentIndex() == 4)
		QTimer::singleShot(0, this, [this]() { populateWorkbenchRail(4); });
}

void MainWindow::installWorkbenchCanvasControls(ModelViewer* viewer)
{
	if (!viewer || !viewer->getViewportWidget()) return;
	auto* viewport = viewer->getViewportWidget();
	if (_workbenchEnabled)
		if (auto* toolbar = viewport->findChild<TabbedViewportToolbar*>()) toolbar->hide();
	auto* controls = new QWidget(viewport);
	controls->setObjectName(QStringLiteral("workbenchCanvasControls"));
	controls->setAttribute(Qt::WA_StyledBackground);
	controls->setStyleSheet(QStringLiteral(
		"QWidget#workbenchCanvasControls { background: transparent; border: 1px solid rgba(255, 255, 255, 150); border-radius: 5px; }"
		"QToolButton { background: transparent; border: 0; padding: 5px; border-radius: 5px; }"
		"QToolButton:hover { background: rgba(230, 230, 230, 65); }"
		"QToolButton:checked { background: rgba(90, 165, 230, 115); }"));
	auto* row = new QHBoxLayout(controls);
	row->setContentsMargins(4, 4, 4, 4);
	row->setSpacing(3);
	for (QAction* action : { ui->actionViewFit, ui->actionViewIso, ui->actionViewWindowZoom,
		ui->actionViewRotate, ui->actionViewPan }) {
		auto* tool = new QToolButton(controls);
		tool->setDefaultAction(action);
		tool->setIconSize(QSize(32, 32));
		tool->setFixedSize(48, 48);
		row->addWidget(tool);
	}
	// Web Classic quick view tools: Fit, Home, Window zoom, Rotate, Pan, Projection, Selection tools, Pin.
	auto* projection = new QToolButton(controls);
	projection->setCheckable(true);
	projection->setIconSize(QSize(32, 32));
	projection->setFixedSize(48, 48);
	const auto syncProjection = [this, projection]() {
		const bool ortho = ui->actionViewOrtho->isChecked();
		projection->setChecked(ortho);
		projection->setIcon((ortho ? ui->actionViewOrtho : ui->actionViewPerspective)->icon());
		projection->setToolTip(ortho ? tr("Switch to Perspective") : tr("Switch to Orthographic"));
	};
	syncProjection();
	connect(ui->actionViewOrtho, &QAction::toggled, projection, syncProjection);
	connect(ui->actionViewPerspective, &QAction::toggled, projection, syncProjection);
	connect(projection, &QToolButton::clicked, this, [this, syncProjection]() {
		(ui->actionViewOrtho->isChecked() ? ui->actionViewPerspective : ui->actionViewOrtho)->trigger();
		syncProjection();
	});
	row->addWidget(projection);
	auto* selection = new QToolButton(controls);
	selection->setIcon(QIcon(":/icons/res/select.png"));
	selection->setToolTip(tr("Selection tools"));
	selection->setIconSize(QSize(32, 32));
	selection->setFixedSize(48, 48);
	selection->setPopupMode(QToolButton::InstantPopup);
	auto* selectionTools = new QMenu(selection);
	selectionTools->addAction(ui->actionViewLasso);
	selectionTools->addSeparator();
	selectionTools->addAction(QIcon(QStringLiteral(":/icons/res/clear.png")), tr("Clear selection"), this, [this]() {
		if (auto* child = activeMdiChild()) child->deselectAll();
	});
	selection->setMenu(selectionTools);
	row->addWidget(selection);
	auto* pin = new QToolButton(controls);
	pin->setObjectName(QStringLiteral("workbenchCanvasPin"));
	pin->setCheckable(true);
	pin->setChecked(QSettings().value(QStringLiteral("UI/workbenchCanvasPinned"), false).toBool());
	pin->setIcon(QIcon(pin->isChecked() ? QStringLiteral(":/icons/res/pin.png") : QStringLiteral(":/icons/res/unpin.png")));
	pin->setToolTip(pin->isChecked() ? tr("Allow bottom toolbar to hide") : tr("Keep bottom toolbar visible"));
	pin->setIconSize(QSize(32, 32));
	pin->setFixedSize(48, 48);
	row->addWidget(pin);
	auto* hideTimer = new QTimer(controls);
	hideTimer->setObjectName(QStringLiteral("workbenchCanvasHideTimer"));
	hideTimer->setSingleShot(true);
	// How long the bar stays after the pointer leaves it (ms); adjustable with UI/workbenchCanvasHideMs.
	hideTimer->setInterval(std::clamp(QSettings().value(QStringLiteral("UI/workbenchCanvasHideMs"), 4000).toInt(), 500, 20000));
	connect(hideTimer, &QTimer::timeout, controls, [this, controls, viewport, pin, hideTimer]() {
		if (!_workbenchEnabled || pin->isChecked()) return;
		const QPoint pointer = viewport->mapFromGlobal(QCursor::pos());
		if (controls->underMouse() || (viewport->rect().contains(pointer) && pointer.y() >= viewport->height() - 64)) {
			hideTimer->start();
			return;
		}
		controls->hide();
	});
	connect(pin, &QToolButton::toggled, this, [this, pin, controls, hideTimer](bool pinned) {
		QSettings().setValue(QStringLiteral("UI/workbenchCanvasPinned"), pinned);
		for (ModelViewer* document : _viewers) {
			if (!document || !document->getViewportWidget()) continue;
			auto* other = document->getViewportWidget()->findChild<QToolButton*>(QStringLiteral("workbenchCanvasPin"));
			if (!other || other == pin) continue;
			const QSignalBlocker blocker(other);
			other->setChecked(pinned);
			other->setIcon(QIcon(pinned ? QStringLiteral(":/icons/res/pin.png") : QStringLiteral(":/icons/res/unpin.png")));
			other->setToolTip(pinned ? tr("Allow bottom toolbar to hide") : tr("Keep bottom toolbar visible"));
			if (auto* otherControls = other->parentWidget())
				if (auto* otherTimer = otherControls->findChild<QTimer*>(QStringLiteral("workbenchCanvasHideTimer"))) {
					otherTimer->stop();
					if (pinned && _workbenchEnabled) otherControls->show();
					else if (_workbenchEnabled) otherTimer->start();
				}
		}
		pin->setIcon(QIcon(pinned ? QStringLiteral(":/icons/res/pin.png") : QStringLiteral(":/icons/res/unpin.png")));
		pin->setToolTip(pinned ? tr("Allow bottom toolbar to hide") : tr("Keep bottom toolbar visible"));
		if (pinned) { hideTimer->stop(); controls->show(); controls->raise(); }
		else if (_workbenchEnabled) hideTimer->start();
	});
	controls->adjustSize();
	controls->move((viewport->width() - controls->width()) / 2, viewport->height() - controls->height() - 10);
	controls->setVisible(_workbenchEnabled);
	if (_workbenchEnabled && !pin->isChecked()) hideTimer->start();

	auto* selectionBar = new QWidget(viewport);
	selectionBar->setObjectName(QStringLiteral("workbenchSelectionActions"));
	selectionBar->setAttribute(Qt::WA_StyledBackground);
	selectionBar->setStyleSheet(QStringLiteral(
		"QWidget#workbenchSelectionActions { background: palette(window); border: 1px solid palette(mid); }"
		"QToolButton { border: 0; padding: 5px; border-radius: 5px; }"
		"QToolButton:hover { background: palette(midlight); }"));
	auto* selectionRow = new QHBoxLayout(selectionBar);
	selectionRow->setContentsMargins(7, 3, 3, 3);
	selectionRow->setSpacing(3);
	auto* count = new QLabel(selectionBar);
	count->setObjectName(QStringLiteral("workbenchSelectionHandle"));
	count->setCursor(Qt::SizeAllCursor);
	count->setToolTip(tr("Drag to move this toolbar; double-click to put it back at the top"));
	count->installEventFilter(this);
	selectionRow->addWidget(count);
	auto addSelectionAction = [selectionBar, selectionRow, this](const char* iconName, const QString& label, std::function<void()> run) {
		auto* tool = new QToolButton(selectionBar);
		tool->setIcon(QIcon(QStringLiteral(":/icons/res/") + QLatin1String(iconName) + QStringLiteral(".png")));
		tool->setIconSize(QSize(22, 22));
		tool->setFixedSize(34, 34);
		tool->setToolTip(label);
		connect(tool, &QToolButton::clicked, this, std::move(run));
		selectionRow->addWidget(tool);
	};
	addSelectionAction("hide", tr("Hide selected"), [viewer]() { viewer->hideSelectedItems(); });
	addSelectionAction("show_only", tr("Isolate selected"), [viewer]() { viewer->showOnlySelectedItems(); });
	addSelectionAction("transformations", tr("Transform selected"), [this]() { showTransformationsPropertiesPage(); });
	addSelectionAction("material", tr("Material for selection"), [this]() { showMaterialsPropertiesPage(); });
	auto* selectionMore = new QToolButton(selectionBar);
	selectionMore->setIcon(QIcon(":/icons/res/select.png"));
	selectionMore->setToolTip(tr("More selection actions"));
	selectionMore->setIconSize(QSize(22, 22));
	selectionMore->setFixedSize(34, 34);
	selectionMore->setPopupMode(QToolButton::InstantPopup);
	// Web Classic's selection choices (the same list from the selection bar and the quick view tools).
	auto* selectionChoices = new QMenu(selectionMore);
	selectionChoices->addAction(ui->actionViewLasso);
	selectionChoices->addSeparator();
	selectionChoices->addAction(QIcon(QStringLiteral(":/icons/res/clear.png")), tr("Clear selection"), this, [viewer]() { viewer->deselectAll(); });
	selectionMore->setMenu(selectionChoices);
	selectionRow->addWidget(selectionMore);
	selectionBar->adjustSize();
	placeSelectionStrip(viewport, selectionBar);
	const auto updateSelectionBar = [this, viewer, viewport, controls, selectionBar, count]() {
		const int selected = viewer->getSelectedUuids().size();
		count->setText(tr("%1 selected").arg(selected));
		selectionBar->adjustSize();
		placeSelectionStrip(viewport, selectionBar);
		selectionBar->setVisible(_workbenchEnabled && selected > 0);
		updateWorkbenchSelectionTools();
		if (selectionBar->isVisible()) selectionBar->raise();
	};
	connect(viewport, &ViewportWidget::selectionChanged, selectionBar,
		[updateSelectionBar](const QList<int>&) { updateSelectionBar(); });
	if (auto* tree = viewer->getTreeModel())
		connect(tree, &SceneTreeWidget::selectionUpdated, selectionBar, updateSelectionBar);
	updateSelectionBar();
	connect(viewport, &ViewportWidget::clippingPlanesChanged, this, [this]() { updateSectionRailIcon(); });
	viewport->installEventFilter(this);
}

void MainWindow::retranslateUI()
{
	updateCornerIcons();
	if (_workbenchLayoutAction) _workbenchLayoutAction->setText(tr("Workbench Layout"));
	if (_workbenchWorkspaces) {
		const QStringList names { tr("View"), tr("Inspect"), tr("Edit"), tr("Visualize"), tr("Recent") };
		for (int i = 0; i < names.size(); ++i) _workbenchWorkspaces->setTabText(i, names[i]);
		populateWorkbenchRail(_workbenchWorkspaces->currentIndex());
	}
	if (_workbenchInspectorRoutes) {
		const QStringList names { tr("Document"), tr("Materials"), tr("Transform"), tr("Environment") };
		for (int i = 0; i < names.size(); ++i) _workbenchInspectorRoutes->setTabText(i, names[i]);
	}
	if (_workbenchRailToggle) _workbenchRailToggle->setText(tr("Sidebar"));
	if (_workbenchInspectorToggle) _workbenchInspectorToggle->setText(tr("Inspector"));
	if (auto* action = findChild<QAction*>(QStringLiteral("workbenchSearchAction"))) {
		action->setText(tr("Search commands"));
		action->setToolTip(tr("Search commands"));
	}
	if (auto* action = findChild<QAction*>(QStringLiteral("workbenchExpandAction"))) {
		action->setText(tr("Expand"));
		action->setToolTip(tr("Expand Inspector"));
	}
	if (auto* action = findChild<QAction*>(QStringLiteral("workbenchCloseAction"))) {
		action->setText(tr("Close"));
		action->setToolTip(tr("Close Inspector"));
	}
	if (auto* button = findChild<QToolButton*>(QStringLiteral("workbenchMenuButton"))) {
		button->setAccessibleName(tr("Application menu"));
		button->setToolTip(tr("Application menu"));
	}
	if (auto* button = findChild<QToolButton*>(QStringLiteral("workbenchHomeButton"))) {
		button->setAccessibleName(tr("Start Page"));
		button->setToolTip(tr("Start Page"));
	}
	updateWorkbenchHeader();

	// Right-hand docks: titles, tab labels and the shared document check boxes are all created once with tr(),
	// so they have to be re-applied here (the panels inside retranslate themselves).
	if (_cancelTaskButton)
		_cancelTaskButton->setText(tr("Cancel Loading"));
	if (_documentDock)
		_documentDock->setWindowTitle(tr("Document"));
	if (_propertiesDock)
		_propertiesDock->setWindowTitle(tr("Properties"));
	if (_environmentDock)
		_environmentDock->setWindowTitle(tr("Environment"));
	if (_documentTabWidget)
	{
		_documentTabWidget->setTabText(_documentTabWidget->indexOf(_materialVariantsPanel), tr("Variants"));
		_documentTabWidget->setTabText(_documentTabWidget->indexOf(_animationsPanel), tr("Animations"));
		_documentTabWidget->setTabText(_documentTabWidget->indexOf(_camerasPanel), tr("Cameras"));
	}
	if (_documentSecondaryTabWidget)
	{
		_documentSecondaryTabWidget->setTabText(_documentSecondaryTabWidget->indexOf(_selectionSetsPanel), tr("Selections"));
		_documentSecondaryTabWidget->setTabText(_documentSecondaryTabWidget->indexOf(_sceneStatesPanel), tr("States"));
		_documentSecondaryTabWidget->setTabText(_documentSecondaryTabWidget->indexOf(_simulationPanel), tr("Simulation Results"));
		_documentSecondaryTabWidget->setTabText(_documentSecondaryTabWidget->indexOf(_plot3DControlsPanel), tr("3D Plot"));
	}
	if (_simulationPanel)
	{
		// The Simulation panel's controls are built once with tr(): rebuild them in the new language, then show the active document's result again.
		_simulationPanel->retranslate();
		refreshSimulationPanel(activeMdiChild());
	}
	if (_plot3DControlsPanel)
		_plot3DControlsPanel->retranslate();
	if (_propertiesTabWidget && _propertiesTabWidget->count() >= 2)
	{
		_propertiesTabWidget->setTabText(0, tr("Materials"));
		_propertiesTabWidget->setTabText(1, tr("Transformations"));
	}
	if (_checkBoxAutoFitView)
	{
		_checkBoxAutoFitView->setText(tr("Auto Fit View"));
		_checkBoxAutoFitView->setToolTip(tr("Auto Fit View On Hide/Show"));
	}
	if (_checkBoxSelectionHighlight)
	{
		_checkBoxSelectionHighlight->setText(tr("Selection Highlighting"));
		_checkBoxSelectionHighlight->setToolTip(tr("Selection Highlighting in Viewer"));
	}

	// Recent files submenu
	if (recentFileSubMenuAct && recentFileSubMenuAct->menu())
		recentFileSubMenuAct->menu()->setTitle(tr("Recent..."));
	if (recentFileClearAct)
		recentFileClearAct->setText(tr("Clear Recent Files"));

	// Cancel loading button
	if (_cancelTaskButton)
		_cancelTaskButton->setText(tr("Cancel Loading"));

	// Status tips for dynamically created actions
	if (ui->actionClose)
		ui->actionClose->setStatusTip(tr("Close the active window"));
	if (ui->actionFileClose)
		ui->actionFileClose->setStatusTip(tr("Close the active document"));
	if (ui->actionClose_All)
		ui->actionClose_All->setStatusTip(tr("Close all the windows"));
	if (ui->actionNext)
		ui->actionNext->setStatusTip(tr("Move the focus to the next window"));
	if (ui->actionPrevious)
		ui->actionPrevious->setStatusTip(tr("Move the focus to the previous window"));

	// Recent file actions (text set dynamically)
	updateRecentFileActions();
}

ModelViewer* MainWindow::createMdiChild()
{
	// nullptr, not _mdiArea - createDocumentSubWindow() below reparents this
	// into a new QMdiSubWindow regardless, so constructing with _mdiArea as
	// the parent just means the widget gets reparented twice (once
	// implicitly here, once by addSubWindow()) instead of once. QOpenGLWidget
	// destroys and recreates its GL context on every reparent that changes
	// the top-level window, then relies on a fresh expose event to re-trigger
	// initializeGL() - see refreshFallbackLight()'s doc comment and
	// ViewportWidget::~ViewportWidget()'s cleanup guard for the class of bug
	// this causes if that sequence doesn't complete under XWayland. Matches
	// on_actionNew_triggered()'s identical construction for every
	// subsequently created document, which already uses nullptr here.
	ModelViewer* viewer = new ModelViewer(nullptr);
	QString lastOpenedDir = PathUtils::getDataDirectory() + QString("/sample-models");
	viewer->setLastOpenedDir(lastOpenedDir);
	viewer->setAttribute(Qt::WA_DeleteOnClose);
	QMdiSubWindow* subWindow = createDocumentSubWindow(viewer);
	qDebug() << "MainWindow: created document via Open/createMdiChild -"
	         << "viewer=" << (void*)viewer << "subWindow=" << (void*)subWindow;

	// Apply persisted perspective FOV immediately so the first view uses the
	// setting before any settingsChanged signal fires.
	{
		QSettings s(QCoreApplication::organizationName(), QCoreApplication::applicationName());
		const int fov = s.value("fieldOfViewSpinBox", 45).toInt();
		viewer->getViewportWidget()->setPerspFOV(fov);
	}

	return viewer;
}

void MainWindow::resizeEvent(QResizeEvent* event)
{
	QMainWindow::resizeEvent(event);
	updateWorkbenchCompactness();
}

void MainWindow::updateWorkbenchCompactness()
{
	if (!_workbenchEnabled || !_workbenchRail || !_workbenchRailToggle) return;
	const bool narrow = width() < 740;
	if (_workbenchWorkspacesAction) _workbenchWorkspacesAction->setVisible(!narrow);
	if (_workbenchWorkspaceSelectAction) _workbenchWorkspaceSelectAction->setVisible(narrow);
	if (_workbenchToolsLauncherAction) _workbenchToolsLauncherAction->setVisible(narrow);
	updateWorkbenchRailVisibility();
}

// Web Classic hides the tool rail while the Start Page is the only thing shown, as well as when it is
// collapsed or the window is narrow.
void MainWindow::updateWorkbenchRailVisibility()
{
	if (!_workbenchRail) return;
	const bool collapsed = _workbenchRailToggle && !_workbenchRailToggle->isChecked();
	_workbenchRail->setVisible(_workbenchEnabled && !collapsed && width() >= 740 && _activeDocument != nullptr);
}

bool MainWindow::eventFilter(QObject* watched, QEvent* event)
{
	if (_workbenchInspectorFloating && watched == _rightPanelSplitter && event->type() == QEvent::Resize)
		placeWorkbenchInspectorCard();
	if (watched == _workbenchHeader && event->type() == QEvent::Resize && _documentTabs && _documentTabs->parentWidget() == _workbenchHeader) {
		// Single-row header: the document tabs take what the other header widgets leave and scroll; the workspace tabs never do.
		int used = 28;
		for (QAction* action : _workbenchHeader->actions()) {
			QWidget* widget = _workbenchHeader->widgetForAction(action);
			if (!widget || widget == _documentTabs || !action->isVisible()) continue;
			used += widget->sizeHint().width() + _workbenchHeader->layout()->spacing();
		}
		_documentTabs->setMaximumWidth(std::max(120, _workbenchHeader->width() - used));
	}
	if (watched == _mdiClip && event->type() == QEvent::Resize)
		updateMdiClip();
	if (auto* handle = qobject_cast<QLabel*>(watched); handle && handle->objectName() == QLatin1String("workbenchSelectionHandle")) {
		QWidget* bar = handle->parentWidget();
		QWidget* viewport = bar ? bar->parentWidget() : nullptr;
		const auto* mouse = dynamic_cast<QMouseEvent*>(event);
		if (viewport && mouse) {
			if (event->type() == QEvent::MouseButtonPress && mouse->button() == Qt::LeftButton) {
				handle->setProperty("dragOffset", viewport->mapFromGlobal(mouse->globalPosition().toPoint()) - bar->pos());
				return true;
			}
			if (event->type() == QEvent::MouseMove && (mouse->buttons() & Qt::LeftButton) && handle->property("dragOffset").isValid()) {
				const QPoint target = viewport->mapFromGlobal(mouse->globalPosition().toPoint()) - handle->property("dragOffset").toPoint();
				bar->move(std::clamp(target.x(), 0, std::max(0, viewport->width() - bar->width())),
					std::clamp(target.y(), 0, std::max(0, viewport->height() - bar->height())));
				return true;
			}
			if (event->type() == QEvent::MouseButtonRelease && handle->property("dragOffset").isValid()) {
				handle->setProperty("dragOffset", QVariant());
				const int freeX = std::max(1, viewport->width() - bar->width());
				const int freeY = std::max(1, viewport->height() - bar->height());
				QSettings().setValue(QStringLiteral("UI/workbenchSelectionStrip"), QPointF(double(bar->x()) / freeX, double(bar->y()) / freeY));
				return true;
			}
			if (event->type() == QEvent::MouseButtonDblClick) {
				QSettings().remove(QStringLiteral("UI/workbenchSelectionStrip"));
				placeSelectionStrip(viewport, bar);
				return true;
			}
		}
	}
	if (event->type() == QEvent::MouseButtonRelease && watched->objectName() == QLatin1String("workbenchHomeButton")) {
		ui->actionStartPage->trigger();
		return true;
	}
	if (_mdiArea && watched == _mdiArea->viewport()
		&& (event->type() == QEvent::ChildAdded || event->type() == QEvent::ChildRemoved)) {
		syncDocumentTabs();
	}
	if (_workbenchEnabled && event->type() == QEvent::MouseMove)
		if (auto* viewport = qobject_cast<ViewportWidget*>(watched))
			if (auto* controls = viewport->findChild<QWidget*>(QStringLiteral("workbenchCanvasControls")))
				if (auto* pin = controls->findChild<QToolButton*>(QStringLiteral("workbenchCanvasPin")))
					if (auto* timer = controls->findChild<QTimer*>(QStringLiteral("workbenchCanvasHideTimer"))) {
						const auto* move = static_cast<QMouseEvent*>(event);
						if (pin->isChecked() || move->position().y() >= viewport->height() - 64) {
							controls->show();
							controls->raise();
							if (!pin->isChecked()) timer->start();
						} else if (controls->isVisible() && !timer->isActive()) timer->start();
					}
	if (event->type() == QEvent::Resize) {
		if (auto* viewport = qobject_cast<ViewportWidget*>(watched))
			if (auto* controls = viewport->findChild<QWidget*>(QStringLiteral("workbenchCanvasControls"))) {
				controls->move((viewport->width() - controls->width()) / 2, viewport->height() - controls->height() - 10);
				if (_workbenchEnabled) controls->raise();
				if (auto* selection = viewport->findChild<QWidget*>(QStringLiteral("workbenchSelectionActions"))) {
					placeSelectionStrip(viewport, selection);
					if (_workbenchEnabled && selection->isVisible()) selection->raise();
				}
			}
	}
	if (event->type() == QEvent::ToolTip)
	{
		auto* tabBar = qobject_cast<QTabBar*>(watched);
		if (tabBar && _mdiArea && (tabBar->parentWidget() == _mdiArea || tabBar == _documentTabs))
		{
			auto* helpEvent = static_cast<QHelpEvent*>(event);
			const int index = tabBar->tabAt(helpEvent->pos());
			// QMdiArea keeps this order in sync when tabs are moved or closed.
			const auto windows = _mdiArea->subWindowList(QMdiArea::CreationOrder);
			if (index >= 0 && index < windows.size())
			{
				auto* viewer = qobject_cast<ModelViewer*>(windows.at(index)->widget());
				if (viewer && !viewer->currentFile().isEmpty())
				{
					const QString path = QDir::toNativeSeparators(QFileInfo(viewer->currentFile()).absoluteFilePath());
					QToolTip::showText(helpEvent->globalPos(), path, tabBar, tabBar->tabRect(index));
					return true;
				}
			}
			QToolTip::hideText();
			return true;
		}
	}
	return QMainWindow::eventFilter(watched, event);
}

void MainWindow::refreshDocumentPanelsAfterLoad(ModelViewer* viewer)
{
    // A document that is not the active one is refreshed when it is activated (rebindSharedPanelsTo()).
    if (_shuttingDown || !viewer || viewer != activeMdiChild() || !_sharedPanelsBound)
        return;
    // The panels were bound while the document was empty, and the load sets "active" state (the active variant, animation clip and camera,
    // the active selection set) after the signals that refresh them: show it now.
    _materialVariantsPanel->refresh();
    _animationsPanel->refresh();
    _camerasPanel->refresh();
    _selectionSetsPanel->refresh();
    _sceneStatesPanel->refresh();
    _selectionSetsPanel->syncActiveSet(viewer->getSelectedUuids());
    ui->actionSaveSelectionSet->setEnabled(viewer->hasSelection());
    viewer->updateTransformationValues();
    refreshSimulationPanel(viewer);
    updateViewMenus();
    refreshDocumentDockTabStyling(viewer);
}

QMdiSubWindow* MainWindow::createDocumentSubWindow(ModelViewer* viewer)
{
    _viewers.append(viewer);
    installWorkbenchCanvasControls(viewer);
    connect(viewer, &QWidget::windowTitleChanged, this, [this]() { updateWorkbenchHeader(); });
    connect(viewer, &ModelViewer::documentStateRestored, this, [this, viewer]() { refreshDocumentPanelsAfterLoad(viewer); });
    const QPointer<ViewportWidget> view = viewer->getViewportWidget();
    connect(view.data(), &ViewportWidget::viewStateChanged, this, [this, view]() {
        if (!_shuttingDown && view && activeMdiChild() && activeMdiChild()->getViewportWidget() == view)
            updateViewMenus();
    }, Qt::QueuedConnection);
	// Keep _viewers in sync regardless of how the document is closed (MDI
	// close button, closeAllSubWindows, failed load, etc.). WA_DeleteOnClose
	// deletes the viewer without going through closeSubWindow(), so without
	// this the list accumulates dangling pointers that crash settings apply.
	connect(viewer, &QObject::destroyed, this, [this, viewer]() {
		// On application exit, _viewers is a MainWindow member being torn
		// down as part of ~MainWindow()'s own cascading parent-child
		// destruction - by the time this fires from deep inside that
		// cascade (QWidget's base-class destructor deleting children,
		// which reaches this document's QMdiSubWindow -> its wrapped
		// ModelViewer -> this destroyed() signal), ~MainWindow()'s BODY
		// and its own member destructors (including _viewers itself, a
		// plain QList<ModelViewer*> member, not a pointer) have already
		// run - C++ destroys derived members before the base class - so
		// _viewers is itself an already-destructed object at this point.
		// Touching it (even just removeAll()) is a real crash (confirmed
		// via a coredump: SIGSEGV inside QArrayDataPointer::
		// reallocateAndGrow() reached straight from this lambda), not just
		// a hypothetical one - the _shuttingDown check must come BEFORE
		// any member access, not after it. Only the normal
		// one-document-at-a-time close path (viewer->close() -> deferred
		// deleteLater()) reaches this outside of any destructor call
		// stack, where touching _viewers is safe.
		if (_shuttingDown)
			return;
		// Pointer value only - viewer is mid-QObject-destruction here (this
		// slot runs off QObject::destroyed(), emitted from ~QObject() after
		// ~ModelViewer() has already fully run), so calling any method on it
		// (windowTitle(), etc.) is undefined behavior. Diagnostic for the
		// "tab present, document gone" bug (2026-08-10) - confirms whether a
		// document actually goes through this normal destruction path or
		// disappears some other way.
		qDebug() << "MainWindow: document destroyed (normal close path) - viewer=" << (void*)viewer;
		_viewers.removeAll(viewer);

		const bool viewerWasActive = (viewer == _activeDocument);
		const bool viewerWasLastBound = (viewer == _lastBoundModelViewer);

		// Closing the active document can otherwise leave both
		// activeMdiChild() and activateDocument() pointing through stale
		// ModelViewer pointers until QMdiArea happens to emit a later
		// subWindowActivated() repair signal. Clear those eagerly here.
		if (viewerWasActive)
		{
			_activeDocument = nullptr;
			rebindSharedPanelsTo(nullptr);
			updateMenus();
		}
		if (viewerWasLastBound)
			_lastBoundModelViewer = nullptr;

		// Let QMdiArea finish promoting whichever surviving subwindow is
		// now active, then resync our document bookkeeping from that real
		// post-close state.
		QTimer::singleShot(0, this, [this]() {
			if (_shuttingDown || !_mdiArea)
				return;
			if (QMdiSubWindow* active = _mdiArea->activeSubWindow())
			{
				if (ModelViewer* child = qobject_cast<ModelViewer*>(active->widget()))
				{
					activateDocument(child);
					return;
				}
			}
			activateDocument(nullptr);
		});
	});
	connect(viewer, &ModelViewer::documentModifiedChanged,
	        this, [this, viewer](bool) {
	            if (viewer == activeMdiChild())
	                updateMenus();
	        });

	return _mdiArea->addSubWindow(viewer);
}

void MainWindow::refreshSimulationPanel(ModelViewer* viewer)
{
	if (!_simulationPanel)
		return;
	_simulationPanel->setResults(viewer ? viewer->simulationResults() : QVector<SimulationResultItem>(),
	                             viewer ? viewer->activeSimulationMeshUuid() : QUuid());
	_simulationPanel->setCompareState(viewer && viewer->simulationCompareActive(), viewer && viewer->simulationCompareStacked(),
	                                  viewer && viewer->simulationCompareSharedRange());
	_simulationPanel->setSession(viewer ? viewer->activeSimulationSession() : nullptr);

	// The menu's Compare entry: needs a second result to start, and reads "Exit Compare" while comparing.
	const bool comparing = viewer && viewer->simulationCompareActive();
	ui->actionSimulationCompare->setText(comparing ? tr("Exit Compare") : tr("Compare Results..."));
	ui->actionSimulationCompare->setEnabled(viewer && (comparing || viewer->simulationResults().size() >= 2));
}

void MainWindow::showAdd3DPlotDialog()
{
	ModelViewer* child = activeMdiChild();
	if (!child)
		return;
	if (_documentSecondaryTabWidget && _plot3DControlsPanel)
		_documentSecondaryTabWidget->setCurrentWidget(_plot3DControlsPanel);
	if (Plot3DPanel* existing = child->findChild<Plot3DPanel*>(QString(), Qt::FindDirectChildrenOnly))
	{
		existing->show();
		existing->raise();
		existing->activateWindow();
		return;
	}
	auto* panel = new Plot3DPanel(child, child);
	panel->show();
}

void MainWindow::showSimulationResultsControls()
{
	if (_workbenchEnabled && _workbenchInspectorRoutes) _workbenchInspectorRoutes->setCurrentIndex(0);
	if (_documentDock && _documentSecondaryTabWidget && _simulationPanel)
	{
		if (workbenchInspectorFloatsOnOpen() && !_workbenchInspectorFloating && _workbenchExpandAction)
			_workbenchExpandAction->setChecked(true);
		else if (_rightPanelSplitter && _rightPanelSplitter->sizes().value(1) == 0 && !_workbenchInspectorFloating)
			_rightPanelSplitter->setSizes({ std::max(1, _rightPanelSplitter->width() - 320), 320 });
		_documentDock->show();
		_documentDock->raise();
		_documentSecondaryTabWidget->setCurrentWidget(_simulationPanel);
	}
}

void MainWindow::showPlot3DControls()
{
	if (_workbenchEnabled && _workbenchInspectorRoutes) _workbenchInspectorRoutes->setCurrentIndex(0);
	if (_documentDock && _documentSecondaryTabWidget && _plot3DControlsPanel)
	{
		if (workbenchInspectorFloatsOnOpen() && !_workbenchInspectorFloating && _workbenchExpandAction)
			_workbenchExpandAction->setChecked(true);
		else if (_rightPanelSplitter && _rightPanelSplitter->sizes().value(1) == 0 && !_workbenchInspectorFloating)
			_rightPanelSplitter->setSizes({ std::max(1, _rightPanelSplitter->width() - 320), 320 });
		_documentDock->show();
		_documentDock->raise();
		_documentSecondaryTabWidget->setCurrentWidget(_plot3DControlsPanel);
	}
}

void MainWindow::rebindSharedPanelsTo(ModelViewer* viewer)
{
	if (!viewer)
	{
		// Closing the last document can drive this branch more than once for
		// the same transition (synchronous destroyed() lambda, its deferred
		// singleShot follow-up, and QMdiArea's own subWindowActivated(nullptr)
		// all reach here independently) - only the first needs to do
		// anything; repeated teardown against already-unbound panels is what
		// produced an intermittent crash.
		if (!_sharedPanelsBound)
			return;
		_sharedPanelsBound = false;

		// No active document (last one just closed) - disabling isn't
		// enough on its own: these panels are single shared instances that
		// cache the ModelViewer/ViewportWidget/SceneGraph pointers they were
		// last bound to (see initialize() on each), and disabling a widget
		// doesn't touch those. Left uncleared, the pointers go dangling the
		// moment that document is actually destroyed - and a REENTRANT call
		// into one of these panels can still happen after that (confirmed
        // via a real crash: opening a new document runs its first
        // initializeGL() -> loadRenderSettings() ->
        // ModelViewer::onRenderingModeSelected(), which reaches
        // VisualizationEnvironmentPanel::setPBRLightingMode() - and that
        // panel was still holding the PREVIOUS, by-then-destroyed
        // document's ViewportWidget*, so it called a shader bind on freed
        // memory). Passing nullptr through the same initialize()/setter
        // calls the non-null branch below already uses is what actually
        // clears the dangling references - each of these was already
        // confirmed to handle null viewer/viewport/sceneGraph arguments
        // safely (they're guarded internally, or plain setters with no
        // immediate dereference).
		_materialPropertiesPanel->initialize(nullptr, nullptr);
		_objectTransformPanel->setEnabled(false);
		_visualizationEnvironmentPanel->initialize(nullptr, nullptr);
		_materialVariantsPanel->setSceneGraph(nullptr);
		_animationsPanel->setSceneGraph(nullptr);
		_animationsPanel->setViewportWidget(nullptr);
		_camerasPanel->setSceneGraph(nullptr);
		_camerasPanel->setViewportWidget(nullptr);
		_selectionSetsPanel->setSceneGraph(nullptr);
		_sceneStatesPanel->setSceneGraph(nullptr);
		if (_plot3DControlsPanel)
			_plot3DControlsPanel->setModelViewer(nullptr);

		_materialVariantsPanel->refresh();
		_animationsPanel->refresh();
		_camerasPanel->refresh();
		_selectionSetsPanel->refresh();
		_sceneStatesPanel->refresh();

		disconnect(_variantDataChangedConnection);
		disconnect(_activeVariantsChangedConnection);
		disconnect(_animationDataChangedConnection);
		disconnect(_gltfCameraDataChangedConnection);
		disconnect(_animationStateChangedConnection);
		disconnect(_selectionSetsChangedConnection);
		disconnect(_selectionSetsSyncConnection);
		_selectionSetsPanel->syncActiveSet({});
		disconnect(_sceneStatesChangedConnection);
		disconnect(_hasMeshesSyncConnection);
		ui->actionFilterByMaterial->setEnabled(false);
		ui->actionFilterByColor->setEnabled(false);
		ui->actionFilterByBoundingBox->setEnabled(false);
		disconnect(_materialPropertiesEyedropperConnection);
		_materialPropertiesPanel->setEyedropperChecked(false);

		_materialPropertiesPanel->setEnabled(false);
		_objectTransformPanel->setEnabled(false);
		_visualizationEnvironmentPanel->setEnabled(false);
		_materialVariantsPanel->setEnabled(false);
		_animationsPanel->setEnabled(false);
		_camerasPanel->setEnabled(false);
		_selectionSetsPanel->setEnabled(false);
		_sceneStatesPanel->setEnabled(false);
		disconnect(_simulationSessionConnection);
		_simulationPanel->setSession(nullptr);
		_simulationPanel->setEnabled(false);
		ui->actionSimulationCompare->setEnabled(false);
		_checkBoxAutoFitView->setEnabled(false);
		_checkBoxSelectionHighlight->setEnabled(false);
		return;
	}

	_sharedPanelsBound = true;

	_materialPropertiesPanel->setEnabled(true);
	_objectTransformPanel->setEnabled(true);
	_visualizationEnvironmentPanel->setEnabled(true);
	_materialVariantsPanel->setEnabled(true);
	_animationsPanel->setEnabled(true);
	_camerasPanel->setEnabled(true);
	_selectionSetsPanel->setEnabled(true);
	_sceneStatesPanel->setEnabled(true);
	_simulationPanel->setEnabled(true);
	_checkBoxAutoFitView->setEnabled(true);
	_checkBoxSelectionHighlight->setEnabled(true);

	ViewportWidget* viewport = viewer->getViewportWidget();

	// Reflect the newly-bound document's own current state, not the
	// previously active document's - blockSignals() so this doesn't loop
	// back through the toggled-> dispatch connections made in the
	// constructor and write it right back (redundantly, but harmlessly,
	// since they'd dispatch to the same viewport this value came from).
	_checkBoxAutoFitView->blockSignals(true);
	_checkBoxAutoFitView->setChecked(viewport->autoFitViewOnUpdate());
	_checkBoxAutoFitView->blockSignals(false);
	_checkBoxSelectionHighlight->blockSignals(true);
	_checkBoxSelectionHighlight->setChecked(viewport->isSelectionHighlighting());
	_checkBoxSelectionHighlight->blockSignals(false);

	// MaterialPropertiesPanel::initialize() has no one-shot guard, so this is
	// already safe to call on every rebind.
	_materialPropertiesPanel->initialize(viewer, viewport);
	// Clears state left over from whichever document was active before -
	// without this, an in-progress mesh-material edit on the previous
	// document would still look "in progress" against the new one.
	_materialPropertiesPanel->setEditingMeshUuid(QUuid());

	_visualizationEnvironmentPanel->setPreviewWidget(_materialPropertiesPanel->getPreviewWidget());
	_visualizationEnvironmentPanel->initialize(viewer, viewport);

	// These two connections are per-ViewportWidget, and every document has
	// its own - reconnect them to the newly-active one each time instead of
	// leaving them wired to whichever viewport was active before.
	disconnect(_environmentPanelDisplayModeConnection);
	_environmentPanelDisplayModeConnection = connect(viewport, QOverload<int>::of(&ViewportWidget::displayModeChanged),
		_visualizationEnvironmentPanel, QOverload<int>::of(&VisualizationEnvironmentPanel::onDisplayModeChanged));

	disconnect(_materialPreviewRenderingModeConnection);
	MaterialPreviewWidget* previewWidget = _materialPropertiesPanel->getPreviewWidget();
	_materialPreviewRenderingModeConnection = connect(viewport, QOverload<int>::of(&ViewportWidget::renderingModeChanged),
		this, [previewWidget](int) { previewWidget->update(); });

	// Reflect the newly-bound document's own current eyedropper state (not
	// whichever document was active before), then keep it live for as long
	// as this document stays active - same "reflect current state, then
	// reconnect" shape as the two connections above.
	_materialPropertiesPanel->setEyedropperChecked(viewport->eyedropperArmed());
	disconnect(_materialPropertiesEyedropperConnection);
	_materialPropertiesEyedropperConnection = connect(viewport, &ViewportWidget::eyedropperArmedChanged,
		_materialPropertiesPanel, &MaterialPropertiesPanel::setEyedropperChecked);

	// Same "reflect current state, then reconnect" shape as the eyedropper
	// sync above - keeps actionSaveSelectionSet enabled/disabled and the
	// Selections panel's active-row highlight live as this document's own
	// selection changes (not just at document-lifecycle points, where
	// updateMenus()/refresh() alone would leave them stale mid-session).
	ui->actionSaveSelectionSet->setEnabled(viewer->hasSelection());
	_selectionSetsPanel->syncActiveSet(viewer->getSelectedUuids());
	disconnect(_selectionSetsSyncConnection);
	_selectionSetsSyncConnection = connect(viewport, &ViewportWidget::selectionChanged, this,
		[this, viewer](const QList<int>&) {
			ui->actionSaveSelectionSet->setEnabled(viewer->hasSelection());
			_selectionSetsPanel->syncActiveSet(viewer->getSelectedUuids());
		});

	// Simulation panel: show this document's active result now, and follow it while this document stays active
	// (an open, a selection change and an edit all emit simulationSessionChanged()).
	refreshSimulationPanel(viewer);
	if (_plot3DControlsPanel)
		_plot3DControlsPanel->setModelViewer(viewer);
	disconnect(_simulationSessionConnection);
	_simulationSessionConnection = connect(viewer, &ModelViewer::simulationSessionChanged, this,
		[this, viewer](bool activateTab) {
			refreshSimulationPanel(viewer);
			if (activateTab && _documentSecondaryTabWidget)
				_documentSecondaryTabWidget->setCurrentWidget(_simulationPanel);
		});

	// Unconditional, not just on switching TO the Transformations tab - if
	// the user was already looking at that tab when a different document
	// activated, only the tab-changed handler would have caught it, leaving
	// the panel showing the previous document's selection's values.
	viewer->updateTransformationValues();

	// Document dock: Variants/Animations/Cameras. setSceneGraph()/
	// setViewportWidget() are plain setters with no one-shot guard or
	// ordering hazard (checked their implementations directly, given what
	// the Environment panel's initialize() ordering bug cost earlier) -
	// safe to call on every rebind.
	SceneGraph* sceneGraph = viewer->sceneGraph();
	_materialVariantsPanel->setSceneGraph(sceneGraph);
	_animationsPanel->setSceneGraph(sceneGraph);
	_animationsPanel->setViewportWidget(viewport);
	_camerasPanel->setSceneGraph(sceneGraph);
	_camerasPanel->setViewportWidget(viewport);
	_selectionSetsPanel->setSceneGraph(sceneGraph);
	_sceneStatesPanel->setSceneGraph(sceneGraph);
	_materialVariantsPanel->refresh();
	_animationsPanel->refresh();
	_camerasPanel->refresh();
	_selectionSetsPanel->refresh();
	_sceneStatesPanel->refresh();

	// Per-document sources (this document's SceneGraph/ViewportWidget, not
	// the shared panels) - disconnect from whichever document was
	// previously bound and reconnect to the new one, same reasoning as the
	// Environment panel's SceneGraph::lightDataChanged connection.
	disconnect(_variantDataChangedConnection);
	disconnect(_activeVariantsChangedConnection);
	disconnect(_animationDataChangedConnection);
	disconnect(_gltfCameraDataChangedConnection);
	disconnect(_structureChangedForVariantsConnection);
	disconnect(_animationStateChangedConnection);
	disconnect(_selectionSetsChangedConnection);
	disconnect(_sceneStatesChangedConnection);
	if (sceneGraph)
	{
		_selectionSetsChangedConnection = connect(sceneGraph, &SceneGraph::selectionSetsChanged, this,
			[this]() { _selectionSetsPanel->refresh(); refreshDocumentDockTabStyling(activeMdiChild()); });
		_sceneStatesChangedConnection = connect(sceneGraph, &SceneGraph::sceneStatesChanged, this,
			[this]() { _sceneStatesPanel->refresh(); refreshDocumentDockTabStyling(activeMdiChild()); });
		_variantDataChangedConnection = connect(sceneGraph, &SceneGraph::variantDataChanged, this,
			[this]() { _materialVariantsPanel->refresh(); refreshDocumentDockTabStyling(activeMdiChild()); });
		_activeVariantsChangedConnection = connect(sceneGraph, &SceneGraph::activeVariantsChanged, this,
			[this]() { _materialVariantsPanel->syncActiveMarks(); });
		// The Variants tab now lists every loaded file (not just ones that
		// already carry KHR_materials_variants), so it needs to refresh
		// whenever the scene structure changes too - e.g. a new file just
		// finished importing - not only when variant data itself changes.
		_structureChangedForVariantsConnection = connect(sceneGraph, &SceneGraph::structureChanged, this,
			[this]() { _materialVariantsPanel->refresh(); refreshDocumentDockTabStyling(activeMdiChild()); });
		_animationDataChangedConnection = connect(sceneGraph, &SceneGraph::animationDataChanged, this,
			[this]() { _animationsPanel->refresh(); refreshDocumentDockTabStyling(activeMdiChild()); });
		// gltfCameraDataChanged also covers user-captured views ("Capture
		// View" in the Cameras tab) - they're stored as regular per-file
		// glTF camera data under SceneGraph's synthetic
		// capturedViewsSourceFileKey() bucket, not a separate concept.
		_gltfCameraDataChangedConnection = connect(sceneGraph, &SceneGraph::gltfCameraDataChanged, this,
			[this]() { _camerasPanel->refresh(); refreshDocumentDockTabStyling(activeMdiChild()); });

		// Reflect the newly-bound document's own current mesh-count state
		// (not whichever document was active before), then keep it live -
		// same "reflect current state, then reconnect" shape as the
		// eyedropper/selection-set-sync connections above.
		disconnect(_hasMeshesSyncConnection);
		auto refreshFilterActionsEnabled = [this, viewport]() {
			const bool hasMeshes = !viewport->getMeshStore().empty();
			ui->actionFilterByMaterial->setEnabled(hasMeshes);
			ui->actionFilterByColor->setEnabled(hasMeshes);
			ui->actionFilterByBoundingBox->setEnabled(hasMeshes);
			ui->actionExport3DPdf->setEnabled(hasMeshes);   // nothing to export from an empty scene
			ui->actionPrint->setEnabled(hasMeshes);
			ui->actionPublishSheets->setEnabled(hasMeshes);
			ui->actionSave->setEnabled(hasMeshes);
			ui->actionSave_As->setEnabled(hasMeshes);
		};
		refreshFilterActionsEnabled();
		_hasMeshesSyncConnection = connect(sceneGraph, &SceneGraph::structureChanged, this, refreshFilterActionsEnabled);
	}
	_animationStateChangedConnection = connect(viewport, &ViewportWidget::animationStateChanged,
		_animationsPanel, &AnimationsPanel::refresh);

	refreshDocumentDockTabStyling(viewer);
	viewer->checkFileOnDisk();   // switching to a document: its file may have been deleted or changed meanwhile
}

void MainWindow::handleActiveDocumentChanged(QMdiSubWindow* subWindow)
{
	// QMdiArea fires this with a null subWindow in TWO unrelated situations
	// it gives no way to tell apart from the signal alone: the last document
	// closing, AND simply "the MDI area itself lost focus to some other
	// top-level widget in this app" - e.g. a non-modal tool dialog like
	// ShrinkWrapDialog/SubdivisionDialog/MeasurementDialog gaining focus
	// while a document is still very much open. Reacting to the second case
	// by clearing _activeDocument disabled Undo/Redo (and every other
	// document-scoped menu action) for as long as such a dialog had focus -
	// confirmed bug ("Undo doesn't work while the Subdivision dialog is
	// active"). The real "no documents open" case is already handled
	// directly, synchronously, where a document actually closes (see the
	// viewerWasActive block in createDocumentSubWindow()'s destroyed()
	// handler) - this signal-driven path only needs to react to a REAL
	// subwindow transition, so a null one is simply ignored here.
	if (!subWindow)
		return;
	activateDocument(qobject_cast<ModelViewer*>(subWindow->widget()));
}

void MainWindow::activateDocument(ModelViewer* child)
{
	// _mdiArea's subWindowActivated signal is Qt's own and fires during
	// app-shutdown cascading widget destruction too, independent of and
	// unguarded by the _shuttingDown check in createDocumentSubWindow()'s
	// destroyed() lambda (that lambda covers a different call path). By the
	// time that cascade reaches _mdiArea, ~MainWindow()'s body has already
	// set _shuttingDown - reaching rebindSharedPanelsTo()/updateMenus() from
	// here after that point risks touching menus/panels mid-teardown, whose
	// own destruction order relative to _mdiArea's isn't guaranteed.
	if (_shuttingDown)
		return;

	// Called both from handleActiveDocumentChanged() (via _mdiArea's
	// subWindowActivated signal) and directly, as a defensive safety net,
	// from presentDocumentFullscreen()/openFile()/updateWindowMenu() for
	// cases where subWindowActivated() may not fire on its own - skip
	// redoing the rebind/undo-stack/repaint-nudge work below if the
	// document isn't actually changing.
	if (child && child == _activeDocument)
		return;

	// The chart windows of the document being left are hidden and those of the one being entered come back (they are top-level
	// windows owned by their document, so Qt would otherwise leave them on screen over another document).
	if (_activeDocument && _activeDocument != child)
		_activeDocument->hideDocumentWindows();
	_activeDocument = child;
	if (child)
		child->showDocumentWindows();
	updateWorkbenchHeader();

	updateMenus();
	for (ModelViewer* viewer : _viewers)
		if (viewer && viewer->getViewportWidget())
			if (auto* toolbar = viewer->getViewportWidget()->findChild<TabbedViewportToolbar*>())
				toolbar->refreshVisualizationButtons();

	// Disconnect from the PREVIOUS child's undo stack before connecting to
	// the new one - without this, every document switch added another
	// connection to the last child's stack, so updateMenus() fired once per
	// prior switch on every subsequent undo/redo.
	if (_lastBoundModelViewer && _lastBoundModelViewer->getUndoStack())
		disconnect(_lastBoundModelViewer->getUndoStack(), &QUndoStack::indexChanged, this, &MainWindow::updateMenus);

	rebindSharedPanelsTo(child);
	_lastBoundModelViewer = child;

	if (child && child->getUndoStack())
	{
		connect(child->getUndoStack(), &QUndoStack::indexChanged,
			this, &MainWindow::updateMenus, Qt::UniqueConnection);
	}

	if (child)
	{
		// A tab becoming current only shows the QOpenGLWidget again - it
		// doesn't itself guarantee a repaint, so without this the viewport
		// can sit on stale/blank contents until something else (a click, an
		// animation frame) happens to trigger one. Also grabs keyboard focus
		// the same way a click into the viewport already does (see
		// ViewportWidget::mousePressEvent()), so camera-navigation keys work
		// immediately on switching tabs instead of requiring a click first.
		if (ViewportWidget* viewport = child->getViewportWidget())
		{
			viewport->setFocus();
			// Neither update() nor repaint() actually fixes this (confirmed
			// by testing both): the viewport reports isVisible()==true with
			// a correct size right here, and repaint() forces Qt to run
			// paintGL() synchronously, yet the screen stayed on stale/black
			// contents until a genuine native input event (the mouse
			// entering the viewport OR passing over a nearby widget like the
			// tab's close button) happened. That points at the window
			// manager/compositor never being told this region needs
			// recompositing - Qt's own internal repaint clearly ran, but
			// nothing reached the compositor without real input activity.
			// A real resize (shrink then restore) forces genuine native
			// ConfigureNotify/Expose events the compositor can't ignore,
			// unlike a pure Qt-level update()/repaint() call - matches the
			// same class of Wayland/XWayland compositor quirk already
			// worked around elsewhere in this codebase (see
			// ViewportWidget::paintGL()'s alpha-stomp comment), just showing
			// up as stale pixels here instead of alpha bleed-through.
			//
			// The shrink and restore need to be genuinely separate event-
			// loop passes, not back-to-back calls - two resize() calls with
			// no event processing between them risk Qt coalescing them into
			// a single net no-op (final size == original size), which would
			// never generate a real native event at all. That's consistent
			// with this only failing "randomly": whether Qt happens to
			// process something in between the two calls isn't guaranteed
			// by calling them consecutively in the same function.
			//
			// Windows-only: DWM doesn't have the "Qt-level repaint never
			// reaches the compositor" bug this works around, so on Windows
			// this is pure liability rather than a needed fix - QOpenGLWidget
			// resize there recreates FBOs/backing stores more synchronously
			// than X11/Wayland, and with multiple documents open the QPointer
			// guard only protects against the viewport being destroyed, not
			// against the user switching to yet another tab before these
			// pending timers fire (each still resizes whatever ViewportWidget
			// it captured, even one that's no longer active/visible).
#if !defined(Q_OS_WIN)
			QPointer<ViewportWidget> guardedViewport(viewport);
			QTimer::singleShot(0, this, [guardedViewport]() {
				if (!guardedViewport)
					return;
				const QSize size = guardedViewport->size();
				guardedViewport->resize(size - QSize(1, 1));
				QTimer::singleShot(0, guardedViewport, [guardedViewport, size]() {
					if (guardedViewport)
						guardedViewport->resize(size);
					});
				});
#else
			// On Windows the viewport no longer crashes now that context sharing
			// keeps the heavy GL resources alive, but a newly-current QOpenGLWidget
			// can still sit black until the next native input event delivers a real
			// paint/update pulse. A lightweight updateRequest on the top-level
			// window, deferred until the tab switch has finished, provides that
			// pulse without the resize churn the old workaround used.
			QPointer<ViewportWidget> guardedViewport(viewport);
			QTimer::singleShot(0, this, [guardedViewport]() {
				if (!guardedViewport)
					return;
				guardedViewport->update();
				if (QWidget* topLevel = guardedViewport->window())
					topLevel->update();
				if (QWindow* windowHandle = guardedViewport->window()->windowHandle())
					windowHandle->requestUpdate();
			});
#endif
		}
	}
	else
	{
	}
}

void MainWindow::setDocumentTabDimmed(int tabIndex, bool dimmed)
{
	QTabBar* tabBar = _documentTabWidget->tabBar();
	if (tabIndex < 0 || tabIndex >= tabBar->count())
		return;
	// QPalette::NoRole clears the override and falls back to the tab bar's
	// normal palette - can't just use a fixed "undimmed" color here since
	// that would stop tracking the app's actual theme (dark vs light).
	tabBar->setTabTextColor(tabIndex, dimmed ? tabBar->palette().color(QPalette::Disabled, QPalette::WindowText)
	                                          : QColor());
}

void MainWindow::refreshDocumentDockTabStyling(ModelViewer* viewer)
{
	if (!_documentTabWidget)
		return;

	SceneGraph* sceneGraph = viewer ? viewer->sceneGraph() : nullptr;
	// Not gated on filesWithVariants(): the Variants tab now lists every
	// loaded file so "Capture Current as Variant..." is reachable even
	// before any variant exists yet (e.g. a freshly loaded STEP/OBJ file).
	const bool hasVariants = sceneGraph && !sceneGraph->allSourceFiles().isEmpty();
	const bool hasAnimations = sceneGraph && !sceneGraph->filesWithAnimations().isEmpty();
	// User-captured views ("Capture View" in the Cameras tab) are already
	// included here - they're stored as regular glTF camera data under
	// SceneGraph's synthetic capturedViewsSourceFileKey() bucket.
	const bool hasCameras = sceneGraph && !sceneGraph->filesWithGltfCameras().isEmpty();

	setDocumentTabDimmed(0, !hasVariants);
	setDocumentTabDimmed(1, !hasAnimations);
	setDocumentTabDimmed(2, !hasCameras);
}

void MainWindow::showMaterialsPropertiesPage()
{
	if (_workbenchEnabled && _workbenchInspectorRoutes) _workbenchInspectorRoutes->setCurrentIndex(1);
	_propertiesTabWidget->setCurrentIndex(0);
	_propertiesDock->setVisible(true);
	_propertiesDock->raise();
}

void MainWindow::showTransformationsPropertiesPage()
{
	if (_workbenchEnabled && _workbenchInspectorRoutes) _workbenchInspectorRoutes->setCurrentIndex(2);
	_propertiesTabWidget->setCurrentIndex(1);
	_propertiesDock->setVisible(true);
	_propertiesDock->raise();
	if (ModelViewer* child = activeMdiChild())
	{
		child->getViewportWidget()->showTransformGizmoForSelection(true);
		child->updateTransformationValues();
	}
}

void MainWindow::showEnvironmentDockPage()
{
	if (_workbenchEnabled && _workbenchInspectorRoutes) _workbenchInspectorRoutes->setCurrentIndex(3);
	_environmentDock->setVisible(true);
	_environmentDock->raise();
}


MainWindow::~MainWindow()
{
	// Must be set before anything below runs Qt's cascading parent-child
	// destruction of _mdiArea/_viewers and their child widgets - see the
	// comment in createDocumentSubWindow()'s destroyed-signal handler.
	_shuttingDown = true;
	delete ui;
}

void MainWindow::readSettings()
{
	QSettings settings(QCoreApplication::organizationName(), QCoreApplication::applicationName());
	static constexpr int kNativeMdiDockStateVersion = 1;
	const QByteArray geometry = settings.value("geometry", QByteArray()).toByteArray();
	if (geometry.isEmpty()) {
		const QRect availableGeometry = screen()->availableGeometry();
		resize(availableGeometry.width() / 3, availableGeometry.height() / 2);
		move((availableGeometry.width() - width()) / 2,
			(availableGeometry.height() - height()) / 2);
	}
	else {
		restoreGeometry(geometry);
	}

	// Native QMainWindow dock state is not compatible with the old Qt-ADS
	// bytes that previously lived under "dockState". Gate restore on an
	// explicit version/key pair so a branch switch from Qt-ADS does not try
	// to deserialize stale foreign state into the new MDI/dock layout.
	// The three right-panel docks live on the NESTED _rightPanelWindow now (see its own doc comment), so their
	// state is restored there, not on this outer window - restoreState() only covers a QMainWindow's OWN docks/
	// toolbars, never a descendant one's.
	if (settings.value("dockStateNativeMdiVersion", 0).toInt() == kNativeMdiDockStateVersion)
	{
		restoreState(settings.value("dockStateNativeMdi").toByteArray());
		if (_rightPanelWindow)
			_rightPanelWindow->restoreState(settings.value("dockStateRightPanel").toByteArray());
	}
	// A layout saved before panels became non-detachable may hold floating or split Inspector docks: put them back.
	if (_rightPanelWindow && _documentDock && _propertiesDock && _environmentDock) {
		for (QDockWidget* dock : { _documentDock, _propertiesDock, _environmentDock })
			if (dock->isFloating()) dock->setFloating(false);
		const QList<QDockWidget*> tabbed = _rightPanelWindow->tabifiedDockWidgets(_documentDock);
		if (!tabbed.contains(_propertiesDock)) _rightPanelWindow->tabifyDockWidget(_documentDock, _propertiesDock);
		if (!tabbed.contains(_environmentDock)) _rightPanelWindow->tabifyDockWidget(_propertiesDock, _environmentDock);
	}

	// _documentTabSplitter's handle position isn't part of QMainWindow's own
	// dock/toolbar state above (that only covers QDockWidget geometry, not
	// an arbitrary child splitter inside one), so it needs its own key.
	const QByteArray splitterState = settings.value("documentTabSplitterState").toByteArray();
	if (_documentTabSplitter && !splitterState.isEmpty())
		_documentTabSplitter->restoreState(splitterState);

	// _rightPanelSplitter's own handle position - same reasoning as _documentTabSplitter above, a separate key
	// since QMainWindow's saveState()/restoreState() knows nothing about a QSplitter it happens to be embedded in.
	const QByteArray rightPanelSplitterState = settings.value("rightPanelSplitterState").toByteArray();
	if (_rightPanelSplitter && !rightPanelSplitterState.isEmpty())
		_rightPanelSplitter->restoreState(rightPanelSplitterState);
}

void MainWindow::writeSettings()
{
	QSettings settings(QCoreApplication::organizationName(), QCoreApplication::applicationName());
	static constexpr int kNativeMdiDockStateVersion = 1;
	// An expanded Inspector card is parented outside the splitter; put it back before its state is saved.
	if (_workbenchInspectorFloating && _workbenchExpandAction) _workbenchExpandAction->setChecked(false);
	settings.setValue("geometry", saveGeometry());
	settings.setValue("dockStateNativeMdiVersion", kNativeMdiDockStateVersion);
	settings.setValue("dockStateNativeMdi", saveState());
	if (_rightPanelWindow)
		settings.setValue("dockStateRightPanel", _rightPanelWindow->saveState());
	if (_documentTabSplitter)
		settings.setValue("documentTabSplitterState", _documentTabSplitter->saveState());
	if (_rightPanelSplitter)
		settings.setValue("rightPanelSplitterState", _rightPanelSplitter->saveState());
	// The Workbench Inspector's own width (the splitter state above is only trusted by Classic).
	if (_workbenchInspectorWidthFitted && _rightPanelSplitter) {
		const int docked = _workbenchInspectorFloating ? 0 : _rightPanelSplitter->sizes().value(1);
		if (docked > 0) _workbenchInspectorWidth = docked;
		settings.setValue("UI/workbenchInspectorWidthPx", _workbenchInspectorWidth);
	}
}

// Workbench: the Inspector opens at the width the user left it at; the first time (or after a reset) at the Web
// 450 px.
void MainWindow::fitWorkbenchInspectorWidth()
{
	if (!_workbenchEnabled || !_rightPanelSplitter || _workbenchInspectorFloating || !isVisible()) return;
	int width = QSettings().value("UI/workbenchInspectorWidthPx", 0).toInt();
	if (width <= 0) {
		width = 450; // wide enough for the pages to fit without a horizontal scroll bar
	}
	// Diagnostic for choosing the Inspector's minimum width: what each scroll page really needs (see the log).
	QStringList pageWidths;
	for (QDockWidget* dock : { _documentDock, _propertiesDock, _environmentDock })
		if (dock)
			for (QScrollArea* area : dock->findChildren<QScrollArea*>())
				if (area->widget())
					pageWidths << QStringLiteral("%1/%2 min=%3 hint=%4").arg(dock->objectName(), area->widget()->metaObject()->className())
						.arg(area->widget()->minimumSizeHint().width()).arg(area->widget()->sizeHint().width());
	qInfo().noquote() << "Workbench Inspector page widths (px, plus about 28 for frame and scroll bar):" << pageWidths.join(QStringLiteral("; "));
	_workbenchInspectorWidth = width;
	_workbenchInspectorWidthFitted = true;
	if (_rightPanelSplitter->sizes().value(1) > 0) {
		const int total = std::max(1, _rightPanelSplitter->width());
		_rightPanelSplitter->setSizes({ std::max(1, total - width), width });
	}
}


namespace
{
// One file is one entry of the recent list however its path was spelled: the separators (the file dialog hands over "D:/a/b.mvf", a
// native path is "D:\\a\\b.mvf"), "." and ".." parts, and on Windows the letter case.
QString recentFilePath(const QString& path)
{
	return QDir::cleanPath(QDir::fromNativeSeparators(path));
}

QString recentFileKey(const QString& path)
{
	const QString p = recentFilePath(path);
#ifdef Q_OS_WIN
	return p.toLower();
#else
	return p;
#endif
}
} // namespace

int MainWindow::recentFilesLimit(const QSettings& settings)
{
	return std::clamp(settings.value(recentFilesLimitKey(), int(DefaultRecentFiles)).toInt(), 1, int(MaxRecentFiles));
}

QStringList MainWindow::readRecentFiles(QSettings& settings)
{
	QStringList result;
	QSet<QString> seen;
	const int limit = recentFilesLimit(settings);
	const int count = settings.beginReadArray(recentFilesKey());
	// Only the first `limit` entries are ever used. Older versions never trimmed the stored list, so it can
	// hold hundreds of stale entries; reading just the head keeps every open and menu refresh cheap. A file stored twice under
	// different spellings of its path (older versions kept the path as it came) is listed once, at its first position.
	for (int i = 0; i < qMin(count, limit * 2) && result.size() < limit; ++i) {
		settings.setArrayIndex(i);
		const QString path = settings.value(fileKey()).toString();
		if (path.isEmpty() || seen.contains(recentFileKey(path)))
			continue;
		seen.insert(recentFileKey(path));
		result.append(recentFilePath(path));
	}
	settings.endArray();
	return result;
}

void MainWindow::writeRecentFiles(const QStringList& files, QSettings& settings)
{
	const int count = qMin(int(files.size()), recentFilesLimit(settings));
	// Drop the whole old array first: beginWriteArray() only sets the new size and would leave stale
	// higher-index entries behind in the registry / ini file.
	settings.remove(recentFilesKey());
	settings.beginWriteArray(recentFilesKey());
	for (int i = 0; i < count; ++i) {
		settings.setArrayIndex(i);
		settings.setValue(fileKey(), files.at(i));
	}
	settings.endArray();
}

QPushButton* MainWindow::cancelTaskButton()
{
	return _cancelTaskButton;
}

void MainWindow::showStatusMessage(const QString& message, int timeout)
{
	if (!_mainWindow)
	{
		return;
	}
	if (QThread::currentThread() != _mainWindow->thread())
	{
		QMetaObject::invokeMethod(_mainWindow, [message, timeout]() {
			MainWindow::showStatusMessage(message, timeout);
		}, Qt::QueuedConnection);
		return;
	}
	_mainWindow->statusBar()->showMessage(message, timeout);
	_mainWindow->statusBar()->update();
}

void MainWindow::setImportWarnings(const QString& fileName, const QStringList& warnings)
{
	if (!_mainWindow)
		return;
	if (QThread::currentThread() != _mainWindow->thread())
	{
		QMetaObject::invokeMethod(_mainWindow, [fileName, warnings]() { MainWindow::setImportWarnings(fileName, warnings); }, Qt::QueuedConnection);
		return;
	}
	_mainWindow->_importWarningsFile = fileName;
	_mainWindow->_importWarnings = warnings;
	_mainWindow->_importWarningsAction->setEnabled(!warnings.isEmpty());
	// Routine notes (inferred unit, merge and tally summaries) stay in the dialog but do not trigger the status message.
	int notable = 0;
	for (const QString& warning : warnings)
	{
		const bool routine = warning.startsWith(QLatin1String("Source length unit")) || warning.startsWith(QLatin1String("3DXML tessellated UVR"))
			|| warning.startsWith(QLatin1String("3DXML tally")) || warning.contains(QLatin1String("mesh leaves merged"))
			|| warning.startsWith(QLatin1String("USD:")) || warning.startsWith(QLatin1String("USD tally"))
			|| warning.startsWith(QLatin1String("USD note")) || warning.startsWith(QLatin1String("USD materials"));
		if (!routine)
			++notable;
	}
	if (notable > 0)
		showStatusMessage(tr("%1: %n import warning(s) - see Help > Last Import Warnings", nullptr, notable).arg(QFileInfo(fileName).fileName()), 15000);
}

void MainWindow::showImportWarningsDialog()
{
	QDialog dialog(this);
	dialog.setWindowTitle(tr("Import Warnings - %1").arg(QFileInfo(_importWarningsFile).fileName()));
	auto* layout = new QVBoxLayout(&dialog);
	auto* text = new QPlainTextEdit(&dialog);
	text->setReadOnly(true);
	text->setLineWrapMode(QPlainTextEdit::WidgetWidth);
	text->setPlainText(_importWarnings.join(QLatin1Char('\n')));
	layout->addWidget(text);
	auto* buttons = new QDialogButtonBox(QDialogButtonBox::Close, &dialog);
	connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
	layout->addWidget(buttons);
	// Like the other dialogs, remember position and size.
	QSettings settings(QCoreApplication::organizationName(), QCoreApplication::applicationName());
	dialog.resize(720, 360);
	dialog.restoreGeometry(settings.value("importWarningsDialog/geometry").toByteArray());
	dialog.exec();
	settings.setValue("importWarningsDialog/geometry", dialog.saveGeometry());
}

void MainWindow::showStatusBalloon(const QString& message, int timeout)
{
	if (!_mainWindow)
		return;
	if (QThread::currentThread() != _mainWindow->thread())
	{
		QMetaObject::invokeMethod(_mainWindow, [message, timeout]() { MainWindow::showStatusBalloon(message, timeout); }, Qt::QueuedConnection);
		return;
	}
	if (!_mainWindow->_statusBalloon)
		_mainWindow->_statusBalloon = new StatusBalloon(_mainWindow);
	_mainWindow->_statusBalloon->showText(message, timeout);
}

void MainWindow::showProgressBar(const bool showCancelButton)
{
	if (!_mainWindow)
	{
		return;
	}
	if (QThread::currentThread() != _mainWindow->thread())
	{
		QMetaObject::invokeMethod(_mainWindow, [showCancelButton]() {
			MainWindow::showProgressBar(showCancelButton);
		}, Qt::QueuedConnection);
		return;
	}
	_fileLoadCancelRequested = false;
	_mainWindow->_progressBar->show();
#if defined _WIN32 && QT_VERSION_MAJOR == 5
	_mainWindow->_windowsTaskbarProgress->show();
#endif 
	if (showCancelButton)
	{
		_mainWindow->_cancelTaskButton->setText(QObject::tr("Cancel Loading"));
		_mainWindow->_cancelTaskButton->setEnabled(true);
		_mainWindow->_cancelTaskButton->show();
	}
}

void MainWindow::showIndeterminateProgressBar()
{
	if (!_mainWindow)
	{
		return;
	}
	if (QThread::currentThread() != _mainWindow->thread())
	{
		QMetaObject::invokeMethod(_mainWindow, []() {
			MainWindow::showIndeterminateProgressBar();
		}, Qt::QueuedConnection);
		return;
	}
	_fileLoadCancelRequested = false;
	_mainWindow->_progressBar->setRange(0, 0);
	_mainWindow->_progressBar->show();	
#if defined _WIN32 && QT_VERSION_MAJOR == 5
	_mainWindow->_windowsTaskbarProgress->show();
#endif 
	_mainWindow->_cancelTaskButton->show();
	_mainWindow->_cancelTaskButton->setText(QObject::tr("Cancel Loading"));
	_mainWindow->_cancelTaskButton->setEnabled(true);
}

void MainWindow::resetProgressBar()
{
	if (!_mainWindow)
	{
		return;
	}
	if (QThread::currentThread() != _mainWindow->thread())
	{
		QMetaObject::invokeMethod(_mainWindow, []() {
			MainWindow::resetProgressBar();
		}, Qt::QueuedConnection);
		return;
	}
	_mainWindow->_progressBar->reset();
	_mainWindow->_progressBar->setRange(0, 100);	
}

void MainWindow::hideProgressBar()
{
	if (!_mainWindow)
	{
		return;
	}
	if (QThread::currentThread() != _mainWindow->thread())
	{
		QMetaObject::invokeMethod(_mainWindow, []() {
			MainWindow::hideProgressBar();
		}, Qt::QueuedConnection);
		return;
	}
	_mainWindow->_progressBar->hide();
#if defined _WIN32 && QT_VERSION_MAJOR == 5
	_mainWindow->_windowsTaskbarProgress->hide();
#endif 
	_mainWindow->_cancelTaskButton->hide();
	_mainWindow->_cancelTaskButton->setText(QObject::tr("Cancel Loading"));
	_mainWindow->_cancelTaskButton->setEnabled(true);
	_fileLoadCancelRequested = false;
}

void MainWindow::setImportProgress(ImportBand band, double fraction)
{
	double from = 0.0, to = 0.5;
	switch (band)
	{
	case ImportBand::Read:        from = 0.0;  to = 0.5;  break;
	case ImportBand::ReadOcct:    from = 0.0;  to = 0.25; break;
	case ImportBand::ReadConvert: from = 0.25; to = 0.5;  break;
	case ImportBand::Process:     from = 0.5;  to = 1.0;  break;
	}
	fraction = std::clamp(fraction, 0.0, 1.0);
	// 100 % is reserved for setImportProgressComplete(): the last mesh batch may not be attached yet when a stage reports 1.0,
	// and rounding must not turn an intermediate value into 100.
	setProgressValue(std::min(99, static_cast<int>(std::lround(100.0 * (from + (to - from) * fraction)))));
}

void MainWindow::setImportProgressComplete()
{
	setProgressValue(100);
}

void MainWindow::setProgressValue(const int& value)
{
	if (!_mainWindow)
	{
		return;
	}
	if (QThread::currentThread() != _mainWindow->thread())
	{
		QMetaObject::invokeMethod(_mainWindow, [value]() {
			MainWindow::setProgressValue(value);
		}, Qt::QueuedConnection);
		return;
	}
	if (value == 0)
	{
		_mainWindow->_progressBar->reset();
#if defined _WIN32 && QT_VERSION_MAJOR == 5
		_mainWindow->_windowsTaskbarProgress->reset();
#endif 
	}
	else
	{
		_mainWindow->_progressBar->setValue(value);
#if defined _WIN32 && QT_VERSION_MAJOR == 5
		_mainWindow->_windowsTaskbarProgress->setValue(value);
#endif 
	}
	_mainWindow->_progressBar->update();
}

void MainWindow::setCancelButtonEnabled(bool enabled)
{
	_mainWindow->_cancelTaskButton->setEnabled(enabled);
}

void MainWindow::setCancelButtonText(const QString& text)
{
	_mainWindow->_cancelTaskButton->setText(text);
}

void MainWindow::requestFileLoadCancel()
{
	_fileLoadCancelRequested = true;
}

void MainWindow::clearFileLoadCancel()
{
	_fileLoadCancelRequested = false;
}

bool MainWindow::isFileLoadCancelRequested()
{
	return _fileLoadCancelRequested;
}

void MainWindow::setLoadingUiLocked(bool locked)
{
	if (!_mainWindow)
	{
		return;
	}
	if (QThread::currentThread() != _mainWindow->thread())
	{
		QMetaObject::invokeMethod(_mainWindow, [locked]() {
			MainWindow::setLoadingUiLocked(locked);
		}, Qt::QueuedConnection);
		return;
	}
	const bool enabled = !locked;
	_mainWindow->menuBar()->setEnabled(enabled);
	if (_mainWindow->_workbenchHeader)
		_mainWindow->_workbenchHeader->setEnabled(enabled);
	if (_mainWindow->_workbenchRail)
		_mainWindow->_workbenchRail->setEnabled(enabled);
	if (_mainWindow->_workbenchInspectorHeader)
		_mainWindow->_workbenchInspectorHeader->setEnabled(enabled);
	if (_mainWindow->_mdiArea)
		_mainWindow->_mdiArea->setEnabled(enabled);
	if (_mainWindow->_propertiesDock)
		_mainWindow->_propertiesDock->setEnabled(enabled);
	if (_mainWindow->_environmentDock)
		_mainWindow->_environmentDock->setEnabled(enabled);
	if (_mainWindow->_documentDock)
		_mainWindow->_documentDock->setEnabled(enabled);
}

void MainWindow::on_actionExit_triggered(bool /*checked*/)
{
	if (canExit())
	{		
		qApp->exit();
	}
}

void MainWindow::on_actionWhatsNew_triggered()
{
	// Same as the Start Page card's "Full release notes on GitHub" button.
	QDesktopServices::openUrl(WhatsNew::releaseNotesUrl());
}

void MainWindow::showStartPageIfDue()
{
	QSettings settings(QCoreApplication::organizationName(), QCoreApplication::applicationName());
	// The page opens unless the user switched it off - but a version whose What's New has not been seen yet always shows it.
	if (settings.value("showStartPageOnStartup", true).toBool() || WhatsNew::dueOnStartup(settings))
		showStartPage(true);
}

void MainWindow::on_actionStartPage_triggered()
{
	showStartPage(false);
}

void MainWindow::showStartPage(bool automatic)
{
	if (_startPageWindow)
	{
		_mdiArea->setActiveSubWindow(_startPageWindow);
		return;
	}

	// Activating the new tab clears _activeDocument, so remember which document was in front.
	ModelViewer* const previousDocument = _activeDocument;

	// An automatic start does not hide a document that was opened on the command line or restored from the last session.
	bool documentOpen = false;
	for (const ModelViewer* viewer : std::as_const(_viewers))
		documentOpen = documentOpen || !viewer->currentFile().isEmpty();

	// The blank "Untitled" document that startup creates (it initialises OpenGL and keeps the splash screen honest) is only
	// a placeholder once the Start Page is the front door: close it, but only when it really is untouched and alone.
	if (automatic && !documentOpen && _viewers.size() == 1)
	{
		ModelViewer* blank = _viewers.first();
		const bool untouched = blank->currentFile().isEmpty() && blank->sceneGraph()
			&& blank->sceneGraph()->root()->children.isEmpty();
		if (untouched)
		{
			blank->setCloseApproved(true);
			blank->close();
		}
	}

	auto* page = new StartPageWidget(this);
	connect(page, &StartPageWidget::openModelRequested, this, &MainWindow::on_actionOpen_triggered);
	connect(page, &StartPageWidget::openFileRequested, this, &MainWindow::openRecentFilePath);
	connect(page, &StartPageWidget::openSampleRequested, this, [this](const QString& relativePath) {
		openFile(PathUtils::getDataDirectory() + QStringLiteral("/sample-models/") + relativePath);
	});
	connect(page, &StartPageWidget::tutorialRequested, this, &MainWindow::on_actionTutorial_triggered);
	connect(page, &StartPageWidget::lessonRequested, this, &MainWindow::showTutorial);
	connect(page, &StartPageWidget::shortcutsRequested, this, [this]() {
		on_actionQuick_Help_triggered();
		if (_helpDialog)
			_helpDialog->showShortcutsTab();
	});
	connect(page, &StartPageWidget::mouseControlsRequested, this, [this]() {
		on_actionQuick_Help_triggered();
		if (_helpDialog)
			_helpDialog->showMouseControlsTab();
	});

	QMdiSubWindow* window = _mdiArea->addSubWindow(page);
	window->setAttribute(Qt::WA_DeleteOnClose);
	// Closing the page changes what the window commands can do (nothing else refreshes them when no document is left).
	connect(window, &QObject::destroyed, this, [this]() {
		if (!_shuttingDown)
			QTimer::singleShot(0, this, &MainWindow::updateMenus);
	});
	window->setWindowTitle(tr("Start Page"));
	window->setWindowIcon(QIcon(QStringLiteral(":/icons/res/quick_help.png")));
	_startPageWindow = window; // set before showing: activation refreshes the menus
	window->showMaximized();

	// Tabs follow creation order, so move this one to the front.
	if (QTabBar* tabBar = _mdiArea->findChild<QTabBar*>())
	{
		const int last = tabBar->count() - 1;
		if (last > 0)
			tabBar->moveTab(last, 0);
	}

	if (automatic)
		WhatsNew::markShown();

	if (!(automatic && documentOpen))
	{
		_mdiArea->setActiveSubWindow(window);
		activateDocument(nullptr);
	}
	else if (previousDocument && _viewers.contains(previousDocument))
	{
		// showMaximized() above can make the new tab current; give the open document back its place.
		if (auto* documentWindow = qobject_cast<QMdiSubWindow*>(previousDocument->parentWidget()))
		{
			_mdiArea->setActiveSubWindow(documentWindow);
			activateDocument(previousDocument);
		}
	}
}

void MainWindow::on_actionQuick_Help_triggered()
{
	// Create as a member variable or use static to keep one instance
	if (!_helpDialog)
	{
		_helpDialog = new QuickHelpDialog(this);
		_helpDialog->setAttribute(Qt::WA_DeleteOnClose);
		_helpDialog->setModal(false);
		_helpDialog->setWindowModality(Qt::NonModal);
		connect(_helpDialog, &QObject::destroyed, []() {
			_helpDialog = nullptr; // Reset pointer when dialog is closed
			});
	}

	_helpDialog->show();
	_helpDialog->raise();
	_helpDialog->activateWindow();
}

void MainWindow::on_actionTutorial_triggered()
{
	showTutorial(0);
}

void MainWindow::on_actionUserGuide_triggered()
{
	// The guide of the UI language when it ships, else the English one (docs/guide next to the data folders; the source tree has the same layout).
	const QString guideDir = PathUtils::getDataDirectory() + "/docs/guide";
	const QString base = QStringLiteral("ModelViewer_Simulation_and_3D_Plotting_Guide");
	const QString language = LanguageManager::instance().currentLanguage().section(QLatin1Char('_'), 0, 0).toLower();
	QString path = guideDir + "/" + base + ".pdf";
	if (!language.isEmpty() && language != QLatin1String("en") && QFile::exists(guideDir + "/" + base + "_" + language + ".pdf"))
		path = guideDir + "/" + base + "_" + language + ".pdf";
	if (QFile::exists(path))
		QDesktopServices::openUrl(QUrl::fromLocalFile(path));
	else
		QMessageBox::warning(this, tr("Guide Not Found"),
			tr("The PDF guide was not found at:\n%1\n\nPlease ensure the documentation files are installed correctly.").arg(path));
}

void MainWindow::showTutorial(int lesson)
{
	QSettings settings(QCoreApplication::organizationName(), QCoreApplication::applicationName());

	// Check if user has saved a preference
	QString tutorialMode = settings.value("tutorial/displayMode", "ask").toString();

	if (tutorialMode == "ask")
	{
		// Ask user which method they prefer
		QMessageBox msgBox(this);
		msgBox.setWindowTitle(tr("Tutorial Display Method"));
		msgBox.setText(tr("How would you like to view the tutorial?"));
		msgBox.setInformativeText(tr("Choose between an integrated dialog or opening in your web browser."));
		msgBox.setIcon(QMessageBox::Question);

		QPushButton* dialogButton = msgBox.addButton(tr("Dialog Window"), QMessageBox::AcceptRole);
		QPushButton* browserButton = msgBox.addButton(tr("Web Browser"), QMessageBox::AcceptRole);
		msgBox.addButton(QMessageBox::Cancel);

		QCheckBox* rememberCheckbox = new QCheckBox(tr("Remember my choice"), &msgBox);
		msgBox.setCheckBox(rememberCheckbox);

		msgBox.exec();

		if (msgBox.clickedButton() == dialogButton)
		{
			tutorialMode = "dialog";
			if (rememberCheckbox->isChecked())
			{
				settings.setValue("tutorial/displayMode", "dialog");
				settings.setValue("checkTutorialLaunch", false);
			}
		}
		else if (msgBox.clickedButton() == browserButton)
		{
			tutorialMode = "browser";
			if (rememberCheckbox->isChecked())
			{
				settings.setValue("tutorial/displayMode", "browser");
				settings.setValue("checkTutorialLaunch", false);
			}
		}
		else
		{
			// User cancelled
			return;
		}
	}

	// Open tutorial based on chosen mode
	if (tutorialMode == "dialog")
	{
		TutorialDialog* tutorial = new TutorialDialog(this);
		tutorial->setAttribute(Qt::WA_DeleteOnClose);
		tutorial->show();
		if (lesson > 0)
			tutorial->showLesson(lesson);
	}
	else if (tutorialMode == "browser")
	{
		// The page of the UI language when it exists, else the English one.
		const QString tutorialDir = PathUtils::getDataDirectory() + "/data/tutorials";
		const QString fileName = lesson > 0 ? QString("lesson%1.html").arg(lesson, 2, 10, QChar('0')) : QStringLiteral("index.html");
		const QString language = LanguageManager::instance().currentLanguage().section(QLatin1Char('_'), 0, 0).toLower();
		QString tutorialPath = tutorialDir + "/" + fileName;
		if (!language.isEmpty() && language != QLatin1String("en") && QFile::exists(tutorialDir + "/" + language + "/" + fileName))
			tutorialPath = tutorialDir + "/" + language + "/" + fileName;
		QFile tutorialFile(tutorialPath);

		if (tutorialFile.exists())
		{
			QDesktopServices::openUrl(QUrl::fromLocalFile(tutorialPath));
		}
		else
		{
			QMessageBox::warning(this, tr("Tutorial Not Found"),
				tr("Tutorial file not found at:\n%1\n\n"
					"Please ensure the tutorial files are installed correctly.").arg(tutorialPath));
		}
	}
}

#include "LogViewer.h"
void MainWindow::on_actionView_Logs_triggered()
{
	// Create as a member variable or use static to keep one instance
	static LogViewer* logViewer = nullptr;
	if (!logViewer)
	{
		logViewer = new LogViewer(this);
		logViewer->setAttribute(Qt::WA_DeleteOnClose);
		connect(logViewer, &QObject::destroyed, []() {
			logViewer = nullptr; // Reset pointer when dialog is closed
			});
	}
	logViewer->show();
	logViewer->raise();
	logViewer->activateWindow();
}

void MainWindow::on_actionOpen_Logs_Folder_triggered()
{
	// Open the logs folder in the system file explorer
	QString logsPath = Logger::instance().getLogDirectory();
	if (QDir(logsPath).exists())
	{
		QDesktopServices::openUrl(QUrl::fromLocalFile(logsPath));
	}
	else
	{
		QMessageBox::warning(this, tr("Logs Folder Not Found"),
			tr("The logs folder could not be found at:\n%1\n\n"
				"Please ensure the application has permission to create and access the logs directory.").arg(logsPath));
	}
}

void MainWindow::on_actionShow_Console_triggered()
{
	// The console panel's own close button only hides it (see
	// ConsolePanel::closeEvent()) rather than destroying it, but the
	// Settings dialog's "Enable console" checkbox only re-applies when its
	// checked state actually *changes* from what was last saved - if the
	// user closed the panel that way, there was previously no way back
	// short of restarting the app. setConsoleEnabled(true) is the same
	// call Settings' Apply makes, so this also creates the panel on first
	// use and keeps the checkbox in sync next time Settings is opened.
	Logger::instance().setConsoleEnabled(true);

	// Settings' own checkbox persists under this separate key (read by
	// main.cpp at startup) rather than the "logging/consoleEnabled" key
	// setConsoleEnabled() above writes to - keep both in sync so the
	// checkbox reflects reality next time Settings is opened, and so the
	// console still auto-shows on the next launch.
	QSettings settings(QCoreApplication::organizationName(), QCoreApplication::applicationName());
	settings.setValue("enableConsoleCheckBox", true);
}

void MainWindow::on_actionAbout_triggered(bool /*checked*/)
{
	AboutDialog dlg(graphicsInfo(), this);
	dlg.exec();
}

void MainWindow::showEvent(QShowEvent* event)
{
	QWidget::showEvent(event);
	// After the first layout pass, so the splitter and the panels have their real sizes.
	if (!_workbenchInspectorWidthFitted)
		QTimer::singleShot(0, this, [this]() { fitWorkbenchInspectorWidth(); });

#if defined _WIN32 && QT_VERSION_MAJOR == 5
	QWinTaskbarButton* windowsTaskbarButton = new QWinTaskbarButton(this);    //Create the taskbar button which will show the progress
	windowsTaskbarButton->setWindow(windowHandle());    //Associate the taskbar button to the progress bar, assuming that the progress bar is its own window
	_windowsTaskbarProgress = windowsTaskbarButton->progress();
#endif

	if (_bFirstTime)
	{
		//std::vector<int> mod = { 5 };
		//_viewers[0]->getViewportWidget()->setDisplayList(mod);
		presentDocumentFullscreen(_viewers[0]);
		_viewers[0]->updateDisplayList();

		// Native Qt has no public API for a tabified dock-widget group's
		// icon size (unlike QTabWidget::setIconSize(), used for
		// _documentTabWidget/_propertiesTabWidget's own inner tabs below) -
		// the group's QTabBar is an internal widget QMainWindowLayout
		// creates lazily once the window is actually laid out/shown, but
		// it's still a real, findable child widget. 20x20 chosen to look
		// uniform against the other tab bars in this window (user-tuned),
		// vs. the style's smaller (commonly 16px) default this would
		// otherwise use. Excludes the other QTabBars already in this window's
		// tree (_documentTabWidget/_documentSecondaryTabWidget/
		// _propertiesTabWidget's own inner tabs, and _mdiArea's TabbedView
		// document-tab bar) so only the Document/Properties/Environment
		// group's tab bar is touched.
		const QSet<QTabBar*> otherTabBars = { _documentTabWidget->tabBar(), _documentSecondaryTabWidget->tabBar(),
			_propertiesTabWidget->tabBar(), _mdiArea->findChild<QTabBar*>() };
		for (QTabBar* bar : findChildren<QTabBar*>())
		{
			if (!otherTabBars.contains(bar))
				bar->setIconSize(QSize(20, 20));
		}

		// Document tabs (_mdiArea's own TabbedView tab bar, not touched by
		// the icon-size loop above) default to expanding to fill the whole
		// tab bar width - with only one or two documents open that stretches
		// each tab across a large chunk of the window instead of sizing to
		// its label/icon. setExpanding(false) is Qt's documented switch for
		// this (QTabBar::expanding). setAutoHide(false) is explicit
		// insurance against QTabBar's own default of hiding itself entirely
		// with fewer than 2 tabs - this app always wants the strip visible,
		// even for a single open document.
		if (QTabBar* mdiTabBar = _mdiArea->findChild<QTabBar*>())
		{
			mdiTabBar->setExpanding(false);
			mdiTabBar->setAutoHide(false);
		}

		// The Start Page that replaces the old startup popups (Quick Help and What's New) is opened by main() through
		// showStartPageIfDue(), before the splash screen closes.

		_bFirstTime = false;
	}
}

void MainWindow::closeEvent(QCloseEvent* event)
{
	// canExit() below can show one or more prompts (per-document unsaved-
	// changes checks, then the generic exit confirmation) - if this close
	// request arrived while the app wasn't the foreground window (notably
	// Windows' taskbar "Close all windows" on a grouped icon, which can
	// fire this even when some other application currently has focus),
	// those dialogs could otherwise appear behind other windows or not
	// visibly grab attention at all. Bring the window forward first so
	// whatever canExit() shows is actually seen.
	if (isMinimized())
	{
		showNormal();
	}
	raise();
	activateWindow();

#ifdef _WIN32
	// activateWindow() above calls SetForegroundWindow() internally, but
	// Windows' anti-focus-stealing heuristic silently ignores that when the
	// request comes from a process that didn't receive the most recent
	// input event - exactly this case, where the input (right-click +
	// "Close all windows") went to Explorer, not to this process. This is
	// the standard workaround: temporarily attaching this thread's input
	// queue to the current foreground window's thread borrows the
	// exemption Windows normally reserves for whichever process the user
	// just interacted with, letting SetForegroundWindow() actually take
	// effect instead of being a silent no-op.
	HWND hwnd = reinterpret_cast<HWND>(winId());
	HWND foregroundWnd = GetForegroundWindow();
	if (foregroundWnd && foregroundWnd != hwnd)
	{
		DWORD foregroundThreadId = GetWindowThreadProcessId(foregroundWnd, nullptr);
		DWORD currentThreadId = GetCurrentThreadId();
		if (foregroundThreadId != 0 && foregroundThreadId != currentThreadId)
		{
			AttachThreadInput(foregroundThreadId, currentThreadId, TRUE);
			SetForegroundWindow(hwnd);
			AttachThreadInput(foregroundThreadId, currentThreadId, FALSE);
		}
		else
		{
			SetForegroundWindow(hwnd);
		}

		// The AttachThreadInput exemption above doesn't reliably survive
		// every path into this handler (observed: still just flashes the
		// taskbar button - Windows' documented fallback when
		// SetForegroundWindow() is silently denied - rather than actually
		// raising the window, with ConsolePanel now also present as a
		// second top-level window in the same taskbar group). Minimizing
		// and immediately restoring is one of the few cases Windows grants
		// foreground activation unconditionally, regardless of the
		// anti-focus-stealing lock, so fall back to it if the window still
		// isn't foreground.
		if (GetForegroundWindow() != hwnd)
		{
			ShowWindow(hwnd, SW_MINIMIZE);
			ShowWindow(hwnd, SW_RESTORE);
		}
	}
#endif

	if (canExit())
	{
		writeSettings();
		event->accept();
		qApp->exit();		
	}
	else
	{
		event->ignore();
	}	
}

void MainWindow::dragEnterEvent(QDragEnterEvent* event)
{
	if (event->mimeData()->hasUrls())
	{
		event->acceptProposedAction();
	}
}

void MainWindow::dropEvent(QDropEvent* event)
{
	QStringList supportedExtensions = ModelViewerApplication::supportedImportExtensions();
	QApplication::setOverrideCursor(Qt::WaitCursor);
	foreach(const QUrl & url, event->mimeData()->urls())
	{
		QString fileName = url.toLocalFile();
		ModelViewer::setLastOpenedDir(QFileInfo(fileName).path()); // store path for next time
		QFileInfo fi(fileName);
		QString extn = fi.suffix();
		if (!supportedExtensions[0].contains(extn, Qt::CaseInsensitive)
			&& extn != "mvf" && !isSupportedResultFile(fileName))
		{
			QMessageBox::critical(this, tr("Error"), url.toString() + tr("\nUnsupported file format: ") + extn);
		}
		else
		{
			openFile(fileName);
		}
	}
	QApplication::restoreOverrideCursor();
}

void MainWindow::on_actionNew_triggered()
{
	ModelViewer* viewer = new ModelViewer(nullptr);
	viewer->setAttribute(Qt::WA_DeleteOnClose);
	viewer->setSessionNumber(++_viewerCount);
	QMdiSubWindow* subWindow = createDocumentSubWindow(viewer);
	qDebug() << "MainWindow: created document via New -"
	         << "viewer=" << (void*)viewer << "subWindow=" << (void*)subWindow
	         << "title=" << viewer->windowTitle();
	viewer->showMaximized();
	// Matches presentDocumentFullscreen()'s eager activateDocument() call
	// (used by every other document-creation path - Open, the startup
	// document) instead of relying solely on QMdiArea's own
	// subWindowActivated signal to establish _activeDocument.
	activateDocument(viewer);
	//std::vector<int> mod = { 5 };
	//viewer->getViewportWidget()->setDisplayList(mod);
	viewer->updateDisplayList();
}

void MainWindow::presentDocumentFullscreen(ModelViewer* viewer)
{
	viewer->showMaximized();
	// The very first startup document can be visibly current before
	// QMdiArea has emitted any subWindowActivated signal that would
	// otherwise drive _activeDocument. Establish it eagerly here so
	// commands that depend on activeMdiChild() (for example Shift+Recent-
	// file import) target the already-visible document even before the
	// first user focus transition.
	activateDocument(viewer);
}

void MainWindow::on_actionOpen_triggered()
{
	QFileDialog fileDialog(this, tr("Open Model File"), ModelViewer::getLastOpenedDir());
	fileDialog.setFileMode(QFileDialog::ExistingFile);	
	QStringList supportedExtensions = ModelViewerApplication::supportedImportExtensions();
	supportedExtensions[0].insert(supportedExtensions[0].lastIndexOf(')'), " *.mvf");
	// Simulation results (.vtu/.vtk, ...): part of "All Supported Files" and offered as their own filter. They open
	// in a new document like any other file (ModelViewer::loadFile() routes them).
	QString resultGlobs;
	for (const QString& extension : supportedResultExtensions())
		resultGlobs += QStringLiteral(" *.") + extension;
	supportedExtensions[0].insert(supportedExtensions[0].lastIndexOf(')'), resultGlobs);
	supportedExtensions.append(tr("Simulation Results (%1)").arg(resultGlobs.trimmed()));
	QStringList nativeFilter = { "ModelViewer Files (*.mvf)" };
	supportedExtensions.append(nativeFilter);
	fileDialog.setNameFilters(supportedExtensions);
	fileDialog.selectNameFilter(ModelViewer::getLastSelectedFilter());
	QString fileName;
	if (fileDialog.exec())
	{
        fileName = fileDialog.selectedFiles().at(0);
		ModelViewer::setLastSelectedFilter(fileDialog.selectedNameFilter());
	}

	if (!fileName.isEmpty())
	{
		QApplication::setOverrideCursor(Qt::WaitCursor);
		openFile(fileName);
		QApplication::restoreOverrideCursor();
		MainWindow::mainWindow()->activateWindow();
		QApplication::alert(MainWindow::mainWindow());
	}
}

bool MainWindow::openFile(const QString& fileName)
{
	if (QMdiSubWindow* existing = findMdiChild(fileName))
	{
		_mdiArea->setActiveSubWindow(existing);
		// Defensive, mirroring updateWindowMenu()'s equivalent call: keeps
		// _activeDocument in sync even if setActiveSubWindow() doesn't
		// re-emit subWindowActivated for an already-active subwindow.
		if (ModelViewer* child = qobject_cast<ModelViewer*>(existing->widget()))
			activateDocument(child);
		return true;
	}
	const bool succeeded = loadFile(fileName);

	return succeeded;
}

void MainWindow::cancelFileLoading()
{
	if (activeMdiChild())
	{
		ViewportWidget* viewportWidget = activeMdiChild()->getViewportWidget();
		if (viewportWidget)
			viewportWidget->cancelAssImpModelLoading();
	}
}

void MainWindow::closeSubWindow()
{
	// close() runs ModelViewer::closeEvent() (unsaved-changes save prompt)
	// and, if accepted, WA_DeleteOnClose schedules its deletion - the
	// destroyed-signal handler in createDocumentSubWindow() removes it from
	// _viewers; its QMdiSubWindow auto-deletes along with it.
	if (ModelViewer* viewer = activeMdiChild())
		viewer->close();
	else if (_startPageWindow && _mdiArea->activeSubWindow() == _startPageWindow)
		_startPageWindow->close(); // the Start Page is a closable tab too
}

void MainWindow::closeAllSubWindows()
{
	// One review for all documents; a Cancel (or a failed save) stops the whole Close All.
	bool promptShown = false;
	if (!reviewUnsavedDocuments(false, promptShown))
		return;
	// Snapshot first - closing each viewer mutates _viewers via the
	// destroyed-signal handler in createDocumentSubWindow().
	const QList<ModelViewer*> viewers = _viewers;
	for (ModelViewer* viewer : viewers)
	{
		viewer->setCloseApproved(true);   // already asked: closeEvent() must not ask again
		viewer->close();
	}
}

bool MainWindow::loadFile(const QString& fileName)
{
	ModelViewer* child = createMdiChild();
	presentDocumentFullscreen(child);
	const bool succeeded = child->loadFile(fileName);
	if (!succeeded)
		child->close();
	else
	{
		child->setWindowTitle(QFileInfo(fileName).fileName());
		child->setCurrentFile(fileName);
		child->setDocumentModified(false);
		MainWindow::prependToRecentFiles(fileName);
		updateMenus();
	}
	return succeeded;
}

void MainWindow::on_actionImport_triggered()
{
	if (activeMdiChild())
	{
		activeMdiChild()->importModel();
		updateMenus();
	}

}

void MainWindow::on_actionExport_triggered()
{
	if (activeMdiChild())
		activeMdiChild()->exportModel();
}

void MainWindow::on_actionSave_triggered()
{
	if (activeMdiChild())
		activeMdiChild()->save();
}

void MainWindow::on_actionSave_As_triggered()
{
	if (activeMdiChild())
		activeMdiChild()->saveAs();
}

#include "SettingsDialog.h"
void MainWindow::on_actionSettings_triggered()
{
	SettingsDialog* settingsDialog = new SettingsDialog(this);
	settingsDialog->setAttribute(Qt::WA_DeleteOnClose);
	settingsDialog->setMaxMSAASamples(ModelViewerApplication::supportedMSAASamples());
	settingsDialog->setMaxAnisotropy(ModelViewerApplication::supportedAnisotropicFilteringLevel());	
	settingsDialog->setModal(true);
	settingsDialog->show();

	connect(settingsDialog, &SettingsDialog::settingsChanged, this, [this, settingsDialog]() {
		{
			// The recent-files count may have changed: rewrite the list now, so a lowered count drops the surplus entries
			// from the registry instead of only hiding them (the write clears the stored array first).
			QSettings recentSettings(QCoreApplication::organizationName(), QCoreApplication::applicationName());
			const QStringList kept = readRecentFiles(recentSettings);
			if (!kept.isEmpty())
				writeRecentFiles(kept, recentSettings);
			updateRecentFileActions(); // menu and Start Page
		}
		if (!_viewers.empty())
		{
			int anIsoVals[] = {1, 2, 4, 8, 16};
			int idx = settingsDialog->renderingAnisotropyIndex();
			if (idx < 0 || idx >= static_cast<int>(sizeof(anIsoVals) / sizeof(anIsoVals[0])))
				idx = 0;
			for (ModelViewer* viewer : _viewers)
			{
				ViewportWidget* vp = viewer ? viewer->getViewportWidget() : nullptr;
				if (!vp) continue;

				const ViewportWidget::CameraPose pose = vp->saveCameraPose();

				vp->setAnisotropicFilteringLevel(anIsoVals[idx]);
				vp->setShowCenterAxisOverride(settingsDialog->displayShowCenterTrihedron());
				vp->setShowCornerAxisOverride(settingsDialog->displayShowCornerTrihedron());
				vp->setShowViewCubeOverride(settingsDialog->displayShowViewCube());
				vp->setCornerAxisPosition(static_cast<CornerAxisPosition>(settingsDialog->displayCornerTrihedronPosition()));
				if (vp->getSelectionManager())
					vp->getSelectionManager()->setHoverHighlightMode(settingsDialog->displayHoverHighlightMode());
				vp->setPerspFOV(settingsDialog->displayFieldOfView());
				if (vp->getViewToolbar())
					vp->getViewToolbar()->setFeatureEdgeModesVisible(settingsDialog->displayShowWireframe());
				vp->setDebugOverlayAvailability(
					settingsDialog->displayShowBoundingBox(),
					settingsDialog->displayShowVertexNormals(),
					settingsDialog->displayShowFaceNormals());
				vp->loadBgColorSettings();
				vp->loadNavigationSettings();
				vp->loadRenderSettings();
				vp->loadTextOverlaySettings();
				vp->loadSectionCappingSettings();

				vp->restoreCameraPose(pose);

				// Navigation Tree font size - a plain Qt widget font, not a
				// TextRenderer concern like the overlay text scale above, so
				// it's applied directly here rather than through a
				// ViewportWidget "load...Settings()" method.
				if (SceneTreeWidget* tree = viewer->getTreeModel())
				{
					QFont treeFont = tree->font();
					treeFont.setPointSize(settingsDialog->generalNavigationTreeFontSize());
					tree->setFont(treeFont);
				}
			}
		}
		// Re-read QSettings now that they have been committed (OK / Apply).
		updateMenus();
		});

	// Live toggle: update the Tools menu immediately when the checkbox is
	// flipped, without waiting for OK/Apply (which is when QSettings is written).
	// The bool is passed directly so we don't have to re-read QSettings.
	connect(settingsDialog, &SettingsDialog::textureDebugPanelVisibilityChanged,
	        this, [this](bool enabled) {
		const bool hasMdiChild = (activeMdiChild() != nullptr);
		ui->actionVisualizationSeparator->setVisible(enabled && hasMdiChild);
		ui->actionTextureDebugger->setVisible(enabled && hasMdiChild);
		ToolsToolbar::setTextureDebuggerVisibleEverywhere(enabled);
	});

	connect(settingsDialog, &SettingsDialog::clearCachesRequested, this, [this]() {
		for (ModelViewer* viewer : _viewers)
		{
			ViewportWidget* vp = viewer ? viewer->getViewportWidget() : nullptr;
			if (!vp)
				continue;
			// Each MDI document owns its own GL context; the cache-clearing
			// glDeleteTextures calls require that context current.
			vp->makeCurrent();
			vp->clearTextureCache();
			vp->doneCurrent();
		}
	});
}

void MainWindow::on_actionTile_Horizontally_triggered()
{
	_mdiArea->tileSubWindows();
	if (_mdiArea->subWindowList().isEmpty())
		return;

	QPoint position(0, 0);
	foreach(QMdiSubWindow * window, _mdiArea->subWindowList())
	{
		QRect rect(0, 0, _mdiArea->width() / _mdiArea->subWindowList().count(), _mdiArea->height());
		window->setGeometry(rect);
		window->move(position);
		position.setX(position.x() + window->width());
	}
}

void MainWindow::on_actionTile_Vertically_triggered()
{
	_mdiArea->tileSubWindows();
	if (_mdiArea->subWindowList().isEmpty())
		return;

	QPoint position(0, 0);
	foreach(QMdiSubWindow * window, _mdiArea->subWindowList())
	{
		QRect rect(0, 0, _mdiArea->width(), _mdiArea->height() / _mdiArea->subWindowList().count());
		window->setGeometry(rect);
		window->move(position);
		position.setY(position.y() + window->height());
	}
}

void MainWindow::on_actionTile_triggered()
{
	_mdiArea->tileSubWindows();
}

void MainWindow::on_actionCascade_triggered()
{
	_mdiArea->cascadeSubWindows();
}

MainWindow* MainWindow::mainWindow()
{
	if (_mainWindow == nullptr)
		_mainWindow = new MainWindow();
	return _mainWindow;
}

void MainWindow::updateMenus()
{
    updateViewMenus();
	bool hasMdiChild = (activeMdiChild() != nullptr);
	ui->actionSave->setVisible(hasMdiChild);
	ui->actionSave_As->setVisible(hasMdiChild);
	if (hasMdiChild)
	{
		// Save is available for every document with content, modified or not (the `*` and the close prompt say when saving is necessary; Save
		// itself does nothing when there is nothing to write), so a view-only session can be saved on purpose.
		const bool hasContent = !activeMdiChild()->getViewportWidget()->getMeshStore().empty();
		ui->actionSave->setEnabled(hasContent);
		ui->actionSave_As->setEnabled(hasContent);
	}
#ifndef QT_NO_CLIPBOARD
	//pasteAct->setEnabled(hasMdiChild);
#endif
	ui->actionImport->setVisible(hasMdiChild);
	ui->actionExport->setVisible(hasMdiChild);
	// Window-scoped state (Close, the Window menu) follows the active MDI window, which may be the Start Page; document-scoped
	// state follows the active document.
	const bool startPageActive = _startPageWindow && _mdiArea->activeSubWindow() == _startPageWindow;
	ui->actionClose->setEnabled(hasMdiChild || startPageActive);
	ui->actionFileClose->setVisible(hasMdiChild || startPageActive);
	const int documentCount = _viewers.count();
	ui->actionClose_All->setVisible(hasMdiChild && documentCount > 1);

	ui->menuWindows->menuAction()->setVisible(hasMdiChild || startPageActive);

	// The Visualization menu is always visible - Ray Tracing is a
	// permanent, non-debug entry; only the Texture Debugger action (and
	// its separator) stay gated behind the Settings debug flag.
	ui->actionRayTracing->setEnabled(hasMdiChild);
	ui->actionAdd3DPlot->setEnabled(hasMdiChild);
	ui->actionMeasure->setEnabled(hasMdiChild);
	// Also requires at least one mesh loaded (short-circuits before
	// dereferencing activeMdiChild() when hasMdiChild is false) - both
	// dialogs have nothing to list/filter against an empty scene. Re-
	// evaluated live on every import/delete too (see the per-SceneGraph
	// structureChanged connect in rebindSharedPanelsTo()), not just at
	// these document-lifecycle points.
	const bool hasMeshesForFilters = hasMdiChild && !activeMdiChild()->getViewportWidget()->getMeshStore().empty();
	ui->actionFilterByMaterial->setEnabled(hasMeshesForFilters);
	ui->actionFilterByColor->setEnabled(hasMeshesForFilters);
	ui->actionFilterByBoundingBox->setEnabled(hasMeshesForFilters);
	// Also requires an active selection (short-circuits before dereferencing
	// activeMdiChild() when hasMdiChild is false) - saving an empty
	// selection set is meaningless, and this is re-evaluated live on every
	// selection change too (see the per-viewport selectionChanged connect
	// in rebindSharedPanelsTo(), not just at these document-lifecycle points).
	ui->actionSaveSelectionSet->setEnabled(hasMdiChild && activeMdiChild()->hasSelection());
	// Not gated on hasSelection, unlike actionSaveSelectionSet above - an
	// empty selection is a meaningful part of a scene state, not "nothing to
	// save."
	ui->actionSaveSceneState->setEnabled(hasMdiChild);
	ui->actionAnnotate->setEnabled(hasMdiChild);
	ui->actionExportReport->setEnabled(hasMdiChild);
	ui->actionPrint->setEnabled(hasMeshesForFilters);
	ui->actionPublishSheets->setEnabled(hasMeshesForFilters);
	ui->actionExport3DPdf->setEnabled(hasMeshesForFilters);   // needs an open document that has geometry (kept live by the structureChanged sync)
	ui->actionBatchRenderViews->setEnabled(hasMdiChild);
	ui->actionMassProperties->setEnabled(hasMdiChild);
	ui->actionSurfaceAnalysis->setEnabled(hasMdiChild);
	ui->actionShrinkWrap->setEnabled(hasMdiChild);
	ui->actionSubdivideSurface->setEnabled(hasMdiChild);
	ui->actionReconstructSurface->setEnabled(hasMdiChild);
	ui->actionRepairMesh->setEnabled(hasMdiChild);
	ui->actionFillHoles->setEnabled(hasMdiChild);
	ui->actionOpenSimulationResult->setEnabled(hasMdiChild);
	ui->actionGenerateUVs->setEnabled(hasMdiChild);
	ui->actionPurgeRedundantNodes->setEnabled(hasMdiChild);
	{
		QSettings s(QCoreApplication::organizationName(), QCoreApplication::applicationName());
		const bool debugEnabled = s.value("showTextureDebugPanelCheckBox", false).toBool();
		ui->actionVisualizationSeparator->setVisible(debugEnabled && hasMdiChild);
		ui->actionTextureDebugger->setVisible(debugEnabled && hasMdiChild);
		ToolsToolbar::setTextureDebuggerVisibleEverywhere(debugEnabled);
	}
	ui->actionTile->setEnabled(hasMdiChild);
	ui->actionTile_Horizontally->setEnabled(hasMdiChild);
	ui->actionTile_Vertically->setEnabled(hasMdiChild);
	ui->actionCascade->setEnabled(hasMdiChild);
	// Next/Previous walk every tab, the Start Page included.
	const bool severalWindows = (hasMdiChild || startPageActive) && _mdiArea->subWindowList().count() > 1;
	ui->actionNext->setVisible(severalWindows);
	ui->actionPrevious->setVisible(severalWindows);

#ifndef QT_NO_CLIPBOARD
	//bool hasSelection = (activeMdiChild() && activeMdiChild()->textCursor().hasSelection());
	//cutAct->setEnabled(hasSelection);
	//copyAct->setEnabled(hasSelection);
#endif

	ui->actionUndo->setVisible(hasMdiChild);
	ui->actionRedo->setVisible(hasMdiChild);
	if (hasMdiChild)
	{
		ui->actionUndo->setEnabled(activeMdiChild()->hasUndo());
		ui->actionRedo->setEnabled(activeMdiChild()->hasRedo());
	}
	// Undo/Redo actions
	ui->actionUndo->setVisible(hasMdiChild);
	ui->actionRedo->setVisible(hasMdiChild);

	if (hasMdiChild && activeMdiChild()->getUndoStack())
	{
		QUndoStack* stack = activeMdiChild()->getUndoStack();

		// Update with descriptive text
		if (stack->canUndo())
			ui->actionUndo->setText(tr("&Undo %1").arg(stack->undoText()));
		else
			ui->actionUndo->setText(tr("&Undo"));

		if (stack->canRedo())
			ui->actionRedo->setText(tr("&Redo %1").arg(stack->redoText()));
		else
			ui->actionRedo->setText(tr("&Redo"));

		ui->actionUndo->setEnabled(stack->canUndo());
		ui->actionRedo->setEnabled(stack->canRedo());
	}
	else
	{
		ui->actionUndo->setText(tr("&Undo"));
		ui->actionRedo->setText(tr("&Redo"));
		ui->actionUndo->setEnabled(false);
		ui->actionRedo->setEnabled(false);
	}
}

void MainWindow::updateWindowMenu()
{
	ui->menuWindows->clear();
	ui->menuWindows->addAction(ui->actionClose);
	ui->menuWindows->addAction(ui->actionClose_All);
	ui->menuWindows->addSeparator();
	ui->menuWindows->addAction(ui->actionCascade);
	ui->menuWindows->addAction(ui->actionTile);
	ui->menuWindows->addAction(ui->actionTile_Horizontally);
	ui->menuWindows->addAction(ui->actionTile_Vertically);
	ui->menuWindows->addSeparator();
	ui->menuWindows->addAction(ui->actionNext);
	ui->menuWindows->addAction(ui->actionPrevious);

	if (!_viewers.isEmpty() || _startPageWindow)
		ui->menuWindows->addSeparator();

	if (_startPageWindow)
	{
		QMdiSubWindow* startPage = _startPageWindow;
		QAction* action = ui->menuWindows->addAction(tr("Start Page"), startPage, [this, startPage]() {
			_mdiArea->setActiveSubWindow(startPage);
		});
		action->setCheckable(true);
		action->setChecked(_mdiArea->activeSubWindow() == startPage);
	}

	for (ModelViewer* child : std::as_const(_viewers))
	{
		auto* subWindow = qobject_cast<QMdiSubWindow*>(child->parentWidget());
		if (!subWindow)
		{
			// Diagnostic for the "tab present, document gone from the Window
			// menu" bug (2026-08-10) - _viewers still references this
			// ModelViewer, but its parentWidget() no longer resolves to a
			// QMdiSubWindow, so it's silently skipped here without ever
			// being removed from _viewers. Logging the actual parent type
			// pins down whether this is a real reparent/detach or something
			// else (e.g. a mid-destruction qobject_cast quirk).
			qWarning() << "MainWindow::updateWindowMenu - skipping tracked document with non-QMdiSubWindow parent:"
			           << "viewer=" << (void*)child << "title=" << child->windowTitle()
			           << "currentFile=" << child->currentFile()
			           << "parentWidget=" << (child->parentWidget() ? child->parentWidget()->metaObject()->className() : "null");
			continue;
		}

		const QString text = child->currentFile().isEmpty() ? child->windowTitle() : QFileInfo(child->currentFile()).fileName();
		QAction* action = ui->menuWindows->addAction(text, subWindow, [this, subWindow, child]() {
			_mdiArea->setActiveSubWindow(subWindow);
			// Defensive, mirroring openFile()'s equivalent call: keeps
			// _activeDocument in sync even if setActiveSubWindow() doesn't
			// re-emit subWindowActivated for an already-active subwindow.
			activateDocument(child);
			});
		action->setCheckable(true);
		action->setChecked(child == activeMdiChild());
	}
}

ModelViewer* MainWindow::activeMdiChild() const
{
	return _activeDocument;
}

QMdiSubWindow* MainWindow::findMdiChild(const QString& fileName) const
{
	for (QMdiSubWindow* window : _mdiArea->subWindowList())
	{
		if (auto* child = qobject_cast<ModelViewer*>(window->widget()))
			if (child->currentFile() == fileName)
				return window;
	}
	return nullptr;
}

void MainWindow::activateDocumentForClose(ModelViewer* viewer)
{
	// The question and any Save As / overwrite prompt of this document are parented to it: show it first.
	if (auto* sub = qobject_cast<QMdiSubWindow*>(viewer->parentWidget()))
		_mdiArea->setActiveSubWindow(sub);
	activateDocument(viewer);
}

bool MainWindow::reviewUnsavedDocuments(bool exiting, bool& promptShown)
{
	promptShown = false;
	const QList<ModelViewer*> viewers = _viewers;

	// A running analysis computation keeps its document open (cancel is requested; close again once it has unwound).
	for (ModelViewer* viewer : viewers)
	{
		if (viewer->cancelAnalysisIfBusy())
		{
			activateDocumentForClose(viewer);
			showStatusMessage(tr("A computation is still running in \"%1\". It is being cancelled: close again when it has finished.")
				.arg(viewer->documentBaseTitle()), 10000);
			return false;
		}
	}

	// Documents with something to save, in tab order (_viewers is in creation order).
	QList<ModelViewer*> unsaved;
	for (ModelViewer* viewer : viewers)
	{
		const bool modified = viewer->refreshModifiedForClose();
		if (modified || viewer->unsavedMaterialCount() > 0)
			unsaved.append(viewer);
	}
	if (unsaved.isEmpty())
		return true;

	// One document: the plain question, naming it.
	if (unsaved.size() == 1)
	{
		promptShown = true;
		activateDocumentForClose(unsaved.first());
		return unsaved.first()->confirmClose();
	}

	QList<UnsavedDocumentInfo> infos;
	for (ModelViewer* viewer : std::as_const(unsaved))
		infos.append(viewer->unsavedDocumentInfo());
	promptShown = true;
	UnsavedChangesDialog dialog(infos, exiting, this);
	dialog.exec();
	if (dialog.result() == UnsavedChangesDialog::Result::Cancel)
		return false;
	if (dialog.result() == UnsavedChangesDialog::Result::DontSave)
		return true;

	// Save the ticked documents one by one. Nothing is closed or discarded until all of them are saved: a cancelled save or a
	// failure leaves every document open (the ones already saved stay saved).
	const QList<int> rows = dialog.checkedRows();
	bool skipped = false;
	int done = 0;
	for (int row : rows)
	{
		ModelViewer* viewer = unsaved.at(row);
		++done;
		activateDocumentForClose(viewer);
		showStatusMessage(tr("Saving %1 of %2: %3").arg(done).arg(rows.size()).arg(viewer->documentBaseTitle()), 0);
		for (;;)
		{
			bool ok = true;
			if (viewer->unsavedMaterialCount() > 0)
				ok = viewer->saveMaterialsQuietly();   // a failure was reported by that call
			if (ok && viewer->refreshModifiedForClose())
				ok = viewer->save();
			if (ok)
				break;
			if (!viewer->lastSaveFailed())
				return false;   // cancelled by the user (Save As, overwrite or options prompt), or the materials could not be saved

			QMessageBox box(QMessageBox::Warning, tr("Save changes"),
				tr("Could not save \"%1\".").arg(viewer->documentBaseTitle()), QMessageBox::NoButton, this);
			box.setInformativeText(tr("If you skip it, the other documents are still saved, but the application stays open."));
			QPushButton* retry = box.addButton(tr("Retry"), QMessageBox::AcceptRole);
			QPushButton* skip = box.addButton(tr("Skip this document"), QMessageBox::ActionRole);
			box.addButton(QMessageBox::Cancel);
			box.setDefaultButton(retry);
			box.exec();
			if (box.clickedButton() == retry)
				continue;
			if (box.clickedButton() == skip)
			{
				skipped = true;
				break;
			}
			return false;
		}
	}
	if (skipped)
		showStatusMessage(tr("Some documents were not saved, so they stay open."), 10000);
	else
		showStatusMessage(QString(), 1);
	return !skipped;
}

bool MainWindow::canExit()
{
	// Query the documents FIRST, before the generic "are you sure?"
	// confirmation below. Windows applies a much shorter non-responsive
	// timeout to a bulk/grouped close than to a single window's X button,
	// and it silently force-terminates the process once that timeout
	// elapses - so the data-safety questions must come first, and the common
	// case (nothing unsaved) must respond immediately with no dialog at all.
	// All documents are reviewed together (one question for one document, one
	// review dialog for several) instead of one question per document.
	bool promptShown = false;
	if (!reviewUnsavedDocuments(true, promptShown))
		return false;  // Exit cancelled - don't close application

	// A review question has just been answered with Save or Don't Save: that was the explicit exit decision, no second question.
	// Otherwise the optional "are you sure?" - a genuinely low-stakes question, as every document is clean.
	QSettings settings(QCoreApplication::organizationName(), QCoreApplication::applicationName());
	bool confirmOnExit = settings.value("checkConfirmExit", true).toBool();
	if (confirmOnExit && !promptShown)
	{
		QMessageBox::StandardButton reply = QMessageBox::question(
			this,
			tr("Confirm Exit"),
			tr("Are you sure you want to exit the application?"),
			QMessageBox::Yes | QMessageBox::No
		);
		if (reply != QMessageBox::Yes)
		{
			return false; // User chose not to exit
		}
	}

	// The exit is final: only now do the documents drop their unsaved materials from the shared library.
	for (ModelViewer* child : std::as_const(_viewers))
		child->finalizeClose();
	return true;
}

bool MainWindow::hasRecentFiles()
{
	QSettings settings(QCoreApplication::organizationName(), QCoreApplication::applicationName());
	const int count = settings.beginReadArray(recentFilesKey());
	settings.endArray();
	return count > 0;
}

void MainWindow::prependToRecentFiles(const QString& fileName)
{
	QSettings settings(QCoreApplication::organizationName(), QCoreApplication::applicationName());

	const QStringList oldRecentFiles = readRecentFiles(settings);
	QStringList recentFiles{ recentFilePath(fileName) };
	for (const QString& file : oldRecentFiles)
	{
		if (recentFileKey(file) != recentFileKey(fileName))
			recentFiles.append(file);
	}
	if (oldRecentFiles != recentFiles)
		writeRecentFiles(recentFiles, settings);

	setRecentFilesVisible(!recentFiles.isEmpty());
}

void MainWindow::setRecentFilesVisible(bool visible)
{
	recentFileSubMenuAct->setVisible(visible);
	recentFileSeparator->setVisible(visible);
}

void MainWindow::updateRecentFileActions()
{
	QSettings settings(QCoreApplication::organizationName(), QCoreApplication::applicationName());

	const QStringList recentFiles = readRecentFiles(settings);
	const int count = qMin(recentFilesLimit(settings), recentFiles.size());

	int i = 0;
	for (; i < count; ++i)
	{
		const QString filePath = recentFiles.at(i);
		const QString fileName = QFileInfo(filePath).fileName();

		QAction* act = recentFileActs[i];
		act->setText(tr("&%1 %2").arg(i + 1).arg(fileName));
		act->setData(filePath);
		act->setStatusTip(tr("%1 -> Shift-click to import into active document").arg(QDir::toNativeSeparators(filePath)));
		act->setToolTip(tr("Click to open • Shift-click to import into active window"));
		act->setVisible(true);
	}

	for (; i < MaxRecentFiles; ++i)
		recentFileActs[i]->setVisible(false);

	if (recentFileClearSeparator)
		recentFileClearSeparator->setVisible(count > 0);
	if (recentFileClearAct)
		recentFileClearAct->setVisible(count > 0);

	// The Start Page lists the same files; keep it in step (a removed or cleared entry must not stay clickable).
	if (_startPageWindow)
		if (auto* page = qobject_cast<StartPageWidget*>(_startPageWindow->widget()))
			page->refreshRecentFiles();
}

void MainWindow::clearRecentFiles()
{
	QSettings settings(QCoreApplication::organizationName(), QCoreApplication::applicationName());
	settings.remove(recentFilesKey());
	setRecentFilesVisible(false);
	updateRecentFileActions();
}

void MainWindow::removeFromRecentFiles(const QString& fileName)
{
    QSettings settings(QCoreApplication::organizationName(), QCoreApplication::applicationName());
    QStringList recentFiles = readRecentFiles(settings);
    recentFiles.erase(std::remove_if(recentFiles.begin(), recentFiles.end(),
        [&fileName](const QString& file) { return recentFileKey(file) == recentFileKey(fileName); }), recentFiles.end());
    writeRecentFiles(recentFiles, settings);
    setRecentFilesVisible(!recentFiles.isEmpty());
}

void MainWindow::openRecentFile()
{
	QAction* action = qobject_cast<QAction*>(sender());
	if (!action)
		return;

	openRecentFilePath(action->data().toString());
}

void MainWindow::openRecentFilePath(const QString& filePath)
{
	if (filePath.isEmpty())
		return;

	if (!QFile::exists(filePath))
	{
		QMessageBox::StandardButton reply = QMessageBox::question(
			this,
			tr("File Not Found"),
			tr("The file '%1' no longer exists. Would you like to remove it from the recent files?")
			.arg(filePath),
			QMessageBox::Yes | QMessageBox::No
		);

		if (reply == QMessageBox::Yes)
		{
			removeFromRecentFiles(filePath);
			updateRecentFileActions();
		}
		return;
	}

	const bool shiftPressed =
		QApplication::keyboardModifiers() & Qt::ShiftModifier;

	QApplication::setOverrideCursor(Qt::WaitCursor);

	if (shiftPressed && activeMdiChild())
	{
		// SHIFT -> Import into active document
		activeMdiChild()->loadFile(filePath);
	}
	else
	{
		// Default -> Open as new document
		openFile(filePath);
	}

	QApplication::restoreOverrideCursor();
	activateWindow();
	QApplication::alert(this);
}

