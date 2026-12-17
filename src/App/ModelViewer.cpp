#include "FloatingPanelDialog.h"
#include "ImportDiagnostics.h"
#include "Logger.h"
#include <QElapsedTimer>
#include "AddMeasurementCommand.h"
#include "AddAnnotationCommand.h"
#include "MeasurementVisibilityCommand.h"
#include "AnnotationVisibilityCommand.h"
#include "AssImpModelLoader.h"
#include "CaptureCameraCommand.h"
#include "CaptureVariantCommand.h"
#include "DeleteMeasurementCommand.h"
#include "DeleteAnnotationCommand.h"
#include "AnnotationTextCommand.h"
#include "SetDefaultVariantCommand.h"
#include "CutCommand.h"
#include "DeleteMeshCommand.h"
#include "MetadataDeleteCommand.h"
#include "DuplicateCommand.h"
#include "SplitByConnectivityCommand.h"
#include "MergeByAdjacencyCommand.h"
#include "GroupMeshesCommand.h"
#include "PurgeRedundantNodesCommand.h"
#include "ShrinkWrapCommand.h"
#include "ExplodedViewPanel.h"
#include "PasteCommand.h"
#include "RenameMeshCommand.h"
#include "RenameNodeCommand.h"
#include "ViewportWidget.h"
#include "PhaseLog.h"
#include "MeasurementDialog.h"
#include "AnnotationDialog.h"
#include "ShrinkWrapDialog.h"
#include "SurfaceAnalysisDialog.h"
#include "MassPropertiesDialog.h"
#include "RecordedDrawingJson.h"
#include "MeshInfoDialog.h"
#include "ReportExportDialog.h"
#include "BatchRenderViewsDialog.h"
#include "SubdivisionDialog.h"
#include "ReconstructSurfaceDialog.h"
#include "SimulationLegendWidget.h"
#include "SimulationTimelineWidget.h"
#include "RepairMeshDialog.h"
#include "FillHolesDialog.h"
#include "UVGenerationDialog.h"
#include "LanguageManager.h"
#include "MainWindow.h"
#include "MaterialPreviewWidget.h"
#include "MeshProperties.h"
#include "ModelViewer.h"
#include "ToolsToolbar.h"
#include "LengthUnits.h"
#include "ImportUnitsDialog.h"
#include "ModelViewerApplication.h"
#include "MvfDocument.h"
#include "MvfFormat.h"
#include "MvfMeshPreparationWorker.h"
#include "MvfSceneBuilder.h"
#include "SceneTreeWidget.h"
#include "ObjectTransformPanel.h"
#include "MaterialPropertiesPanel.h"
#include "MaterialLibraryWidget.h"
#include "PathUtils.h"
#include "SelectionCommand.h"
#include "TransformCommand.h"
#include "RenderableMesh.h"
#include "VisibilityCommand.h"
#include "MaterialGrouping.h"
#include "MeshColorUtils.h"
#include "FilterByMaterialDialog.h"
#include "FilterByColorDialog.h"
#include "FilterByBoundingBoxDialog.h"
#include "SaveSelectionSetCommand.h"
#include "DeleteSelectionSetCommand.h"
#include "SaveSceneStateCommand.h"
#include "DeleteSceneStateCommand.h"
#include <assimp/Importer.hpp>
#include <algorithm>
#include <functional>
#include <numeric>
#include <unordered_map>
#include <unordered_set>
#include <QApplication>
#include <QCheckBox>
#include <QColorDialog>
#include <QDataStream>
#include <QDir>
#include <QFileInfo>
#include <QMutex>
#include <QMutexLocker>
#include <QTemporaryDir>
#include <QEventLoop>
#include <QFile>
#include <QDesktopServices>
#include <QFileDialog>
#include <QUrl>
#include <QSaveFile>
#include <QLineEdit>
#include <QMdiSubWindow>
#include <QActionGroup>
#include <QMenu>
#include <QAbstractButton>
#include <QMessageBox>
#include <QPushButton>
#include <QPainter>
#include <QPropertyAnimation>
#include <QEasingCurve>
#include <QCursor>
#include <QProxyStyle>
#include <QSignalBlocker>
#include <QThread>
#include <QTimer>
#include <QScopeGuard>
#include <QJsonDocument>
#include <QJsonObject>
#include <QToolButton>
#include <QToolTip>
#include <QStyleOptionButton>
#include <QHBoxLayout>
#include <QVBoxLayout>
#include <QTabBar>
#include <QTabWidget>
#include <QScrollArea>
#include <QtMath>
#include <cmath>
#include <limits>

// Width of the nav panel's narrowed/collapsed strip - just enough for
// _navCollapseButton itself, matching its own locked 14px width plus the
// overlay wrapper's own 6px margins (see ViewportWidget::attachOverlayPanel()).
// Shared by updateNavigationOverlayGeometry() (the actual geometry target),
// tryHideNavigation() (the hide animation's end value), and
// trackPointerForNavigation() (the hover-sensitive proximity threshold) so
// the three can't drift apart from each other.
static constexpr int kNavigationCollapsedWidth = 26;

QString ModelViewer::_lastOpenedDir;
QString ModelViewer::_lastSelectedFilter;
QList<ClipboardEntry> ModelViewer::s_clipboard;
QPointer<ModelViewer> ModelViewer::s_clipboardSourceViewer;
quint64                ModelViewer::s_clipboardGeneration = 0;

namespace
{
QMatrix4x4 buildWorldRotationDeltaMatrix(const QVector3D& rotation)
{
	QMatrix4x4 matrix;
	matrix.setToIdentity();
	matrix.rotate(rotation.x(), QVector3D(1.0f, 0.0f, 0.0f));
	matrix.rotate(rotation.y(), QVector3D(0.0f, 1.0f, 0.0f));
	matrix.rotate(rotation.z(), QVector3D(0.0f, 0.0f, 1.0f));
	return matrix;
}

QVector3D canonicalizeEulerFromRotationMatrix(const QMatrix4x4& rotationOnly)
{
	auto normalizeDegrees180 = [](float degrees) {
		float normalized = std::fmod(degrees + 180.0f, 360.0f);
		if (normalized < 0.0f)
			normalized += 360.0f;
		normalized -= 180.0f;
		if (std::abs(normalized) < 1.0e-4f)
			return 0.0f;
		if (std::abs(normalized - 180.0f) < 1.0e-4f || std::abs(normalized + 180.0f) < 1.0e-4f)
			return 180.0f;
		return normalized;
	};
	auto canonicalizeEuler = [&](const QVector3D& euler) {
		const QVector3D primary(
			normalizeDegrees180(euler.x()),
			normalizeDegrees180(euler.y()),
			normalizeDegrees180(euler.z()));
		const QVector3D alternate(
			normalizeDegrees180(euler.x() + 180.0f),
			normalizeDegrees180(180.0f - euler.y()),
			normalizeDegrees180(euler.z() + 180.0f));
		const float primaryScore = std::abs(primary.x()) + std::abs(primary.y()) + std::abs(primary.z());
		const float alternateScore = std::abs(alternate.x()) + std::abs(alternate.y()) + std::abs(alternate.z());
		return (alternateScore + 1.0e-4f < primaryScore) ? alternate : primary;
	};

	const float m00 = rotationOnly(0, 0);
	const float m01 = rotationOnly(0, 1);
	const float m02 = rotationOnly(0, 2);
	const float m10 = rotationOnly(1, 0);
	const float m11 = rotationOnly(1, 1);
	const float m12 = rotationOnly(1, 2);
	const float m22 = rotationOnly(2, 2);
	const float yRadians = std::asin(std::clamp(m02, -1.0f, 1.0f));
	const float cosY = std::cos(yRadians);

	float xRadians = 0.0f;
	float zRadians = 0.0f;
	if (std::abs(cosY) > 1.0e-6f)
	{
		xRadians = std::atan2(-m12, m22);
		zRadians = std::atan2(-m01, m00);
	}
	else
	{
		xRadians = std::atan2(m10, m11);
		zRadians = 0.0f;
	}

	return canonicalizeEuler(QVector3D(
		qRadiansToDegrees(xRadians),
		qRadiansToDegrees(yRadians),
		qRadiansToDegrees(zRadians)));
}

QVector3D computeSelectionCog(ViewportWidget* widget, const std::vector<int>& ids)
{
	QVector3D center(0.0f, 0.0f, 0.0f);
	int count = 0;
	for (int id : ids)
	{
		SceneMesh* mesh = widget ? widget->getMeshByIndex(id) : nullptr;
		if (!mesh)
			continue;

		center += mesh->getStableTransformCenter();
		++count;
	}

	if (count > 0)
		center /= static_cast<float>(count);

	return center;
}
}

ModelViewer::ModelViewer(QWidget* parent) : QWidget(parent)
{
	setAttribute(Qt::WA_DeleteOnClose);

	_documentSaved = false;
	setDocumentModified(false);
	_runningFirstTime = true;

	_textureDirOpenedFirstTime = true;

	setupUi(this);

	// Scene graph — owns the node hierarchy mirroring the loaded aiScene tree.
	_sceneGraph = new SceneGraph(this);

	// Initialize undo stack
	_undoStack = new QUndoStack(this);
	QSettings settings(QCoreApplication::organizationName(), QCoreApplication::applicationName());
	int maxUndo = settings.value("spinBoxUndoLimit", 50).toInt(); // Keep last 50 operations as default
	_undoStack->setUndoLimit(maxUndo);

	// Settings -> General -> Navigation Tree Font Size - seeded once here
	// (MainWindow's SettingsDialog::settingsChanged handler re-applies this
	// live to every already-open document's tree, same as the other
	// per-document Settings values it pushes).
	if (treeWidgetModel)
	{
		QFont treeFont = treeWidgetModel->font();
		treeFont.setPointSize(settings.value("spinBoxNavigationTreeFontSize", treeFont.pointSize()).toInt());
		treeWidgetModel->setFont(treeFont);
	}

	// Seed the default HDRI/LDRI skybox indices from the configured Settings presets
	// (if any). Presets are matched by folder name rather than index, since the
	// scanned folder list (and therefore index order) can change if presets are
	// added/removed.
	{
		const QString envmapRoot = PathUtils::getDataDirectory() + "/textures/envmap/skyboxes";

		const QString hdriPresetName = settings.value("comboBoxDefaultSkyboxHDRI", QString()).toString();
		if (!hdriPresetName.isEmpty())
		{
			QDir hdriDir(envmapRoot + "/HDRI");
			const int idx = hdriDir.entryList(QDir::Dirs | QDir::NoDotAndDotDot).indexOf(hdriPresetName);
			if (idx >= 0)
				_skyBoxHDRIIndex = idx;
		}

		const QString ldriPresetName = settings.value("comboBoxDefaultSkyboxLDRI", QString()).toString();
		if (!ldriPresetName.isEmpty())
		{
			QDir ldriDir(envmapRoot + "/LDRI");
			const int idx = ldriDir.entryList(QDir::Dirs | QDir::NoDotAndDotDot).indexOf(ldriPresetName);
			if (idx >= 0)
				_skyBoxLDRIIndex = idx;
		}
	}

	// Detect when undo becomes unavailable
	connect(_undoStack, &QUndoStack::canUndoChanged,
		this, [this](bool canUndo) {
			if (_lastCanUndo && !canUndo)  // Transition: true -> false
			{
				MainWindow::showStatusMessage(tr("Nothing to undo"), 2000);
			}
			_lastCanUndo = canUndo;
		});

	// Detect when redo becomes unavailable  
	connect(_undoStack, &QUndoStack::canRedoChanged,
		this, [this](bool canRedo) {
			if (_lastCanRedo && !canRedo)  // Transition: true -> false
			{
				MainWindow::showStatusMessage(tr("Nothing to redo"), 2000);
			}
			_lastCanRedo = canRedo;
		});

	setupUndoStackMonitoring();

	setAttribute(Qt::WA_DeleteOnClose);
		
	int values[] = { 0, 2, 4, 8, 16, 32 };
	int samples = values[std::clamp(settings.value("msaaComboBox", 2).toInt(), 0, 5)]; // default 4x, see ModelViewerApplication.cpp
	bool vsyncEnabled = settings.value("vsyncCheckBox", true).toBool();

	QSurfaceFormat format;
	format.setVersion(4, 5); // OpenGL version 4.5
	format.setProfile(QSurfaceFormat::CoreProfile);
	format.setDepthBufferSize(24);
	format.setStencilBufferSize(8);
	format.setAlphaBufferSize(0); // see ModelViewerApplication.cpp for why (Wayland compositor bleed-through)
	format.setSwapInterval(vsyncEnabled ? 1 : 0);
	format.setStereo(true);
	format.setSwapBehavior(QSurfaceFormat::DoubleBuffer);
	format.setRenderableType(QSurfaceFormat::OpenGL);
	format.setSamples(samples); // Set MSAA samples
	if (qEnvironmentVariableIntValue("MODELVIEWER_GL_DEBUG") != 0)
		format.setOption(QSurfaceFormat::DebugContext);   // OpenGL debug messages go to the log (see ViewportWidget::initializeGL)
	_viewportWidget = new ViewportWidget(this, "viewportWidget");
	// Plot3D / Simulation colours are display overlays, not vertex data; the path tracer asks for them when it builds a scene.
	_viewportWidget->setPathTracerColorProvider([this]() {
		QHash<QUuid, std::vector<float>> colors = simulationBakedColors();
		colors.insert(plot3DBakedColors());
		return colors;
	});
    connect(_viewportWidget, &ViewportWidget::toolCommandRequested, this, &ModelViewer::executeToolCommand);
    connect(_viewportWidget, &ViewportWidget::selectionChanged, this, &ModelViewer::updateMeshTools, Qt::QueuedConnection);
    connect(&LanguageManager::instance(), &LanguageManager::languageChanged, this, &ModelViewer::updateMeshTools, Qt::QueuedConnection);
	_viewportWidget->setAttribute(Qt::WA_DeleteOnClose);
	_viewportWidget->setFormat(format);
	_viewportWidget->setMouseTracking(true);
	// Put the GL widget inside the frame
	QVBoxLayout* flayout = new QVBoxLayout(glFrame);
	flayout->setContentsMargins(0, 0, 0, 0);
	flayout->addWidget(_viewportWidget, 1);

	connect(_viewportWidget, &ViewportWidget::singleSelectionDone, this, &ModelViewer::setListRow);
	connect(_viewportWidget, &ViewportWidget::sweepSelectionDone, this, &ModelViewer::setListRows);
	connect(_viewportWidget, &ViewportWidget::eyedropperMaterialSampled, this, &ModelViewer::onEyedropperMaterialSampled);
	connect(_viewportWidget, &ViewportWidget::eyedropperStrokeFinished, this, &ModelViewer::applyEyedropperStroke);
	connect(_viewportWidget, &ViewportWidget::meshRecycleStateChanged, this, [this](const QUuid&, bool inRecycleBin) {
		auto refreshPlotAndSimulationPanels = [this]() {
			refreshPlot3DAxes();
			emit plot3DSessionsChanged(false);
			emit simulationSessionChanged(false);
		};
		if (inRecycleBin)
		{
			refreshPlotAndSimulationPanels();
			return;
		}
		// DeleteMeshCommand restores the runtime mesh first, then restores its UUID into SceneGraph. Refreshing
		// synchronously here sees the mesh but still sees its old visibility snapshot, hides the shared Plot3D axes,
		// and leaves them hidden until the user toggles the checkbox. Run after the complete undo transaction instead.
		QTimer::singleShot(0, this, refreshPlotAndSimulationPanels);
	});
	connect(_viewportWidget, &ViewportWidget::meshAboutToBeDeleted, this, [this](SceneMesh* mesh) {
		if (!mesh)
			return;
		const QUuid uuid = mesh->uuid();
		// Controllers own GPU-side overlays keyed by mesh UUID.  A mesh can be
		// in the recycle bin while Undo is possible, so draw-time visibility is
		// handled in ViewportWidget; this final-destruction hook releases the
		// retained controller data once the mesh cannot return.
		_viewportWidget->clearSimulationGlyphs(uuid);
		_viewportWidget->clearSimulationTensorGlyphs(uuid);
		_viewportWidget->clearSimulationVolume(uuid);
		_viewportWidget->clearSimulationSlices(uuid);
		_viewportWidget->clearSimulationStreamlines(uuid);
		_viewportWidget->setPlot3DSectionProbeEnabled(uuid, false);
		if (_pathlineAnimation.mesh == uuid)
			endPathlineAnimation(false); // the mesh is going away: nothing on it to restore
		for (auto it = _plot3DSessions.begin(); it != _plot3DSessions.end(); ++it)
		{
			if (it->meshUuid != uuid)
				continue;
			const bool wasActive = _activePlot3DMesh == uuid;
			_plot3DSessions.erase(it);
			if (wasActive)
			{
				_activePlot3DMesh = _plot3DSessions.isEmpty() ? QUuid() : _plot3DSessions.front().meshUuid;
				if (_activePlot3DMesh.isNull()) _viewportWidget->clearPlot3DAxisLayout();
				else activatePlot3DSession(_activePlot3DMesh);
			}
			emit plot3DSessionsChanged(false);
			break;
		}
	});
	connect(_viewportWidget, &ViewportWidget::zoomAndPanSet, this, [this]() {
		if (_treeRebuildPending)
			rebuildTreeFromCurrentState();
	});

	treeWidgetModel->setSceneGraph(_sceneGraph);
	treeWidgetModel->setViewportWidget(_viewportWidget);

	// SceneTreeWidget::rebuild() only enqueues work and starts a batching
	// timer (see processRebuildBatch()) - topLevelItemCount() is still 0
	// (or stale) immediately after calling it, so the search box/label
	// enabled-state toggle has to wait for the tree to actually finish
	// populating, not run right after rebuild() returns.
	//
	// setEnabled(), not setVisible(): hiding/showing this row changed how
	// much space it occupies in modelNavigationWidget's layout, which showed
	// up as the panel's own reveal width looking different (a visible jump)
	// between an empty document and one with a loaded model. Staying visible
	// but grayed out when there's nothing to search keeps the panel's layout
	// identical either way - only its usability changes.
	connect(treeWidgetModel, &SceneTreeWidget::rebuildComplete, this, [this]() {
		// The rebuild kept the checkbox states the old tree had when it started; a visibility change made since (a tool hiding its input
		// meshes right after updateDisplayList(), for instance) is in _visibleMeshUuids only.
		if (_syncTreeVisibilityAfterRebuild)
		{
			_syncTreeVisibilityAfterRebuild = false;
			syncTreeVisibilityFromModel();
		}
		const bool hasItems = treeWidgetModel->topLevelItemCount() > 0;
		label_23->setEnabled(hasItems);
		searchBox->setEnabled(hasItems);
	});

	// rebuild() only enqueues work and starts a batching timer - the actual
	// selection restore happens later, in finalizeRebuild(), entirely under
	// blockSignals(true) (so selectionUpdated/handleTreeWidgetSelectionChanged
	// never fire for it - only rebuildComplete() does, once signals are
	// unblocked again). Calling updateMeshTools() synchronously right after
	// treeWidgetModel->rebuild() returns (as rebuildTreeFromCurrentState()
	// used to) would see the tree still empty/mid-reconstruction and disable
	// every mesh tool regardless of the selection about to be restored.
	connect(treeWidgetModel, &SceneTreeWidget::rebuildComplete, this, &ModelViewer::updateMeshTools);

	// Exploded View Panel — created inside ViewportWidget; wire SceneGraph + selection clearing here.
	{
		ExplodedViewPanel* evPanel = _viewportWidget->getExplodedViewPanel();
		evPanel->setSceneGraph(_sceneGraph);
		connect(evPanel, &ExplodedViewPanel::selectionClearRequested,
		        this,    &ModelViewer::deselectAll);
	}

	// Texture Debug Panel — created once per viewer, shown on demand via
	// Visualization → Texture Debugger (visible only when the setting is enabled).
	{
		_textureDebugPanel = new TextureDebugPanel(this);
		_textureDebugPanel->setViewportWidget(_viewportWidget);
		_textureDebugPanel->setModelViewer(this);

		connect(_viewportWidget,          &ViewportWidget::selectionChanged,
		        _textureDebugPanel, &TextureDebugPanel::onSelectionChanged);
		connect(_viewportWidget,          &ViewportWidget::textureReadbackReady,
		        _textureDebugPanel, &TextureDebugPanel::onTextureReadbackReady);
		connect(_textureDebugPanel, &TextureDebugPanel::requestPBRMode,
		        this, [this]() { onRenderingModeSelected("PBR"); });
		// Keep the Tools-tab button highlighted while the panel is open, like the other tool dialogs.
		_viewportWidget->getToolsToolbar()->trackToolWindow(QStringLiteral("texture_debug"), _textureDebugPanel);
	}

	connect(_sceneGraph, &SceneGraph::structureChanged,
	        this, &ModelViewer::validateCutClipboard);
	connect(_sceneGraph, &SceneGraph::structureChanged,
	        this, &ModelViewer::validateVariantData);
	connect(_sceneGraph, &SceneGraph::structureChanged,
	        this, &ModelViewer::validateAnimationData);
	connect(_sceneGraph, &SceneGraph::structureChanged,
	        this, &ModelViewer::validateCameraData);
	connect(_sceneGraph, &SceneGraph::structureChanged,
	        this, &ModelViewer::validateLightData);
	connect(_sceneGraph, &SceneGraph::structureChanged, this, [this]() {
		refreshPlot3DAxes();
		emit plot3DSessionsChanged(false);
	});
	treeWidgetModel->installEventFilter(this);
	treeWidgetModel->viewport()->installEventFilter(this);

	// NOT setContextMenuPolicy(Qt::CustomContextMenu) here - that would silently override
	// SceneTreeWidget's own constructor, which deliberately sets Qt::DefaultContextMenu so its
	// contextMenuEvent() override gets a chance to hit-test each request first (forwarding a
	// right-click on the transparent overlay background to the viewport's own context menu
	// instead of raising the tree's - see that override's doc comment). With CustomContextMenu
	// policy, QWidget::event() emits customContextMenuRequested() directly for EVERY right-click
	// regardless of position, before that override - or this connection - ever runs.
	connect(treeWidgetModel, &SceneTreeWidget::customContextMenuRequested, this, &ModelViewer::showContextMenu);

	// Rename via tree widget's internal delegate handling
	connect(treeWidgetModel, &SceneTreeWidget::meshRenamed,
	        this, &ModelViewer::handleTreeWidgetMeshRenamed);
	connect(treeWidgetModel, &SceneTreeWidget::nodeRenamed,
	        this, &ModelViewer::handleTreeWidgetNodeRenamed);

	_viewerStatePollTimer = new QTimer(this);
	_viewerStatePollTimer->setInterval(1000);
	connect(_viewerStatePollTimer, &QTimer::timeout, this, [this] { checkViewerStateDirty(); });
	_viewerStatePollTimer->start();

	QTimer* searchTimer = new QTimer(this);
	searchTimer->setSingleShot(true);
	searchTimer->setInterval(500);

	connect(searchBox, &QLineEdit::textEdited, this, [searchTimer](const QString&) {
		searchTimer->start();
		});

	connect(searchTimer, &QTimer::timeout, this, [this]() {
		treeWidgetModel->filterItems(searchBox->text());

		// Visual feedback if no match
		bool anySelected = treeWidgetModel->hasMeshSelection();
		searchBox->setStyleSheet((anySelected || searchBox->text().isEmpty()) ? "" : "QLineEdit { border: 2px solid red; }");
		});

	connect(treeWidgetModel, &SceneTreeWidget::selectionUpdated,
	        this, &ModelViewer::handleTreeWidgetSelectionChanged);

	connect(treeWidgetModel, &SceneTreeWidget::meshVisibilityChanged,
	        this, &ModelViewer::handleTreeWidgetVisibilityChanged);

	// Delete/Ctrl+Shift+I/E/A/P/R used to be registered here as one QShortcut
	// per document. Even after scoping them to
	// Qt::WidgetWithChildrenShortcut, multiple simultaneously-open documents
	// still reported them as ambiguous (unlike the ViewToolbar Home
	// shortcut's parent/child inversion, which that context fix genuinely
	// resolved). Moved to single MainWindow-owned instances dispatching via
	// activeMdiChild() instead - see MainWindow's constructor - which
	// sidesteps the whole class of bug by construction: with only one
	// instance total, there is nothing for it to be ambiguous with
	// regardless of how many documents are open or how they're arranged.

	// predefinedMaterialsPanel/objectTransformPanel/tabWidgetVizAttribs/
	// visualizationEnvironmentPanel are MainWindow's single shared instances
	// now (used to be built per-document by Ui_ModelViewer::setupUi()) -
	// their signal wiring and rebind-to-this-document calls live in
	// MainWindow's constructor/rebindSharedPanelsTo() instead of here.
	predefinedMaterialsPanel = MainWindow::mainWindow()->materialPropertiesPanel();
	objectTransformPanel = MainWindow::mainWindow()->objectTransformPanel();
	tabWidgetVizAttribs = MainWindow::mainWindow()->propertiesTabWidget();
	visualizationEnvironmentPanel = MainWindow::mainWindow()->visualizationEnvironmentPanel();

	connectPlot3DViewportSignals(); // Plot3D text notes: placed / moved / edit / delete (any document, with or without a Simulation result)

	// Connect ViewToolbar rendering mode selection
	connect(_viewportWidget->getViewToolbar(), &ViewToolbar::renderingModeSelected,
		this, &ModelViewer::requestRenderingMode);

	connect(_viewportWidget->getViewToolbar(), &ViewToolbar::selectionFilterRequested,
		this, [this](const QString& filter) {
			_viewportWidget->setLassoToolArmed(false);
			if (filter == QStringLiteral("material")) filterSelectionByMaterial();
			else if (filter == QStringLiteral("color")) filterSelectionByColor();
			else if (filter == QStringLiteral("boundingBox")) filterSelectionByBoundingBox();
		});
	const auto refreshSelectionFilters = [this] {
		_viewportWidget->getViewToolbar()->setSelectionFiltersEnabled(!_viewportWidget->getMeshStore().empty());
	};
	connect(_sceneGraph, &SceneGraph::structureChanged, this, refreshSelectionFilters);
	refreshSelectionFilters();

	// Connect ViewToolbar navigation selection
	connect(_viewportWidget->getViewToolbar(), &ViewToolbar::rotateViewRequested,
		_viewportWidget, [this]() { _viewportWidget->setRotationActive(true); });

	connect(_viewportWidget->getViewToolbar(), &ViewToolbar::panViewRequested,
		_viewportWidget, [this]() { _viewportWidget->setPanningActive(true); });

	connect(_viewportWidget->getViewToolbar(), &ViewToolbar::zoomViewRequested,
		_viewportWidget, [this]() { _viewportWidget->setZoomingActive(true); });

	modelNavigationWidget->setProperty("transparentOverlaySurface", true);
	label_23->setProperty("transparentOverlayText", true);
	labelMeshCount->setProperty("transparentOverlayText", true);
	attachNavigationOverlay();

	_hasPBRAlbedoTex = false;	
	_hasPBRMetallicTex = false;
	_hasPBRRoughnessTex = false;
	_hasPBRAOTex = false;
	_hasPBROpacTex = false;
	_hasPBRNormalTex = false;
	_hasPBRHeightTex = false;
	_heightPBRTexScale = 0.02f;

	_progressiveLoadingEnabled = QSettings(QCoreApplication::organizationName(), QCoreApplication::applicationName()).value("checkProgressiveLoading", true).toBool();
	_animateProgressiveFitEnabled = QSettings(QCoreApplication::organizationName(), QCoreApplication::applicationName()).value("checkAnimateProgressiveFit", true).toBool();

	updateControls();

	connect(&LanguageManager::instance(), &LanguageManager::languageChanged, this, [this]() {
		// uic's retranslateUi() also re-applies the .ui file's own windowTitle ("Session 1", in the new language), which
		// would overwrite this document's real title with a wrong one. Derive the title again instead: the file name for a
		// document that has one, otherwise "Session N" with this document's own number in the new language.
		retranslateUi(this);
		refreshDocumentTitle();
		retranslateUI();  // if needed
		});
}

ModelViewer::~ModelViewer()
{
	if (_undoStack)
	{
		disconnect(_undoStack, nullptr, nullptr, nullptr);  // Prevent callbacks
		_undoStack->clear();
	}
	if (_viewportWidget)
	{
		delete _viewportWidget;
	}
}

void ModelViewer::retranslateUI()
{
	// Dynamically created	
	retranslateSimulation();
	// The in-viewer colour legend of the active 3D plot ("<plot> - Value", its tooltip) is built from tr() when it is refreshed,
	// so it has to be refreshed again for the new language, exactly as the Simulation legend is just above.
	refreshPlot3DLegend();
}

void ModelViewer::close()
{
	// QMdiSubWindow's documented auto-close cascade only reliably runs
	// top-down (closing the subwindow closes its embedded widget) - closing
	// the embedded widget directly does not reliably tear down the
	// QMdiSubWindow/tab itself, leaving an empty tab behind. Redirecting to
	// the subwindow's own close() fixes that at the source.
	if (QMdiSubWindow* subWin = qobject_cast<QMdiSubWindow*>(parentWidget()))
	{
		subWin->close(); // Closes the MDI tab/subwindow container
	}
	else
	{
		// Not yet parented to a QMdiSubWindow (or no longer is) - fall back
		// to the real QWidget::close(). Plain this->close() here would
		// recurse into THIS function forever: ModelViewer::close() isn't
		// virtual and isn't overriding anything (QWidget::close() isn't
		// virtual either), so declaring it just hides the base class name -
		// this->close() would resolve back to ModelViewer::close(), not
		// QWidget::close(), without the explicit qualification below.
		QWidget::close();
	}
}

void ModelViewer::deselectAll()
{
	treeWidgetModel->clearMeshSelection();
	resetTransformationValues();
	handleTreeWidgetSelectionChanged();
}

void ModelViewer::deselectAllWithUndo()
{
	// Only push a command if there is something to deselect, so that
	// pressing Esc on an already-empty selection does not pollute the undo stack.
	if (hasSelection())
		setSelectionWithUndo(QSet<int>{});
}

void ModelViewer::setListRow(int index)
{
	if (index == -1)
	{
		// Viewport empty-space click (or toggle-deselect): clear selection with undo.
		// Guard against empty undo entries when nothing is selected.
		if (hasSelection())
			setSelectionWithUndo(QSet<int>{});
		return;
	}

	std::vector<SceneMesh*> meshes = _viewportWidget->getMeshStore();
	SceneMesh* mesh = meshes.at(index);

	// Build new selection set
	QSet<int> newSelection;
	std::vector<int> currentIDs = getSelectedIDs();
	newSelection = QSet<int>(currentIDs.begin(), currentIDs.end());

	if (mesh->isSelected())
	{
		// Toggle off
		newSelection.remove(index);
	}
	else
	{		
		newSelection.insert(index);
	}

	// Apply selection with undo support
	setSelectionWithUndo(newSelection);

	// Update transformation panel if needed
	if (tabWidgetVizAttribs->currentIndex() == 1)
	{
		if (newSelection.size() == 1)
			updateTransformationValues();
		else
			resetTransformationValues();
	}
}

void ModelViewer::setListRows(QList<int> indices)
{
	// Build selection set from indices
	QSet<int> newSelection;
	for (int index : indices)
		newSelection.insert(index);

	// An empty result is meaningful for Replace and Subtract gestures: it
	// clears the previous selection. Avoid pushing an undo command only when
	// the authoritative tree selection already matches the gesture result.
	const std::vector<int> currentIds = getSelectedIDs();
	const QSet<int> currentSelection(currentIds.cbegin(), currentIds.cend());
	if (newSelection == currentSelection)
		return;

	// Apply selection with undo support
	setSelectionWithUndo(newSelection);
}

void ModelViewer::setTransformation()
{
	if (!checkForActiveSelection())
		return;

	QApplication::setOverrideCursor(Qt::WaitCursor);

	// Get transformation values from panel
	QVector3D translate = objectTransformPanel->getTranslation();
	QVector3D rotate = objectTransformPanel->getRotation();
	QVector3D scale = objectTransformPanel->getScale();

	// Get UUIDs of selected meshes
	QVector<QUuid> uuids;
	std::vector<int> ids = getSelectedIDs();
	for (int id : ids)
	{
		QUuid uuid = _viewportWidget->getUuidByIndex(id);
		if (!uuid.isNull())
			uuids.append(uuid);
	}

	if (ids.size() > 1)
	{
		QMap<QUuid, TransformState> oldStates;
		QMap<QUuid, TransformState> newStates;
		const QVector3D pivot = computeSelectionCog(_viewportWidget, ids);
		const QMatrix4x4 rotationDelta = buildWorldRotationDeltaMatrix(rotate);
		const bool hasTranslationDelta = translate.lengthSquared() > 1.0e-8f;
		const bool hasRotationDelta = rotate.lengthSquared() > 1.0e-8f;
		const bool hasScaleDelta =
			std::abs(scale.x() - 1.0f) > 1.0e-8f ||
			std::abs(scale.y() - 1.0f) > 1.0e-8f ||
			std::abs(scale.z() - 1.0f) > 1.0e-8f;

		for (int id : ids)
		{
			SceneMesh* mesh = _viewportWidget->getMeshByIndex(id);
			if (!mesh)
				continue;

			const QUuid uuid = _viewportWidget->getUuidByIndex(id);
			if (uuid.isNull())
				continue;

			const QVector3D startTranslation = mesh->getTranslation();
			const QVector3D startRotation = mesh->getRotation();
			const QVector3D startScale = mesh->getScaling();
			const QQuaternion startQuat = mesh->getRotationQuaternion();
			oldStates.insert(uuid, TransformState(startTranslation, startRotation, startScale, startQuat));

			QVector3D newTranslation = startTranslation;
			QVector3D newScale = QVector3D(
				startScale.x() * scale.x(),
				startScale.y() * scale.y(),
				startScale.z() * scale.z());
			QQuaternion newQuat = startQuat;
			QVector3D displayRotation = startRotation;

			QVector3D offset = startTranslation - pivot;
			if (hasScaleDelta)
			{
				offset = QVector3D(offset.x() * scale.x(), offset.y() * scale.y(), offset.z() * scale.z());
			}
			if (hasRotationDelta)
			{
				const QQuaternion deltaQuat =
					QQuaternion::fromRotationMatrix(rotationDelta.toGenericMatrix<3, 3>()).normalized();
				offset = rotationDelta.map(offset);
				newQuat = (deltaQuat * startQuat).normalized();
				QMatrix4x4 displayRotationMatrix;
				displayRotationMatrix.setToIdentity();
				displayRotationMatrix.rotate(newQuat);
				displayRotation = canonicalizeEulerFromRotationMatrix(displayRotationMatrix);
			}
			newTranslation = pivot + offset + translate;

			newStates.insert(uuid, TransformState(newTranslation, displayRotation, newScale, newQuat));
		}

		if (!oldStates.isEmpty() && (hasTranslationDelta || hasRotationDelta || hasScaleDelta))
		{
			_undoStack->push(new TransformCommand(
				this, _viewportWidget, oldStates, newStates, tr("Transform Selection"), false));
		}

		objectTransformPanel->setTranslationValues(QVector3D(0.0f, 0.0f, 0.0f));
		objectTransformPanel->setRotationValues(QVector3D(0.0f, 0.0f, 0.0f));
		objectTransformPanel->setScaleValues(QVector3D(1.0f, 1.0f, 1.0f));
		_viewportWidget->update();
		QApplication::restoreOverrideCursor();
		return;
	}

	// Create and push transform command
	// redo() will be called automatically and will apply the transformation
	_undoStack->push(new TransformCommand(
		this, _viewportWidget, uuids, translate, rotate, scale
	));

	// Update UI (transformation already applied by command's redo())
	_viewportWidget->update();

	QApplication::restoreOverrideCursor();
}

void ModelViewer::resetTransformation()
{
	if (!checkForActiveSelection())
		return;

	QApplication::setOverrideCursor(Qt::WaitCursor);

	// Get UUIDs of selected meshes
	QVector<QUuid> uuids;
	std::vector<int> ids = getSelectedIDs();
	for (int id : ids)
	{
		QUuid uuid = _viewportWidget->getUuidByIndex(id);
		if (!uuid.isNull())
			uuids.append(uuid);
	}

	// Reset is transformation to identity values
	QVector3D identity_trans(0, 0, 0);
	QVector3D identity_rot(0, 0, 0);
	QVector3D identity_scale(1, 1, 1);

	// Create and push transform command with identity values
	_undoStack->push(new TransformCommand(
		this, _viewportWidget, uuids,
		identity_trans, identity_rot, identity_scale,
		tr("Reset Transform")  // Different text for reset
	));

	// Reset panel values
	objectTransformPanel->resetAllValues();

	// Update UI
	_viewportWidget->update();

	QApplication::restoreOverrideCursor();
}

void ModelViewer::syncLightPositionUiToScene()
{
	if (!_viewportWidget || !visualizationEnvironmentPanel)
		return;

	float range = _viewportWidget->getBoundingSphere().getRadius() * 4.0f;
	float offset = _viewportWidget->getFloorSize() * 1.25f;
	_viewportWidget->logLightState("syncLightPositionUiToScene: before");
	visualizationEnvironmentPanel->updateLightPositionRanges(range, offset);
	_viewportWidget->logLightState("syncLightPositionUiToScene: after");
}

void ModelViewer::updateTransformationValues()
{
	try
	{
		QList<QUuid> selected = treeWidgetModel->selectedMeshUuids();
		if (!selected.isEmpty())
		{
			if (selected.size() > 1)
			{
				objectTransformPanel->setTranslationValues(QVector3D(0.0f, 0.0f, 0.0f));
				objectTransformPanel->setRotationValues(QVector3D(0.0f, 0.0f, 0.0f));
				objectTransformPanel->setScaleValues(QVector3D(1.0f, 1.0f, 1.0f));
				return;
			}

			SceneMesh* mesh = _viewportWidget->getMeshByUuid(selected.at(0));
			if (mesh)
			{
				QVector3D trans = mesh->getTranslation();
				QVector3D rot = mesh->getRotation();
				QVector3D scale = mesh->getScaling();
				objectTransformPanel->setTranslationValues(trans);
				objectTransformPanel->setRotationValues(rot);
				objectTransformPanel->setScaleValues(scale);
			}
		}
		else
		{
			objectTransformPanel->resetAllValues();   // nothing selected: do not keep showing the previously selected mesh's values
		}
	}
	catch (const std::exception& ex)
	{
		std::cout << "Exception raised in ModelViewer::on_tabWidgetVizAttribs_currentChanged\n" << ex.what() << std::endl;
	}
}

void ModelViewer::resetTransformationValues()
{
	objectTransformPanel->resetAllValues();
}

void ModelViewer::updateControls()
{
	visualizationEnvironmentPanel->updateButtonStyles();
	// ADS Lighting mode (computed from PBR properties)
}

QString ModelViewer::getSupportedQtImagesFilter()
{
	QList<QByteArray> supportedFormats = QImageReader::supportedImageFormats();
	QList<QString> filters;
	QString filter("All Supported Images (");
	for (const QByteArray& ba : supportedFormats)
	{
		filter += QString("*.%1 ").arg(QString(ba));
		filters.push_back(QString("*.%1").arg(QString(ba)));
	}
	filter += ")";
	for (const QString& fil : filters)
	{
		filter += ";;" + fil;
	}
	return filter;
}

void ModelViewer::attachNavigationOverlay()
{
	// Permanent now, not a toggle - the docked/detached choice and its
	// tab-removal/reattach-button bookkeeping are gone. Called once from the
	// constructor; the navigation tree lives as a transparent CAD-style
	// overlay glued to this document's own viewport for its entire lifetime.
	if (!modelNavigationWidget || _navigationOverlay)
		return;

	modelNavigationWidget->setAttribute(Qt::WA_NoSystemBackground, true);
	modelNavigationWidget->setAutoFillBackground(false);
	modelNavigationWidget->setProperty("detachedOverlayMode", true);
	treeWidgetModel->setDetachedOverlayMode(true);

	// A freshly created document always starts with an empty tree (loadFile()
	// runs after this, not before) - grayed out (not hidden - see the
	// rebuildComplete() handler below for why) until it actually finds
	// content, which is the sole source of truth for this from here on
	// (covers loading, deleting down to nothing, etc.).
	label_23->setEnabled(false);
	searchBox->setEnabled(false);

	// Pinned state is shared across documents (persisted, not per-instance) -
	// a new document should open already pinned/unpinned to match whatever
	// the user left it as on another one, and that should survive a restart
	// too, same as the other QSettings-backed UI state in this app. Starts
	// already at its resting geometry (no animation, no hide-timer flash of
	// full width) - _navRevealAnimation/_navHideTimer are for USER-triggered
	// reveal/hide afterward, not this initial setup.
	{
		QSettings settings(QCoreApplication::organizationName(), QCoreApplication::applicationName());
		_navigationPinned = settings.value(QStringLiteral("NavigationPanelPinned"), true).toBool();
	}
	_navigationRevealed = _navigationPinned;

	// navPinButton is a real .ui member (ModelViewer.ui's search-box row,
	// right of searchBox) - only present/visible while modelNavigationWidget
	// itself is, since it's part of the panel's own content, not the
	// always-visible collapsed strip. Transparent background at every state
	// (including checked/pinned) - the icon swap (pin.png/unpin.png, see
	// updateNavPinButton()) is the only persistent state indicator; only
	// hover gets a faint highlight, same treatment as _navCollapseButton.
	navPinButton->setStyleSheet(QStringLiteral(
		"QToolButton { background: transparent; border: none; }"
		"QToolButton:hover { background: rgba(128,128,128,60); border: none; }"));
	// Set checked (and icon/tooltip via updateNavPinButton()) BEFORE
	// connecting toggled() below, so this initial sync can't recursively
	// re-enter applyNavigationPinned() during construction.
	navPinButton->setChecked(_navigationPinned);
	updateNavPinButton();
	connect(navPinButton, &QToolButton::toggled, this, [](bool pinned) {
		ModelViewer::setNavigationPinnedPreference(pinned);
	});
	// Keep selection feedback beside the desktop tree; its context menu and
	// keyboard shortcuts already provide the actions without extra buttons.
	auto* treeSummary = new QWidget(modelNavigationWidget);
	treeSummary->setObjectName(QStringLiteral("workbenchTreeSummary"));
	auto* summaryRow = new QHBoxLayout(treeSummary);
	summaryRow->setContentsMargins(4, 0, 4, 0);
	auto* selectedCount = new QLabel(treeSummary);
	summaryRow->addWidget(selectedCount, 1);
	// The Web's summary row: count, Actions (the tree's context menu for the selection) and Clear selection.
	auto* treeActions = new QToolButton(treeSummary);
	treeActions->setText(tr("Actions"));
	treeActions->setToolTip(tr("Actions for the Model Tree selection"));
	treeActions->setAutoRaise(true);
	connect(treeActions, &QToolButton::clicked, this, [this]() {
		const QList<QTreeWidgetItem*> items = treeWidgetModel->selectedItems();
		if (items.isEmpty()) return;
		treeWidgetModel->scrollToItem(items.first());
		showContextMenu(treeWidgetModel->visualItemRect(items.first()).center());
	});
	summaryRow->addWidget(treeActions);
	auto* treeClear = new QToolButton(treeSummary);
	treeClear->setIcon(QIcon(QStringLiteral(":/icons/res/clear.png")));
	treeClear->setToolTip(tr("Clear selection"));
	treeClear->setAutoRaise(true);
	connect(treeClear, &QToolButton::clicked, this, [this]() { deselectAll(); });
	summaryRow->addWidget(treeClear);
	// Model Tree options (Web: compact / comfortable rows), remembered between sessions.
	auto* treeOptions = new QToolButton(treeSummary);
	treeOptions->setText(QStringLiteral("\u22EF"));
	treeOptions->setToolTip(tr("Model Tree options"));
	treeOptions->setAutoRaise(true);
	treeOptions->setPopupMode(QToolButton::InstantPopup);
	auto* densityMenu = new QMenu(treeOptions);
	auto* densityGroup = new QActionGroup(densityMenu);
	const bool comfortable = QSettings().value(QStringLiteral("UI/workbenchTreeDensity"), QStringLiteral("compact")).toString() == QLatin1String("comfortable");
	for (const bool comfortableRows : { false, true }) {
		QAction* action = densityMenu->addAction(comfortableRows ? tr("Comfortable rows") : tr("Compact rows"));
		action->setCheckable(true);
		action->setChecked(comfortableRows == comfortable);
		densityGroup->addAction(action);
		connect(action, &QAction::triggered, this, [this, comfortableRows]() {
			QSettings().setValue(QStringLiteral("UI/workbenchTreeDensity"), comfortableRows ? QStringLiteral("comfortable") : QStringLiteral("compact"));
			if (treeWidgetModel) treeWidgetModel->setRowPadding(comfortableRows ? 4 : 0);
		});
	}
	treeOptions->setMenu(densityMenu);
	summaryRow->addWidget(treeOptions);
	treeWidgetModel->setRowPadding(comfortable ? 4 : 0);
	if (auto* treeLayout = qobject_cast<QVBoxLayout*>(modelNavigationWidget->layout()))
		treeLayout->insertWidget(2, treeSummary);
	const auto refreshTreeSummary = [this, selectedCount, treeActions, treeClear]() {
		const int selected = getSelectedUuids().size();
		selectedCount->setText(selected > 0 ? tr("%1 selected").arg(selected) : tr("No selection"));
		treeActions->setEnabled(selected > 0);
		treeClear->setEnabled(selected > 0);
	};
	connect(treeWidgetModel, &SceneTreeWidget::selectionUpdated, treeSummary, refreshTreeSummary);
	connect(_viewportWidget, &ViewportWidget::selectionChanged, treeSummary,
		[refreshTreeSummary](const QList<int>&) { refreshTreeSummary(); });
	refreshTreeSummary();
	treeSummary->setVisible(MainWindow::mainWindow()->workbenchEnabled());

	// The overlay is an absolutely-positioned floating child of
	// _viewportWidget (see attachOverlayPanel() below), not a normal
	// side-by-side grid column - so the chevron strip has to be wrapped
	// INSIDE the same content widget that gets attached as the overlay,
	// glued to modelNavigationWidget's own left edge, rather than living
	// in this document's outer gridLayout (which attachOverlayPanel()
	// reparents modelNavigationWidget away from entirely). Always visible
	// regardless of reveal state - it's the hover-sensitive area
	// trackPointerForNavigation()/eventFilter()'s Enter-Leave handling
	// reveal/hide from, replacing the old click-to-toggle.
	_navCollapseButton = new QToolButton();
	_navCollapseButton->setObjectName(QStringLiteral("navCollapseButton"));
	_navCollapseButton->setMinimumSize(14, 0);
	_navCollapseButton->setMaximumSize(14, QWIDGETSIZE_MAX);
	_navCollapseButton->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Expanding);
	_navCollapseButton->setAutoRaise(true);
	// Transparent at rest, a faint highlight only while actually hovered - so
	// the strip reads as part of the translucent overlay, not opaque widget
	// chrome sitting on top of the viewer.
	_navCollapseButton->setStyleSheet(QStringLiteral(
		"QToolButton { background: transparent; border: none; }"
		"QToolButton:hover { background: rgba(128,128,128,60); border: none; }"));
	_navCollapseButton->setText(_navigationRevealed ? QStringLiteral("◀") : QStringLiteral("▶"));
	// Only "hover to show" is ever actually true here - hovering an already-
	// shown panel never hides it, only moving away (when unpinned) does, so
	// this tooltip must not claim hover does both, updated per reveal state
	// below alongside the chevron text.
	_navCollapseButton->setToolTip(_navigationRevealed
		? tr("Auto-hides after a few seconds when unpinned")
		: tr("Hover to show the navigation panel"));
	_navCollapseButton->installEventFilter(this);
	// Click shortcut, pinned state only - see _navCollapseButton's own doc
	// comment. Goes through setNavigationPinnedPreference() (not a local-only
	// applyNavigationPinned()) so it persists and syncs to every open
	// document exactly like actually clicking navPinButton off would;
	// collapseNavigationNow() then handles the "and hide" half immediately
	// for this document, bypassing tryHideNavigation()'s own
	// isNavigationInteracting() guard, which would otherwise keep it open
	// since the cursor is necessarily still over the strip right after this
	// click.
	connect(_navCollapseButton, &QToolButton::clicked, this, [this]()
	{
		if (!_navigationPinned)
			return;
		ModelViewer::setNavigationPinnedPreference(false);
		collapseNavigationNow();
	});

	// Right-edge counterpart to _navCollapseButton above - an invisible drag
	// strip the user can pull to resize the panel, matching the established
	// event-filter pattern in VisualizationEnvironmentPanel's punctual-lights
	// tree handle, just horizontal instead of vertical - but with no visible
	// line even on hover, only the resize cursor, per explicit user request.
	_navResizeHandle = new QFrame();
	_navResizeHandle->setObjectName(QStringLiteral("navResizeHandle"));
	_navResizeHandle->setFrameShape(QFrame::NoFrame);
	_navResizeHandle->setCursor(Qt::SizeHorCursor);
	_navResizeHandle->setFixedWidth(6);
	_navResizeHandle->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Expanding);
	_navResizeHandle->setToolTip(tr("Drag to resize the navigation panel"));
	_navResizeHandle->installEventFilter(this);

	auto* navComposite = new QWidget();
	navComposite->setObjectName(QStringLiteral("navComposite"));
	// Transparent like modelNavigationWidget itself, so the overlay
	// wrapper's own translucent panel styling (applyOverlayPanelStyle())
	// shows through instead of this composite's plain default background
	// covering it.
	navComposite->setAttribute(Qt::WA_NoSystemBackground, true);
	navComposite->setAutoFillBackground(false);
	auto* navCompositeLayout = new QHBoxLayout(navComposite);
	navCompositeLayout->setContentsMargins(0, 0, 0, 0);
	navCompositeLayout->setSpacing(0);
	navCompositeLayout->addWidget(_navCollapseButton);
	navCompositeLayout->addWidget(modelNavigationWidget, 1);
	navCompositeLayout->addWidget(_navResizeHandle);

	// Apply the persisted reveal state loaded above.
	modelNavigationWidget->setVisible(_navigationRevealed);
	_navResizeHandle->setVisible(_navigationRevealed);

	_navigationOverlay = _viewportWidget->attachOverlayPanel(
		navComposite,
		QRect(0, 0, _navigationOverlayWidth, std::max(120, _viewportWidget->height())),
		Qt::AlignTop | Qt::AlignLeft,
		"navigationOverlayPanel");

	if (_navigationOverlay)
	{
		// Hover-reveal machinery, mirroring TabbedViewportToolbar's own
		// _animation/_hideTimer exactly (220ms OutCubic, single-shot hide
		// timer) - just animating geometry (width) instead of pos, since
		// this panel resizes in place rather than sliding off-screen.
		_navRevealAnimation = new QPropertyAnimation(_navigationOverlay, "geometry", this);
		_navRevealAnimation->setDuration(220);
		_navRevealAnimation->setEasingCurve(QEasingCurve::OutCubic);
		// Connected once, here, not inside tryHideNavigation() - Qt::UniqueConnection
		// only dedupes plain member-function-pointer connections, not lambdas, so
		// reconnecting a lambda per hide cycle would silently accumulate duplicate
		// handlers over the panel's lifetime. Checking _navigationRevealed here
		// correctly no-ops when a REVEAL (not hide) animation is what just finished.
		connect(_navRevealAnimation, &QPropertyAnimation::finished, this, [this]()
		{
			if (!_navigationRevealed)
			{
				modelNavigationWidget->setVisible(false);
				_navResizeHandle->setVisible(false);
			}
		});
		_navHideTimer = new QTimer(this);
		_navHideTimer->setSingleShot(true);
		_navHideTimer->setInterval(5000);
		connect(_navHideTimer, &QTimer::timeout, this, &ModelViewer::tryHideNavigation);

		// Hover-intent delay for trackPointerForNavigation()'s proximity check
		// only - re-checks the cursor is STILL in the sensitive zone (via
		// QCursor::pos(), same technique TabbedViewportToolbar::tryHide() uses
		// to read current position from inside a timer callback) before
		// actually revealing, rather than reacting to the very first frame
		// the cursor was seen there. _navCollapseButton's own direct hover
		// (eventFilter()'s Enter handling) stays instant - deliberately
		// landing on the button itself isn't the "just passing through" case
		// this guards against.
		_navRevealDelayTimer = new QTimer(this);
		_navRevealDelayTimer->setSingleShot(true);
		_navRevealDelayTimer->setInterval(200);
		connect(_navRevealDelayTimer, &QTimer::timeout, this, [this]()
		{
			if (!_viewportWidget)
				return;
			const QPoint pos = _viewportWidget->mapFromGlobal(QCursor::pos());
			if (pos.x() <= kNavigationCollapsedWidth)
				revealNavigation();
		});
		// Note: no event filter installed on _navigationOverlay itself for
		// Enter/Leave - _navCollapseButton (above) is the actual hover-
		// sensitive trigger. Hovering the REVEALED panel's own content
		// (search box, tree) instead just needs isNavigationInteracting()'s
		// underMouse() check, re-evaluated whenever _navHideTimer fires, to
		// keep it open - no separate live tracking needed for that part.

		_viewportWidget->refreshDetachedNavigationOverlayTheme();
		updateNavigationOverlayGeometry();
		_navigationOverlay->show();
		// The navigation overlay and tabbed toolbar are viewport siblings.
		// Raise the outer container so both pages and the pin remain above
		// the overlay immediately, including when the toolbar is pinned.
		_viewportWidget->raiseViewportToolbar();
		QMetaObject::invokeMethod(this, [this]()
		{
			if (_navigationOverlay && _viewportWidget)
				_viewportWidget->refreshDetachedNavigationOverlayTheme();
		}, Qt::QueuedConnection);
	}

	// setVisible(), not show() - must still respect the persisted reveal
	// state instead of unconditionally forcing this on.
	modelNavigationWidget->setVisible(_navigationRevealed);
}

void ModelViewer::toggleNavigationPanel()
{
	if (_navigationRevealed) {
		if (_navigationPinned) setNavigationPinnedPreference(false);
		collapseNavigationNow();
	} else revealNavigation();
}

void ModelViewer::revealNavigation()
{
	if (!_navigationOverlay || !_navRevealAnimation)
		return;

	if (_navHideTimer)
		_navHideTimer->stop();
	if (_navRevealDelayTimer)
		_navRevealDelayTimer->stop();
	_navigationOverlay->raise();
	// The nav panel is pinned by default, so this whole function (and its
	// raise() above) runs on nearly every mouse move over the viewport via
	// trackPointerForNavigation() - unconditionally re-raising here would
	// permanently win the stacking order against TabbedViewportToolbar's own
	// raise() calls (attachNavigationOverlay()'s one-time
	// raiseViewportToolbar() at construction only established the ordering
	// once, not permanently). Re-assert it right after every time this
	// panel raises itself, so the toolbar always ends up back on top
	// regardless of how often either one raises. The simulation result legend needs exactly the same
	// treatment (it sat underneath this panel and looked like it vanished on every mouse move).
	if (_simulationLegend)
		_simulationLegend->raise();
	if (_plot3DLegend)
	{
		_plot3DLegend->reposition(); // keep it below the Simulation legend's current bottom edge
		_plot3DLegend->raise();
	}
	if (_simulationTimeline && _simulationTimeline->isVisible())
		_simulationTimeline->raise();
	if (_viewportWidget)
		_viewportWidget->raiseViewportToolbar();
	if (_navigationRevealed)
		return;

	_navigationRevealed = true;
	if (_navCollapseButton)
	{
		_navCollapseButton->setText(QStringLiteral("◀"));
		_navCollapseButton->setToolTip(tr("Auto-hides after a few seconds when unpinned"));
	}
	// Shown immediately (not on animation finish) so content is visible AS
	// the panel widens, matching how it visually reads as "sliding open"
	// rather than popping in only once the animation completes.
	modelNavigationWidget->setVisible(true);
	_navResizeHandle->setVisible(true);
	_navRevealAnimation->stop();
	_navRevealAnimation->setStartValue(_navigationOverlay->geometry());
	_navRevealAnimation->setEndValue(QRect(0, 0, _navigationOverlayWidth, _navigationOverlay->height()));
	_navRevealAnimation->start();
}

void ModelViewer::tryHideNavigation()
{
	if (!_navigationOverlay || !_navRevealAnimation)
		return;

	if (_navigationPinned)
	{
		if (_navHideTimer)
			_navHideTimer->stop();
		return;
	}

	if (isNavigationInteracting())
	{
		if (_navHideTimer)
			_navHideTimer->start();
		return;
	}

	collapseNavigationNow();
}

void ModelViewer::collapseNavigationNow()
{
	if (!_navigationOverlay || !_navRevealAnimation || !_navigationRevealed)
		return;

	if (_navHideTimer)
		_navHideTimer->stop();
	if (_navRevealDelayTimer)
		_navRevealDelayTimer->stop();

	_navigationRevealed = false;
	if (_navCollapseButton)
	{
		_navCollapseButton->setText(QStringLiteral("▶"));
		_navCollapseButton->setToolTip(tr("Hover to show the navigation panel"));
	}
	_navRevealAnimation->stop();
	_navRevealAnimation->setStartValue(_navigationOverlay->geometry());
	_navRevealAnimation->setEndValue(QRect(0, 0, kNavigationCollapsedWidth, _navigationOverlay->height()));
	// Content stays visible until the animation's finished handler (connected
	// once, at construction - see attachNavigationOverlay()) hides it, only
	// once fully narrowed - hiding it up front would squash/reflow the
	// search box and tree into the shrinking width for the whole animation
	// instead of a clean slide-closed.
	_navRevealAnimation->start();
}

bool ModelViewer::isNavigationInteracting() const
{
	if (!_navigationOverlay)
		return false;
	if (_navigationOverlay->underMouse() || _navResizeDragActive)
		return true;
	QWidget* focus = QApplication::focusWidget();
	return focus && (focus == _navigationOverlay || _navigationOverlay->isAncestorOf(focus));
}

// Local, per-instance state application only - no QSettings write, no
// broadcast to other documents. Mirrors TabbedViewportToolbar::applyPinned()
// exactly, including why the split exists: setNavigationPinnedPreference()
// below calls this on EVERY open ModelViewer (this one included), so this
// method must never itself write settings or re-iterate instances, or that
// would recurse/duplicate the write per open document.
void ModelViewer::applyNavigationPinned(bool pinned)
{
	_navigationPinned = pinned;
	// navPinButton is a real .ui member, valid from setupUi() on - no null
	// guard needed the way the old dynamically-constructed _navPinButton
	// pointer required.
	const QSignalBlocker blocker(navPinButton);
	navPinButton->setChecked(pinned);
	updateNavPinButton();
	if (pinned)
		revealNavigation();
	else if (_navHideTimer)
		_navHideTimer->start();
}

// The actual pin-button toggle handler (see the toggled() connection in
// attachNavigationOverlay()) - writes the persisted preference once, then
// applies it uniformly to every open document's nav panel, matching
// TabbedViewportToolbar::setPinnedPreference()'s identical app-wide sync.
void ModelViewer::setNavigationPinnedPreference(bool pinned)
{
	QSettings settings(QCoreApplication::organizationName(), QCoreApplication::applicationName());
	settings.setValue(QStringLiteral("NavigationPanelPinned"), pinned);
	for (QWidget* widget : QApplication::allWidgets())
	{
		if (auto* viewer = qobject_cast<ModelViewer*>(widget))
			viewer->applyNavigationPinned(pinned);
	}
}

void ModelViewer::updateNavPinButton()
{
	navPinButton->setIcon(QIcon(_navigationPinned ? QStringLiteral(":/icons/res/pin.png")
	                                               : QStringLiteral(":/icons/res/unpin.png")));
	const QString text = _navigationPinned
		? tr("Allow navigation panel to hide automatically")
		: tr("Keep navigation panel visible");
	navPinButton->setToolTip(text);
	navPinButton->setAccessibleName(text);
}

void ModelViewer::trackPointerForNavigation(const QPoint& viewportPos)
{
	if (!_navigationOverlay)
		return;

	// Pinned or already genuinely interacting with the panel: reveal
	// instantly, same as before - only the pure proximity case below (cursor
	// merely passing through the collapsed strip's x-range) gets debounced.
	if (_navigationPinned || isNavigationInteracting())
	{
		if (_navRevealDelayTimer)
			_navRevealDelayTimer->stop();
		revealNavigation();
		return;
	}

	if (viewportPos.x() <= kNavigationCollapsedWidth)
	{
		if (_navRevealDelayTimer && !_navRevealDelayTimer->isActive())
			_navRevealDelayTimer->start();
		return;
	}

	if (_navRevealDelayTimer)
		_navRevealDelayTimer->stop();
	if (_navHideTimer && !_navHideTimer->isActive())
		_navHideTimer->start();
}

void ModelViewer::updateNavigationOverlayGeometry()
{
	if (!_navigationOverlay || !_viewportWidget)
		return;

	// Now that the checkbox row and mesh-count text have both moved out of
	// this overlay (into MainWindow's shared Document tab), there's no
	// longer anything needing headroom above the search box/tree - flush
	// against the viewport's top-left edge for a seamless look.
	const int overlayTop = 0;
	const int overlayLeft = 0;
	// A live reveal/hide animation and a direct geometry write (this
	// function, called e.g. from viewport resizeEvent()) must never fight
	// each other - stop it and just jump straight to whatever the current
	// reveal state's target geometry is.
	if (_navRevealAnimation)
		_navRevealAnimation->stop();
	// Full height, no bottom margin - deliberately overlaps the bottom-docked
	// ViewToolbar's hover-reveal strip (see ViewportWidget::mouseMoveEvent())
	// wherever the two intersect, so the toolbar won't auto-reveal while the
	// mouse is over the navigation panel. Accepted as a reasonable trade-off:
	// the toolbar's reveal area outside the panel's width is unaffected.
	_navigationOverlay->setGeometry(
		overlayLeft,
		overlayTop,
		_navigationRevealed ? _navigationOverlayWidth : kNavigationCollapsedWidth,
		std::max(120, _viewportWidget->height() - overlayTop));
}

void ModelViewer::showTextureDebugPanel()
{
	if (!_textureDebugPanel)
		return;
	_textureDebugPanel->show();
	_textureDebugPanel->raise();
	_textureDebugPanel->activateWindow();
	// Trigger an immediate readback if there is already a selection.
	_textureDebugPanel->refresh();
}

void ModelViewer::applyVariant(const QString& sourceFile, int variantIndex)
{
	if (!_viewportWidget || !_sceneGraph)
		return;

	// A variant belongs to one set; -1 is the default of every set (a file without sets has the one set 0, as glTF always did).
	const GltfVariantData data = _sceneGraph->variantDataForFile(sourceFile);
	if (variantIndex >= 0)
		applyVariantInSet(sourceFile, data.setOfVariant(variantIndex), variantIndex);
	else
		for (int set = 0; set < data.setCount(); ++set)
			applyVariantInSet(sourceFile, set, -1);
}

QSet<QUuid> ModelViewer::variantHiddenMeshUuids() const
{
	QSet<QUuid> excluded;
	if (!_viewportWidget || !_sceneGraph)
		return excluded;
	const QSet<QUuid> visible = getVisibleUuids();
	for (const QString& file : _sceneGraph->filesWithVariants())
	{
		const GltfVariantData data = _sceneGraph->variantDataForFile(file);
		if (!data.hasSubsetEffects())
			continue;
		QSet<int> controlled; // scene meshes some variant of this file hides or shows
		for (auto it = data.hiddenMeshes.cbegin(); it != data.hiddenMeshes.cend(); ++it)
			controlled.unite(QSet<int>(it.value().begin(), it.value().end()));
		for (auto it = data.shownMeshes.cbegin(); it != data.shownMeshes.cend(); ++it)
			controlled.unite(QSet<int>(it.value().begin(), it.value().end()));
		for (SceneMesh* mesh : _viewportWidget->getMeshStore())
			if (mesh && mesh->getSourceFile() == file && controlled.contains(mesh->getSceneIndex()) && !visible.contains(mesh->uuid()))
				excluded.insert(mesh->uuid());
	}
	return excluded;
}

void ModelViewer::applyVariantInSet(const QString& sourceFile, int setIndex, int variantIndex)
{
	if (!_viewportWidget || !_sceneGraph)
		return;

	const GltfVariantData data = _sceneGraph->variantDataForFile(sourceFile);
	const bool severalSets = data.sets.size() > 1;
	const int setFirst = (setIndex >= 0 && setIndex < data.sets.size()) ? data.sets[setIndex].first : 0;
	const int setEnd = (setIndex >= 0 && setIndex < data.sets.size()) ? setFirst + data.sets[setIndex].count : data.variantNames.size();
	const std::vector<SceneMesh*>& meshes = _viewportWidget->getMeshStore();

	// Visibility: leave the effects of the set's previous choice, then enter the new one (hidden and shown scene meshes of this file).
	if (data.hasSubsetEffects())
	{
		auto meshesOf = [&](const QVector<int>& sceneIndices) {
			const QSet<int> wanted(sceneIndices.begin(), sceneIndices.end());
			QList<QUuid> uuids;
			for (SceneMesh* mesh : meshes)
				if (mesh && mesh->getSourceFile() == sourceFile && wanted.contains(mesh->getSceneIndex()))
					uuids.append(mesh->uuid());
			return uuids;
		};
		const QSet<QUuid> before = getVisibleUuids();
		QSet<QUuid> visible = before;
		const int previous = _sceneGraph->activeVariantInSet(sourceFile, setIndex);
		if (previous >= 0)
		{
			for (const QUuid& uuid : meshesOf(data.hiddenMeshes.value(previous)))
				visible.insert(uuid);
			for (const QUuid& uuid : meshesOf(data.shownMeshes.value(previous)))
				visible.remove(uuid);
		}
		if (variantIndex >= 0)
		{
			for (const QUuid& uuid : meshesOf(data.hiddenMeshes.value(variantIndex)))
				visible.remove(uuid);
			for (const QUuid& uuid : meshesOf(data.shownMeshes.value(variantIndex)))
				visible.insert(uuid);
		}
		// Two sets may control the same mesh. The meshes this change touches take the effect of the active variants of all sets, the later
		// set winning, whichever set was clicked last.
		if (severalSets)
		{
			QSet<QUuid> touched;
			for (const int v : { previous, variantIndex })
				if (v >= 0)
				{
					for (const QUuid& uuid : meshesOf(data.hiddenMeshes.value(v)))
						touched.insert(uuid);
					for (const QUuid& uuid : meshesOf(data.shownMeshes.value(v)))
						touched.insert(uuid);
				}
			for (int set = 0; set < data.sets.size(); ++set)
			{
				const int chosen = set == setIndex ? variantIndex : _sceneGraph->activeVariantInSet(sourceFile, set);
				if (chosen < 0)
					continue;
				for (const QUuid& uuid : meshesOf(data.hiddenMeshes.value(chosen)))
					if (touched.contains(uuid))
						visible.remove(uuid);
				for (const QUuid& uuid : meshesOf(data.shownMeshes.value(chosen)))
					if (touched.contains(uuid))
						visible.insert(uuid);
			}
		}
		if (visible != before)
			setVisibilityWithoutUndo(visible);
	}

	for (SceneMesh* mesh : meshes)
	{
		if (!mesh || mesh->getSourceFile() != sourceFile)
			continue;
		if (!mesh->hasVariants())
			continue;
		if (variantIndex < 0 && severalSets)
		{
			// The default of one set puts back only the meshes that set gives other materials to.
			bool mapped = false;
			for (const GltfVariantMapping& mapping : mesh->variantMappings())
				for (const int v : mapping.variantIndices)
					mapped = mapped || (v >= setFirst && v < setEnd);
			if (!mapped)
				continue;
		}

		const Material* mat = mesh->materialForVariant(variantIndex);
		if (mat)
		{
			// Resolve texture paths → GPU IDs before applying.
			// The prebuilt variant Materials carry paths but texture IDs
			// are 0 until resolveMaterialTextures uploads them, matching
			// what setTexturesToObjects does for the regular material path.
			const Material resolved = ViewportWidget::resolveMaterialTextures(_viewportWidget, *mat);
			mesh->setMaterial(resolved);
			mesh->setTextureMaps(resolved);
			mesh->invertOpacityADSMap(resolved.isOpacityMapInverted());
			mesh->invertOpacityPBRMap(resolved.isOpacityMapInverted());
			mesh->setActiveVariantIndex(variantIndex);
		}
	}

	_sceneGraph->setActiveVariantInSet(sourceFile, setIndex, variantIndex);
	_viewportWidget->refreshAnimationMaterialState(sourceFile);
	_viewportWidget->update();
	_viewportWidget->notifyRayTracedSceneMutated();
}

void ModelViewer::deleteVariant(const QString& sourceFile, int variantIndex)
{
	if (!_sceneGraph || !_viewportWidget || !_undoStack || sourceFile.isEmpty())
		return;
	_undoStack->push(new MetadataDeleteCommand(
		this, _viewportWidget, MetadataDeleteCommand::Kind::Variant,
		sourceFile, variantIndex, tr("Delete Variant")));
}

void ModelViewer::deleteAnimationClip(const QString& sourceFile, int clipIndex)
{
	if (!_sceneGraph || !_viewportWidget || !_undoStack || sourceFile.isEmpty())
		return;
	_undoStack->push(new MetadataDeleteCommand(
		this, _viewportWidget, MetadataDeleteCommand::Kind::Animation,
		sourceFile, clipIndex, tr("Delete Animation")));
}

void ModelViewer::deleteGltfCamera(const QString& sourceFile, int cameraIndex)
{
	if (!_sceneGraph || !_viewportWidget || !_undoStack || sourceFile.isEmpty())
		return;
	_undoStack->push(new MetadataDeleteCommand(
		this, _viewportWidget, MetadataDeleteCommand::Kind::Camera,
		sourceFile, cameraIndex, tr("Delete Camera")));
}

void ModelViewer::captureVariant(const QString& sourceFile, const QString& variantName)
{
	if (!_sceneGraph || !_viewportWidget || !_undoStack || sourceFile.isEmpty() || variantName.isEmpty())
		return;
	_undoStack->push(new CaptureVariantCommand(this, _viewportWidget, sourceFile, variantName));
}

void ModelViewer::setVariantAsDefault(const QString& sourceFile, int variantIndex)
{
	if (!_sceneGraph || !_viewportWidget || !_undoStack || sourceFile.isEmpty() || variantIndex < 0)
		return;
	_undoStack->push(new SetDefaultVariantCommand(this, _viewportWidget, sourceFile, variantIndex));
}

void ModelViewer::captureCameraView(const QString& name)
{
	if (!_sceneGraph || !_viewportWidget || !_undoStack || name.isEmpty())
		return;
	_undoStack->push(new CaptureCameraCommand(this, _viewportWidget, name));
}

void ModelViewer::addMeasurement(const Measurement& measurement)
{
	if (!_sceneGraph || !_viewportWidget || !_undoStack || measurement.anchors.isEmpty())
		return;
	_undoStack->push(new AddMeasurementCommand(this, _viewportWidget, measurement));
}

void ModelViewer::deleteMeasurement(const QUuid& measurementId)
{
	if (!_sceneGraph || !_viewportWidget || !_undoStack || measurementId.isNull())
		return;
	_undoStack->push(new DeleteMeasurementCommand(this, _viewportWidget, measurementId));
}

void ModelViewer::deleteSelectedMeasurements()
{
	if (!_viewportWidget)
		return;

	const QSet<QUuid> selected = _viewportWidget->selectedMeasurementIds();
	if (selected.isEmpty())
		return;

	const bool multiple = selected.size() > 1;
	if (multiple && _undoStack)
		_undoStack->beginMacro(tr("Delete %1 Measurements").arg(selected.size()));

	for (const QUuid& id : selected)
		deleteMeasurement(id);

	if (multiple && _undoStack)
		_undoStack->endMacro();

	_viewportWidget->setSelectedMeasurementIds({});
}

void ModelViewer::addAnnotation(const Annotation& annotation)
{
	if (!_sceneGraph || !_viewportWidget || !_undoStack || !annotation.anchor.isValid())
		return;
	_undoStack->push(new AddAnnotationCommand(this, _viewportWidget, annotation));
}

void ModelViewer::deleteAnnotation(const QUuid& annotationId)
{
	if (!_sceneGraph || !_viewportWidget || !_undoStack || annotationId.isNull())
		return;
	_undoStack->push(new DeleteAnnotationCommand(this, _viewportWidget, annotationId));
}

void ModelViewer::deleteSelectedAnnotations()
{
	if (!_viewportWidget)
		return;

	const QSet<QUuid> selected = _viewportWidget->selectedAnnotationIds();
	if (selected.isEmpty())
		return;

	const bool multiple = selected.size() > 1;
	if (multiple && _undoStack)
		_undoStack->beginMacro(tr("Delete %1 Annotations").arg(selected.size()));

	for (const QUuid& id : selected)
		deleteAnnotation(id);

	if (multiple && _undoStack)
		_undoStack->endMacro();

	_viewportWidget->setSelectedAnnotationIds({});
}

void ModelViewer::setAnnotationText(const QUuid& annotationId, const QString& text)
{
	if (!_sceneGraph || !_viewportWidget || !_undoStack || annotationId.isNull())
		return;

	const int index = _sceneGraph->annotationIndexById(annotationId);
	if (index < 0)
		return;

	const QString oldText = _sceneGraph->annotations().at(index).text;
	if (oldText == text)
		return;

	_undoStack->push(new AnnotationTextCommand(this, _viewportWidget, annotationId, oldText, text));
}

bool ModelViewer::prepareOperationDialog(QWidget* keep)
{
	const auto operationWindows = QApplication::topLevelWidgets();
	const auto isOperation = [](QWidget* window) {
		return qobject_cast<MeasurementDialog*>(window) || qobject_cast<AnnotationDialog*>(window)
			|| qobject_cast<ShrinkWrapDialog*>(window) || qobject_cast<SubdivisionDialog*>(window)
			|| qobject_cast<ReconstructSurfaceDialog*>(window) || qobject_cast<RepairMeshDialog*>(window)
			|| qobject_cast<FillHolesDialog*>(window) || qobject_cast<SurfaceAnalysisDialog*>(window)
			|| qobject_cast<UVGenerationDialog*>(window) || qobject_cast<FilterByMaterialDialog*>(window)
			|| qobject_cast<FilterByColorDialog*>(window) || qobject_cast<FilterByBoundingBoxDialog*>(window);
	};
	for (QWidget* window : operationWindows)
	{
		if (window != keep && isOperation(window)
			&& window->property("operationBusy").toBool())
		{
			MainWindow::showStatusMessage(tr("Finish the current operation before opening another tool."), 5000);
			return false;
		}
	}
	for (QWidget* window : operationWindows)
	{
		if (window != keep && isOperation(window) && !window->close())
		{
			MainWindow::showStatusMessage(tr("Close the current operation before opening another tool."), 5000);
			return false;
		}
	}
	return true;
}

void ModelViewer::openMeasurementDialog(const QUuid& selectId)
{
	MeasurementDialog* dialog = findChild<MeasurementDialog*>(QString(), Qt::FindDirectChildrenOnly);
	if (!prepareOperationDialog(dialog)) return;
	if (!dialog)
	{
		dialog = new MeasurementDialog(this, this);
		dialog->setAttribute(Qt::WA_DeleteOnClose);
	}
    _viewportWidget->getToolsToolbar()->trackToolWindow(QStringLiteral("measure"), dialog);
	dialog->show();
	dialog->raise();
	dialog->activateWindow();

	if (!selectId.isNull() && _viewportWidget)
		_viewportWidget->setSelectedMeasurementIds({ selectId });
}

void ModelViewer::openAnnotationDialog(const QUuid& selectId)
{
	AnnotationDialog* dialog = findChild<AnnotationDialog*>(QString(), Qt::FindDirectChildrenOnly);
	if (!prepareOperationDialog(dialog)) return;
	if (!dialog)
	{
		dialog = new AnnotationDialog(this, this);
		dialog->setAttribute(Qt::WA_DeleteOnClose);
	}
    _viewportWidget->getToolsToolbar()->trackToolWindow(QStringLiteral("annotate"), dialog);
	dialog->show();
	dialog->raise();
	dialog->activateWindow();

	if (!selectId.isNull() && _viewportWidget)
		_viewportWidget->setSelectedAnnotationIds({ selectId });
}

QSet<QUuid> ModelViewer::getVisibleMeasurementUuids() const
{
	QSet<QUuid> ids;
	if (_sceneGraph)
	{
		for (const Measurement& m : _sceneGraph->measurements())
			if (m.visible)
				ids.insert(m.id);
	}
	return ids;
}

void ModelViewer::setMeasurementVisibilityWithUndo(const QSet<QUuid>& newVisibleIds, const QString& commandText)
{
	if (!_sceneGraph || !_viewportWidget || !_undoStack)
		return;
	// Note: push() automatically calls redo() on the command
	_undoStack->push(new MeasurementVisibilityCommand(this, _viewportWidget, newVisibleIds, commandText));
}

void ModelViewer::setMeasurementVisibilityWithoutUndo(const QSet<QUuid>& visibleIds)
{
	if (!_sceneGraph)
		return;
	for (const Measurement& m : _sceneGraph->measurements())
		_sceneGraph->setMeasurementVisible(m.id, visibleIds.contains(m.id));

	// Measurement visibility mutates SceneGraph directly, never through
	// ViewportWidget::setDisplayList() - without this, bounds went stale
	// and "Auto Fit View On Hide/Show" silently never applied here.
	if (_viewportWidget)
		_viewportWidget->refreshMeasurementAnnotationBounds();
}

void ModelViewer::hideSelectedMeasurements()
{
	if (!_viewportWidget)
		return;
	const QSet<QUuid> selected = _viewportWidget->selectedMeasurementIds();
	if (selected.isEmpty())
		return;
	QSet<QUuid> newVisible = getVisibleMeasurementUuids();
	newVisible -= selected;
	setMeasurementVisibilityWithUndo(newVisible, tr("Hide Measurement"));
}

void ModelViewer::showSelectedMeasurements()
{
	if (!_viewportWidget)
		return;
	const QSet<QUuid> selected = _viewportWidget->selectedMeasurementIds();
	if (selected.isEmpty())
		return;
	QSet<QUuid> newVisible = getVisibleMeasurementUuids();
	newVisible += selected;
	setMeasurementVisibilityWithUndo(newVisible, tr("Show Measurement"));
}

QSet<QUuid> ModelViewer::getVisibleAnnotationUuids() const
{
	QSet<QUuid> ids;
	if (_sceneGraph)
	{
		for (const Annotation& a : _sceneGraph->annotations())
			if (a.visible)
				ids.insert(a.id);
	}
	return ids;
}

void ModelViewer::setAnnotationVisibilityWithUndo(const QSet<QUuid>& newVisibleIds, const QString& commandText)
{
	if (!_sceneGraph || !_viewportWidget || !_undoStack)
		return;
	_undoStack->push(new AnnotationVisibilityCommand(this, _viewportWidget, newVisibleIds, commandText));
}

void ModelViewer::setAnnotationVisibilityWithoutUndo(const QSet<QUuid>& visibleIds)
{
	if (!_sceneGraph)
		return;
	for (const Annotation& a : _sceneGraph->annotations())
		_sceneGraph->setAnnotationVisible(a.id, visibleIds.contains(a.id));

	// Same reasoning as setMeasurementVisibilityWithoutUndo() above.
	if (_viewportWidget)
		_viewportWidget->refreshMeasurementAnnotationBounds();
}

void ModelViewer::hideSelectedAnnotations()
{
	if (!_viewportWidget)
		return;
	const QSet<QUuid> selected = _viewportWidget->selectedAnnotationIds();
	if (selected.isEmpty())
		return;
	QSet<QUuid> newVisible = getVisibleAnnotationUuids();
	newVisible -= selected;
	setAnnotationVisibilityWithUndo(newVisible, tr("Hide Annotation"));
}

void ModelViewer::showSelectedAnnotations()
{
	if (!_viewportWidget)
		return;
	const QSet<QUuid> selected = _viewportWidget->selectedAnnotationIds();
	if (selected.isEmpty())
		return;
	QSet<QUuid> newVisible = getVisibleAnnotationUuids();
	newVisible += selected;
	setAnnotationVisibilityWithUndo(newVisible, tr("Show Annotation"));
}

void ModelViewer::setupUndoStackMonitoring()
{
	// Connect to stack changes
	connect(_undoStack, &QUndoStack::indexChanged,
		this, &ModelViewer::onUndoStackChanged);

	// Initialize cache
	_lastUndoIndex = _undoStack ? _undoStack->index() : 0;
	_savedUndoIndex = _lastUndoIndex;
	_lastStackCount = 0;
	_cachedReferencedUuids.clear();
}

void ModelViewer::onUndoStackChanged()
{
	if (!_undoStack || !_viewportWidget)
		return;

	// Any undo/redo/push (material edits, transforms, visibility, light
	// edits, delete/paste, ...) can change what ray-traced mode should be
	// showing - unlike raw camera interaction, none of this already flows
	// through mousePressEvent()/wheelEvent()/etc., so it needs its own nudge
	// back to the live raster feed + settle countdown.
	_viewportWidget->notifyRayTracedSceneMutated();

	const int currentIndex = _undoStack->index();
	int currentCount = _undoStack->count();

	int changedCommandIndex = -1;
	if (currentIndex > _lastUndoIndex)
		changedCommandIndex = currentIndex - 1;
	else if (currentIndex < _lastUndoIndex)
		changedCommandIndex = _lastUndoIndex - 1;

	if (changedCommandIndex >= 0 && changedCommandIndex < currentCount)
	{
		if (undoCommandAffectsDocument(_undoStack->command(changedCommandIndex)))
		{
			_documentSaved = false;
		}
	}

	setDocumentModified(_nonUndoDocumentDirty || _viewerStateDirty || hasUnsavedUndoDocumentChanges());

	// Only cleanup when stack size changes (commands added/purged)
	// Not on every undo/redo (which just changes index)
	if (currentCount != _lastStackCount)
	{
		// Check if commands were purged (count decreased)
		// or if this is the first operation (count increased from 0)
		bool shouldCleanup = (currentCount < _lastStackCount) ||
			(_lastStackCount == 0 && currentCount > 0);

		if (shouldCleanup)
		{
			cleanupOrphanedMeshes();
		}
		else
		{
			// Count increased - command was added
			// Update cache incrementally instead of full scan

			// Get the newly added command (at current index - 1)
			int newCmdIndex = _undoStack->index() - 1;
			if (newCmdIndex >= 0 && newCmdIndex < _undoStack->count())
			{
				const QUndoCommand* cmd = _undoStack->command(newCmdIndex);

				if (const auto* delCmd = dynamic_cast<const DeleteMeshCommand*>(cmd))
					_cachedReferencedUuids.unite(delCmd->getReferencedUuids());
				else if (const auto* dupCmd = dynamic_cast<const DuplicateCommand*>(cmd))
					_cachedReferencedUuids.unite(dupCmd->getReferencedUuids());
				else if (const auto* pasteCmd = dynamic_cast<const PasteCommand*>(cmd))
					_cachedReferencedUuids.unite(pasteCmd->getReferencedUuids());
			}
		}

		_lastStackCount = currentCount;
	}

	_lastUndoIndex = currentIndex;
}

bool ModelViewer::undoCommandAffectsDocument(const QUndoCommand* command) const
{
	if (!command)
		return false;
	if (const auto* modelCommand = dynamic_cast<const ModelViewerCommand*>(command))
		return modelCommand->affectsDocument();
	// A macro (beginMacro/endMacro, for example one Generate UVs run over several meshes) is a plain QUndoCommand: it affects the
	// document when any of its commands does. Without this a multi-mesh macro never marked the document modified.
	for (int i = 0; i < command->childCount(); ++i)
	{
		if (undoCommandAffectsDocument(command->child(i)))
			return true;
	}
	return false;
}

bool ModelViewer::hasUnsavedUndoDocumentChanges() const
{
	if (!_undoStack)
		return false;

	const int currentIndex = _undoStack->index();
	const int commandCount = _undoStack->count();
	if (currentIndex == _savedUndoIndex)
		return false;
	if (_savedUndoIndex < 0 || _savedUndoIndex > commandCount)
		return true;

	const int rangeBegin = std::min(currentIndex, _savedUndoIndex);
	const int rangeEnd = std::max(currentIndex, _savedUndoIndex);
	for (int index = rangeBegin; index < rangeEnd; ++index)
	{
		if (undoCommandAffectsDocument(_undoStack->command(index)))
			return true;
	}
	return false;
}

void ModelViewer::cleanupOrphanedMeshes()
{
	// Get current set of referenced UUIDs by scanning stack
	QSet<QUuid> currentlyReferenced = scanStackForReferencedUuids();

	// Find UUIDs that were in cache but no longer referenced
	QSet<QUuid> orphaned = _cachedReferencedUuids - currentlyReferenced;

	if (!orphaned.isEmpty())
	{
		// Permanently delete orphaned meshes from recycle bin
		for (const QUuid& uuid : orphaned)
		{
			_viewportWidget->permanentlyDeleteFromBin(uuid);
		}

		qDebug() << "Cleaned up" << orphaned.size()
			<< "orphaned mesh(es) from recycle bin";
	}

	// Update cache
	_cachedReferencedUuids = currentlyReferenced;
}

bool ModelViewer::saveMaterialsBeforeClose(bool quiet)
{
	// Get the material panel
	MaterialPropertiesPanel* materialPanel = predefinedMaterialsPanel;
	if (!materialPanel)
	{
		qWarning() << "Material panel not available for saving unsaved materials";
		return false;
	}

	// Get all unsaved material keys
	QSet<QString> unsavedKeys = materialPanel->getUnsavedMaterialKeys();
	if (unsavedKeys.isEmpty())
	{
		return true;  // Nothing to save
	}

	int savedCount = 0;
	int failedCount = 0;

	// Block signals during batch save to prevent "select a mesh" dialogs during tree refresh
	materialPanel->beginSaveUnsavedMaterials();

	// Save each unsaved material to the library
	for (const QString& key : unsavedKeys)
	{
		// Get cached material with metadata
		auto cachedIt = _materialCache.find(key);
		if (cachedIt == _materialCache.end())
		{
			qWarning() << "Material key not found in cache:" << key;
			failedCount++;
			continue;
		}

		const CachedMaterial& cached = cachedIt.value();
		QString groupLabel = cached.group;
		QString materialName = cached.name;
		const Material& material = cached.material;

		// Save to library using existing infrastructure
		// Pass nullptr as parent to suppress "Overwrite?" dialog during closeEvent
		// User already chose "Save All", so we auto-confirm overwrites
		QString errorMsg;
		bool success = MaterialLibraryWidget::saveUserMaterialToUserLocation(
			groupLabel,
			key,
			materialName,
			material,
			nullptr,  // No parent = no confirmation dialog
			&errorMsg
		);

		if (success)
		{
			// Remove from unsaved set
			materialPanel->removeMaterialFromUnsaved(key);
			_ownedUnsavedMaterials.remove(key);
			savedCount++;
		}
		else
		{
			failedCount++;
			qWarning() << "FAILED to save material:" << materialName;
			qWarning() << "  Key:" << key;
			qWarning() << "  Group:" << groupLabel;
			qWarning() << "  Error:" << errorMsg;
		}
	}

	// Unblock signals and refresh tree BEFORE showing dialogs
	// This prevents the tree refresh from triggering material selection signals
	// which would cause "Please select a mesh" warnings
	materialPanel->endSaveUnsavedMaterials();

	// Show result to user
	if (failedCount > 0)
	{
		QString msg = QString(tr("Saved %1 of %2 material(s). %3 failed to save."))
			.arg(savedCount)
			.arg(savedCount + failedCount)
			.arg(failedCount);
		QMessageBox::warning(this, tr("Save Materials - Partial Success"), msg);
		return false;  // Some materials failed to save
	}
	else if (savedCount > 0)
	{
		if (quiet)
			MainWindow::showStatusMessage(tr("Saved %n material(s) to the library.", nullptr, savedCount), 5000);
		else
		{
			QString msg = QString(tr("Successfully saved %1 material(s) to library.")).arg(savedCount);
			QMessageBox::information(this, tr("Materials Saved"), msg);
		}
		return true;  // All saved successfully
	}

	return true;  // Nothing needed saving
}

void ModelViewer::cleanupUnsavedMaterialsFromLibrary()
{
	// Remove ONLY unsaved materials CREATED BY THIS MDI from shared library when it closes
	// This allows other MDIs' unsaved materials to remain visible

	if (_ownedUnsavedMaterials.isEmpty())
		return;

	// Remove from shared material map - only owned materials
	auto& sharedMap = const_cast<QMap<QString, std::function<Material()>>&>(
		MaterialLibraryWidget::sharedMaterialMap());

	for (const QString& key : _ownedUnsavedMaterials)
	{
		sharedMap.remove(key);
	}

	// Remove from shared groups - only owned materials
	auto& mutableGroups = const_cast<QVector<QPair<QString, QVector<QPair<QString, QString>>>>&>(
		MaterialLibraryWidget::sharedGroups());

	for (auto& groupPair : mutableGroups)
	{
		// Remove only unsaved materials owned by this MDI
		auto& materials = groupPair.second;
		materials.erase(
			std::remove_if(materials.begin(), materials.end(),
				[this](const QPair<QString, QString>& item) {
					return _ownedUnsavedMaterials.contains(item.second);
				}),
			materials.end()
		);
	}

}

QSet<QUuid> ModelViewer::scanStackForReferencedUuids()
{
	QSet<QUuid> referenced;

	// Scan all commands in the undo stack
	int count = _undoStack->count();
	for (int i = 0; i < count; ++i)
	{
		const QUndoCommand* cmd = _undoStack->command(i);

		if (const auto* delCmd = dynamic_cast<const DeleteMeshCommand*>(cmd))
			referenced.unite(delCmd->getReferencedUuids());
		else if (const auto* dupCmd = dynamic_cast<const DuplicateCommand*>(cmd))
			referenced.unite(dupCmd->getReferencedUuids());
		else if (const auto* pasteCmd = dynamic_cast<const PasteCommand*>(cmd))
			referenced.unite(pasteCmd->getReferencedUuids());
		// CutCommand::getReferencedUuids() returns {} — nothing goes to the bin
	}

	return referenced;
}

void ModelViewer::updateDisplayList()
{
	_viewportWidget->setTransmissionEnabled(false);
	for (SceneMesh* mesh : _viewportWidget->getMeshStore())
	{
		const Material& mat = mesh->getMaterial();
		if (mat.hasTransmission() || mat.diffuseTransmissionFactor() > 0.0f)
		{
			_viewportWidget->setTransmissionEnabled(true);
			break;
		}
	}

	const bool shouldAutoFit = _viewportWidget->autoFitViewOnUpdate();
	_viewportWidget->setAutoFitViewOnUpdate(false);

	ImportDiagnostics::checkpoint("viewer.display-list-begin");
	_visibleMeshUuids = collectVisibleUuidsFromDisplayList();
	if (_progressiveLoadingEnabled)
	{
		const QList<QUuid> pendingSceneUuids = _viewportWidget->getPendingSceneUuids();
		for (const QUuid& uuid : pendingSceneUuids)
		{
			if (!uuid.isNull() && !_viewportWidget->isInitiallyHiddenImportMesh(uuid))
				_visibleMeshUuids.insert(uuid);
		}
	}
	ImportDiagnostics::checkpoint("viewer.display-list-visible-collected");
	applyVisibleMeshState(false);
	ImportDiagnostics::checkpoint("viewer.display-list-visibility-applied");

	++_treeRebuildGeneration;
	_treeRebuildPending = false;
	// A progressive load calls this after every paced batch; restarting a whole-tree rebuild each
	// time keeps the panel flickering and, on a large assembly, never lets it finish.
	if (!_treeRebuildDeferred)
		rebuildTreeFromCurrentState();
	ImportDiagnostics::checkpoint("viewer.display-list-tree-started");
	_viewportWidget->setAutoFitViewOnUpdate(shouldAutoFit);

	// Start the fit animation immediately using the bounding sphere already
	// computed by setDisplayList() above — no need to wait for the tree
	// rebuild.  Skip when the mesh store is empty (e.g. the initial show
	// before any file is loaded) to avoid fitting an empty / sentinel sphere.
	if (shouldAutoFit &&
		!_viewportWidget->getMeshStore().empty() &&
		_viewportWidget->cameraMode() == Camera::CameraMode::Orbit)
	{
		if (!_viewportWidget->isGltfCameraActive())
		{
			if (!_viewportWidget->getPendingSceneUuids().isEmpty() && !_animateProgressiveFitEnabled)
				_viewportWidget->fitAllImmediate();
			else
				_viewportWidget->fitAll();
		}
	}

	
}

void ModelViewer::updateSelectionStatusMessage()
{
	int count = static_cast<int>(treeWidgetModel->selectedMeshUuids().count());
	if (count)
	{
		QString noun = count > 1 ? tr("objects") : tr("object");
		MainWindow::showStatusMessage(QString(tr("Selected %1 %2")).arg(count).arg(noun));
	}
	else
		MainWindow::showStatusMessage(tr("No selection"), 2000);
}

void ModelViewer::showEvent(QShowEvent*)
{
	//showMaximized();
	if (_runningFirstTime)
	{
		updateDisplayList();
		_runningFirstTime = false;
	}
}

bool ModelViewer::eventFilter(QObject* watched, QEvent* event)
{
	if (watched == _navResizeHandle)
	{
		auto* me = static_cast<QMouseEvent*>(event);
		switch (event->type())
		{
		case QEvent::MouseButtonPress:
			if (me->button() == Qt::LeftButton)
			{
				_navResizeDragStartX = me->globalPosition().x();
				_navResizeDragStartWidth = _navigationOverlayWidth;
				// isNavigationInteracting() covers the drag for the rest of its
				// duration - a resize-drag counts as "still using the panel"
				// just as much as an open flyout counts for
				// TabbedViewportToolbar::isInteracting().
				_navResizeDragActive = true;
				return true;
			}
			break;

		case QEvent::MouseMove:
			if ((me->buttons() & Qt::LeftButton) && _viewportWidget)
			{
				constexpr int kMinWidth = 200;
				const int maxWidth = qMax(kMinWidth, _viewportWidget->width() / 2);
				const int delta = static_cast<int>(me->globalPosition().x() - _navResizeDragStartX);
				_navigationOverlayWidth = qBound(kMinWidth, _navResizeDragStartWidth + delta, maxWidth);
				updateNavigationOverlayGeometry();
				return true;
			}
			break;

		case QEvent::MouseButtonRelease:
			_navResizeDragActive = false;
			return true;

		default:
			break;
		}
	}

	if (watched == _navCollapseButton)
	{
		// The always-visible left-edge strip is the actual hover-sensitive
		// trigger now (replacing the old click-to-toggle) -
		// trackPointerForNavigation() (called from
		// ViewportWidget::mouseMoveEvent()) handles proximity from elsewhere
		// in the bare viewport; this handles the cursor actually reaching the
		// strip itself. Qt delivers Enter/Leave for the button directly (it's
		// the topmost widget under the cursor there), never routing through
		// ViewportWidget::mouseMoveEvent() at all - so this is the path
		// anyone hovering the visible strip actually hits, and needs the
		// same hover-intent delay as the proximity check, not an instant
		// reveal, or a quick cursor pass over the strip pops the panel open
		// exactly like the un-debounced proximity case did.
		if (event->type() == QEvent::Enter)
		{
			if (_navigationPinned)
				revealNavigation();
			else if (_navRevealDelayTimer && !_navRevealDelayTimer->isActive())
				_navRevealDelayTimer->start();
		}
		else if (event->type() == QEvent::Leave)
		{
			if (_navRevealDelayTimer)
				_navRevealDelayTimer->stop();
			if (!_navigationPinned && _navHideTimer)
				_navHideTimer->start();
		}
	}

	if (_treeRebuildPending &&
		(watched == treeWidgetModel || watched == treeWidgetModel->viewport()))
	{
		switch (event->type())
		{
		case QEvent::Enter:
		case QEvent::FocusIn:
		case QEvent::MouseButtonPress:
		case QEvent::MouseButtonDblClick:
		case QEvent::ContextMenu:
		case QEvent::KeyPress:
			rebuildTreeFromCurrentState();
			break;
		default:
			break;
		}
	}

	if (_treeVisibilityDirty &&
		(watched == treeWidgetModel || watched == treeWidgetModel->viewport()))
	{
		switch (event->type())
		{
		case QEvent::Enter:
		case QEvent::FocusIn:
		case QEvent::MouseButtonPress:
		case QEvent::MouseButtonDblClick:
		case QEvent::ContextMenu:
		case QEvent::KeyPress:
			syncTreeVisibilityFromModel();
			break;
		default:
			break;
		}
	}

	return QWidget::eventFilter(watched, event);
}

void ModelViewer::keyPressEvent(QKeyEvent* event)
{
	if (event->modifiers() == Qt::ControlModifier)
	{
		if (event->key() == Qt::Key_A)
		{
			selectAll();
		}
	}
	else if (event->modifiers() == Qt::AltModifier)
	{
		if (event->key() == Qt::Key_A)
			hideAllItems();
		if (event->key() == Qt::Key_C)
			centerScreen();
	}
	else if (event->modifiers() == Qt::ShiftModifier)
	{
		if (event->key() == Qt::Key_A)
			showAllItems();
	}
	else
	{
	}

	QWidget::keyPressEvent(event);
}

void ModelViewer::selectAll()
{
	if (treeWidgetModel->meshCount() > 0)
	{
		QSet<QUuid> toSelect;
		if (_viewportWidget->isVisibleSwapped())
		{
			// Visible-swapped mode: select the "hidden" meshes (unchecked)
			const QSet<QUuid> visible = getVisibleUuids();
			const auto& store = _viewportWidget->getMeshStore();
			for (size_t i = 0; i < store.size(); ++i)
			{
				QUuid uuid = _viewportWidget->getUuidByIndex(static_cast<int>(i));
				if (!visible.contains(uuid)) toSelect.insert(uuid);
			}
		}
		else
		{
			// Normal mode: select all visible (checked) meshes
			toSelect = getVisibleUuids();
		}
		treeWidgetModel->setSelectionByUuids(toSelect);
		handleTreeWidgetSelectionChanged();
	}
}

void ModelViewer::dragEnterEvent(QDragEnterEvent* event)
{
	if (event->mimeData()->hasUrls())
	{
		event->acceptProposedAction();
	}
}

void ModelViewer::dropEvent(QDropEvent* event)
{
	QStringList supportedExtensions = ModelViewerApplication::supportedImportExtensions();
	QApplication::setOverrideCursor(Qt::WaitCursor);
	foreach(const QUrl & url, event->mimeData()->urls())
	{
		QString fileName = url.toLocalFile();
		_lastOpenedDir = QFileInfo(fileName).path(); // store path for next time
		QFileInfo fi(fileName);
		QString extn = fi.suffix();
		if (!supportedExtensions[0].contains(extn, Qt::CaseInsensitive)
			&& extn != "mvf" && !isSupportedResultFile(fileName))
		{
			QMessageBox::critical(this, tr("Error"), url.toString() + tr("\nUnsupported file format: ") + extn);
		}
		else
		{
			if (isSupportedResultFile(fileName))
				openSimulationResultFile(fileName); // dropped onto a document: added to it
			else if (extn == "mvf")
			{
				// An .mvf is a whole session, not content to add: loading it here would clear this document's meshes and
				// every plot/simulation session on it - silently, with no unsaved-changes prompt. Open it as its own
				// document exactly like File > Open and a drop on the main window do (MainWindow::openFile() also
				// re-activates it if that file is already open).
				MainWindow::mainWindow()->openFile(fileName);
			}
			else
			{
				UVMethod method;
				QSettings settings(QCoreApplication::organizationName(), QCoreApplication::applicationName());
				bool remember = settings.value("RememberUVMethod", false).toBool();
				if (remember)
				{
					int value = settings.value("UVMethod", static_cast<int>(UVMethod::None)).toInt();
					method = static_cast<UVMethod>(value);
				}
				else
					method = askUserForUVMethod(this).method;
				QString errMsg;
				_progressiveLoadingEnabled = settings.value("checkProgressiveLoading", true).toBool();
				_animateProgressiveFitEnabled = settings.value("checkAnimateProgressiveFit", true).toBool();
				bool success = _viewportWidget->loadAssImpModel(fileName, method, errMsg, _progressiveLoadingEnabled);
				if (!success)
				{
					if (errMsg == "Model loading cancelled by user.")
					{
						continue;
					}
					QMessageBox::critical(this, tr("Error"), tr("Failed to load model: ") + fileName + "\n" + errMsg);
					continue;
				}
			}

			updateDisplayList();
		}
	}
	QApplication::restoreOverrideCursor();
}

void ModelViewer::resizeEvent(QResizeEvent* event)
{
	QWidget::resizeEvent(event);
	updateNavigationOverlayGeometry();
}

void ModelViewer::mouseMoveEvent(QMouseEvent* event)
{
	QWidget::mouseMoveEvent(event);
}


bool ModelViewer::cancelAnalysisIfBusy()
{
	// The analysis dialogs run a responsive nested event loop while their
	// background worker is active. Do not let closing this parent destroy a
	// dialog whose member function is still on the stack; request cancellation
	// and let the user close the document again once it has unwound.
	if (auto* dialog = findChild<SurfaceAnalysisDialog*>(QString(), Qt::FindDirectChildrenOnly);
		dialog && dialog->isComputationInFlight())
	{
		dialog->requestComputationCancel();
		return true;
	}
	if (auto* dialog = findChild<MassPropertiesDialog*>(QString(), Qt::FindDirectChildrenOnly);
		dialog && dialog->isComputationInFlight())
	{
		dialog->requestComputationCancel();
		return true;
	}
	return false;
}

bool ModelViewer::refreshModifiedForClose()
{
	// Check the live view state even if the timer has not ticked since the last edit.
	checkViewerStateDirty(true);
	return _documentModified;
}

int ModelViewer::unsavedMaterialCount() const
{
	return predefinedMaterialsPanel ? static_cast<int>(predefinedMaterialsPanel->getUnsavedMaterialKeys().size()) : 0;
}

UnsavedDocumentInfo ModelViewer::unsavedDocumentInfo() const
{
	UnsavedDocumentInfo info;
	info.name = documentBaseTitle();
	info.path = _currentFile;
	info.modified = _documentModified;
	info.unsavedMaterials = unsavedMaterialCount();
	if (_currentFile.isEmpty())
		info.kind = UnsavedDocumentInfo::Kind::Untitled;
	else if (QFileInfo(_currentFile).suffix().compare(QLatin1String("mvf"), Qt::CaseInsensitive) != 0)
		info.kind = UnsavedDocumentInfo::Kind::ImportedNotMvf;   // an imported file: Save asks for a .mvf name
	else
		info.kind = UnsavedDocumentInfo::Kind::Mvf;
	switch (diskState())
	{
	case DiskState::Changed: info.disk = UnsavedDocumentInfo::Disk::Changed; break;
	case DiskState::Missing: info.disk = UnsavedDocumentInfo::Disk::Missing; break;
	default: info.disk = UnsavedDocumentInfo::Disk::Unchanged; break;
	}
	return info;
}

bool ModelViewer::saveMaterialsQuietly()
{
	return saveMaterialsBeforeClose(true);
}

void ModelViewer::finalizeClose()
{
	// Unsaved materials are MDI-scoped and should not appear in other MDIs
	cleanupUnsavedMaterialsFromLibrary();
}

bool ModelViewer::confirmClose()
{
	// Check for unsaved materials first
	MaterialPropertiesPanel* materialPanel = predefinedMaterialsPanel;
	QSet<QString> unsavedKeys = materialPanel ? materialPanel->getUnsavedMaterialKeys() : QSet<QString>();

	if (!unsavedKeys.isEmpty())
	{
		int count = unsavedKeys.size();
		QString msg = QString(tr("You have %1 unsaved material(s). Do you want to save them?")).arg(count);

		QMessageBox::StandardButton reply = QMessageBox::question(
			this,
			tr("Unsaved Materials"),
			msg,
			QMessageBox::Yes | QMessageBox::No | QMessageBox::Cancel);

		if (reply == QMessageBox::Cancel)
			return false;
		if (reply == QMessageBox::Yes)
		{
			// Save all unsaved materials to library
			if (!saveMaterialsBeforeClose())
			{
				// Ask user if they want to close anyway
				int closeAnyway = QMessageBox::question(this,
					tr("Save Failed"),
					tr("Failed to save some materials. Close anyway?"),
					QMessageBox::Yes | QMessageBox::No,
					QMessageBox::No);

				if (closeAnyway != QMessageBox::Yes)
					return false;
			}
		}
		// If No, just proceed with closing (materials will be discarded)
	}

	if (refreshModifiedForClose())
	{
		auto ret = QMessageBox::question(this, tr("Unsaved Changes"),
			tr("Save changes to \"%1\" before closing?").arg(documentBaseTitle()),
			QMessageBox::Yes | QMessageBox::No | QMessageBox::Cancel,
			QMessageBox::Yes);
		if (ret == QMessageBox::Yes)
		{
			if (!save())
				return false;
		}
		else if (ret == QMessageBox::Cancel)
			return false;
	}
	return true;
}

void ModelViewer::closeEvent(QCloseEvent* event)
{
	if (cancelAnalysisIfBusy())
	{
		event->ignore();
		return;
	}

	// An application-level review (Exit, Close All) has already asked about this document.
	if (!_closeApproved && !confirmClose())
	{
		event->ignore();
		return;
	}

	finalizeClose();
	event->accept();
}

void ModelViewer::setCurrentFile(const QString& fileName)
{
	_currentFile = fileName;
	_documentSaved = true;
	_nonUndoDocumentDirty = false;
	resetViewerStateBaseline();
	_savedUndoIndex = _undoStack ? _undoStack->index() : 0;
	setDocumentModified(false);
}

QString ModelViewer::currentFile() const
{
	return _currentFile;
}

void ModelViewer::importModel()
{
	onFileImport();
}

void ModelViewer::exportModel()
{
	onFileExport();
}

void ModelViewer::setDocumentModified(bool modified)
{
	const bool changed = (_documentModified != modified);
	_documentModified = modified;
	refreshDocumentTitle();
	if (changed)
		emit documentModifiedChanged(_documentModified);
}

QString ModelViewer::documentBaseTitle() const
{
	return _currentFile.isEmpty()
		? tr("Session %1").arg(_sessionNumber)
		: QFileInfo(_currentFile).fileName();
}

void ModelViewer::refreshDocumentTitle()
{
	const QString baseTitle = documentBaseTitle();
	setWindowTitle(_documentModified ? tr("%1*").arg(baseTitle) : baseTitle);
}

void ModelViewer::setSessionNumber(int number)
{
	_sessionNumber = number;
	refreshDocumentTitle();
}

// View settings the MVF saves (display and rendering mode, shading, ground, floor, shadows, environment, skybox, lights, tone mapping, background,
// axis, clipping, ray tracing, up axis, exploded view, debug overlay) are part of the document: changing one makes it modified. Navigation and
// projection (orientation, pan, zoom, camera mode, projection, oblique mode) are saved too but are left out of the comparison
// (buildViewerStateJson(forDirtyCheck)). They are
// changed from many places (the panels, the toolbars, the menus), so the state is compared against the one at the last load or save instead of
// hooking every setter. A change of what the document holds
// (meshes added or removed, an import, an undo) re-bases the comparison for a couple of seconds, because those operations change the view too.
void ModelViewer::resetViewerStateBaseline()
{
	_viewerStateDirty = false;
	if (!_viewportWidget)
		return;
	_viewerStateBaseline = QJsonDocument(buildViewerStateJson(true)).toJson(QJsonDocument::Compact);
	_fullStateBaseline = QJsonDocument(buildViewerStateJson(false)).toJson(QJsonDocument::Compact);
	_viewerStateBaselineMeshCount = static_cast<int>(_viewportWidget->getMeshStore().size());
	_viewerStateSettleTicks = 0;
}

bool ModelViewer::hasUnsavedViewState() const
{
	if (!_viewportWidget || _fullStateBaseline.isEmpty())
		return true;   // nothing to compare against: treat as unsaved
	return QJsonDocument(buildViewerStateJson(false)).toJson(QJsonDocument::Compact) != _fullStateBaseline;
}

void ModelViewer::checkViewerStateDirty(bool closing)
{
	if (_documentLoading || !_viewportWidget || (!closing && !isVisible()))
		return;
	const int meshCount = static_cast<int>(_viewportWidget->getMeshStore().size());
	if (meshCount == 0)
	{
		resetViewerStateBaseline();
		return;
	}
	const QByteArray current = QJsonDocument(buildViewerStateJson(true)).toJson(QJsonDocument::Compact);
	if (!closing && meshCount != _viewerStateBaselineMeshCount)
	{
		_viewerStateBaseline = current;
		_viewerStateBaselineMeshCount = meshCount;
		_viewerStateSettleTicks = 2;
		if (_viewerStateDirty)
		{
			_viewerStateDirty = false;
			const bool undoDirty = hasUnsavedUndoDocumentChanges();
			setDocumentModified(_nonUndoDocumentDirty || undoDirty);
		}
		return;
	}
	if (_viewerStateBaseline.isEmpty() || (!closing && _viewerStateSettleTicks > 0))
	{
		if (_viewerStateSettleTicks > 0)
			--_viewerStateSettleTicks;
		_viewerStateBaseline = current;
		return;
	}
	const bool differs = current != _viewerStateBaseline;
	if (differs == _viewerStateDirty)
		return;
	_viewerStateDirty = differs;
	if (differs)
		_documentSaved = false;
	setDocumentModified(_nonUndoDocumentDirty || _viewerStateDirty || hasUnsavedUndoDocumentChanges());
}

void ModelViewer::markNonUndoDocumentModified()
{
	_nonUndoDocumentDirty = true;
	_documentSaved = false;
	setDocumentModified(true);
}

void ModelViewer::rememberFileOnDisk(const QString& fileName)
{
	const QFileInfo info(fileName);
	_trackedFile = fileName;
	_trackedModified = info.exists() ? info.lastModified() : QDateTime();
	_trackedSize = info.exists() ? info.size() : -1;
	_diskNotice = false;
}

ModelViewer::DiskState ModelViewer::diskState() const
{
	if (_trackedFile.isEmpty())
		return DiskState::Unchanged;
	const QFileInfo info(_trackedFile);   // a fresh object: nothing cached
	if (!info.exists())
		return DiskState::Missing;
	if (info.size() != _trackedSize || info.lastModified() != _trackedModified)
		return DiskState::Changed;
	return DiskState::Unchanged;
}

void ModelViewer::checkFileOnDisk()
{
	if (_documentLoading || _trackedFile.isEmpty())
		return;
	const DiskState state = diskState();
	if (state == DiskState::Unchanged)
	{
		_diskNotice = false;
		return;
	}
	if (_diskNotice)
		return;   // reported once per difference, not on every activation
	_diskNotice = true;
	const QString name = QFileInfo(_trackedFile).fileName();
	if (state == DiskState::Missing)
	{
		// The document is intact in memory: it counts as modified, so closing it offers to save it again, and Save writes the file again.
		markNonUndoDocumentModified();
		MainWindow::showStatusMessage(tr("%1 was deleted from disk. Save writes it again.").arg(name), 10000);
	}
	else
	{
		MainWindow::showStatusMessage(tr("%1 was changed on disk by another program. Saving will ask before overwriting it.").arg(name), 10000);
	}
}

bool ModelViewer::save()
{
	_lastSaveFailed = false;
	// If current file's extension is not .mvf, call saveAs
	// this way, user cannot accidentally overwrite non-mvf files
	QString ext = QFileInfo(_currentFile).suffix();
	if (ext.toLower() != "mvf")
	{
		return saveAs();
	}

	if (_currentFile.isEmpty())
	{
		return saveAs();
	}

	return writeDocument(_currentFile, false);
}

bool ModelViewer::writeDocument(QString fileName, bool force)
{
	_lastSaveFailed = false;
	// Nothing to write: neither the content nor any saved state (the camera included) differs from the file, and the file is still there.
	// Save is available for every document with content, so a repeated click must not rewrite the file for nothing.
	if (!force && !_documentModified && !hasUnsavedViewState() && QFileInfo::exists(fileName))
	{
		MainWindow::showStatusMessage(tr("Nothing to save"), 2000);
		return true;
	}

	// The file changed on disk since this document read or wrote it (another program, another ModelViewer): saving would overwrite that.
	// A deleted file is simply written again.
	if (!_trackedFile.isEmpty() && QFileInfo(_trackedFile) == QFileInfo(fileName) && diskState() == DiskState::Changed)
	{
		QMessageBox box(QMessageBox::Warning, tr("File changed on disk"),
			tr("%1 was changed on disk since it was opened or last saved, by another program or another ModelViewer.\n\n"
			   "Saving overwrites those changes.").arg(QFileInfo(fileName).fileName()), QMessageBox::NoButton, this);
		QPushButton* overwrite = box.addButton(tr("Overwrite"), QMessageBox::DestructiveRole);
		QPushButton* saveUnderAnotherName = box.addButton(tr("Save As..."), QMessageBox::ActionRole);
		QPushButton* cancel = box.addButton(tr("Cancel"), QMessageBox::RejectRole);
		box.setDefaultButton(cancel);
		box.exec();
		if (box.clickedButton() == saveUnderAnotherName)
			return saveAs();
		if (box.clickedButton() != overwrite)
			return false;
	}

	if (!promptSimulationSaveOptions())
		return false; // cancelled

	if (saveToFile(fileName))
	{
		_currentFile = fileName;
		rememberFileOnDisk(fileName);
		_documentSaved = true;
		_nonUndoDocumentDirty = false;
		resetViewerStateBaseline();
		_savedUndoIndex = _undoStack ? _undoStack->index() : 0;
		setDocumentModified(false);
		if (!_simulationSaveNotes.isEmpty())
			MainWindow::showStatusMessage(tr("File saved - %1").arg(_simulationSaveNotes.join(QLatin1Char(' '))), 8000);
		else
			MainWindow::showStatusMessage(tr("File saved"), 2000);
		return true;
	}
	else
	{
		_lastSaveFailed = true;
		QMessageBox::critical(this, tr("Error"), tr("Failed to save file: %1").arg(fileName));
		return false;
	}
}

bool ModelViewer::saveAs()
{
	_lastSaveFailed = false;
	// Set the filter for .mvf files
	QString filter = tr("Model Viewer Files (*.mvf)");
	QString fileName = QFileDialog::getSaveFileName(this, tr("Save Model"), currentFile(), filter);

	if (fileName.isEmpty())
		return false;

	// Ensure the file has the .mvf extension
	if (!fileName.endsWith(".mvf", Qt::CaseInsensitive))
		fileName += ".mvf";

	return writeDocument(fileName, true);   // the chosen file is written even when the document has nothing new to save
}

void ModelViewer::setDocumentSaved(bool saved)
{
	_documentSaved = saved;
	if (saved)
	{
		setWindowTitle(tr("%1").arg(QFileInfo(_currentFile).fileName()));
	}
	else
	{
		setWindowTitle(tr("%1*").arg(QFileInfo(_currentFile).fileName()));
	}
}

QString ModelViewer::getLastOpenedDir()
{
	return _lastOpenedDir;
}

void ModelViewer::setLastOpenedDir(const QString& lastOpenedDir)
{
	_lastOpenedDir = lastOpenedDir;
}

QString ModelViewer::getLastSelectedFilter()
{
	return _lastSelectedFilter;
}

void ModelViewer::setLastSelectedFilter(const QString& lastSelectedFilter)
{
	_lastSelectedFilter = lastSelectedFilter;
}

void ModelViewer::showContextMenu(const QPoint& pos)
{
	setFocus();
	ImportDiagnostics::checkpoint("tree.contextmenu-begin");

	const bool clickedAssembly = treeWidgetModel->isAssemblyAt(pos);

	// Run ensureAssemblySelectionAt once to determine whether there are any
	// mesh descendants (used to decide which menu sections to show).
	if (clickedAssembly)
		treeWidgetModel->ensureAssemblySelectionAt(pos);
	ImportDiagnostics::checkpoint("tree.contextmenu-ensure-end");

	// NOT hasMeshSelection(): on a first right-click of a previously
	// unselected assembly, ensureAssemblySelectionAt() above selects only
	// the assembly item itself (under blocked signals) - hasMeshSelection()
	// only checks whether a SELECTED item is itself a leaf, so it would read
	// false here even though the assembly has mesh descendants, hiding the
	// entire mesh-operations section (Duplicate, Delete, ...) on that first
	// click. selectedMeshUuids() correctly expands an assembly selection to
	// its leaf descendants via collectLeaves(), matching what the menu
	// actions below actually operate on (expandThen() re-expands the same
	// way right before running).
	const bool hasMeshes = !treeWidgetModel->selectedMeshUuids().isEmpty();

	if (!hasMeshes && !clickedAssembly) return;

	const SceneNode* assemblyNode = clickedAssembly
	    ? treeWidgetModel->nodeAt(pos)
	    : nullptr;

	// A single-mesh assembly is treated as a redundant wrapper around that
	// one mesh, not a real grouping - same rule ToolsToolbar's
	// meshToolDisabledReasons() already uses to decide when Duplicate is
	// available (see its own comment there).
	const bool singleMeshAssembly = clickedAssembly && assemblyNode
	    && _sceneGraph->collectMeshUuids(assemblyNode).size() == 1;

	// Visual feedback: narrow the highlight to just the right-clicked node.
	// Save the full selection so we can restore it if the user dismisses.
	const QSet<QUuid> savedSelection = getSelectedUuids();
	ImportDiagnostics::checkpoint("tree.contextmenu-saved-selection", -1, savedSelection.size());
	if (clickedAssembly)
		treeWidgetModel->highlightSingleItemAt(pos);
	ImportDiagnostics::checkpoint("tree.contextmenu-highlight-end");

	// Flag set by any action that intentionally changes selection state.
	// If the menu is dismissed without an action, savedSelection is restored.
	bool actionTaken = false;

	// For assembly right-clicks each mesh-op action must re-expand the
	// selection to the full subtree right before it runs, because
	// highlightSingleItemAt narrowed it to a single item.
	// We collect the UUIDs directly instead of relying on ensureAssemblySelectionAt,
	// which is a no-op when the assembly item is already selected.
	auto expandThen = [&](auto fn) {
		return [this, clickedAssembly, assemblyNode, &actionTaken, fn]() mutable {
			actionTaken = true;
			if (clickedAssembly && assemblyNode)
			{
				const QList<QUuid> uuids = _sceneGraph->collectMeshUuids(assemblyNode);
				setSelectionWithoutUndo(QSet<QUuid>(uuids.begin(), uuids.end()));
			}
			fn();
		};
	};

	QMenu myMenu;

	// ---- Expand / Collapse (assembly only) ---------------------------------
	if (clickedAssembly && treeWidgetModel->hasChildrenAt(pos))
	{
		myMenu.addAction(QIcon(QPixmap(":/icons/res/expand.png")),
		    tr("Expand/Collapse to 1st Level"), treeWidgetModel,
		    [this, pos]() { treeWidgetModel->expandOneLevelAt(pos); });

		myMenu.addAction(QIcon(QPixmap(":/icons/res/expandall.png")),
		    tr("Expand All Children"), treeWidgetModel,
		    [this, pos]() { treeWidgetModel->expandSubtreeAt(pos); });

		myMenu.addSeparator();

		myMenu.addAction(QIcon(QPixmap(":/icons/res/collapse.png")),
		    tr("Collapse All Children"), treeWidgetModel,
		    [this, pos]() { treeWidgetModel->collapseAllBelowAt(pos); });

		myMenu.addSeparator();
	}

	// ---- Select Parent -------------------------------------------------------
	// Grouped with Expand/Collapse above as one contiguous "navigate the
	// hierarchy" cluster (look downward into the subtree, then upward to the
	// container) rather than leading the whole menu - it's reached for less
	// often than Expand/Collapse on a freshly right-clicked item, so it
	// doesn't need top billing, just a stable home next to the other
	// no-side-effect navigation actions.
	//
	// Uses the clicked tree item's own QTreeWidgetItem::parent(), NOT the
	// SceneGraph's structural SceneNode::parent - a childless "pure mesh
	// holder" SceneNode has its meshes flattened directly into its
	// grandparent's tree item (see buildSubtree()'s leaf-optimization,
	// SceneTreeWidget.cpp), so a mesh's true SceneNode owner frequently has
	// no tree item of its own at all (findNodeForMesh()'s uuid then matches
	// nothing in the tree - confirmed dead end). Asking the tree for its own
	// parent item instead always matches what's actually displayed, for
	// both a clicked mesh leaf and a clicked assembly alike.
	{
		QTreeWidgetItem* clickedItem = treeWidgetModel->itemAt(pos);
		QTreeWidgetItem* parentItem = clickedItem ? clickedItem->parent() : nullptr;
		const QUuid parentUuid = parentItem
			? parentItem->data(0, SceneTreeWidget::NodeUuidRole).value<QUuid>()
			: QUuid();

		if (!parentUuid.isNull())
		{
			myMenu.addAction(QIcon(":/icons/res/select_parent.png"), tr("Select Parent"), this, [this, parentUuid, &actionTaken]() {
				actionTaken = true;
				treeWidgetModel->selectNodeByUuid(parentUuid);
			});
			myMenu.addSeparator();
		}
	}

	// ---- Rename --------------------------------------------------------------
	// Double-click expands/collapses an assembly, so renaming has its own entry (and F2).
	if (treeWidgetModel->itemAt(pos))
	{
		myMenu.addAction(tr("Rename	F2"), this, [this, pos, &actionTaken]() {
			actionTaken = true;
			treeWidgetModel->beginRenameAt(pos);
		});
		myMenu.addSeparator();
	}

	// ---- Copy / Cut --------------------------------------------------------
	myMenu.addAction(QIcon(":/icons/res/copy.png"), tr("Copy") + QLatin1Char('\t') + QKeySequence(QKeySequence::Copy).toString(QKeySequence::NativeText), this, [this, &actionTaken]() {
		actionTaken = true;
		copySelectedItems();
	});

	myMenu.addAction(QIcon(":/icons/res/cut.png"), tr("Cut") + QLatin1Char('\t') + QKeySequence(QKeySequence::Cut).toString(QKeySequence::NativeText), this, [this, &actionTaken]() {
		actionTaken = true;
		cutSelectedItems();
	});

	// ---- Paste (assembly target only, clipboard must be non-empty) ---------
	if (clickedAssembly && assemblyNode && !s_clipboard.isEmpty())
	{
		myMenu.addAction(QIcon(":/icons/res/paste.png"), tr("Paste") + QLatin1Char('\t') + QKeySequence(QKeySequence::Paste).toString(QKeySequence::NativeText), this,
		    [this, assemblyNode, &actionTaken]() {
		        actionTaken = true;
		        pasteIntoSelectedNode(assemblyNode);
		    });
	}

	// ---- Import Units (synthetic file node only) ---------------------------
	// SceneNode::importUnit lives on the synthetic per-import file node, not
	// on an assembly/leaf mesh within it - see LengthUnits.h's own doc
	// comment for the resolution order this sets the first link of. Reached
	// here (not from Mass Properties/Surface Analysis themselves) because a
	// unit is a property of one imported FILE, not of whatever multi-mesh
	// selection happens to be open in one of those dialogs at the time.
	if (clickedAssembly && assemblyNode && assemblyNode->isSynthetic)
	{
		// Deliberately does NOT set actionTaken - this action never touches
		// the mesh selection (unlike the expandThen()-wrapped actions below,
		// or Select Parent above, which both deliberately establish a new
		// real selection). Leaving actionTaken false lets the "no action
		// taken" path at the bottom of this function restore the real
		// pre-click selection (savedSelection), undoing
		// highlightSingleItemAt()'s purely-visual, signal-blocked narrowing
		// above - without this, the tree/viewport are left in that
		// transient single-item state with no real selection underneath it,
		// so a later empty-viewport click has nothing valid to clear.
		myMenu.addAction(QIcon(":/icons/res/import_units.png"), tr("Import Units..."), this, [this, nodeUuid = assemblyNode->nodeUuid]() {
			if (SceneNode* fileNode = _sceneGraph->findNodeByUuid(nodeUuid))
				showImportUnitsDialog(fileNode);
		});
		myMenu.addSeparator();
	}

	// ---- Purge Redundant Nodes (any assembly node - collapses redundant single-mesh wrapper nodes within its own
	// subtree only; see purgeRedundantAssemblyNodes()'s own doc comment). Same "does not set actionTaken" reasoning
	// as Import Units just above - this reorganizes structure below the clicked node, not the mesh selection. ----
	if (clickedAssembly && assemblyNode)
	{
		myMenu.addAction(QIcon(":/icons/res/ungroup_captures.png"), tr("Purge Redundant Nodes"), this,
		    [this, nodeUuid = assemblyNode->nodeUuid]() {
		        if (SceneNode* node = _sceneGraph->findNodeByUuid(nodeUuid))
		            purgeRedundantAssemblyNodes(node);
		    });
		myMenu.addSeparator();
	}

	// ---- Mesh operations ---------------------------------------------------
	if (hasMeshes)
	{
		myMenu.addSeparator();
		myMenu.addAction(QIcon(":/icons/res/center_screen.png"), tr("Center Screen"), this, expandThen([this]() { centerScreen(); }));
		myMenu.addAction(QIcon(":/icons/res/transformations.png"), tr("Transformations"), this, expandThen([this]() { showTransformationsPage(); }));
		myMenu.addAction(QIcon(":/icons/res/material.png"), tr("Edit Material"), this, expandThen([this]() { editMeshMaterial(); }));
		myMenu.addSeparator();
		myMenu.addAction(QIcon(":/icons/res/hide.png"), tr("Hide"), this, expandThen([this]() { hideSelectedItems(); }));
		myMenu.addAction(QIcon(":/icons/res/show.png"), tr("Show"), this, expandThen([this]() { showSelectedItems(); }));
		myMenu.addAction(QIcon(":/icons/res/show_only.png"), tr("Show Only"), this, expandThen([this]() { showOnlySelectedItems(); }));
		myMenu.addSeparator();
		// Duplicate is deliberately a leaf-only shortcut (see c5686ad's commit
		// message): it clones each mesh flatly back into its own existing
		// parent, with no new mirrored assembly subtree - Copy+Paste is the
		// hierarchy-preserving path for assembly-level duplication. Split/
		// Merge have no such concern (neither reproduces assembly structure -
		// they just insert/combine specific meshes wherever they already
		// live), so unlike Duplicate they're available for assembly clicks too.
		// A single-mesh assembly is the one exception: it's a redundant
		// wrapper around exactly one mesh, so Duplicate sees through it the
		// same way the ToolsToolbar's Duplicate button already does - only a
		// genuine multi-mesh assembly still hides this entry.
		if (!clickedAssembly || singleMeshAssembly)
			myMenu.addAction(QIcon(":/icons/res/duplicate_meshes.png"), tr("Duplicate"), this, expandThen([this]() { duplicateSelectedItems(); }));
		myMenu.addAction(QIcon(":/icons/res/split_by_connectivity.png"), tr("Split by Connectivity"), this, expandThen([this]() { splitSelectedMeshesByConnectivity(); }));
		myMenu.addAction(QIcon(":/icons/res/merge_by_adjacency.png"), tr("Merge by Adjacency"), this, expandThen([this]() { mergeSelectedMeshesByAdjacency(); }));
		myMenu.addAction(QIcon(":/icons/res/merge_selected.png"), tr("Merge Selected"), this, expandThen([this]() { mergeSelectedMeshes(); }));
		myMenu.addAction(QIcon(":/icons/res/mesh_union.png"), tr("Mesh Union"), this, expandThen([this]() { unionSelectedMeshes(); }));
		myMenu.addAction(QIcon(":/icons/res/group_meshes.png"), tr("Group"), this, expandThen([this]() { groupSelectedMeshes(); }));
		myMenu.addAction(QIcon(":/icons/res/delete.png"), tr("Delete"), this, expandThen([this]() { deleteSelectedItems(); }));
		myMenu.addSeparator();
		myMenu.addAction(QIcon(":/icons/res/mesh_info.png"), tr("Mesh Info"), this, expandThen([this]() { displaySelectedMeshInfo(); }));
	}

	ImportDiagnostics::checkpoint("tree.contextmenu-built");
	myMenu.exec(treeWidgetModel->mapMenuToGlobal(pos));

	// If no action was taken (menu dismissed), restore the previous selection.
	if (!actionTaken)
	{
		// Restoring must neither scroll nor expand: scrolling to the first selected mesh
		// opens every ancestor, which undid Expand/Collapse to 1st Level and Collapse All.
		treeWidgetModel->setRevealOnSelect(false);
		setSelectionWithoutUndo(savedSelection);
		treeWidgetModel->setRevealOnSelect(true);
	}
	ImportDiagnostics::checkpoint("tree.contextmenu-end");
}

void ModelViewer::centerScreen()
{
	std::vector<int> selectedIDs = getSelectedIDs();
	_viewportWidget->centerScreen(selectedIDs);
}

void ModelViewer::copySelectedItems()
{
	// Starting a new Copy always resets the clipboard outright (same as any
	// OS clipboard - a new Copy replaces whatever was there before,
	// regardless of which document it came from).
	s_clipboard.clear();
	s_clipboardSourceViewer = this;
	++s_clipboardGeneration;

	// Collect selected assemblies (deduplicated against each other below)
	QList<const SceneNode*> assemblies = treeWidgetModel->selectedAssemblyNodes();
	QList<QUuid> leafUuids = treeWidgetModel->selectedMeshUuids();

	// Build set of all mesh UUIDs covered by selected assemblies so we can
	// skip leaf entries that are already inside a copied subtree.
	QSet<QUuid> coveredByAssembly;
	for (const SceneNode* node : assemblies)
	{
		for (const QUuid& uuid : _sceneGraph->collectMeshUuids(node))
			coveredByAssembly.insert(uuid);
	}

	// Also skip assemblies that are descendants of another selected assembly.
	// Build a set of all assembly node UUIDs for quick ancestor lookup.
	QSet<QUuid> selectedAssemblyUuids;
	for (const SceneNode* node : assemblies)
		selectedAssemblyUuids.insert(node->nodeUuid);

	auto hasSelectedAncestor = [&](const SceneNode* node) -> bool {
		for (const SceneNode* p = node->parent; p; p = p->parent)
			if (selectedAssemblyUuids.contains(p->nodeUuid))
				return true;
		return false;
	};

	// Add top-level assembly entries
	for (const SceneNode* node : assemblies)
	{
		if (hasSelectedAncestor(node))
			continue;  // covered by a higher selected assembly

		ClipboardEntry entry;
		entry.isLeaf       = false;
		entry.assemblyRoot = snapshotSceneNode(node);
		s_clipboard.append(entry);
	}

	// Add standalone leaf entries (not covered by any selected assembly)
	for (const QUuid& uuid : leafUuids)
	{
		if (coveredByAssembly.contains(uuid))
			continue;

		ClipboardEntry entry;
		entry.isLeaf   = true;
		entry.leafUuid = uuid;
		s_clipboard.append(entry);
	}
}

void ModelViewer::cutSelectedItems()
{
	// Same deduplication logic as copySelectedItems, but entries are
	// tagged isCut=true and carry source location UUIDs.
	s_clipboard.clear();
	s_clipboardSourceViewer = this;
	++s_clipboardGeneration;

	QList<const SceneNode*> assemblies = treeWidgetModel->selectedAssemblyNodes();
	QList<QUuid>            leafUuids  = treeWidgetModel->selectedMeshUuids();

	QSet<QUuid> coveredByAssembly;
	for (const SceneNode* node : assemblies)
		for (const QUuid& uuid : _sceneGraph->collectMeshUuids(node))
			coveredByAssembly.insert(uuid);

	QSet<QUuid> selectedAssemblyUuids;
	for (const SceneNode* node : assemblies)
		selectedAssemblyUuids.insert(node->nodeUuid);

	auto hasSelectedAncestor = [&](const SceneNode* node) -> bool {
		for (const SceneNode* p = node->parent; p; p = p->parent)
			if (selectedAssemblyUuids.contains(p->nodeUuid))
				return true;
		return false;
	};

	QSet<QUuid> cutMeshUuids;
	QSet<QUuid> cutNodeUuids;

	for (const SceneNode* node : assemblies)
	{
		if (hasSelectedAncestor(node))
			continue;

		ClipboardEntry entry;
		entry.isLeaf             = false;
		entry.isCut              = true;
		entry.cutNodeUuid        = node->nodeUuid;
		entry.cutSourceNodeUuid  = node->parent ? node->parent->nodeUuid : QUuid();
		entry.cutSourcePosition  = node->parent
		    ? node->parent->children.indexOf(const_cast<SceneNode*>(node))
		    : 0;
		s_clipboard.append(entry);

		cutNodeUuids.insert(node->nodeUuid);
		for (const QUuid& uuid : _sceneGraph->collectMeshUuids(node))
			cutMeshUuids.insert(uuid);
	}

	for (const QUuid& uuid : leafUuids)
	{
		if (coveredByAssembly.contains(uuid))
			continue;

		SceneNode* owner = _sceneGraph->findNodeForMesh(uuid);

		ClipboardEntry entry;
		entry.isLeaf            = true;
		entry.isCut             = true;
		entry.leafUuid          = uuid;
		entry.cutSourceNodeUuid = owner ? owner->nodeUuid : QUuid();
		entry.cutSourcePosition = owner ? owner->meshUuids.indexOf(uuid) : 0;
		s_clipboard.append(entry);

		cutMeshUuids.insert(uuid);
	}

	if (s_clipboard.isEmpty())
		return;

	treeWidgetModel->markAsCut(cutMeshUuids, cutNodeUuids);
	_undoStack->push(new CutCommand(this, _viewportWidget, s_clipboard,
	                                cutMeshUuids, cutNodeUuids));
}

void ModelViewer::clearCutMarks(quint64 generation)
{
	// No-op if some other document has since taken over the clipboard
	// (Copy/Cut bumps s_clipboardGeneration) - an Undo/Redo reaching this
	// call from deep in a stale command must not clobber whichever
	// document's clipboard is actually current now.
	if (generation != s_clipboardGeneration)
		return;

	s_clipboard.clear();
	treeWidgetModel->clearCutMarks();
}

void ModelViewer::reapplyCutMarks(quint64 generation,
                                  const QList<ClipboardEntry>& entries,
                                  const QSet<QUuid>&           meshUuids,
                                  const QSet<QUuid>&           nodeUuids)
{
	if (generation != s_clipboardGeneration)
		return;

	s_clipboard = entries;
	treeWidgetModel->markAsCut(meshUuids, nodeUuids);
}

void ModelViewer::validateCutClipboard()
{
	// The clipboard may currently belong to a different document (Copy/Cut
	// ran there, not here) - only that document's own structural changes
	// are allowed to invalidate it. Without this, editing ANY document
	// would wipe out a cut pending in some other, unrelated document.
	if (s_clipboardSourceViewer.data() != this)
		return;

	if (s_clipboard.isEmpty())
		return;

	// Only validate cut-mode clipboard entries.
	bool anyCut = false;
	for (const ClipboardEntry& e : s_clipboard)
		if (e.isCut) { anyCut = true; break; }

	if (!anyCut)
		return;

	for (const ClipboardEntry& entry : s_clipboard)
	{
		if (!entry.isCut)
			continue;

		if (entry.isLeaf)
		{
			if (!_sceneGraph->findNodeForMesh(entry.leafUuid))
			{
				invalidateCutClipboard();
				return;
			}
		}
		else
		{
			if (!_sceneGraph->findNodeByUuid(entry.cutNodeUuid))
			{
				invalidateCutClipboard();
				return;
			}
		}
	}
}

void ModelViewer::validateVariantData()
{
	if (!_sceneGraph || !_viewportWidget)
		return;

	const QStringList files = _sceneGraph->filesWithVariants();
	if (files.isEmpty())
		return;

	const std::vector<SceneMesh*> meshes = _viewportWidget->getMeshStore();

	for (const QString& sourceFile : files)
	{
		// A mesh counts as live only if it matches the source file AND is
		// still registered in the SceneGraph. Meshes removed by a delete
		// command are unregistered from the graph immediately but may linger
		// in the store until the deferred cleanup pass runs.
		const bool hasLiveMesh = std::any_of(meshes.begin(), meshes.end(),
			[&](SceneMesh* m)
			{
				return m
				    && m->getSourceFile() == sourceFile
				    && _sceneGraph->findNodeForMesh(m->uuid()) != nullptr;
			});

		if (!hasLiveMesh)
			_sceneGraph->clearVariantData(sourceFile);
	}
}

void ModelViewer::validateAnimationData()
{
	if (!_sceneGraph || !_viewportWidget)
		return;

	const QStringList files = _sceneGraph->filesWithAnimations();
	if (files.isEmpty())
		return;

	const std::vector<SceneMesh*> meshes = _viewportWidget->getMeshStore();
	for (const QString& sourceFile : files)
	{
		const bool hasLiveMesh = std::any_of(meshes.begin(), meshes.end(),
			[&](SceneMesh* mesh)
			{
				return mesh
					&& mesh->getSourceFile() == sourceFile
					&& _sceneGraph->findNodeForMesh(mesh->uuid()) != nullptr;
			});

		if (!hasLiveMesh)
		{
			_sceneGraph->clearAnimationData(sourceFile);
			// Also drop ViewportWidget's cached runtime (default transforms, UUID
			// lookup tables) for this file and stop playback if it was active.
			_viewportWidget->clearAnimationRuntimeForFile(sourceFile);
		}
	}
}

void ModelViewer::validateCameraData()
{
	if (!_sceneGraph || !_viewportWidget)
		return;

	const QStringList files = _sceneGraph->filesWithGltfCameras();
	const std::vector<SceneMesh*>& meshes = _viewportWidget->getMeshStore();

	for (const QString& sourceFile : files)
	{
		const bool hasLiveMesh = std::any_of(meshes.cbegin(), meshes.cend(),
			[&](SceneMesh* mesh)
			{
				return mesh
					&& mesh->getSourceFile() == sourceFile
					&& _sceneGraph->findNodeForMesh(mesh->uuid()) != nullptr;
			});

		if (!hasLiveMesh)
		{
			// If the active glTF camera belongs to this file, revert to system camera.
			if (_viewportWidget->activeGltfCameraFile() == sourceFile)
				_viewportWidget->resetToSystemCamera();

			_sceneGraph->clearGltfCameraData(sourceFile);
		}
	}
}

void ModelViewer::validateLightData()
{
	if (!_sceneGraph || !_viewportWidget)
		return;

	const QStringList files = _sceneGraph->filesWithLights();
	const std::vector<SceneMesh*>& meshes = _viewportWidget->getMeshStore();

	for (const QString& sourceFile : files)
	{
		// User-added lights belong to the scene and have no mesh of their own.
		if (SceneGraph::isUserLightsKey(sourceFile))
			continue;

		const bool hasLiveMesh = std::any_of(meshes.cbegin(), meshes.cend(),
			[&](SceneMesh* mesh)
			{
				return mesh
					&& mesh->getSourceFile() == sourceFile
					&& _sceneGraph->findNodeForMesh(mesh->uuid()) != nullptr;
			});

		if (!hasLiveMesh)
			_sceneGraph->clearLightData(sourceFile);
	}
}

void ModelViewer::invalidateCutClipboard()
{
	s_clipboard.clear();
	treeWidgetModel->clearCutMarks();
}

ClipboardNode ModelViewer::snapshotSceneNode(const SceneNode* n)
{
	ClipboardNode cn;
	cn.name           = n->name;
	cn.localTransform = n->localTransform;
	cn.meshUuids      = n->meshUuids;
	for (const SceneNode* child : n->children)
		cn.children.append(snapshotSceneNode(child));
	return cn;
}

SceneNode* ModelViewer::cloneClipboardSubtree(const ClipboardNode& cn, SceneNode* parent,
                                              ViewportWidget* srcVp, bool resolveTextures,
                                              QList<QUuid>& allUuids)
{
	SceneNode* node      = new SceneNode();
	node->nodeUuid       = QUuid::createUuid();
	node->name           = cn.name;
	node->localTransform = cn.localTransform;
	node->parent         = parent;

	for (const QUuid& srcUuid : cn.meshUuids)
	{
		SceneMesh* original = srcVp->getMeshByUuid(srcUuid);
		if (!original) continue;

		SceneMesh* clone = original->clone();
		clone->setName(_viewportWidget->generateUniqueMeshName(original->getName()));
		_viewportWidget->addToDisplay(clone);
		if (resolveTextures)
		{
			const Material resolved = ViewportWidget::resolveMaterialTextures(_viewportWidget, clone->getMaterial());
			clone->setTextureMaps(resolved);
		}

		node->meshUuids.append(clone->uuid());
		allUuids.append(clone->uuid());
	}

	for (const ClipboardNode& childCn : cn.children)
		node->children.append(cloneClipboardSubtree(childCn, node, srcVp, resolveTextures, allUuids));

	return node;
}

// A mesh listed directly on the document's invisible root belongs to no node: the scene tree, the exporters and the MVF
// writer all walk root->children only, so such a mesh shows in the viewport but not in the tree, and is dropped on export
// and on save. A leaf pasted at the top level (the only place an empty document offers Paste) therefore gets its own node.
//
// A mesh is drawn at the world transform of its node chain (its scene render transform); the MVF stores only the node
// matrices and rebuilds that transform on load. The new node therefore carries the mesh's current scene render transform
// as its own matrix, so the mesh does not move when the document is saved and reopened.
static aiMatrix4x4 aiFromQt(const QMatrix4x4& m)
{
	aiMatrix4x4 out;
	out.a1 = m(0, 0); out.a2 = m(0, 1); out.a3 = m(0, 2); out.a4 = m(0, 3);
	out.b1 = m(1, 0); out.b2 = m(1, 1); out.b3 = m(1, 2); out.b4 = m(1, 3);
	out.c1 = m(2, 0); out.c2 = m(2, 1); out.c3 = m(2, 2); out.c4 = m(2, 3);
	out.d1 = m(3, 0); out.d2 = m(3, 1); out.d3 = m(3, 2); out.d4 = m(3, 3);
	return out;
}

static QMatrix4x4 qtFromAi(const aiMatrix4x4& m)
{
	QMatrix4x4 out;
	out.setRow(0, QVector4D(m.a1, m.a2, m.a3, m.a4));
	out.setRow(1, QVector4D(m.b1, m.b2, m.b3, m.b4));
	out.setRow(2, QVector4D(m.c1, m.c2, m.c3, m.c4));
	out.setRow(3, QVector4D(m.d1, m.d2, m.d3, m.d4));
	return out;
}

// World transform of a node: the product of the local matrices from the document root down to it.
static QMatrix4x4 nodeWorldTransform(const SceneNode* node)
{
	QList<const SceneNode*> chain;
	for (const SceneNode* n = node; n; n = n->parent)
		chain.prepend(n);
	QMatrix4x4 world;
	for (const SceneNode* n : chain)
		world = world * qtFromAi(n->localTransform);
	return world;
}

static bool sameTransform(const QMatrix4x4& a, const QMatrix4x4& b)
{
	for (int r = 0; r < 4; ++r)
		for (int c = 0; c < 4; ++c)
			if (std::abs(a(r, c) - b(r, c)) > 1e-5f * std::max(1.0f, std::abs(a(r, c))))
				return false;
	return true;
}

// The matrix a new node under `parent` needs so that a mesh drawn at `meshWorld` stays where it is once the MVF has rebuilt
// its transform from the node chain: parentWorld * local = meshWorld.
static QMatrix4x4 localForMeshWorld(const SceneNode* parent, const QMatrix4x4& meshWorld)
{
	return nodeWorldTransform(parent).inverted() * meshWorld;
}

// True when a mesh pasted directly into `parent` would be rebuilt at another place than it is drawn at.
static bool pasteNeedsWrapper(const SceneGraph* sceneGraph, const SceneNode* parent, const QMatrix4x4& meshWorld)
{
	return parent == sceneGraph->root() || !sameTransform(nodeWorldTransform(parent), meshWorld);
}

// Where the MVF would rebuild a mesh: the world transform of its own node chain. That, not the mesh's live render transform,
// is what the wrapper has to reproduce, so a paste into a node with the same chain adds nothing and behaves as it always did.
static QMatrix4x4 meshChainWorld(const SceneGraph* sceneGraph, const QUuid& meshUuid, const QMatrix4x4& fallback)
{
	const SceneNode* owner = sceneGraph ? sceneGraph->findNodeForMesh(meshUuid) : nullptr;
	return owner ? nodeWorldTransform(owner) : fallback;
}

static PasteCommand::PastedItem pasteLeafAsRootChild(SceneGraph* sceneGraph, SceneNode* root, const SceneMesh* clone,
                                                     const QMatrix4x4& meshWorld)
{
	SceneNode* node = new SceneNode();
	node->nodeUuid  = QUuid::createUuid();
	node->name      = clone->getName();
	node->localTransform = aiFromQt(localForMeshWorld(root, meshWorld));
	node->parent    = root;
	node->meshUuids.append(clone->uuid());

	const int childPos = root->children.size();
	sceneGraph->insertChildNode(root, node, childPos);

	PasteCommand::PastedItem item;
	item.type             = PasteCommand::PastedItem::Subtree;
	item.subtreeRoot      = node;
	item.subtreeParent    = root;
	item.childPosition    = childPos;
	item.subtreeMeshUuids = { clone->uuid() };
	return item;
}

void ModelViewer::pasteFromShortcut()
{
	if (s_clipboard.isEmpty() || !_sceneGraph)
		return;

	const SceneNode* target = nullptr;
	if (const QTreeWidgetItem* current = treeWidgetModel->currentItem(); current && !treeWidgetModel->selectedItems().isEmpty())
	{
		if (current->data(0, SceneTreeWidget::IsLeafRole).toBool())
			target = _sceneGraph->findNodeForMesh(current->data(0, SceneTreeWidget::MeshUuidRole).value<QUuid>());
		else
			target = _sceneGraph->findNodeByUuid(current->data(0, SceneTreeWidget::NodeUuidRole).value<QUuid>());
	}
	pasteIntoSelectedNode(target ? target : _sceneGraph->root());
}

void ModelViewer::pasteIntoSelectedNode(const SceneNode* targetNode)
{
	if (s_clipboard.isEmpty() || !targetNode)
		return;

	// true when the clipboard's UUIDs resolve against a DIFFERENT document
	// than this one (Copy/Cut ran there, Paste is running here).
	const bool crossDoc = s_clipboardSourceViewer && s_clipboardSourceViewer.data() != this;

	QApplication::setOverrideCursor(Qt::WaitCursor);

	const bool isCutPaste = s_clipboard.first().isCut;
	const QSet<QUuid> originalSelection = getSelectedUuids();
	QList<PasteCommand::PastedItem> items;

	// Cast away const — targetNode is owned by SceneGraph and will remain
	// valid for the lifetime of this command.
	SceneNode* target = const_cast<SceneNode*>(targetNode);

	if (isCutPaste && crossDoc)
	{
		// Cross-document cut+paste is structurally different enough (source
		// and destination are two different SceneGraphs/undo stacks) that it
		// doesn't fit this function's same-document move logic below - see
		// performCrossDocumentCutPaste()'s own doc comment.
		performCrossDocumentCutPaste(target);
		QApplication::restoreOverrideCursor();
		return;
	}

	if (isCutPaste)
	{
		// ---- Cut-paste: move items within the scene (no cloning) -----------

		// Validate all sources before touching anything.
		for (const ClipboardEntry& entry : s_clipboard)
		{
			if (entry.isLeaf)
			{
				if (!_sceneGraph->findNodeForMesh(entry.leafUuid))
				{
					invalidateCutClipboard();
					QApplication::restoreOverrideCursor();
					return;
				}
			}
			else
			{
				if (!_sceneGraph->findNodeByUuid(entry.cutNodeUuid))
				{
					invalidateCutClipboard();
					QApplication::restoreOverrideCursor();
					return;
				}
			}
		}

		// Snapshot and clear clipboard before executing moves so that
		// structureChanged signals fired mid-move don't trigger validateCutClipboard
		// with a stale clipboard while items are temporarily un-registered.
		const QList<ClipboardEntry> cutEntries = s_clipboard;
		s_clipboard.clear();

		for (const ClipboardEntry& entry : cutEntries)
		{
			if (entry.isLeaf)
			{
				// A mesh must never sit on the hidden root (the tree, the exporters and the MVF writer only walk its
				// children): pasted on the background it moves into a new top-level node of its own.
				SceneNode* destination = target;
				SceneNode* wrapper     = nullptr;
				int        wrapperPos  = 0;
				const SceneMesh* moved = _viewportWidget->getMeshByUuid(entry.leafUuid);
				const QMatrix4x4 movedWorld = moved ? meshChainWorld(_sceneGraph, entry.leafUuid, moved->getSceneRenderTransform()) : QMatrix4x4();
				if (moved && pasteNeedsWrapper(_sceneGraph, target, movedWorld))
				{
					wrapper           = new SceneNode();
					wrapper->nodeUuid = QUuid::createUuid();
					wrapper->name     = moved->getName();
					wrapper->localTransform = aiFromQt(localForMeshWorld(target, movedWorld));
					wrapperPos        = target->children.size();
					_sceneGraph->insertChildNode(target, wrapper, wrapperPos);
					destination       = wrapper;
				}

				int srcPos = 0;
				SceneNode* srcOwner = _sceneGraph->removeMeshUuid(entry.leafUuid, srcPos);
				const int dstPos = destination->meshUuids.size();
				_sceneGraph->restoreMeshUuid(destination, entry.leafUuid, dstPos);

				PasteCommand::PastedItem item;
				item.type            = PasteCommand::PastedItem::Mesh;
				item.isCut           = true;
				item.meshUuid        = entry.leafUuid;
				item.ownerNode       = destination;
				item.wrapperNode     = wrapper;
				item.wrapperParent   = wrapper ? target : nullptr;
				item.wrapperPosition = wrapperPos;
				item.meshPosition    = dstPos;
				item.srcOwnerNode    = srcOwner;
				item.srcMeshPosition = srcPos;
				items.append(item);
			}
			else
			{
				SceneNode* subtree  = _sceneGraph->findNodeByUuid(entry.cutNodeUuid);
				SceneNode* srcParent = subtree->parent; // capture before removeChildNode clears it
				int srcPos = 0;
				_sceneGraph->removeChildNode(srcParent, subtree, srcPos);
				const int dstPos = target->children.size();
				_sceneGraph->insertChildNode(target, subtree, dstPos);

				PasteCommand::PastedItem item;
				item.type               = PasteCommand::PastedItem::Subtree;
				item.isCut              = true;
				item.subtreeRoot        = subtree;
				item.subtreeParent      = target;
				item.childPosition      = dstPos;
				item.subtreeMeshUuids   = _sceneGraph->collectMeshUuids(subtree);
				item.srcSubtreeParent   = srcParent;
				item.srcChildPosition   = srcPos;
				items.append(item);
			}
		}

		if (!items.isEmpty())
		{
			_viewportWidget->updateView();
			updateDisplayList();
			_undoStack->push(new PasteCommand(this, _viewportWidget, items,
			                                  originalSelection, cutEntries));
			// Clear marks AFTER the command is pushed (command holds its own copy).
			clearCutMarks(s_clipboardGeneration);
		}
	}
	else
	{
		// ---- Copy-paste: clone meshes and insert as new items --------------
		// srcVp resolves the ORIGINAL mesh being cloned FROM - the source
		// document's viewport for a cross-document paste, otherwise just
		// this document's own (same as before this existed). Everything
		// else (clone(), addToDisplay(), _sceneGraph inserts, the
		// PasteCommand push) stays targeted at THIS document/target
		// unchanged - GL contexts are shared app-wide (Qt::AA_ShareOpenGLContexts),
		// so a mesh cloned from another document's context is already usable
		// here with no extra work beyond the texture re-resolve below.
		ViewportWidget* srcVp = crossDoc ? s_clipboardSourceViewer->getViewportWidget()
		                                 : _viewportWidget;

		// clone() and addToDisplay() both require a current GL context.
		_viewportWidget->makeCurrent();

		for (const ClipboardEntry& entry : s_clipboard)
		{
			if (entry.isLeaf)
			{
				SceneMesh* original = srcVp->getMeshByUuid(entry.leafUuid);
				if (!original) continue;

				SceneMesh* clone = original->clone();
				clone->setName(_viewportWidget->generateUniqueMeshName(original->getName()));
				_viewportWidget->addToDisplay(clone);
				if (crossDoc)
				{
					const Material resolved = ViewportWidget::resolveMaterialTextures(_viewportWidget, clone->getMaterial());
					clone->setTextureMaps(resolved);
				}

				const QMatrix4x4 sourceWorld = meshChainWorld(crossDoc ? s_clipboardSourceViewer->sceneGraph() : _sceneGraph,
				                                             entry.leafUuid, clone->getSceneRenderTransform());
				if (pasteNeedsWrapper(_sceneGraph, target, sourceWorld))
				{
					items.append(pasteLeafAsRootChild(_sceneGraph, target, clone, sourceWorld));
					continue;
				}

				const QUuid newUuid  = clone->uuid();
				const int insertPos  = target->meshUuids.size();
				_sceneGraph->restoreMeshUuid(target, newUuid, insertPos);

				PasteCommand::PastedItem item;
				item.type         = PasteCommand::PastedItem::Mesh;
				item.meshUuid     = newUuid;
				item.ownerNode    = target;
				item.meshPosition = insertPos;
				items.append(item);
			}
			else
			{
				QList<QUuid> allUuids;
				SceneNode* clonedRoot = cloneClipboardSubtree(entry.assemblyRoot, target, srcVp, crossDoc, allUuids);
				const int childPos    = target->children.size();
				_sceneGraph->insertChildNode(target, clonedRoot, childPos);

				PasteCommand::PastedItem item;
				item.type             = PasteCommand::PastedItem::Subtree;
				item.subtreeRoot      = clonedRoot;
				item.subtreeParent    = target;
				item.childPosition    = childPos;
				item.subtreeMeshUuids = allUuids;
				items.append(item);
			}
		}

		_viewportWidget->doneCurrent();

		if (!items.isEmpty())
		{
			updateDisplayList();
			_undoStack->push(new PasteCommand(this, _viewportWidget, items,
			                                  originalSelection));
		}
	}

	QApplication::restoreOverrideCursor();
}

void ModelViewer::performCrossDocumentCutPaste(SceneNode* target)
{
	// Snapshot before any early return clears it - s_clipboard/
	// s_clipboardSourceViewer are cleared unconditionally before we return,
	// same as invalidateCutClipboard() does for the same-document case.
	ModelViewer* src = s_clipboardSourceViewer.data();
	if (!src)
	{
		s_clipboard.clear();
		MainWindow::showStatusMessage(tr("Paste failed: the document this was cut from has since been closed."), 4000);
		return;
	}

	ViewportWidget* srcVp = src->getViewportWidget();
	const QSet<QUuid> originalSelection = getSelectedUuids();
	QList<PasteCommand::PastedItem> items;
	QVector<QUuid> srcUuids;   // leaf UUIDs actually removed from the source
	bool anyAssemblyFellBackToCopy = false;

	_viewportWidget->makeCurrent();

	for (const ClipboardEntry& entry : s_clipboard)
	{
		if (entry.isLeaf)
		{
			SceneMesh* original = srcVp->getMeshByUuid(entry.leafUuid);
			if (!original)
				continue;

			SceneMesh* clone = original->clone();
			clone->setName(_viewportWidget->generateUniqueMeshName(original->getName()));
			_viewportWidget->addToDisplay(clone);

			const Material resolved = ViewportWidget::resolveMaterialTextures(_viewportWidget, clone->getMaterial());
			clone->setTextureMaps(resolved);

			const QMatrix4x4 sourceWorld = meshChainWorld(src->sceneGraph(), entry.leafUuid, clone->getSceneRenderTransform());
			if (pasteNeedsWrapper(_sceneGraph, target, sourceWorld))
			{
				items.append(pasteLeafAsRootChild(_sceneGraph, target, clone, sourceWorld));
				srcUuids.append(entry.leafUuid);
				continue;
			}

			const QUuid newUuid = clone->uuid();
			const int insertPos = target->meshUuids.size();
			_sceneGraph->restoreMeshUuid(target, newUuid, insertPos);

			PasteCommand::PastedItem item;
			item.type         = PasteCommand::PastedItem::Mesh;
			item.meshUuid     = newUuid;
			item.ownerNode    = target;
			item.meshPosition = insertPos;
			items.append(item);

			srcUuids.append(entry.leafUuid);
		}
		else
		{
			// Nothing in SceneGraph can detach/clean up an emptied-out
			// ASSEMBLY node's wrapper the way detachEmptyFileNode() does
			// for synthetic file nodes, so this can't be genuinely MOVED
			// yet - fall back to copy semantics instead of rejecting the
			// whole paste: clone it into the target and leave the source
			// assembly exactly as it was (not cut, still fully intact).
			//
			// entry.assemblyRoot is NOT usable here - cutSelectedItems()
			// only ever populates cutNodeUuid/cutSourceNodeUuid/
			// cutSourcePosition for an assembly entry (everything the
			// same-document move-by-pointer path needs), never
			// assemblyRoot (only copySelectedItems() populates that).
			// Using it directly clones an empty, default-constructed
			// ClipboardNode - an empty node with nothing in it silently
			// gets inserted, which looks exactly like "paste did nothing".
			// Build the snapshot on demand instead, from the still-live
			// source node (cut items stay in the scene, just grayed out,
			// until paste actually completes).
			SceneNode* liveSourceNode = src->sceneGraph()->findNodeByUuid(entry.cutNodeUuid);
			if (!liveSourceNode)
				continue;

			anyAssemblyFellBackToCopy = true;

			QList<QUuid> allUuids;
			SceneNode* clonedRoot = cloneClipboardSubtree(snapshotSceneNode(liveSourceNode), target, srcVp, true, allUuids);
			const int childPos    = target->children.size();
			_sceneGraph->insertChildNode(target, clonedRoot, childPos);

			PasteCommand::PastedItem item;
			item.type             = PasteCommand::PastedItem::Subtree;
			item.subtreeRoot      = clonedRoot;
			item.subtreeParent    = target;
			item.childPosition    = childPos;
			item.subtreeMeshUuids = allUuids;
			items.append(item);
		}
	}

	_viewportWidget->doneCurrent();

	if (!items.isEmpty())
	{
		updateDisplayList();
		// Two independent commands, one per document's own QUndoStack -
		// there is no cross-stack undo mechanism in this codebase, so a
		// cross-document move can only ever be two separately-undoable
		// halves. Text on both makes that explicit to the user. If nothing
		// leaf-level was actually cut (assembly-only selection), skip the
		// source-side delete entirely - there's nothing to remove there.
		_undoStack->push(new PasteCommand(this, _viewportWidget, items,
		                                  originalSelection, {},
		                                  tr("Paste (moved from another document)")));
		if (!srcUuids.isEmpty())
		{
			src->getUndoStack()->push(new DeleteMeshCommand(src, srcVp, srcUuids,
			                                  tr("Cut (moved to another document)")));
		}
	}

	// clearCutMarks() clears s_clipboard itself (guarded by generation match,
	// which still holds - nothing else has touched the clipboard since).
	src->clearCutMarks(s_clipboardGeneration);
	s_clipboardSourceViewer = nullptr;

	if (anyAssemblyFellBackToCopy)
	{
		// A status message rather than a modal QMessageBox - this function
		// runs from inside a context menu action's triggered handler (that
		// QMenu's own exec() is still unwinding), and popping a modal
		// dialog there - even deferred via QTimer::singleShot(0) - was
		// observed to interfere with the paste that had just completed.
		MainWindow::showStatusMessage(
			tr("Pasted group as a copy - moving a whole group into a different document isn't supported yet, so the original was left in place."),
			5000);
	}
}

void ModelViewer::duplicateSelectedItems()
{
	const QList<QUuid> selectedUuids = treeWidgetModel->selectedMeshUuids();
	if (selectedUuids.isEmpty())
		return;

	QApplication::setOverrideCursor(Qt::WaitCursor);

	const QSet<QUuid> originalSelection(selectedUuids.begin(), selectedUuids.end());

	QVector<DuplicateCommand::DuplicateEntry> entries;

	_viewportWidget->makeCurrent();
	for (const QUuid& srcUuid : selectedUuids)
	{
		SceneNode* ownerNode = _sceneGraph->findNodeForMesh(srcUuid);
		if (!ownerNode)
			continue;

		SceneMesh* original = _viewportWidget->getMeshByUuid(srcUuid);
		if (!original)
			continue;

		SceneMesh* clone = original->clone();
		clone->setName(_viewportWidget->generateUniqueMeshName(original->getName()));
		_viewportWidget->addToDisplay(clone);

		const QUuid newUuid  = clone->uuid();
		const int insertPos  = ownerNode->meshUuids.size();
		_sceneGraph->restoreMeshUuid(ownerNode, newUuid, insertPos);

		DuplicateCommand::DuplicateEntry e;
		e.uuid      = newUuid;
		e.ownerNode = ownerNode;
		e.position  = insertPos;
		entries.append(e);
	}
	_viewportWidget->doneCurrent();

	if (!entries.isEmpty())
	{
		updateDisplayList();
		_undoStack->push(new DuplicateCommand(
		    this, _viewportWidget, entries, originalSelection));
	}

	QApplication::restoreOverrideCursor();
}

void ModelViewer::splitSelectedMeshesByConnectivity()
{
	const QList<QUuid> selectedUuids = treeWidgetModel->selectedMeshUuids();
	if (selectedUuids.isEmpty())
		return;

	QApplication::setOverrideCursor(Qt::WaitCursor);

	const QSet<QUuid> originalSelection(selectedUuids.begin(), selectedUuids.end());

	// The pieces of every selected mesh, by primitive kind: connected triangle islands, connected polylines for line meshes, and
	// one piece per point for point meshes (points have no connectivity). Worked out first so a split that would create a very
	// large number of meshes can be confirmed before anything changes.
	QHash<QUuid, std::vector<std::vector<int>>> plannedGroups;
	size_t plannedFragments = 0;
	for (const QUuid& srcUuid : selectedUuids)
	{
		SceneMesh* mesh = _viewportWidget->getMeshByUuid(srcUuid);
		if (!mesh)
			continue;
		std::vector<std::vector<int>> groups = mesh->findConnectedPrimitiveGroups();
		if (groups.size() > 1)
			plannedFragments += groups.size();
		plannedGroups.insert(srcUuid, std::move(groups));
	}
	constexpr size_t kConfirmFragmentCount = 500;
	if (plannedFragments > kConfirmFragmentCount)
	{
		QApplication::restoreOverrideCursor();
		const auto answer = QMessageBox::question(this, tr("Split by Connectivity"),
			tr("This will create %1 separate meshes. Continue?").arg(static_cast<qulonglong>(plannedFragments)),
			QMessageBox::Yes | QMessageBox::No, QMessageBox::No);
		if (answer != QMessageBox::Yes)
			return;
		QApplication::setOverrideCursor(Qt::WaitCursor);
	}

	QVector<SplitByConnectivityCommand*> commands;
	int fragmentCount = 0;
	int alreadyConnectedCount = 0;

	_viewportWidget->makeCurrent();
	for (const QUuid& srcUuid : selectedUuids)
	{
		SceneNode* ownerNode = _sceneGraph->findNodeForMesh(srcUuid);
		if (!ownerNode)
			continue;

		SceneMesh* original = _viewportWidget->getMeshByUuid(srcUuid);
		if (!original)
			continue;

		const std::vector<std::vector<int>>& groups = plannedGroups[srcUuid];
		if (groups.size() <= 1)
		{
			++alreadyConnectedCount;
			continue;
		}

		// Build every fragment before touching the original's tree/store
		// placement, while its vertex/index data is still trivially readable.
		QVector<QUuid> fragmentUuids;
		fragmentUuids.reserve(static_cast<int>(groups.size()));
		for (size_t i = 0; i < groups.size(); ++i)
		{
			const QString fragmentName = _viewportWidget->generateUniqueMeshName(
				QString("%1_%2").arg(original->getName()).arg(i + 1));
			SceneMesh* fragment = original->extractFragment(groups[i], fragmentName);
			_viewportWidget->addToDisplay(fragment);
			fragmentUuids.append(fragment->uuid());
		}

		// Remove the original from the tree and recycle-bin it - capture its
		// tree position first so undo can put it back exactly there.
		int originalPosition = 0;
		_sceneGraph->removeMeshUuid(srcUuid, originalPosition);
		const int originalIndex = _viewportWidget->getIndexByUuid(srcUuid);
		if (originalIndex >= 0)
			_viewportWidget->moveToRecycleBin(srcUuid, originalIndex);

		// Insert the fragments into the tree, as new siblings under the same node.
		QVector<SplitByConnectivityCommand::FragmentEntry> entries;
		entries.reserve(fragmentUuids.size());
		for (const QUuid& fragUuid : fragmentUuids)
		{
			const int insertPos = ownerNode->meshUuids.size();
			_sceneGraph->restoreMeshUuid(ownerNode, fragUuid, insertPos);

			SplitByConnectivityCommand::FragmentEntry e;
			e.uuid     = fragUuid;
			e.position = insertPos;
			entries.append(e);
		}

		commands.append(new SplitByConnectivityCommand(
			this, _viewportWidget, srcUuid, originalPosition, ownerNode, entries, originalSelection));

		fragmentCount += static_cast<int>(groups.size());
	}
	_viewportWidget->doneCurrent();

	if (!commands.isEmpty())
	{
		updateDisplayList();
		if (commands.size() == 1)
		{
			_undoStack->push(commands.first());
		}
		else
		{
			_undoStack->beginMacro(tr("Split by Connectivity"));
			for (SplitByConnectivityCommand* cmd : commands)
				_undoStack->push(cmd);
			_undoStack->endMacro();
		}
	}

	QApplication::restoreOverrideCursor();

	if (commands.isEmpty() && alreadyConnectedCount > 0)
	{
		QMessageBox::information(this, tr("Split by Connectivity"),
			alreadyConnectedCount == 1
				? tr("The selected mesh is already a single connected piece - nothing to split.")
				: tr("All %1 selected meshes are already single connected pieces - nothing to split.").arg(alreadyConnectedCount));
	}
	else if (alreadyConnectedCount > 0)
	{
		MainWindow::showStatusMessage(tr("Split %1 mesh(es) into %2 piece(s); %3 mesh(es) were already a single connected piece.")
			.arg(commands.size()).arg(fragmentCount).arg(alreadyConnectedCount));
	}
	else if (!commands.isEmpty())
	{
		MainWindow::showStatusMessage(tr("Split %1 mesh(es) into %2 piece(s).").arg(commands.size()).arg(fragmentCount));
	}
}

namespace
{
	// Union-Find (path-compressed find, union by nothing-fancy) over a small
	// set of indices - the user's selection, never large enough to need
	// union-by-rank.
	int ufFind(std::vector<int>& parent, int x)
	{
		while (parent[x] != x)
		{
			parent[x] = parent[parent[x]];
			x = parent[x];
		}
		return x;
	}

	void ufUnite(std::vector<int>& parent, int a, int b)
	{
		a = ufFind(parent, a);
		b = ufFind(parent, b);
		if (a != b)
			parent[a] = b;
	}

	// Quantized world-space vertex-position keys for one mesh, one entry per
	// vertex - used to detect adjacency ACROSS separate mesh objects (unlike
	// SceneMesh::buildPositionWeldMap(), which welds vertices WITHIN one
	// mesh). Same quantize-then-FNV-1a-hash tolerance (eps = 1e-4) that
	// function uses, applied to getTrsfPoints() (world-space, not local) so
	// two separately-authored pieces meant to share a boundary vertex are
	// detected despite living under different transforms.
	std::unordered_set<int64_t> meshWorldPositionKeys(SceneMesh* mesh)
	{
		std::unordered_set<int64_t> keys;
		if (!mesh)
			return keys;

		const std::vector<float>& pts = mesh->getTrsfPoints();
		const size_t nVerts = pts.size() / 3;
		keys.reserve(nVerts);

		constexpr float kEps = 1e-4f;
		auto quantize = [](float v) -> int64_t { return static_cast<int64_t>(std::llround(v / kEps)); };

		for (size_t i = 0; i < nVerts; ++i)
		{
			const int64_t qx = quantize(pts[i * 3]);
			const int64_t qy = quantize(pts[i * 3 + 1]);
			const int64_t qz = quantize(pts[i * 3 + 2]);
			uint64_t h = 1469598103934665603ull;  // FNV-1a offset basis
			for (int64_t v : { qx, qy, qz })
			{
				h ^= static_cast<uint64_t>(v);
				h *= 1099511628211ull;  // FNV-1a prime
			}
			keys.insert(static_cast<int64_t>(h));
		}
		return keys;
	}

	bool meshesShareAVertex(const std::unordered_set<int64_t>& a, const std::unordered_set<int64_t>& b)
	{
		const std::unordered_set<int64_t>& smaller = a.size() <= b.size() ? a : b;
		const std::unordered_set<int64_t>& larger  = a.size() <= b.size() ? b : a;
		for (int64_t key : smaller)
		{
			if (larger.count(key))
				return true;
		}
		return false;
	}

	// groupIndicesByMaterial() used to live here - promoted to include/MaterialGrouping.h +
	// src/MaterialGrouping.cpp so Filter by Material and the material eyedropper can call it
	// too, not just this file's merge/union paths.
}

void ModelViewer::mergeSelectedMeshesByAdjacency()
{
	const QList<QUuid> selectedUuids = treeWidgetModel->selectedMeshUuids();
	if (selectedUuids.isEmpty())
		return;

	if (selectedUuids.size() < 2)
		return;

	const QSet<QUuid> originalSelection(selectedUuids.begin(), selectedUuids.end());

	QApplication::setOverrideCursor(Qt::WaitCursor);

	QVector<SceneMesh*> meshes;
	QVector<SceneNode*> ownerNodes;
	QVector<QUuid> uuids;
	for (const QUuid& u : selectedUuids)
	{
		SceneNode* node = _sceneGraph->findNodeForMesh(u);
		SceneMesh* mesh = _viewportWidget->getMeshByUuid(u);
		if (!node || !mesh)
			continue;
		meshes.append(mesh);
		ownerNodes.append(node);
		uuids.append(u);
	}

	const int n = meshes.size();
	if (n < 2)
	{
		QApplication::restoreOverrideCursor();
		return;
	}

	QVector<std::unordered_set<int64_t>> keySets(n);
	for (int i = 0; i < n; ++i)
		keySets[i] = meshWorldPositionKeys(meshes[i]);

	std::vector<int> parent(n);
	std::iota(parent.begin(), parent.end(), 0);
	for (int i = 0; i < n; ++i)
	{
		for (int j = i + 1; j < n; ++j)
		{
			if (meshesShareAVertex(keySets[i], keySets[j]))
				ufUnite(parent, i, j);
		}
	}

	std::unordered_map<int, std::vector<int>> clusters;
	for (int i = 0; i < n; ++i)
		clusters[ufFind(parent, i)].push_back(i);

	// Classify each touching (size > 1) cluster before touching the scene:
	// compatible clusters (same source file, tracked original material
	// index, and primitive mode across every member - an untracked/-1 index
	// never counts as "matching", the safe, conservative default) merge
	// unconditionally; mismatched ones need the user's say-so below, since
	// merging them means cascading one mesh's material onto the others.
	std::vector<std::vector<int>> compatibleGroups;
	std::vector<std::vector<int>> mismatchedGroups;
	for (auto& [root, members] : clusters)
	{
		if (members.size() <= 1)
			continue;

		SceneMesh* refMesh = meshes[members[0]];
		bool compatible = refMesh->getOriginalMaterialIndex() >= 0;
		for (size_t k = 1; compatible && k < members.size(); ++k)
		{
			SceneMesh* m = meshes[members[k]];
			compatible = (m->getPrimitiveMode() == refMesh->getPrimitiveMode()) &&
			             (m->getOriginalMaterialIndex() == refMesh->getOriginalMaterialIndex()) &&
			             (m->getSourceFile() == refMesh->getSourceFile());
		}

		if (compatible)
			compatibleGroups.push_back(members);
		else
			mismatchedGroups.push_back(members);
	}

	// Ask once, up front, how the user wants every mismatched (touching-but-multi-material)
	// cluster handled - only bother asking if there's actually one to decide about. Three-way
	// choice instead of the old Yes/No: Mesh Union/Merge is a legitimate real-boolean-op
	// workflow that sometimes genuinely wants one blob regardless of material (Cascade), so
	// that path stays available - Keep Materials Separate is the new, additional option that
	// never loses material info, splitting each mismatched cluster into one merge per material
	// instead of cascading the first mesh's material onto the whole cluster.
	enum class MismatchedClusterChoice { Skip, CascadeMaterial, KeepSeparate };
	MismatchedClusterChoice mismatchedChoice = MismatchedClusterChoice::Skip;
	if (!mismatchedGroups.empty())
	{
		QApplication::restoreOverrideCursor();
		QMessageBox box(this);
		box.setWindowTitle(tr("Merge by Adjacency"));
		box.setText(mismatchedGroups.size() == 1
			? tr("One touching group of selected meshes has different materials.")
			: tr("%1 touching groups of selected meshes have different materials.").arg(mismatchedGroups.size()));
		box.setInformativeText(tr("\"Keep Materials Separate\" splits each group into one merge per "
		                          "material instead of merging everything in it into one, using the "
		                          "first mesh's material."));
		QAbstractButton* keepSeparateButton = box.addButton(tr("Keep Materials Separate"), QMessageBox::ActionRole);
		QAbstractButton* cascadeButton = box.addButton(tr("Merge Anyway"), QMessageBox::ActionRole);
		box.addButton(QMessageBox::Cancel);
		box.setDefaultButton(static_cast<QPushButton*>(keepSeparateButton));
		box.exec();

		if (box.clickedButton() == keepSeparateButton)
			mismatchedChoice = MismatchedClusterChoice::KeepSeparate;
		else if (box.clickedButton() == cascadeButton)
			mismatchedChoice = MismatchedClusterChoice::CascadeMaterial;
		QApplication::setOverrideCursor(Qt::WaitCursor);
	}

	std::vector<std::vector<int>> groupsToMerge = compatibleGroups;
	int cascadedClusterCount = 0;
	int separatedClusterCount = 0;
	int separatedResultGroupCount = 0;
	int separatedSingletonCount = 0;
	for (const std::vector<int>& members : mismatchedGroups)
	{
		if (mismatchedChoice == MismatchedClusterChoice::CascadeMaterial)
		{
			groupsToMerge.push_back(members);
			++cascadedClusterCount;
		}
		else if (mismatchedChoice == MismatchedClusterChoice::KeepSeparate)
		{
			++separatedClusterCount;
			for (const std::vector<int>& subGroup : groupIndicesByMaterial(meshes, members))
			{
				if (subGroup.size() >= 2)
				{
					groupsToMerge.push_back(subGroup);
					++separatedResultGroupCount;
				}
				else
				{
					++separatedSingletonCount;
				}
			}
		}
	}
	const int skippedClusterCount = static_cast<int>(mismatchedGroups.size())
		- cascadedClusterCount - separatedClusterCount;

	QVector<MergeByAdjacencyCommand*> commands;
	int meshesMergedCount = 0;

	_viewportWidget->makeCurrent();
	for (const std::vector<int>& members : groupsToMerge)
	{
		SceneMesh* refMesh = meshes[members[0]];
		QVector<SceneMesh*> clusterMeshes;
		clusterMeshes.reserve(static_cast<int>(members.size()));
		for (int idx : members)
			clusterMeshes.append(meshes[idx]);

		const QString mergedName = _viewportWidget->generateUniqueMeshName(refMesh->getName() + "_Merged");
		SceneMesh* merged = SceneMesh::mergeMeshes(clusterMeshes, mergedName);
		_viewportWidget->addToDisplay(merged);
		const QUuid mergedUuid = merged->uuid();

		// Remove each source from its own tree position and recycle-bin it,
		// capturing its (node, position) for undo.
		QVector<MergeByAdjacencyCommand::SourceEntry> sourceEntries;
		sourceEntries.reserve(static_cast<int>(members.size()));
		for (int idx : members)
		{
			const QUuid& u = uuids[idx];
			int pos = 0;
			_sceneGraph->removeMeshUuid(u, pos);
			const int meshIndex = _viewportWidget->getIndexByUuid(u);
			if (meshIndex >= 0)
				_viewportWidget->moveToRecycleBin(u, meshIndex);

			MergeByAdjacencyCommand::SourceEntry e;
			e.uuid      = u;
			e.ownerNode = ownerNodes[idx];
			e.position  = pos;
			sourceEntries.append(e);
		}

		// Insert the merged mesh under the first source's own node.
		SceneNode* targetNode = ownerNodes[members[0]];
		const int mergedPosition = targetNode->meshUuids.size();
		_sceneGraph->restoreMeshUuid(targetNode, mergedUuid, mergedPosition);

		commands.append(new MergeByAdjacencyCommand(
			this, _viewportWidget, sourceEntries, mergedUuid, targetNode, mergedPosition, originalSelection));

		meshesMergedCount += static_cast<int>(members.size());
	}
	_viewportWidget->doneCurrent();

	if (!commands.isEmpty())
	{
		updateDisplayList();
		if (commands.size() == 1)
		{
			_undoStack->push(commands.first());
		}
		else
		{
			_undoStack->beginMacro(tr("Merge by Adjacency"));
			for (MergeByAdjacencyCommand* cmd : commands)
				_undoStack->push(cmd);
			_undoStack->endMacro();
		}
	}

	QApplication::restoreOverrideCursor();

	if (commands.isEmpty() && (skippedClusterCount > 0 || separatedClusterCount > 0))
	{
		QMessageBox::information(this, tr("Merge by Adjacency"),
			tr("Found %1 touching group(s) of selected meshes with different materials, left unmerged.")
				.arg(skippedClusterCount + separatedClusterCount));
	}
	else if (commands.isEmpty())
	{
		QMessageBox::information(this, tr("Merge by Adjacency"),
			tr("None of the selected meshes are touching - nothing to merge."));
	}
	else
	{
		QString summary = tr("Merged %1 group(s) (%2 meshes total) into %1 mesh(es).")
			.arg(commands.size()).arg(meshesMergedCount);
		QStringList details;
		if (cascadedClusterCount > 0)
			details << tr("%1 mixed-material group(s) used a cascaded material").arg(cascadedClusterCount);
		if (separatedClusterCount > 0)
		{
			details << tr("%1 mixed-material group(s) split into %2 per-material merge(s)%3")
				.arg(separatedClusterCount).arg(separatedResultGroupCount)
				.arg(separatedSingletonCount > 0
					? tr(" (%1 mesh(es) left unmerged - unique material within their group)").arg(separatedSingletonCount)
					: QString());
		}
		if (skippedClusterCount > 0)
			details << tr("%1 mixed-material group(s) left unmerged").arg(skippedClusterCount);
		if (!details.isEmpty())
			summary += tr(" (%1)").arg(details.join(tr("; ")));
		MainWindow::showStatusMessage(summary);
	}
}

// Shared body for mergeSelectedMeshes()/unionSelectedMeshes() - identical in
// every respect except which SceneMesh combining function is used and the
// action's display name (undo text, dialog titles). combineFn is type-
// erased (rather than a plain function pointer, as before
// SceneMesh::booleanUnionMeshes() gained its outUsedRealUnion parameter)
// so unionSelectedMeshes() can wrap that extra parameter in a closure while
// mergeSelectedMeshes() keeps calling the plain 2-argument mergeMeshes() -
// the optional outDetail string lets a combineFn append extra context to
// the final status message (currently only used by unionSelectedMeshes(),
// to say when the real union wasn't possible and plain concatenation ran
// instead - see that function below).
void ModelViewer::combineSelectedMeshes(
	const std::function<SceneMesh*(const QVector<SceneMesh*>&, const QString&, QString* outDetail)>& combineFn,
	const QString& actionName)
{
	const QList<QUuid> selectedUuids = treeWidgetModel->selectedMeshUuids();
	if (selectedUuids.isEmpty())
		return;

	const QSet<QUuid> originalSelection(selectedUuids.begin(), selectedUuids.end());

	QVector<SceneMesh*> meshes;
	QVector<SceneNode*> ownerNodes;
	QVector<QUuid> uuids;
	for (const QUuid& u : selectedUuids)
	{
		SceneNode* node = _sceneGraph->findNodeForMesh(u);
		SceneMesh* mesh = _viewportWidget->getMeshByUuid(u);
		if (!node || !mesh)
			continue;
		meshes.append(mesh);
		ownerNodes.append(node);
		uuids.append(u);
	}

	if (meshes.size() < 2)
		return;

	QApplication::setOverrideCursor(Qt::WaitCursor);

	// Same material-compatibility gate as mergeSelectedMeshesByAdjacency(),
	// applied once to the whole selection instead of per-cluster - see that
	// method's doc comment for why an untracked/-1 material index never
	// counts as "matching".
	SceneMesh* refMesh = meshes.first();
	bool compatible = refMesh->getOriginalMaterialIndex() >= 0;
	for (int i = 1; compatible && i < meshes.size(); ++i)
	{
		SceneMesh* m = meshes[i];
		compatible = (m->getPrimitiveMode() == refMesh->getPrimitiveMode()) &&
		             (m->getOriginalMaterialIndex() == refMesh->getOriginalMaterialIndex()) &&
		             (m->getSourceFile() == refMesh->getSourceFile());
	}

	// Same three-way choice as mergeSelectedMeshesByAdjacency() (see its own doc comment for why
	// "cascade the first mesh's material" stays available rather than being replaced outright -
	// Union in particular is a real boolean op, not just concatenation, and sometimes genuinely
	// wants one blob regardless of material). Only asked when the whole selection doesn't
	// already share one material; groupsToCombine is a single whole-selection group in every
	// other case, matching today's existing single-result behavior exactly.
	std::vector<int> allIndices(meshes.size());
	std::iota(allIndices.begin(), allIndices.end(), 0);
	std::vector<std::vector<int>> groupsToCombine{ allIndices };
	int separatedSingletonCount = 0;

	if (!compatible)
	{
		QApplication::restoreOverrideCursor();
		QMessageBox box(this);
		box.setWindowTitle(actionName);
		box.setText(tr("The selected meshes have different materials."));
		box.setInformativeText(tr("\"Keep Materials Separate\" combines each material's own meshes "
		                          "into its own result instead of combining everything into one, "
		                          "using the first mesh's material."));
		QAbstractButton* keepSeparateButton = box.addButton(tr("Keep Materials Separate"), QMessageBox::ActionRole);
		QAbstractButton* combineButton = box.addButton(actionName + tr(" Anyway"), QMessageBox::ActionRole);
		box.addButton(QMessageBox::Cancel);
		box.setDefaultButton(static_cast<QPushButton*>(keepSeparateButton));
		box.exec();

		if (box.clickedButton() == keepSeparateButton)
		{
			groupsToCombine.clear();
			for (const std::vector<int>& group : groupIndicesByMaterial(meshes, allIndices))
			{
				if (group.size() >= 2)
					groupsToCombine.push_back(group);
				else
					++separatedSingletonCount;
			}
		}
		else if (box.clickedButton() != combineButton)
		{
			QMessageBox::information(this, actionName,
				tr("The selected meshes have different materials - nothing merged."));
			return;
		}
		// else: combineButton clicked - groupsToCombine stays the single whole-selection group,
		// same as today's existing "Yes, merge anyway" behavior.
		QApplication::setOverrideCursor(Qt::WaitCursor);
	}

	_viewportWidget->makeCurrent();

	QVector<MergeByAdjacencyCommand*> commands;
	int meshesCombinedCount = 0;
	int groupsUsedFallback = 0;
	int groupsDeclinedByUser = 0;
	for (const std::vector<int>& group : groupsToCombine)
	{
		SceneMesh* groupRefMesh = meshes[group[0]];
		QVector<SceneMesh*> groupMeshes;
		groupMeshes.reserve(static_cast<int>(group.size()));
		for (int idx : group)
			groupMeshes.append(meshes[idx]);

		const QString mergedName = _viewportWidget->generateUniqueMeshName(groupRefMesh->getName() + "_Merged");
		QString detail;
		SceneMesh* merged = combineFn(groupMeshes, mergedName, &detail);
		if (!merged)
		{
			// combineFn (currently only unionSelectedMeshes()'s) can decline to
			// produce a result - e.g. the user was asked whether to fall back
			// to a plain merge after a real union failed, and said no. Leave
			// this group's meshes exactly as they were (no recycle-bin move,
			// no command) and move on to the next group.
			++groupsDeclinedByUser;
			continue;
		}
		if (!detail.isEmpty())
			++groupsUsedFallback;
		_viewportWidget->addToDisplay(merged);
		const QUuid mergedUuid = merged->uuid();

		// Remove each source from its own tree position and recycle-bin it, capturing its
		// (node, position) for undo - same bookkeeping mergeSelectedMeshesByAdjacency() uses
		// per-cluster.
		QVector<MergeByAdjacencyCommand::SourceEntry> sourceEntries;
		sourceEntries.reserve(static_cast<int>(group.size()));
		for (int idx : group)
		{
			const QUuid& u = uuids[idx];
			int pos = 0;
			_sceneGraph->removeMeshUuid(u, pos);
			const int meshIndex = _viewportWidget->getIndexByUuid(u);
			if (meshIndex >= 0)
				_viewportWidget->moveToRecycleBin(u, meshIndex);

			MergeByAdjacencyCommand::SourceEntry e;
			e.uuid      = u;
			e.ownerNode = ownerNodes[idx];
			e.position  = pos;
			sourceEntries.append(e);
		}

		// Insert the combined mesh under the group's first source's own node.
		SceneNode* targetNode = ownerNodes[group[0]];
		const int mergedPosition = targetNode->meshUuids.size();
		_sceneGraph->restoreMeshUuid(targetNode, mergedUuid, mergedPosition);

		commands.append(new MergeByAdjacencyCommand(
			this, _viewportWidget, sourceEntries, mergedUuid, targetNode, mergedPosition, originalSelection,
			actionName));

		meshesCombinedCount += static_cast<int>(group.size());
	}
	_viewportWidget->doneCurrent();

	if (!commands.isEmpty())
	{
		updateDisplayList();
		if (commands.size() == 1)
		{
			_undoStack->push(commands.first());
		}
		else
		{
			_undoStack->beginMacro(actionName);
			for (MergeByAdjacencyCommand* cmd : commands)
				_undoStack->push(cmd);
			_undoStack->endMacro();
		}
	}

	QApplication::restoreOverrideCursor();

	if (commands.isEmpty() && groupsDeclinedByUser > 0)
	{
		// Every group was declined (the common case: a single-group union
		// that failed, and the user said no to the plain-merge fallback) -
		// nothing was combined at all, so neither of the two messages below
		// (which both assume at least one result) fits.
		MainWindow::showStatusMessage(tr("Nothing combined - union declined for %1 group(s).").arg(groupsDeclinedByUser));
	}
	else if (commands.size() == 1 && separatedSingletonCount == 0 && groupsDeclinedByUser == 0)
	{
		// Exact wording as before this change, for the common (already-compatible or
		// merge-anyway) single-result case - no behavior/message change there.
		MainWindow::showStatusMessage(tr("Combined %1 selected meshes into 1.").arg(meshes.size())
			+ (groupsUsedFallback > 0 ? tr(" (geometry couldn't be unioned - used plain concatenation instead)") : QString()));
	}
	else
	{
		QString summary = tr("Combined %1 of %2 selected mesh(es) into %3 result(s), grouped by material.")
			.arg(meshesCombinedCount).arg(meshes.size()).arg(commands.size());
		QStringList details;
		if (groupsUsedFallback > 0)
			details << tr("%1 group(s) couldn't be unioned - used plain concatenation instead").arg(groupsUsedFallback);
		if (groupsDeclinedByUser > 0)
			details << tr("%1 group(s) left uncombined - union declined").arg(groupsDeclinedByUser);
		if (separatedSingletonCount > 0)
			details << tr("%1 mesh(es) left uncombined - unique material within the selection").arg(separatedSingletonCount);
		if (!details.isEmpty())
			summary += tr(" (%1)").arg(details.join(tr("; ")));
		MainWindow::showStatusMessage(summary);
	}
}

void ModelViewer::mergeSelectedMeshes()
{
	combineSelectedMeshes(
		[](const QVector<SceneMesh*>& meshes, const QString& name, QString*) {
			return SceneMesh::mergeMeshes(meshes, name);
		},
		tr("Merge Selected"));
}

void ModelViewer::unionSelectedMeshes()
{
	combineSelectedMeshes(
		[this](const QVector<SceneMesh*>& meshes, const QString& name, QString* outDetail) -> SceneMesh* {
			// allowMergeFallback=false: don't let booleanUnionMeshes() silently
			// substitute plain concatenation for a real union - ask the user
			// first (see this function's own doc comment history / project
			// memory project_curvature_edge_welding_provenance_design.md's
			// "deferred as a separate follow-up" note for why this replaced
			// the previous silent-fallback-with-a-status-message behavior).
			bool usedRealUnion = false;
			SceneMesh* result = SceneMesh::booleanUnionMeshes(meshes, name, &usedRealUnion, /*allowMergeFallback=*/false);
			if (result)
				return result; // real union succeeded

			// Real union failed - same makeCurrent()/doneCurrent()-safe pattern as the
			// material-compatibility prompt above: restore the override cursor before a
			// blocking dialog, reapply it after, so a modal prompt doesn't sit under a
			// wait cursor.
			QApplication::restoreOverrideCursor();
			const QMessageBox::StandardButton choice = QMessageBox::question(this, tr("Mesh Union"),
				tr("\"%1\" and the rest of the selection couldn't be combined into a true solid union.\n\n"
				   "Merge them as a plain combination instead (like \"Merge Selected\")? "
				   "Choosing \"No\" leaves these meshes uncombined.").arg(meshes.first() ? meshes.first()->getName() : QString()),
				QMessageBox::Yes | QMessageBox::No, QMessageBox::Yes);
			QApplication::setOverrideCursor(Qt::WaitCursor);

			if (choice != QMessageBox::Yes)
				return nullptr; // user declined - this group is left uncombined

			if (outDetail)
				*outDetail = tr(" (geometry couldn't be unioned - used plain concatenation instead)");
			return SceneMesh::mergeMeshes(meshes, name);
		},
		tr("Mesh Union"));
}

void ModelViewer::groupSelectedMeshes()
{
	const QList<QUuid> selectedUuids = treeWidgetModel->selectedMeshUuids();
	if (selectedUuids.isEmpty())
		return;

	const QSet<QUuid> originalSelection(selectedUuids.begin(), selectedUuids.end());

	QVector<SceneNode*> ownerNodes;
	QVector<QUuid> uuids;
	for (const QUuid& u : selectedUuids)
	{
		SceneNode* node = _sceneGraph->findNodeForMesh(u);
		if (!node)
			continue;
		ownerNodes.append(node);
		uuids.append(u);
	}

	if (uuids.isEmpty())
		return;

	QApplication::setOverrideCursor(Qt::WaitCursor);

	// Capture each mesh's original (node, position) before moving anything,
	// so undo can put every mesh back exactly where it came from.
	QVector<GroupMeshesCommand::MeshEntry> meshEntries;
	meshEntries.reserve(uuids.size());
	for (int i = 0; i < uuids.size(); ++i)
	{
		GroupMeshesCommand::MeshEntry e;
		e.uuid              = uuids[i];
		e.originalOwnerNode = ownerNodes[i];
		e.originalPosition  = ownerNodes[i]->meshUuids.indexOf(uuids[i]);
		meshEntries.append(e);
	}

	// The new group becomes a new CHILD of the first selected mesh's own
	// owner node - i.e. nested one level under wherever these meshes
	// currently live as direct entries, not a sibling of that owner. That
	// owner keeps whatever other meshes weren't selected; the group only
	// takes the ones the user actually picked.
	SceneNode* groupParent = ownerNodes.first();

	SceneNode* groupNode = new SceneNode();
	groupNode->nodeUuid = QUuid::createUuid();
	groupNode->name = tr("Group");

	const int groupPosition = groupParent->children.size();
	_sceneGraph->insertChildNode(groupParent, groupNode, groupPosition);

	for (const GroupMeshesCommand::MeshEntry& e : meshEntries)
	{
		int pos = 0;
		_sceneGraph->removeMeshUuid(e.uuid, pos);
		_sceneGraph->restoreMeshUuid(groupNode, e.uuid, groupNode->meshUuids.size());
	}

	updateDisplayList();
	_undoStack->push(new GroupMeshesCommand(
		this, _viewportWidget, groupNode, groupParent, groupPosition, meshEntries, originalSelection));

	QApplication::restoreOverrideCursor();

	MainWindow::showStatusMessage(tr("Grouped %1 mesh(es).").arg(meshEntries.size()));
}

namespace
{
	// Bottom-up (children first): a node only qualifies once its own single child has already settled into a
	// leaf with exactly one mesh - which a nested wrapper only reaches after ITS OWN children have already been
	// promoted. Applies each qualifying promotion immediately, through the real SceneGraph API, rather than a
	// separate dry-run scan - so by the time recursion returns to a node's parent, that node's children/meshUuids
	// (and the SceneGraph's own UUID lookup table) already reflect the promotion, and the parent's own check
	// sees it exactly as it will be, with no separate simulation to keep in sync.
	//
	// cameraHostNames: names of the nodes that host a glTF camera. Their identity and transform chain are what the
	// camera is resolved against (activation, export), so such a node is neither collapsed nor absorbed.
	void purgeNodeRecursive(SceneGraph* sceneGraph, ViewportWidget* viewport, SceneNode* node,
		QVector<PurgeRedundantNodesCommand::PromotionEntry>& promotions, const QSet<QString>& cameraHostNames)
	{
		const QList<SceneNode*> children = node->children; // snapshot - node->children shrinks as children settle
		for (SceneNode* child : children)
			purgeNodeRecursive(sceneGraph, viewport, child, promotions, cameraHostNames);

		// Keep the file boundary and its import correction/unit metadata intact.
		if (node->isSynthetic || node == sceneGraph->root() || node->children.size() != 1 || !node->meshUuids.isEmpty())
			return;

		SceneNode* onlyChild = node->children.first();
		if (!onlyChild->children.isEmpty() || onlyChild->meshUuids.size() != 1)
			return;
		if (cameraHostNames.contains(node->name) || cameraHostNames.contains(onlyChild->name))
			return;

		PurgeRedundantNodesCommand::PromotionEntry entry;
		entry.meshUuid = onlyChild->meshUuids.first();
		entry.survivorNode = node;
		entry.eliminatedNode = onlyChild;
		entry.meshNameAfter = node->name;
		entry.survivorTransformBefore = node->localTransform;
		entry.survivorTransformAfter = node->localTransform * onlyChild->localTransform;
		if (SceneMesh* mesh = viewport->getMeshByUuid(entry.meshUuid))
			entry.meshNameBefore = mesh->getName();

		int pos = 0;
		sceneGraph->removeMeshUuid(entry.meshUuid, pos);
		sceneGraph->restoreMeshUuid(node, entry.meshUuid, node->meshUuids.size());

		sceneGraph->removeChildNode(node, onlyChild, entry.eliminatedPosition);
		node->localTransform = entry.survivorTransformAfter;

		if (SceneMesh* mesh = viewport->getMeshByUuid(entry.meshUuid))
			mesh->setName(entry.meshNameAfter);

		promotions.append(entry);
	}
}

void ModelViewer::purgeRedundantNodesAfterLoad(SceneNode* fileNode)
{
	QSettings settings(QCoreApplication::organizationName(), QCoreApplication::applicationName());
	if (!settings.value("checkPurgeRedundantNodes", true).toBool())
		return;

	// Runtime animation bindings refer to the imported node identities. These
	// nodes are functional, rather than redundant wrappers, even with one child.
	const QList<SceneNode*> files = fileNode ? QList<SceneNode*>{fileNode} : _sceneGraph->root()->children;
	for (SceneNode* file : files)
	{
		const auto animation = _sceneGraph->animationDataForFile(file->sourceFile);
		if (!animation.isEmpty() || animation.hasSkinning)
			continue;
		purgeRedundantAssemblyNodes(file, true);
	}
}

void ModelViewer::purgeRedundantAssemblyNodes(SceneNode* scanRoot, bool automatic)
{
	if (!scanRoot)
		scanRoot = _sceneGraph->root();
	if (!scanRoot)
		return;

	const QList<QUuid> selectedUuids = treeWidgetModel->selectedMeshUuids();
	const QSet<QUuid> originalSelection(selectedUuids.begin(), selectedUuids.end());

	QApplication::setOverrideCursor(Qt::WaitCursor);

	QVector<PurgeRedundantNodesCommand::PromotionEntry> promotions;
	QSet<QString> cameraHostNames;
	for (const SceneNode* file : _sceneGraph->root()->children)
	{
		const GltfCameraData cameraData = _sceneGraph->gltfCameraDataForFile(file->sourceFile);
		for (const GltfCameraEntry& camera : cameraData.cameras)
			if (!camera.nodeName.isEmpty())
				cameraHostNames.insert(camera.nodeName);
	}
	ImportDiagnostics::checkpoint("viewer.purge-scan-begin");
	{
		// Every promotion edits the scene graph three times; without a batch each edit rebuilt the whole tree and re-ran the
		// validators, which is quadratic in the part count (hours for an assembly of tens of thousands of parts).
		SceneGraph::StructureBatch batch(*_sceneGraph);
		purgeNodeRecursive(_sceneGraph, _viewportWidget, scanRoot, promotions, cameraHostNames);
		ImportDiagnostics::checkpoint("viewer.purge-edits-done", -1, static_cast<quint64>(promotions.size()), 0);
	} // the single deferred structureChanged() (tree rebuild and validators) runs when the batch closes
	ImportDiagnostics::checkpoint("viewer.purge-scan-end", -1, static_cast<quint64>(promotions.size()), 0);

	if (promotions.isEmpty())
	{
		QApplication::restoreOverrideCursor();
		if (!automatic)
			MainWindow::showStatusMessage(tr("Nothing to purge - no redundant single-mesh sub-assembly nodes found."));
		return;
	}

	updateDisplayList();
	_undoStack->push(new PurgeRedundantNodesCommand(this, _viewportWidget, promotions, originalSelection));
	if (automatic)
		setSelectionWithoutUndo(originalSelection);

	QApplication::restoreOverrideCursor();

	if (!automatic)
		MainWindow::showStatusMessage(tr("Purged %1 redundant node(s).").arg(promotions.size()));
}

void ModelViewer::openShrinkWrapDialog()
{
	ShrinkWrapDialog* dialog = findChild<ShrinkWrapDialog*>(QString(), Qt::FindDirectChildrenOnly);
	if (!prepareOperationDialog(dialog)) return;
	if (!dialog)
	{
		dialog = new ShrinkWrapDialog(this, this);
		dialog->setAttribute(Qt::WA_DeleteOnClose);
	}
	// Whatever's already tree-selected when the menu is clicked goes
	// straight into the working list - same effect whether this is a fresh
	// dialog or the menu was clicked again while it was already open with a
	// new tree selection made since.
	dialog->addCurrentTreeSelection();
    _viewportWidget->getToolsToolbar()->trackToolWindow(QStringLiteral("shrink"), dialog);
	dialog->show();
	dialog->raise();
	dialog->activateWindow();
}

void ModelViewer::openSurfaceAnalysisDialog(const QString& mode)
{
	SurfaceAnalysisDialog* dialog = findChild<SurfaceAnalysisDialog*>(QString(), Qt::FindDirectChildrenOnly);
	if (!prepareOperationDialog(dialog)) return;
	if (dialog)
	{
		dialog->seedFromViewportSelection();
	}
	else
	{
		// The constructor seeds the dialog's mesh list from the current viewport selection.
		dialog = new SurfaceAnalysisDialog(this, this);
		dialog->setAttribute(Qt::WA_DeleteOnClose);
	}
    if (!mode.isEmpty()) dialog->selectMode(mode);
    _viewportWidget->getToolsToolbar()->trackToolWindow(QStringLiteral("analysis"), dialog);
	dialog->show();
	dialog->raise();
	dialog->activateWindow();
}

void ModelViewer::openMassPropertiesDialog()
{
	MassPropertiesDialog* dialog = findChild<MassPropertiesDialog*>(QString(), Qt::FindDirectChildrenOnly);
	if (dialog)
	{
		dialog->seedFromViewportSelection();
	}
	else
	{
		// The constructor seeds its mesh list from the current viewport selection and computes the first report.
		dialog = new MassPropertiesDialog(this, this);
		dialog->setAttribute(Qt::WA_DeleteOnClose);
	}
	_viewportWidget->getToolsToolbar()->trackToolWindow(QStringLiteral("mass"), dialog);
	dialog->show();
	dialog->raise();
	dialog->activateWindow();
}

void ModelViewer::commitShrinkWrap(SceneNode* wrapNode, SceneNode* wrapParent, int wrapPosition,
                                    const QUuid& wrappedMeshUuid, const QSet<QUuid>& originalSelection,
                                    const QVector<QUuid>& inputsToHide)
{
	if (!_sceneGraph || !_viewportWidget || !_undoStack || !wrapNode || !wrapParent)
		return;
	auto* command = new ShrinkWrapCommand(
		this, _viewportWidget, wrapNode, wrapParent, wrapPosition, wrappedMeshUuid, originalSelection);
	command->setInputsToHide(inputsToHide);
	_undoStack->push(command);
}

void ModelViewer::openSubdivisionDialog()
{
	SubdivisionDialog* dialog = findChild<SubdivisionDialog*>(QString(), Qt::FindDirectChildrenOnly);
	if (!prepareOperationDialog(dialog)) return;
	if (!dialog)
	{
		dialog = new SubdivisionDialog(this, this);
		dialog->setAttribute(Qt::WA_DeleteOnClose);
	}
	// Same seed-with-current-tree-selection convention as
	// openShrinkWrapDialog() above.
	dialog->addCurrentTreeSelection();
    _viewportWidget->getToolsToolbar()->trackToolWindow(QStringLiteral("subdivide"), dialog);
	dialog->show();
	dialog->raise();
	dialog->activateWindow();
}

void ModelViewer::commitSubdivision(SceneNode* node, SceneNode* parent, int position,
                                     const QUuid& meshUuid, const QSet<QUuid>& originalSelection,
                                     const QVector<QUuid>& inputsToHide)
{
	if (!_sceneGraph || !_viewportWidget || !_undoStack || !node || !parent)
		return;
	auto* command = new ShrinkWrapCommand(
		this, _viewportWidget, node, parent, position, meshUuid, originalSelection, tr("Subdivide"));
	command->setInputsToHide(inputsToHide);
	_undoStack->push(command);
}

void ModelViewer::openReconstructSurfaceDialog()
{
	ReconstructSurfaceDialog* dialog = findChild<ReconstructSurfaceDialog*>(QString(), Qt::FindDirectChildrenOnly);
	if (!prepareOperationDialog(dialog)) return;
	if (!dialog)
	{
		dialog = new ReconstructSurfaceDialog(this, this);
		dialog->setAttribute(Qt::WA_DeleteOnClose);
	}
	// Same seed-with-current-tree-selection convention as
	// openShrinkWrapDialog()/openSubdivisionDialog() above.
	dialog->addCurrentTreeSelection();
    _viewportWidget->getToolsToolbar()->trackToolWindow(QStringLiteral("reconstruct"), dialog);
	dialog->show();
	dialog->raise();
	dialog->activateWindow();
}

void ModelViewer::commitReconstructSurface(SceneNode* node, SceneNode* parent, int position,
                                            const QUuid& meshUuid, const QSet<QUuid>& originalSelection,
                                            const QVector<QUuid>& inputsToHide)
{
	if (!_sceneGraph || !_viewportWidget || !_undoStack || !node || !parent)
		return;
	auto* command = new ShrinkWrapCommand(
		this, _viewportWidget, node, parent, position, meshUuid, originalSelection, tr("Reconstruct Surface"));
	command->setInputsToHide(inputsToHide);
	_undoStack->push(command);
}

void ModelViewer::openRepairMeshDialog()
{
	RepairMeshDialog* dialog = findChild<RepairMeshDialog*>(QString(), Qt::FindDirectChildrenOnly);
	if (!prepareOperationDialog(dialog)) return;
	if (!dialog)
	{
		dialog = new RepairMeshDialog(this, this);
		dialog->setAttribute(Qt::WA_DeleteOnClose);
	}
	// Same seed-with-current-tree-selection convention as
	// openShrinkWrapDialog()/openSubdivisionDialog() above.
	dialog->addCurrentTreeSelection();
    _viewportWidget->getToolsToolbar()->trackToolWindow(QStringLiteral("repair"), dialog);
	dialog->show();
	dialog->raise();
	dialog->activateWindow();
}

void ModelViewer::commitRepairMesh(const QVector<RepairMeshResult>& results, const QSet<QUuid>& originalSelection)
{
	if (!_sceneGraph || !_viewportWidget || !_undoStack || results.isEmpty())
		return;

	// One Ctrl+Z should undo an entire multi-mesh Generate click as a single step - same
	// beginMacro()/endMacro() wrapping commitUVGeneration() uses for the same "one user action,
	// several underlying commands" reason. Skipped entirely for the common single-mesh case so
	// the undo-stack entry shows that command's own text directly instead of a redundant
	// one-item macro.
	const bool macro = results.size() > 1;
	if (macro)
		_undoStack->beginMacro(tr("Repair Mesh (%1)").arg(results.size()));

	for (const RepairMeshResult& result : results)
	{
		if (!result.node || !result.parent)
			continue;
		auto* command = new ShrinkWrapCommand(
			this, _viewportWidget, result.node, result.parent, result.position,
			result.meshUuid, originalSelection, tr("Repair Mesh"));
		if (!result.sourceUuid.isNull())
			command->setInputsToHide({ result.sourceUuid });
		_undoStack->push(command);
	}

	if (macro)
		_undoStack->endMacro();
}

void ModelViewer::openFillHolesDialog()
{
	FillHolesDialog* dialog = findChild<FillHolesDialog*>(QString(), Qt::FindDirectChildrenOnly);
	if (!prepareOperationDialog(dialog)) return;
	if (!dialog)
	{
		dialog = new FillHolesDialog(this, this);
		dialog->setAttribute(Qt::WA_DeleteOnClose);
	}
	// Same seed-with-current-tree-selection convention as
	// openRepairMeshDialog()/openShrinkWrapDialog() above.
	dialog->addCurrentTreeSelection();
    _viewportWidget->getToolsToolbar()->trackToolWindow(QStringLiteral("fill"), dialog);
	dialog->show();
	dialog->raise();
	dialog->activateWindow();
}

void ModelViewer::commitFillHoles(const QVector<FillHolesResult>& results, const QSet<QUuid>& originalSelection)
{
	if (!_sceneGraph || !_viewportWidget || !_undoStack || results.isEmpty())
		return;

	// Same one-Ctrl+Z-undoes-the-whole-batch macro convention as commitRepairMesh() above.
	const bool macro = results.size() > 1;
	if (macro)
		_undoStack->beginMacro(tr("Fill Holes (%1)").arg(results.size()));

	for (const FillHolesResult& result : results)
	{
		if (!result.node || !result.parent)
			continue;
		auto* command = new ShrinkWrapCommand(
			this, _viewportWidget, result.node, result.parent, result.position,
			result.meshUuid, originalSelection, tr("Fill Holes"));
		if (!result.sourceUuid.isNull())
			command->setInputsToHide({ result.sourceUuid });
		_undoStack->push(command);
	}

	if (macro)
		_undoStack->endMacro();
}

void ModelViewer::replaceToolResults(const QVector<QUuid>& meshUuids, const QString& text)
{
	if (!_undoStack || !_viewportWidget || meshUuids.isEmpty())
		return;
	_undoStack->push(new DeleteMeshCommand(this, _viewportWidget, meshUuids, text));
}

void ModelViewer::deleteSelectedItems()
{
	if (!checkForActiveSelection())
		return;

	QMessageBox::StandardButton reply = QMessageBox::question(
		this,
		tr("Delete"),
		tr("Delete selected item(s)?"),
		QMessageBox::Yes | QMessageBox::No
	);

	if (reply != QMessageBox::Yes)
		return;

	// Get UUIDs of selected meshes
	std::vector<int> indices = getSelectedIDs();
	QVector<QUuid> uuidsToDelete;

	for (int index : indices)
	{
		QUuid uuid = _viewportWidget->getUuidByIndex(index);
		if (!uuid.isNull())
			uuidsToDelete.append(uuid);
	}

	if (uuidsToDelete.isEmpty())
		return;

	// Push delete command (will move to recycle bin)
	_undoStack->push(new DeleteMeshCommand(this, _viewportWidget, uuidsToDelete));

	// Update UI
	updateControls();
}

#include "SetMeshUVsCommand.h"
void ModelViewer::generateUvsAutomatically(const QVector<QUuid>& meshUuids)
{
	// Same sequence as UVGenerationDialog::onGenerateClicked(): snapshot each mesh, generate (this mutates the meshes in place), then push
	// one SetMeshUVsCommand per mesh. The command is what makes the change undoable AND marks the document modified, so a save writes it
	// (generating without it left the document "unchanged", and the new UVs were not in the MVF).
	struct Target
	{
		int id;
		QUuid uuid;
		SceneMesh* mesh;
		std::vector<Vertex> beforeVertices;
		std::vector<unsigned int> beforeIndices;
		std::vector<quint64> beforeSourceMeshIds;
	};
	std::vector<Target> targets;
	for (const QUuid& uuid : meshUuids)
	{
		const int id = _viewportWidget->getIndexByUuid(uuid);
		SceneMesh* mesh = _viewportWidget->getMeshByUuid(uuid);
		if (id < 0 || !mesh)
			continue;
		Target target;
		target.id = id;
		target.uuid = uuid;
		target.mesh = mesh;
		mesh->getMeshData(target.beforeVertices, target.beforeIndices);
		target.beforeSourceMeshIds = mesh->getSourceMeshIds();
		targets.push_back(std::move(target));
	}
	if (targets.empty())
		return;

	std::vector<int> ids;
	for (const Target& target : targets)
		ids.push_back(target.id);

	const UVMethod method = UVMethod::SmartProject;
	QApplication::setOverrideCursor(Qt::WaitCursor);
	QString error;
	const bool ok = _viewportWidget->generateUVsForMeshes(ids, method, UVConfig{}, error);
	QApplication::restoreOverrideCursor();
	if (!ok)
	{
		QMessageBox::warning(this, tr("Generate UV coordinates"), tr("UV generation failed: %1").arg(error));
		return;
	}

	const QString methodName = tr("Smart Project");
	QVector<QUndoCommand*> commands;
	for (Target& target : targets)
	{
		std::vector<Vertex> afterVertices;
		std::vector<unsigned int> afterIndices;
		target.mesh->getMeshData(afterVertices, afterIndices);
		commands.push_back(new SetMeshUVsCommand(this, _viewportWidget, target.uuid,
			std::move(target.beforeVertices), std::move(target.beforeIndices),
			std::move(afterVertices), std::move(afterIndices),
			std::move(target.beforeSourceMeshIds), target.mesh->getSourceMeshIds(),
			tr("Generate UVs (%1)").arg(methodName)));
	}
	commitUVGeneration(commands, methodName);
}

void ModelViewer::offerUvGenerationForTexturedMeshes(const QVector<QUuid>& meshUuids)
{
	// The answer the user asked to remember; lasts until the application is closed.
	enum class Remembered { Ask, Never, Always };
	static Remembered remembered = Remembered::Ask;
	if (remembered == Remembered::Never || !_viewportWidget)
		return;

	QVector<QUuid> needUvs;
	QStringList names;
	for (const QUuid& uuid : meshUuids)
	{
		SceneMesh* mesh = _viewportWidget->getMeshByUuid(uuid);
		if (!mesh || !mesh->hasTextures())
			continue;
		const std::vector<float>& uv = mesh->cpuTexCoords();
		const bool hasRealUvs = std::any_of(uv.begin(), uv.end(), [](float v) { return v != 0.0f; });
		if (hasRealUvs)
			continue;
		needUvs.append(uuid);
		if (names.size() < 5)
			names << mesh->getName();
	}
	if (needUvs.isEmpty())
		return;

	if (remembered == Remembered::Always)
	{
		generateUvsAutomatically(needUvs);
		return;
	}

	QMessageBox box(QMessageBox::Question, tr("Generate UV coordinates?"),
		tr("%n selected mesh(es) have no UV coordinates (typical for CAD parts), so the texture of this material shows no pattern on them.\n\n"
		   "Generate UV coordinates for them now?", nullptr, needUvs.size()),
		QMessageBox::NoButton, this);
	if (needUvs.size() > 1 || !names.isEmpty())
		box.setInformativeText(names.join(QStringLiteral(", ")) + (needUvs.size() > names.size() ? QStringLiteral(", ...") : QString()));
	QPushButton* generate = box.addButton(tr("Generate UVs..."), QMessageBox::AcceptRole);
	QPushButton* automatic = box.addButton(tr("Generate now"), QMessageBox::AcceptRole);
	automatic->setToolTip(tr("Generates UVs with the Smart Project method and default settings, without opening the dialog."));
	box.addButton(tr("Not now"), QMessageBox::RejectRole);
	QCheckBox* remember = new QCheckBox(tr("Remember my choice for this session (Generate now: always generate automatically; Not now: never ask)"), &box);
	box.setCheckBox(remember);
	box.setDefaultButton(generate);
	box.exec();
	if (box.clickedButton() == automatic)
	{
		if (remember->isChecked())
			remembered = Remembered::Always;
		generateUvsAutomatically(needUvs);
		return;
	}
	if (box.clickedButton() != generate)
	{
		if (remember->isChecked())
			remembered = Remembered::Never;
		return;
	}

	UVGenerationDialog* dialog = findChild<UVGenerationDialog*>(QString(), Qt::FindDirectChildrenOnly);
	if (!prepareOperationDialog(dialog)) return;
	if (!dialog)
	{
		dialog = new UVGenerationDialog(this, this);
		dialog->setAttribute(Qt::WA_DeleteOnClose);
	}
	dialog->addMeshUuids(needUvs);
	_viewportWidget->getToolsToolbar()->trackToolWindow(QStringLiteral("uv"), dialog);
	dialog->show();
	dialog->raise();
	dialog->activateWindow();
}

void ModelViewer::openUVGenerationDialog()
{
	UVGenerationDialog* dialog = findChild<UVGenerationDialog*>(QString(), Qt::FindDirectChildrenOnly);
	if (!prepareOperationDialog(dialog)) return;
	if (!dialog)
	{
		dialog = new UVGenerationDialog(this, this);
		dialog->setAttribute(Qt::WA_DeleteOnClose);
	}
	// Whatever's already tree-selected when the menu is clicked goes
	// straight into the working list - same effect whether this is a fresh
	// dialog or the menu was clicked again while it was already open with a
	// new tree selection made since. Mirrors openShrinkWrapDialog() exactly.
	dialog->addCurrentTreeSelection();
    _viewportWidget->getToolsToolbar()->trackToolWindow(QStringLiteral("uv"), dialog);
	dialog->show();
	dialog->raise();
	dialog->activateWindow();
}

void ModelViewer::commitUVGeneration(QVector<QUndoCommand*> commands, const QString& methodName)
{
	if (!_undoStack || commands.isEmpty())
	{
		qDeleteAll(commands);
		return;
	}

	// One Ctrl+Z should undo an entire multi-mesh Generate click as a single
	// step - same beginMacro()/endMacro() wrapping hideAllItems() uses for
	// the same "one user action, several underlying commands" reason. Skip
	// the macro entirely for the common single-mesh case so the undo-stack
	// entry shows that command's own text directly instead of a redundant
	// one-item macro.
	const bool macro = commands.size() > 1;
	if (macro)
		_undoStack->beginMacro(tr("Generate UVs (%1)").arg(methodName));

	for (QUndoCommand* command : commands)
		_undoStack->push(command);

	if (macro)
		_undoStack->endMacro();
}

void ModelViewer::hideAllItems()
{
	// Hide All is one coherent action across every content type - meshes,
	// measurements, and annotations together, not just meshes - wrapped in
	// an undo macro so a single Ctrl+Z reverses all of it at once. Without
	// this, hiding all meshes left measurements/annotations visible (their
	// own, entirely separate visibility path never got touched), which read
	// as broken/disconnected rather than "Hide All" actually meaning all.
	if (_undoStack)
		_undoStack->beginMacro(tr("Hide All"));

	// Hide all meshes (empty visibility set)
	QSet<QUuid> newVisible;  // Empty set
	setVisibilityWithUndo(newVisible, tr("Hide All"));

	// Only push a measurement/annotation command if there's actually
	// something to hide - avoids polluting the undo stack with a no-op
	// entry for the common case of a document with no measurements/
	// annotations at all.
	if (!getVisibleMeasurementUuids().isEmpty())
		setMeasurementVisibilityWithUndo(QSet<QUuid>(), tr("Hide All Measurements"));
	if (!getVisibleAnnotationUuids().isEmpty())
		setAnnotationVisibilityWithUndo(QSet<QUuid>(), tr("Hide All Annotations"));

	if (_undoStack)
		_undoStack->endMacro();

	// Turn off swap visible if it was on
	if (_viewportWidget->isVisibleSwapped())
		_viewportWidget->swapVisible(false);
}

void ModelViewer::hideSelectedItems()
{
	if (!checkForActiveSelection())
		return;

	// Get current visibility
	QSet<QUuid> currentlyVisible = getVisibleUuids();

	// Get UUIDs of selected items to hide
	std::vector<int> selectedIds = getSelectedIDs();
	QSet<QUuid> toHide;
	for (int id : selectedIds)
	{
		QUuid uuid = _viewportWidget->getUuidByIndex(id);
		if (!uuid.isNull())
			toHide.insert(uuid);
	}

	// Calculate new visibility (remove selected from visible set)
	QSet<QUuid> newVisible = currentlyVisible - toHide;

	// Apply visibility with undo support
	setVisibilityWithUndo(newVisible, tr("Hide"));

	// Clear selection (preserve existing behavior)
	deselectAll();
}

void ModelViewer::showOnlySelectedItems()
{
	if (!checkForActiveSelection())
		return;

	// Get UUIDs of selected items - these will be the ONLY visible ones
	std::vector<int> selectedIds = getSelectedIDs();
	QSet<QUuid> newVisible;
	for (int id : selectedIds)
	{
		QUuid uuid = _viewportWidget->getUuidByIndex(id);
		if (!uuid.isNull())
			newVisible.insert(uuid);
	}

	// Apply visibility with undo support
	setVisibilityWithUndo(newVisible, tr("Show Only"));

	// Turn off swap visible if it was on
	if (_viewportWidget->isVisibleSwapped())
		_viewportWidget->swapVisible(false);
}

void ModelViewer::filterSelectionByMaterial()
{
	if (_viewportWidget->getMeshStore().empty())
		return;

	// Non-modal, per-document singleton - same findChild-reuse-or-create
	// pattern as ModelViewer::openShrinkWrapDialog(). The dialog live-
	// previews the selection as its material choice changes and applies
	// Show Only/Hide directly, so there's nothing to read back here.
	auto* dialog = findChild<FilterByMaterialDialog*>(QString(), Qt::FindDirectChildrenOnly);
	if (!prepareOperationDialog(dialog)) return;
	if (!dialog)
	{
		dialog = new FilterByMaterialDialog(this, this);
		dialog->setAttribute(Qt::WA_DeleteOnClose);
	}
	dialog->show();
	dialog->raise();
	dialog->activateWindow();
}

void ModelViewer::filterSelectionByColor()
{
	std::vector<SceneMesh*> meshStore = _viewportWidget->getMeshStore();
	if (meshStore.empty())
		return;

	auto* dialog = findChild<FilterByColorDialog*>(QString(), Qt::FindDirectChildrenOnly);
	if (!prepareOperationDialog(dialog)) return;
	if (!dialog)
	{
		// Seed the target color list from the DISTINCT representative
		// colors of the current selection - real prior intent (the user
		// already selected these meshes). The rows start unselected and the
		// dialog changes nothing in the viewport until the user selects a
		// row (rows that stand for the current selection then show as
		// selected, see FilterByColorDialog::syncRowsFromViewerSelection()). Deduped within a
		// small epsilon so near-identical colors (e.g. minor shading
		// variance across a multi-mesh selection) don't spam the list with
		// near-duplicate rows. Empty if nothing was selected - the dialog
		// then starts with an empty list, nothing live, until the user adds
		// a color themselves (see FilterByColorDialog.h's doc comment for
		// why there's no arbitrary default color any more). Only done for a
		// fresh dialog - reopening an already-open one keeps whatever color
		// list the user already built.
		QVector<QVector3D> selectionColors;
		const std::vector<int> currentSelection = getSelectedIDs();
		for (int id : currentSelection)
		{
			if (id >= 0 && id < static_cast<int>(meshStore.size()))
				selectionColors.push_back(meshRepresentativeColor(meshStore[id]));
		}
		const QVector<QVector3D> initialColors = dedupedColors({}, selectionColors);

		dialog = new FilterByColorDialog(this, initialColors, this);
		dialog->setAttribute(Qt::WA_DeleteOnClose);
	}
	dialog->show();
	dialog->raise();
	dialog->activateWindow();
}

void ModelViewer::filterSelectionByBoundingBox()
{
	std::vector<SceneMesh*> meshStore = _viewportWidget->getMeshStore();
	if (meshStore.empty())
		return;

	auto* dialog = findChild<FilterByBoundingBoxDialog*>(QString(), Qt::FindDirectChildrenOnly);
	if (!prepareOperationDialog(dialog)) return;
	if (!dialog)
	{
		// Seed the six limits from the current selection's combined bounds
		// (real prior intent, same reasoning as filterSelectionByColor()'s
		// own seeding) - or, if nothing is selected, from the whole scene's
		// combined bounds, so the dialog never opens with a degenerate
		// all-zero box that would silently match nothing. Only done for a
		// fresh dialog - reopening an already-open one keeps whatever limits
		// the user already set (re-seed via its own "Use Current Selection's
		// Bounds" button instead).
		const std::vector<int> currentSelection = getSelectedIDs();
		BoundingBox initialBounds;
		bool any = false;
		auto includeMesh = [&](SceneMesh* mesh) {
			if (!mesh)
				return;
			if (!any)
			{
				initialBounds = mesh->getBoundingBox();
				any = true;
			}
			else
			{
				initialBounds.addBox(mesh->getBoundingBox());
			}
		};
		if (!currentSelection.empty())
		{
			for (int id : currentSelection)
				if (id >= 0 && id < static_cast<int>(meshStore.size()))
					includeMesh(meshStore[id]);
		}
		else
		{
			for (SceneMesh* mesh : meshStore)
				includeMesh(mesh);
		}

		dialog = new FilterByBoundingBoxDialog(this, initialBounds, this);
		dialog->setAttribute(Qt::WA_DeleteOnClose);
	}
	dialog->show();
	dialog->raise();
	dialog->activateWindow();
}

void ModelViewer::saveCurrentSelectionAsSet(const QString& name)
{
	if (!_sceneGraph || name.trimmed().isEmpty())
		return;

	std::vector<int> selectedIds = getSelectedIDs();
	if (selectedIds.empty())
		return;

	QSet<QUuid> uuids;
	for (int id : selectedIds)
	{
		QUuid uuid = _viewportWidget->getUuidByIndex(id);
		if (!uuid.isNull())
			uuids.insert(uuid);
	}
	if (uuids.isEmpty())
		return;

	SelectionSet set;
	set.id = QUuid::createUuid();
	set.name = name.trimmed();
	set.meshUuids = uuids;

	_undoStack->push(new SaveSelectionSetCommand(this, _viewportWidget, set));
}

void ModelViewer::recallSelectionSet(const QUuid& setId)
{
	if (!_sceneGraph)
		return;

	const int index = _sceneGraph->selectionSetIndexById(setId);
	if (index < 0)
		return;

	const SelectionSet& set = _sceneGraph->selectionSets().at(index);

	QSet<int> ids;
	QSet<QUuid> resolvedUuids;
	for (const QUuid& uuid : set.meshUuids)
	{
		const int meshIndex = _viewportWidget->getIndexByUuid(uuid);
		if (meshIndex >= 0)
		{
			ids.insert(meshIndex);
			resolvedUuids.insert(uuid);
		}
	}
	if (ids.isEmpty())
		return;

	// Reveal any of the set's own members that are currently hidden - a
	// saved selection is a "jump back to this" bookmark, and leaving a
	// hidden member hidden would silently fail to select part of the set
	// with no visual feedback (same "show, not show only" behavior as
	// showSelectedItems() - never touches visibility of anything OUTSIDE
	// the set). Both the reveal and the selection change land in one undo
	// macro so a single Ctrl+Z reverses both together, same convention as
	// Merge by Adjacency/the material-grouped Union.
	const QSet<QUuid> currentlyVisible = getVisibleUuids();
	const bool hasHiddenMembers = !(resolvedUuids - currentlyVisible).isEmpty();

	if (hasHiddenMembers)
	{
		_undoStack->beginMacro(tr("Recall Selection Set"));
		setVisibilityWithUndo(currentlyVisible | resolvedUuids, tr("Show"));
		setSelectionWithUndo(ids);
		_undoStack->endMacro();
	}
	else
	{
		setSelectionWithUndo(ids);
	}
}

void ModelViewer::deleteSelectionSet(const QUuid& setId)
{
	if (!_sceneGraph)
		return;
	if (_sceneGraph->selectionSetIndexById(setId) < 0)
		return;

	_undoStack->push(new DeleteSelectionSetCommand(this, _viewportWidget, setId));
}

void ModelViewer::saveCurrentSceneState(const QString& name)
{
	if (!_sceneGraph || !_viewportWidget || name.trimmed().isEmpty())
		return;

	SceneState state;
	state.id = QUuid::createUuid();
	state.name = name.trimmed();
	state.camera = _viewportWidget->captureCurrentCameraEntry(state.name);
	state.visibleMeshUuids = getVisibleUuids();
	state.selectedMeshUuids = getSelectedUuids();
	for (const QString& file : _sceneGraph->filesWithVariants())
	{
		const GltfVariantData data = _sceneGraph->variantDataForFile(file);
		const bool severalSets = data.sets.size() > 1;
		for (int set = 0; set < data.setCount(); ++set)
			state.variantSelections[file][set] = severalSets ? _sceneGraph->activeVariantInSet(file, set) : _sceneGraph->activeVariantForFile(file);
	}

	// Presentation state - see SceneStateData.h for why this now mirrors the
	// full "viewerState" document-defaults field set verbatim.
	state.displayMode = static_cast<int>(_viewportWidget->getDisplayMode());
	// RAY_TRACED is tracked separately from SceneRenderController's own
	// RenderingMode (see RenderEnums.h's doc comment on RenderingMode) - the
	// "armed" check has to come first since getRenderingMode() itself never
	// returns RAY_TRACED.
	state.renderingMode = _viewportWidget->isRayTracedRenderingModeArmed()
		? QStringLiteral("RayTraced")
		: (_viewportWidget->getRenderingMode() == RenderingMode::ADS_BLINN_PHONG
			? QStringLiteral("ADS")
			: QStringLiteral("PBR"));
	state.groundMode = static_cast<int>(_viewportWidget->groundMode());
	state.skyBoxShown = _viewportWidget->isSkyBoxShown();
	state.skyBoxHDRIEnabled = _viewportWidget->isSkyBoxHDRIEnabled();
	state.skyBoxFolderPath = _viewportWidget->getCurrentSkyboxFolder();
	state.skyBoxBlurPercent = _viewportWidget->getSkyBoxBlurPercent();
	state.skyBoxFOV = _viewportWidget->getSkyBoxFOV();
	state.skyBoxZRotationDegrees = _viewportWidget->getSkyBoxZRotationDegrees();
	state.floorTextureShown = _viewportWidget->isFloorTextureShown();
	state.floorTexturePath = _viewportWidget->getFloorTexturePath();
	state.floorTexRepeatS = _viewportWidget->getFloorTexRepeatS();
	state.floorTexRepeatT = _viewportWidget->getFloorTexRepeatT();
	state.floorOffsetPercent = _viewportWidget->getFloorOffsetPercent();
	state.shadowQuality = static_cast<int>(_viewportWidget->getShadowQuality());
	state.reflectionsEnabled = _viewportWidget->areReflectionsEnabled();
	state.shadowsEnabled = _viewportWidget->areShadowsEnabled();
	state.selfShadowsEnabled = _viewportWidget->areSelfShadowsEnabled();
	state.shadowCatcherDarkness = _viewportWidget->shadowCatcherDarkness();
	state.shadowCatcherBaseColor = _viewportWidget->shadowCatcherBaseColor();
	state.shadowCatcherMetalness = _viewportWidget->shadowCatcherMetalness();
	state.shadowCatcherRoughness = _viewportWidget->shadowCatcherRoughness();
	state.environmentEnabled = _viewportWidget->isEnvironmentMapEnabled();
	state.iblEnabled = _viewportWidget->isIBLEnabled();
	state.envMapExposureStops = std::log2(std::max(_viewportWidget->getEnvMapExposure(), 1.0e-6f));
	state.iblExposureStops = std::log2(std::max(_viewportWidget->getIBLExposure(), 1.0e-6f));
	state.defaultLightsEnabled = _viewportWidget->areDefaultLightsEnabled();
	state.punctualLightsEnabled = _viewportWidget->arePunctualLightsEnabled();
	state.showLights = _viewportWidget->areLightsShown();
	state.defaultLightColor = _viewportWidget->getDefaultLightColor();
	state.defaultLightOffset = _viewportWidget->getLightOffset();
	state.hdrToneMapping = _viewportWidget->getHdrToneMapping();
	state.hdrToneMappingMode = static_cast<int>(_viewportWidget->getHDRToneMappingMode());
	state.gammaCorrection = _viewportWidget->getGammaCorrection();
	state.screenGamma = _viewportWidget->getScreenGamma();
	state.bgTopColor = _viewportWidget->getBgTopColor();
	state.bgBotColor = _viewportWidget->getBgBotColor();

	_undoStack->push(new SaveSceneStateCommand(this, _viewportWidget, state));
}

void ModelViewer::recallSceneState(const QUuid& stateId)
{
	if (!_sceneGraph || !_viewportWidget)
		return;

	const int index = _sceneGraph->sceneStateIndexById(stateId);
	if (index < 0)
		return;

	const SceneState& state = _sceneGraph->sceneStates().at(index);

	// Camera restore is immediate and NOT undoable - matches this app's
	// existing convention that no camera activation is ever on the undo
	// stack (see activateCameraEntry()'s own doc comment). Applied here
	// FIRST so a Ray-Traced state's requestRayTracedRenderNow() call below
	// already sees the right pose for its first snapshot - but this is NOT
	// the final word on camera position; see the second activateCameraEntry()
	// call after the visibility/selection restore below for why.
	_viewportWidget->activateCameraEntry(state.camera);

	// Presentation state - also immediate/not undoable, same convention as
	// camera above (no display/rendering-mode change anywhere in this app
	// is on the undo stack either).
	//
	// Order matters a lot here, confirmed the hard way (a real, reported
	// bug: recalling a Ray-Traced state with GroundMode::InfinitePlane
	// showed Floor instead). setDisplayMode() unconditionally emits
	// displayModeChanged(), which VisualizationEnvironmentPanel::
	// onDisplayModeChanged() reacts to by re-asserting the ground-mode
	// DEFAULT for whatever rendering mode is CURRENTLY active (Floor for
	// realistic shading, None for ADS) - "unconditionally re-asserted on
	// every mode switch," per that function's own doc comment. Calling
	// setDisplayMode() AFTER onRenderingModeSelected("RayTraced") - the
	// original order here - fired that reset a second time with nothing
	// left to correct it back to InfinitePlane afterward, clobbering the
	// value onRenderingModeSelected() had just correctly set via its own
	// applyRayTracedGroundDefaultsOnce() call.
	//
	// Fixed by restoring in the same relative order a normal user
	// interaction would naturally produce: display mode first (whatever
	// stale ground-mode side effect it causes is harmless, since it's about
	// to be overridden anyway), THEN the rendering-mode switch itself
	// (routed through onRenderingModeSelected() rather than ViewportWidget::
	// setRenderingMode() directly, so the toolbar's active-mode indicator
	// stays in sync - same entry point RtRenderDialog::onRenderClicked()
	// uses; its own internal sequence re-asserts that mode's OWN canonical
	// ground-mode default as its last word), THEN an EXPLICIT setGroundMode()
	// to the state's actual saved value - not just relying on the mode's
	// default, since the user can freely override ground mode after a mode
	// switch and it sticks (see SceneStateData.h's own doc comment) - BEFORE
	// starting the ray-traced render itself, so its first snapshot already
	// reflects the correct ground mode instead of needing an extra rebuild
	// a moment later (same reasoning applyRayTracedGroundDefaultsOnce()'s
	// own doc comment gives for its call-before-arm ordering). Skybox/
	// background restore last, same as before - onRenderingModeSelected()
	// also has skybox/HDRI side effects, and the state's own saved values
	// need to win over those defaults too.
	_viewportWidget->setDisplayMode(static_cast<DisplayMode>(state.displayMode));
	onRenderingModeSelected(state.renderingMode);
	_viewportWidget->setGroundMode(static_cast<GroundMode>(state.groundMode));

	// Everything below is restored for the SAME reason groundMode is set
	// explicitly above: onRenderingModeSelected()'s onDisplayModeChanged()
	// side effect unconditionally re-asserts its own realism-driven defaults
	// for floor/shadows/reflections/env-map/default-lights on every mode
	// switch (see that function's own doc comment), so anything the saved
	// state actually wants has to be applied AFTER the mode switch, as an
	// explicit override - not before, where it would just get clobbered the
	// same way groundMode originally was. All of it (skybox included) also
	// runs BEFORE requestRayTracedRenderNow() at the bottom, so a Ray-Traced
	// state's first interactive snapshot already reflects the full restored
	// look instead of needing a second rebuild moments later.
	_viewportWidget->showSkyBox(state.skyBoxShown);
	_viewportWidget->setSkyBoxTextureHDRI(state.skyBoxHDRIEnabled);
	// Which skybox/HDRI preset (or custom folder) is loaded isn't implied by
	// the HDRI/LDRI toggle above - setSkyBoxTextureHDRI() only picks which
	// preset SET is active, not which member of it. Restore the actual
	// folder explicitly (see SceneStateData.h's skyBoxFolderPath doc comment
	// for why this is a path, not an index), then resync
	// VisualizationEnvironmentPanel's own combo/index bookkeeping to match -
	// via syncSkyBoxSelectionSilently(), not reloadSkyBoxPresets(), since the
	// latter would call setSkyBoxTextureFolder() again itself and reload the
	// texture a second time for no reason.
	if (!state.skyBoxFolderPath.isEmpty())
	{
		_viewportWidget->setSkyBoxTextureFolder(state.skyBoxFolderPath);
		visualizationEnvironmentPanel->syncSkyBoxSelectionSilently();
	}
	_viewportWidget->setSkyBoxBlurPercent(state.skyBoxBlurPercent);
	_viewportWidget->setSkyBoxFOV(state.skyBoxFOV);
	// Applies to the viewport AND syncs the panel's preset combo + fine
	// slider - see its own doc comment (same reason viewerState's load block
	// uses this instead of a raw setSkyBoxZRotationDegrees() call).
	visualizationEnvironmentPanel->restoreSkyBoxRotationDegrees(static_cast<float>(state.skyBoxZRotationDegrees));

	_viewportWidget->showFloorTexture(state.floorTextureShown);
	if (!state.floorTexturePath.isEmpty())
		_viewportWidget->setFloorTextureFromPath(state.floorTexturePath);
	_viewportWidget->setFloorTexRepeatS(state.floorTexRepeatS);
	_viewportWidget->setFloorTexRepeatT(state.floorTexRepeatT);
	_viewportWidget->setFloorOffsetPercent(state.floorOffsetPercent);
	_viewportWidget->setShadowQuality(static_cast<AdaptiveShadowMapper::QualityLevel>(state.shadowQuality));
	_viewportWidget->showReflections(state.reflectionsEnabled);
	_viewportWidget->showShadows(state.shadowsEnabled);
	_viewportWidget->showSelfShadows(state.selfShadowsEnabled);
	_viewportWidget->setShadowCatcherDarkness(state.shadowCatcherDarkness);
	_viewportWidget->setShadowCatcherBaseColor(state.shadowCatcherBaseColor);
	_viewportWidget->setShadowCatcherMetalness(state.shadowCatcherMetalness);
	_viewportWidget->setShadowCatcherRoughness(state.shadowCatcherRoughness);

	_viewportWidget->showEnvironment(state.environmentEnabled);
	_viewportWidget->useIBL(state.iblEnabled);
	_viewportWidget->setEnvMapExposure(state.envMapExposureStops);
	_viewportWidget->setIBLExposure(state.iblExposureStops);

	_viewportWidget->useDefaultLights(state.defaultLightsEnabled);
	_viewportWidget->usePunctualLights(state.punctualLightsEnabled);
	_viewportWidget->showLights(state.showLights);
	_viewportWidget->setDefaultLightColor(state.defaultLightColor);
	// Applies to the viewport AND syncs the panel's X/Y/Z sliders - see
	// viewerState's load block, which uses the same call for the same reason.
	visualizationEnvironmentPanel->restoreDefaultLightOffset(state.defaultLightOffset);

	_viewportWidget->enableHDRToneMapping(state.hdrToneMapping);
	_viewportWidget->setHDRToneMappingMode(static_cast<HDRToneMapMode>(state.hdrToneMappingMode));
	_viewportWidget->enableGammaCorrection(state.gammaCorrection);
	_viewportWidget->setScreenGamma(state.screenGamma);

	_viewportWidget->setBgTopColor(state.bgTopColor);
	_viewportWidget->setBgBotColor(state.bgBotColor);

	if (state.renderingMode == QStringLiteral("RayTraced"))
		_viewportWidget->requestRayTracedRenderNow();

	// Resolve stored selection UUIDs to live indices, dropping any mesh
	// deleted since the state was saved.
	QSet<int> selectedIds;
	for (const QUuid& uuid : state.selectedMeshUuids)
	{
		const int meshIndex = _viewportWidget->getIndexByUuid(uuid);
		if (meshIndex >= 0)
			selectedIds.insert(meshIndex);
	}

	// Visibility + selection land in one undo macro so a single Ctrl+Z
	// reverses both together, same beginMacro()/endMacro() shape
	// recallSelectionSet() uses above. Sets the EXACT saved visibility set,
	// not unioned with what's currently visible - a scene state is a full
	// configuration snapshot, not an "also reveal these" bookmark.
	//
	// setVisibilityWithUndo() below rebuilds the display list, which - via
	// ViewportWidget::setDisplayList() - can itself move the camera we just
	// restored above: it calls fitAll() whenever Auto Fit View is on (real,
	// reported bug: a saved zoomed/panned framing got silently replaced by a
	// fresh fit-to-scene on recall), and unconditionally repositions a Fly/
	// FirstPerson-mode camera via positionGameplayCameraForScene() regardless
	// of Auto Fit. Suppressing Auto Fit for the duration (same save/disable/
	// restore pattern already used around display-list rebuilds elsewhere in
	// this file, e.g. handleActiveDocumentChanged()) stops the first trigger,
	// but not the gameplay-camera one - so the camera is explicitly
	// reactivated again below, AFTER the visibility/selection restore, as the
	// true final step. That second call is what actually guarantees the
	// saved framing is what's on screen when recall finishes, regardless of
	// which (if any) of setDisplayList()'s internal repositioning paths fired.
	const bool shouldAutoFit = _viewportWidget->autoFitViewOnUpdate();
	_viewportWidget->setAutoFitViewOnUpdate(false);

	// The chosen variants first (materials and the meshes a set hides or shows); the saved visibility below then has the last word.
	for (auto file = state.variantSelections.cbegin(); file != state.variantSelections.cend(); ++file)
	{
		if (!_sceneGraph->filesWithVariants().contains(file.key()))
			continue;
		const GltfVariantData data = _sceneGraph->variantDataForFile(file.key());
		const bool severalSets = data.sets.size() > 1;
		for (auto set = file.value().cbegin(); set != file.value().cend(); ++set)
		{
			if (set.key() >= data.setCount())
				continue;
			const int current = severalSets ? _sceneGraph->activeVariantInSet(file.key(), set.key()) : _sceneGraph->activeVariantForFile(file.key());
			if (current != set.value())
				applyVariantInSet(file.key(), set.key(), set.value());
		}
	}

	_undoStack->beginMacro(tr("Recall Scene State"));
	setVisibilityWithUndo(state.visibleMeshUuids, tr("Show"));
	setSelectionWithUndo(selectedIds);
	_undoStack->endMacro();

	_viewportWidget->setAutoFitViewOnUpdate(shouldAutoFit);
	_viewportWidget->activateCameraEntry(state.camera);
}

void ModelViewer::deleteSceneState(const QUuid& stateId)
{
	if (!_sceneGraph)
		return;
	if (_sceneGraph->sceneStateIndexById(stateId) < 0)
		return;

	_undoStack->push(new DeleteSceneStateCommand(this, _viewportWidget, stateId));
}

namespace {
// Logs how long a visibility step took (only steps slower than 20 ms) so a slow Show All / Hide on a large model can be traced.
struct VisibilityLap
{
	const char* label;
	QElapsedTimer clock;
	explicit VisibilityLap(const char* l) : label(l) { clock.start(); }
	~VisibilityLap()
	{
		const qint64 ms = clock.elapsed();
		if (ms >= 20)
			Logger::instance().info(QStringLiteral("[VisibilityDiagnostics] %1 took %2 ms").arg(QLatin1String(label)).arg(ms),
				QStringLiteral("Performance"));
	}
};
}

void ModelViewer::showAllItems()
{
	VisibilityLap lapShowAll("showAllItems total");
	// Show All is one coherent action across every content type - see
	// hideAllItems()'s identical reasoning.
	if (_undoStack)
		_undoStack->beginMacro(tr("Show All"));

	// Get all mesh UUIDs
	QSet<QUuid> newVisible;
	int meshCount = static_cast<int>(_viewportWidget->getMeshStore().size());

	for (int i = 0; i < meshCount; ++i)
	{
		QUuid uuid = _viewportWidget->getUuidByIndex(i);
		if (!uuid.isNull())
			newVisible.insert(uuid);
	}

	// Apply visibility with undo support
	setVisibilityWithUndo(newVisible, tr("Show All"));

	// Only push a measurement/annotation command if there's actually a
	// change to make - same no-op-avoidance reasoning as hideAllItems().
	if (_sceneGraph)
	{
		QSet<QUuid> allMeasurementIds;
		for (const Measurement& m : _sceneGraph->measurements())
			allMeasurementIds.insert(m.id);
		if (allMeasurementIds != getVisibleMeasurementUuids())
			setMeasurementVisibilityWithUndo(allMeasurementIds, tr("Show All Measurements"));

		QSet<QUuid> allAnnotationIds;
		for (const Annotation& a : _sceneGraph->annotations())
			allAnnotationIds.insert(a.id);
		if (allAnnotationIds != getVisibleAnnotationUuids())
			setAnnotationVisibilityWithUndo(allAnnotationIds, tr("Show All Annotations"));
	}

	if (_undoStack)
		_undoStack->endMacro();

	// Turn off swap visible if it was on
	if (_viewportWidget->isVisibleSwapped())
		_viewportWidget->swapVisible(false);
}

void ModelViewer::showSelectedItems()
{
	if (!checkForActiveSelection())
		return;

	// Get current visibility
	QSet<QUuid> currentlyVisible = getVisibleUuids();

	// Get UUIDs of selected items to show
	std::vector<int> selectedIds = getSelectedIDs();
	QSet<QUuid> toShow;
	for (int id : selectedIds)
	{
		QUuid uuid = _viewportWidget->getUuidByIndex(id);
		if (!uuid.isNull())
			toShow.insert(uuid);
	}

	// Calculate new visibility (add selected to visible set)
	QSet<QUuid> newVisible = currentlyVisible | toShow;

	// Apply visibility with undo support
	setVisibilityWithUndo(newVisible, tr("Show"));

	// Clear selection (preserve existing behavior)
	deselectAll();
}

bool ModelViewer::checkForActiveSelection()
{
	if (!hasSelection())
	{
		QMessageBox::information(this, tr("Selection Required"), tr("Please select an object first"));
		return false;
	}
	return true;
}

bool ModelViewer::hasSelection() const
{
	return treeWidgetModel->hasMeshSelection();
}

std::vector<int> ModelViewer::getSelectedIDs() const
{
	return treeWidgetModel->getSelectedIndices();
}

QSet<QUuid> ModelViewer::getSelectedUuids() const
{
	// The tree already holds the selection as mesh uuids; round-tripping them through viewport indices
	// and back (as this used to) only repeated a hash lookup per mesh. Meshes the viewport no longer
	// has are still dropped.
	const QList<QUuid> meshUuids = treeWidgetModel->selectedMeshUuids();
	QSet<QUuid> selectedUuids;
	selectedUuids.reserve(meshUuids.size());

	for (const QUuid& uuid : meshUuids)
	{
		if (!uuid.isNull() && _viewportWidget->getIndexByUuid(uuid) >= 0)
			selectedUuids.insert(uuid);
	}

	return selectedUuids;
}

void ModelViewer::displaySelectedMeshInfo()
{
	// Mesh statistics plus any source properties the importer kept, in a non-modal table (MeshInfoDialog). Mass
	// properties (volume, surface area, mass, center of mass) stay in the Tools -> Mass Properties... dialog.
	if (getSelectedIDs().empty())
		return;
	MeshInfoDialog* dialog = findChild<MeshInfoDialog*>(QString(), Qt::FindDirectChildrenOnly);
	if (dialog)
	{
		dialog->seedFromViewportSelection();
	}
	else
	{
		dialog = new MeshInfoDialog(this, this);
		dialog->setAttribute(Qt::WA_DeleteOnClose);
	}
	dialog->show();
	dialog->raise();
	dialog->activateWindow();
}

void ModelViewer::showVisualizationModelPage()
{
	MainWindow::mainWindow()->showEnvironmentDockPage();
}

void ModelViewer::showPredefinedMaterialsPage()
{
	MainWindow::mainWindow()->showMaterialsPropertiesPage();
}

void ModelViewer::showTransformationsPage()
{
	MainWindow::mainWindow()->showTransformationsPropertiesPage();
}

void ModelViewer::showEnvironmentPage()
{
	MainWindow::mainWindow()->showEnvironmentDockPage();
}

void ModelViewer::handleTreeWidgetVisibilityChanged()
{
	ImportDiagnostics::checkpoint("tree.visibility-changed-begin");
	_visibleMeshUuids = treeWidgetModel->getVisibleUuids();
	ImportDiagnostics::checkpoint("tree.visibility-uuids-end", -1, _visibleMeshUuids.size());
	applyVisibleMeshState(false);
	ImportDiagnostics::checkpoint("tree.visibility-state-end");
	// Scene-tree checkboxes bypass setVisibilityWithoutUndo(), so they must
	// explicitly refresh Plot3D's shared axis extent as well.
	refreshPlot3DAxes();
	ImportDiagnostics::checkpoint("tree.visibility-changed-end");
}

void ModelViewer::releaseTreeFilter()
{
	if (!treeWidgetModel)
		return;
	treeWidgetModel->clearFilterKeepingSelection();
	if (searchBox)
	{
		const QSignalBlocker blocker(searchBox);
		searchBox->clear();
		searchBox->setStyleSheet(QString());
	}
	treeWidgetModel->scrollFirstSelectedToCenter();
}

void ModelViewer::revealSelectionInTree()
{
	if (!treeWidgetModel || !treeWidgetModel->hasMeshSelection())
		return;
	const bool wasRevealed = _navigationRevealed;
	// The tree is the navigation panel, which collapses when it is not pinned: bring it back, and keep it open long enough to be read.
	revealNavigation();
	if (!_navigationPinned && _navHideTimer)
		_navHideTimer->start();
	if (treeWidgetModel->isFilterActive() && treeWidgetModel->selectionHasHiddenRows())
		releaseTreeFilter();
	// A panel that was collapsed gets its size from the reveal animation (220 ms): scroll when it has it.
	QPointer<ModelViewer> self(this);
	QTimer::singleShot(wasRevealed ? 0 : 260, this, [self]() {
		if (self && self->treeWidgetModel)
			self->treeWidgetModel->scrollFirstSelectedToCenter(true);
	});
}

void ModelViewer::handleTreeWidgetSelectionChanged()
{
	// A mesh picked in the viewport can lie in a row the search filter hid. The selection is the document's and the filter only a view of the
	// tree, so the filter ends (the selection stays) instead of leaving a selection the tree cannot show. A selection made inside the filter
	// (its own matches, or a click on a visible row) leaves the filter alone.
	if (treeWidgetModel->isFilterActive() && treeWidgetModel->selectionHasHiddenRows())
		releaseTreeFilter();

	ImportDiagnostics::checkpoint("tree.selection-changed-begin");
	const std::vector<int> selectedVec = treeWidgetModel->getSelectedIndices();
	ImportDiagnostics::checkpoint("tree.selection-indices-end", -1, selectedVec.size());
	const QList<int> selectedIds(selectedVec.begin(), selectedVec.end());

	// Tree-initiated selection: sync SelectionManager silently (no signal) to avoid
	// re-entering this handler via the SelectionManager::selectionChanged → singleSelectionDone
	// → setListRow loop. Visual state is applied separately.
	_viewportWidget->getSelectionManager()->syncSelectedIds(selectedIds);
	_viewportWidget->syncMeshSelectionVisualState();

	_viewportWidget->update();
	updateSelectionStatusMessage();
	ImportDiagnostics::checkpoint("tree.selection-visual-end");

	// Notify panels connected to ViewportWidget::selectionChanged (e.g. TextureDebugPanel).
	emit _viewportWidget->selectionChanged(selectedIds);
	ImportDiagnostics::checkpoint("tree.selection-panels-end");
	// The Transformations panel follows the selection however it changed (tree click, Esc, load); it used to refresh only on a tab switch
	// or a click in the viewport.
	updateTransformationValues();

	if (selectedVec.empty())
	{
		if (_viewportWidget->isExplodedViewManualPlacementActive())
			_viewportWidget->showTransformGizmoForSelection(true);
		else
			_viewportWidget->showTransformGizmoForSelection(false);
	}
	else if (tabWidgetVizAttribs->currentIndex() == 1) // Transformations tab
	{
		_viewportWidget->showTransformGizmoForSelection(true);
	}
}

void ModelViewer::handleTreeWidgetMeshRenamed(const QUuid& uuid, const QString& newName)
{
	SceneMesh* mesh = _viewportWidget->getMeshByUuid(uuid);
	if (!mesh) return;

	// Capture old name before any mutation so the command can restore it.
	const QString oldName   = mesh->getName();
	const QString finalName = computeUniqueName(mesh, newName);

	// Nothing to do if the resolved name matches the current one.
	if (finalName == oldName) return;

	_undoStack->push(new RenameMeshCommand(
	    this, _viewportWidget, treeWidgetModel,
	    uuid, oldName, finalName,
	    tr("Rename \"%1\" to \"%2\"").arg(oldName, finalName)));
}

void ModelViewer::handleTreeWidgetNodeRenamed(const QUuid& nodeUuid, const QString& newName)
{
	if (!_sceneGraph) return;
	const SceneNode* node = _sceneGraph->findNodeByUuid(nodeUuid);
	if (!node || node->name == newName) return;

	const QString oldName = node->name;
	_undoStack->push(new RenameNodeCommand(
	    this, _viewportWidget, treeWidgetModel,
	    nodeUuid, oldName, newName,
	    tr("Rename \"%1\" to \"%2\"").arg(oldName, newName)));
}

void ModelViewer::checkAndRenameModel(SceneMesh* mesh, const QString& name)
{
	bool duplicate = false;
	QString finalName = name;
	int dupCnt = 1;
	std::vector<SceneMesh*> meshes = _viewportWidget->getMeshStore();
	do
	{
		for (SceneMesh* msh : meshes)
		{
			if (msh->getName() == finalName)
			{
				duplicate = true;
				finalName = QString("%1_%2").arg(name).arg(dupCnt);
				dupCnt++;
				break;
			}
			else
				duplicate = false;
		}
	} while (duplicate);
	mesh->setName(finalName);
	updateDisplayList();
}

QString ModelViewer::computeUniqueName(SceneMesh* exclude, const QString& name) const
{
	// Return a version of 'name' that does not collide with any existing mesh
	// name, skipping 'exclude' (the mesh being renamed) so it doesn't conflict
	// with itself.  Appends _1, _2, … until a free slot is found.
	bool    duplicate = false;
	QString finalName = name;
	int     dupCnt    = 1;
	const std::vector<SceneMesh*> meshes = _viewportWidget->getMeshStore();
	do
	{
		duplicate = false;
		for (SceneMesh* msh : meshes)
		{
			if (msh == exclude) continue;
			if (msh->getName() == finalName)
			{
				duplicate = true;
				finalName = QString("%1_%2").arg(name).arg(dupCnt++);
				break;
			}
		}
	} while (duplicate);
	return finalName;
}

void ModelViewer::onFileImport()
{
	QFileDialog fileDialog(this, tr("Import Model File"), _lastOpenedDir);
	fileDialog.setFileMode(QFileDialog::ExistingFiles);
	QStringList supportedExtensions = ModelViewerApplication::supportedImportExtensions();
	// Simulation results (.vtu, .vtk, .frd, .foam, and .exo/.e/.ex2/.g when built with NetCDF) are part of "All Supported
	// Files" and their own filter, as in File > Open. Importing one adds it to this document (loadFile() routes it).
	QString resultGlobs;
	for (const QString& extension : supportedResultExtensions())
		resultGlobs += QStringLiteral(" *.") + extension;
	supportedExtensions[0].insert(supportedExtensions[0].lastIndexOf(')'), resultGlobs);
	supportedExtensions.append(tr("Simulation Results (%1)").arg(resultGlobs.trimmed()));
	fileDialog.setNameFilters(supportedExtensions);

	if (supportedExtensions.contains(_lastSelectedFilter))
	{
		fileDialog.selectNameFilter(_lastSelectedFilter);
	}

	// Run dialog
	QStringList fileNames;
	if (fileDialog.exec())
	{
		fileNames = fileDialog.selectedFiles();
		_lastSelectedFilter = fileDialog.selectedNameFilter();
		_lastOpenedDir = QFileInfo(fileNames.first()).absolutePath();
	}

	importFiles(fileNames);
}

void ModelViewer::importFiles(QStringList& fileNames)
{
	// Load selected files
	if (!fileNames.isEmpty())
	{
		qDebug() << "ModelViewer::importFiles - importing into viewer=" << (void*)this
		         << "title=" << windowTitle()
		         << "parentWidget=" << (parentWidget() ? parentWidget()->metaObject()->className() : "null")
		         << "files=" << fileNames;
		QApplication::setOverrideCursor(Qt::WaitCursor);
		for (const QString& fileName : std::as_const(fileNames))
		{
			loadFile(fileName);
		}
		markNonUndoDocumentModified();

		// New SceneMesh objects were just allocated - see
		// MeasurementController::clearGeometryCaches()'s doc comment for why
		// this is worth doing here specifically (not a hot path, negligible
		// cost, removes even the narrow residual risk of a pointer-keyed
		// cache entry surviving past the mesh it was computed for).
		_viewportWidget->clearMeasurementGeometryCaches();

		QApplication::restoreOverrideCursor();
		MainWindow::mainWindow()->activateWindow();
		QApplication::alert(MainWindow::mainWindow());

		qDebug() << "ModelViewer::importFiles - import complete for viewer=" << (void*)this
		         << "parentWidget=" << (parentWidget() ? parentWidget()->metaObject()->className() : "null");
	}
}


#include "AssImpMeshExporter.h"
#include "ExportFormatRegistry.h"
#include "IModelWriter.h"
#include "SceneMesh.h"
#include "SceneUtils.h"
#include "SceneGraphExporter.h"
#include "Pdf3DExporter.h"
#include "Pdf3DExportDialog.h"
#include "Pdf3DExportProgress.h"
#include "PrintDialog.h"
#include "PrintPage.h"
#include <QPageLayout>
#include <QPrintDialog>
#include <QPrinter>
#include "OverlayToU3d.h"
#include "PartData.h"
#include "SceneToU3d.h"
#include "U3dWriter.h"
#include <assimp/material.h>
#include <QComboBox>
#include <QGridLayout>
#include "ExportFileDialog.h"
#include "Usd/UsdRuntime.h"
#include <QDialog>
#include <QDialogButtonBox>
#include <QLabel>
#include <QListWidget>
void ModelViewer::onFileExport()
{
	exportModelDialog();
}

void ModelViewer::exportModelDialog()
{
	if (!_sceneGraph || !_sceneGraph->root() || !_viewportWidget)
		return;

	// --- Build the format filter list (shared for all file dialogs) ---------------
	Assimp::Exporter assimpExporter;
	QStringList filters;
	QMap<QString, QString> filterToExtension;
	QMap<QString, QString> filterToFormatId; // Assimp format id: several formats share an extension (OBJ with / without MTL, ASCII / binary STL, PLY)

	for (unsigned int i = 0; i < assimpExporter.GetExportFormatCount(); ++i)
	{
		const aiExportFormatDesc* desc = assimpExporter.GetExportFormatDescription(i);
		const QString formatId = QString::fromUtf8(desc->id);
		// glTF 1.0 is obsolete (our importer and every current viewer read glTF 2.0): only the v2 entries are offered.
		if (formatId == QLatin1String("gltf") || formatId == QLatin1String("glb"))
			continue;
		QString ext  = QString::fromUtf8(desc->fileExtension);
		QString descStr = QString::fromUtf8(desc->description);
		QString filter  = QString("%1 (*.%2)").arg(descStr).arg(ext);
		filters.append(filter);
		filterToExtension[filter] = ext;
		filterToFormatId[filter] = formatId;
	}
	// USD is written by our own writer (OpenUSD), not by Assimp; offered when the OpenUSD plug-in folder was found at start-up.
	if (UsdRuntime::available())
	{
		const QList<std::pair<QString, QString>> usdFormats = { { tr("USD text (*.usda)"), QStringLiteral("usda") }, { tr("USD binary (*.usdc)"), QStringLiteral("usdc") },
				{ tr("USD package with textures (*.usdz)"), QStringLiteral("usdz") } };
		for (const auto& usdFormat : usdFormats)
		{
			filters.append(usdFormat.first);
			filterToExtension[usdFormat.first] = usdFormat.second;
			filterToFormatId[usdFormat.first] = usdFormat.second;
		}
	}
	// No combined "all formats" entry: a name does not tell the exporter the format, so one format is always selected and its
	// extension is added to the name (the name is offered without one).
	// 3D PDF is not an Assimp format: it has its own export (and options dialog), started below once the file is chosen.
	const QString pdf3dFilter = tr("3D PDF (*.pdf)");
	filters.append(pdf3dFilter);
	filterToExtension[pdf3dFilter] = "pdf";
	// ------------------------------------------------------------------------------

	// --- Filename dialog ----------------------------------------------------------
	// The dialog opens with the format used last (3D PDF for File > Save as 3D PDF), else glTF binary, else the first format.
	QSettings exportFilterSettings(QCoreApplication::organizationName(), QCoreApplication::applicationName());
	QString selectedFilter = exportFilterSettings.value(QStringLiteral("Export/lastFilter")).toString();
	if (!filters.contains(selectedFilter))
	{
		selectedFilter = filters.value(0);
		for (auto it = filterToExtension.constBegin(); it != filterToExtension.constEnd(); ++it)
		{
			if (it.value() == QLatin1String("glb"))
				selectedFilter = it.key();
		}
	}
	// The name offered is the loaded document's: its own file name, or the first model file in it. The format's extension is added below.
	QString defaultName = _currentFile.isEmpty() ? QString() : QFileInfo(_currentFile).completeBaseName();
	if (defaultName.isEmpty() && !_sceneGraph->root()->children.isEmpty())
		defaultName = QFileInfo(_sceneGraph->root()->children.first()->name).completeBaseName();
	if (defaultName.isEmpty())
		defaultName = QStringLiteral("model");

	// Formats the unit and up-axis choices apply to: glTF fixes both (metres, Y up); OBJ, STL, PLY and 3MF take the choices in the dialog.
	const auto isGltfFormat = [](const QString& id) { return id == QLatin1String("glb2") || id == QLatin1String("gltf2"); };
	const auto isConvertibleFormat = [](const QString& id) {
		return id == QLatin1String("obj") || id == QLatin1String("objnomtl") || id == QLatin1String("stl") || id == QLatin1String("stlb")
			|| id == QLatin1String("ply") || id == QLatin1String("plyb") || id == QLatin1String("3mf") || id == QLatin1String("usda") || id == QLatin1String("usdc") || id == QLatin1String("usdz");
	};
	const auto isUsdFormat = [](const QString& id) { return id == QLatin1String("usda") || id == QLatin1String("usdc") || id == QLatin1String("usdz"); };
	// The up axis each format is normally read with (the viewer's own importer assumes the same): Y for glTF and OBJ, Z for STL, PLY and 3MF.
	const auto formatIsYUp = [](const QString& id) {
		return id == QLatin1String("glb2") || id == QLatin1String("gltf2") || id == QLatin1String("obj") || id == QLatin1String("objnomtl");
	};

	struct UnitChoice { QString key; QString label; double metres; };
	const QList<UnitChoice> unitChoices = {
		{ QStringLiteral("scene"), tr("As in the scene"), 0.0 },
		{ QStringLiteral("mm"), tr("Millimetres"), 0.001 },
		{ QStringLiteral("cm"), tr("Centimetres"), 0.01 },
		{ QStringLiteral("m"), tr("Metres"), 1.0 },
		{ QStringLiteral("in"), tr("Inches"), 0.0254 },
		{ QStringLiteral("ft"), tr("Feet"), 0.3048 } };

	// The system's save dialog on Windows (Qt's own elsewhere) with the unit and up-axis choices in it.
	QSettings exportOptionSettings(QCoreApplication::organizationName(), QCoreApplication::applicationName());
	ExportFileDialog::Request dialogRequest;
	dialogRequest.title = tr("Export Model");
	dialogRequest.directory = _lastOpenedDir;
	dialogRequest.fileName = defaultName;
	for (const QString& filter : filters)
		dialogRequest.formats.append({ filter, filterToExtension.value(filter), filterToFormatId.value(filter) });
	dialogRequest.formatIndex = std::max(0, static_cast<int>(filters.indexOf(selectedFilter)));
	for (const UnitChoice& choice : unitChoices)
		dialogRequest.units.append({ choice.key, choice.label });
	dialogRequest.unitKey = exportOptionSettings.value(QStringLiteral("Export/unitChoice"), QStringLiteral("scene")).toString();
	dialogRequest.upAxes = { { QStringLiteral("default"), tr("Format default") },
		{ QStringLiteral("scene"), tr("As in the scene") }, { QStringLiteral("y"), tr("Y up") }, { QStringLiteral("z"), tr("Z up") } };
	dialogRequest.upKey = exportOptionSettings.value(QStringLiteral("Export/upAxisChoice"), QStringLiteral("default")).toString();
	dialogRequest.stateFor = [&](int formatIndex) {
		ExportFileDialog::State state;
		const QString id = (formatIndex >= 0 && formatIndex < dialogRequest.formats.size()) ? dialogRequest.formats[formatIndex].id : QString();
		state.optionsEnabled = isConvertibleFormat(id);
		// One short line: the hint sits in the Windows dialog and must not wrap. It names the axis "Format default" stands for.
		if (isGltfFormat(id))
			state.hint = tr("glTF: metres, Y up");
		else if (id == QLatin1String("3mf"))
			state.hint = tr("3MF declares its unit. Default: Z up");
		else if (isUsdFormat(id))
			state.hint = tr("USD declares its unit and up axis. Default: as in the scene");
		else if (state.optionsEnabled)
			state.hint = tr("No unit stored. Default: %1").arg(formatIsYUp(id) ? tr("Y up") : tr("Z up"));
		else
			state.hint = tr("No conversion");
		return state;
	};

	const ExportFileDialog::Result dialogResult = ExportFileDialog::run(this, dialogRequest);
	if (!dialogResult.accepted || dialogResult.path.isEmpty())
		return;
	QString fileName = dialogResult.path;
	selectedFilter = dialogRequest.formats.value(dialogResult.formatIndex).label;
	const QString exportUnitKey = dialogResult.unitKey;
	const QString exportUpKey = dialogResult.upKey;
	exportOptionSettings.setValue(QStringLiteral("Export/unitChoice"), exportUnitKey);
	exportOptionSettings.setValue(QStringLiteral("Export/upAxisChoice"), exportUpKey);

	if (fileName.isEmpty())
		return;

	// A name typed with a known extension chooses the format: "part.stl" exports STL whatever "Save as type" shows. Where one extension has
	// several entries (OBJ with / without MTL, ASCII / binary STL and PLY) the entry that is selected stays when it has that extension
	// already; otherwise the usual one is taken (glTF binary, glTF, OBJ with MTL, binary STL, binary PLY).
	{
		const QString typedExt = QFileInfo(fileName).suffix().toLower();
		if (!typedExt.isEmpty() && typedExt != filterToExtension.value(selectedFilter).toLower())
		{
			QString match;
			for (const QString& preferredId : { QStringLiteral("glb2"), QStringLiteral("gltf2"), QStringLiteral("obj"), QStringLiteral("stlb"), QStringLiteral("plyb") })
				for (auto it = filterToFormatId.constBegin(); it != filterToFormatId.constEnd() && match.isEmpty(); ++it)
					if (it.value() == preferredId && filterToExtension.value(it.key()).toLower() == typedExt)
						match = it.key();
			for (auto it = filterToExtension.constBegin(); it != filterToExtension.constEnd() && match.isEmpty(); ++it)
				if (it.value().toLower() == typedExt)
					match = it.key();
			if (!match.isEmpty())
			{
				qDebug().noquote() << QStringLiteral("[Export] the file name ends in .%1: format changed from \"%2\" to \"%3\"").arg(typedExt, selectedFilter, match);
				selectedFilter = match;
			}
		}
	}

	exportFilterSettings.setValue(QStringLiteral("Export/lastFilter"), selectedFilter);
	const QString extToAppend = filterToExtension.value(selectedFilter);
	if (!extToAppend.isEmpty() && !fileName.endsWith("." + extToAppend, Qt::CaseInsensitive))
		fileName += "." + extToAppend;
	// ------------------------------------------------------------------------------

	// Seed the 3D PDF options with the filename from the generic model exporter.
	if (selectedFilter == pdf3dFilter)
	{
		exportAs3DPdf(fileName);
		return;
	}
	// ------------------------------------------------------------------------------

	const QFileInfo destination(fileName);
	if ((destination.exists() || destination.isSymLink()) &&
		QMessageBox::question(this, tr("Replace Export?"), tr("Replace the existing file “%1”?").arg(destination.fileName()),
			QMessageBox::Yes | QMessageBox::No, QMessageBox::No) != QMessageBox::Yes)
		return;

	// --- Scene selection: if multiple files are loaded, ask which one to export ---
	// Shown after the filename dialog (the 3D PDF export needs no scene choice: it exports what is visible), so the user still
	// provides exactly one output filename for the single scene picked here.
	QString selectedSourceFile;   // empty = no filter (single scene loaded)
	const SceneNode* selectedTopLevelNode = nullptr; // chosen node when it has no source file (content pasted into the document)
	const QList<SceneNode*>& fileNodes = _sceneGraph->root()->children;

	if (fileNodes.size() > 1)
	{
		QDialog selDlg(this);
		selDlg.setWindowTitle(tr("Select Scene to Export"));
		selDlg.setMinimumWidth(440);

		QVBoxLayout* vlay = new QVBoxLayout(&selDlg);
		vlay->addWidget(new QLabel(
			tr("Multiple scenes are loaded. Select one to export:"), &selDlg));

		QListWidget* list = new QListWidget(&selDlg);
		list->setSelectionMode(QAbstractItemView::SingleSelection);
		for (const SceneNode* fileNode : fileNodes)
		{
			QListWidgetItem* item = new QListWidgetItem(fileNode->name, list);
			item->setData(Qt::UserRole, fileNode->sourceFile);
			item->setData(Qt::UserRole + 1, QVariant::fromValue<quintptr>(reinterpret_cast<quintptr>(fileNode)));
		}
		list->setCurrentRow(0);   // select first by default
		vlay->addWidget(list);

		QDialogButtonBox* bbox = new QDialogButtonBox(
			QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &selDlg);
		connect(bbox, &QDialogButtonBox::accepted, &selDlg, &QDialog::accept);
		connect(bbox, &QDialogButtonBox::rejected, &selDlg, &QDialog::reject);
		vlay->addWidget(bbox);

		if (selDlg.exec() != QDialog::Accepted)
			return;

		QListWidgetItem* sel = list->currentItem();
		if (!sel)
			return;

		selectedSourceFile = sel->data(Qt::UserRole).toString();
		if (selectedSourceFile.isEmpty())
			selectedTopLevelNode = reinterpret_cast<const SceneNode*>(sel->data(Qt::UserRole + 1).value<quintptr>());
	}
	// ------------------------------------------------------------------------------

	// --- Unit and up axis of the file, from the choices in the file dialog ------------------------------------------
	// targetMetresPerUnit: 0 keeps the scene's own unit; otherwise every exported file is converted to this many metres per unit.
	// exportUpRotation: turns the document's up axis (what the viewer shows as upright) into the one the format is read with.
	double targetMetresPerUnit = 0.0;
	aiMatrix4x4 exportUpRotation;
	char exportUpAxis = 'Y'; // the up axis the written geometry has (formats that declare it, such as USD, write it)
	{
		const QString finalFormatId = filterToFormatId.value(selectedFilter);
		int targetUp = 0; // 0: not turned, 1: Y up, 2: Z up
		if (isGltfFormat(finalFormatId))
			targetUp = 1;
		else if (isConvertibleFormat(finalFormatId))
		{
			for (const UnitChoice& choice : unitChoices)
				if (choice.key == exportUnitKey)
					targetMetresPerUnit = choice.metres;
			if (exportUpKey == QLatin1String("y"))
				targetUp = 1;
			else if (exportUpKey == QLatin1String("z"))
				targetUp = 2;
			else if (exportUpKey == QLatin1String("default"))
				targetUp = isUsdFormat(finalFormatId) ? 0 : (formatIsYUp(finalFormatId) ? 1 : 2);
		}
		const bool documentIsZUp = _viewportWidget->isCameraUpAxisZUp();
		exportUpAxis = targetUp == 1 ? 'Y' : targetUp == 2 ? 'Z' : (documentIsZUp ? 'Z' : 'Y');
		constexpr float kQuarterTurn = 1.57079632679f;
		if (targetUp == 1 && documentIsZUp)
			aiMatrix4x4::RotationX(-kQuarterTurn, exportUpRotation); // Z -> Y
		else if (targetUp == 2 && !documentIsZUp)
			aiMatrix4x4::RotationX(kQuarterTurn, exportUpRotation);  // Y -> Z
		if (!exportUpRotation.IsIdentity())
			qDebug().noquote() << QStringLiteral("[Export] the scene is turned from %1 up to %2 up for the file")
				.arg(documentIsZUp ? QStringLiteral("Z") : QStringLiteral("Y"), targetUp == 1 ? QStringLiteral("Y") : QStringLiteral("Z"));
	}
	// ------------------------------------------------------------------------------

	// --- Build export scene and mesh list ----------------------------------------
	QStringList allowedSourceFiles;
	if (!selectedSourceFile.isEmpty())
		allowedSourceFiles << selectedSourceFile;

	QSettings exportModeSettings(QCoreApplication::organizationName(), QCoreApplication::applicationName());
	const bool exportSelectedOnly = !exportModeSettings.value("radioButtonExportScene", true).toBool();

	QSet<QUuid> selectedMeshUuidSet;
	if (exportSelectedOnly)
	{
		const QList<QUuid> selected = treeWidgetModel->selectedMeshUuids();
		if (selected.isEmpty())
		{
			QMessageBox::warning(this, tr("Nothing Selected"),
				tr("Select one or more meshes in the scene tree before exporting selected meshes."));
			return;
		}
		selectedMeshUuidSet = QSet<QUuid>(selected.begin(), selected.end());
	}

	// Collected as a side effect of the resolver, in the exact order buildExportScene()
	// embeds meshes into copyScene, so triMeshes always stays in 1:1 correspondence with
	// copyScene->mNumMeshes. That correspondence is required for
	// AssImpMeshExporter::exportScene() to take the hierarchy-aware (transform-preserving)
	// path instead of silently falling back to its flat, sceneIndex-based pruning path,
	// which assumes mesh-array positions match the ORIGINAL import scene and would
	// mis-associate meshes/materials for a freshly rebuilt, selection-filtered export scene.
	std::vector<SceneMesh*> triMeshes;
	// Parts of variants that are not chosen (hidden extras, base meshes a chosen variant replaces) are not part of the model as shown.
	// A USD file keeps them: they are written as variant sets (hidden or shown by the variants).
	const bool exportsUsd = isUsdFormat(filterToFormatId.value(selectedFilter));
	const QSet<QUuid> variantExcluded = exportsUsd ? QSet<QUuid>() : variantHiddenMeshUuids();
	auto resolver = [this, exportSelectedOnly, &selectedMeshUuidSet, &triMeshes, &variantExcluded](const QUuid& uuid) -> SceneMesh* {
		if (exportSelectedOnly && !selectedMeshUuidSet.contains(uuid))
			return nullptr;
		if (variantExcluded.contains(uuid))
			return nullptr;
		SceneMesh* mesh = _viewportWidget->getMeshByUuid(uuid);
		if (mesh)
			triMeshes.push_back(mesh);
		return mesh;
	};

	const QString exportExt = QFileInfo(fileName).suffix().toLower();
	const bool flattenTransforms = (exportExt == "obj" || exportExt == "ply" || exportExt == "stl");

	QMap<QString, unsigned int> animMatRemap; // "origMatIdx@sourceFile" → export material index
	// Colours the viewer draws as an overlay (Plot3D, Simulation results) are not in the vertices; bake them for the file.
	QHash<QUuid, std::vector<float>> bakedColors = simulationBakedColors();
	bakedColors.insert(plot3DBakedColors());
	QElapsedTimer exportProfileTimer;
	exportProfileTimer.start();
	std::vector<LengthUnit> exportFileUnits;
	aiScene* copyScene = SceneGraphExporter::buildExportScene(
		_sceneGraph, resolver, flattenTransforms, allowedSourceFiles, &animMatRemap, &bakedColors, nullptr,
		selectedTopLevelNode ? QList<const SceneNode*>{ selectedTopLevelNode } : QList<const SceneNode*>(), &exportFileUnits);
	qDebug().noquote() << QStringLiteral("[ExportProfile] buildExportScene (%1 meshes): %2 ms")
		.arg(copyScene ? copyScene->mNumMeshes : 0).arg(exportProfileTimer.elapsed());

	if (!copyScene)
	{
		QMessageBox::critical(this, tr("Error"), tr("Failed to build export scene."));
		return;
	}

	// Metres per scene unit for each exported file: its own unit when declared or set by the user, else the document default when the user
	// chose one; a file with neither stays unknown (0) and is written unchanged.
	std::vector<double> exportUnitMetres;
	for (const LengthUnit fileUnit : exportFileUnits)
	{
		const LengthUnit known = fileUnit != LengthUnit::Unknown ? fileUnit : _defaultImportUnit;
		exportUnitMetres.push_back(known != LengthUnit::Unknown ? lengthUnitToMillimeters(known) * 0.001 : 0.0);
	}
	if (targetMetresPerUnit > 0.0 && copyScene->mRootNode)
	{
		// The unit the user chose: each exported file is scaled by (its metres per unit) / (the chosen metres per unit), which the writers
		// apply through the node matrices; the files whose unit is not known stay as they are.
		std::size_t unknownUnitFiles = 0;
		for (unsigned int i = 0; i < copyScene->mRootNode->mNumChildren && i < exportUnitMetres.size(); ++i)
		{
			if (!(exportUnitMetres[i] > 0.0))
			{
				++unknownUnitFiles;
				continue;
			}
			const double factor = exportUnitMetres[i] / targetMetresPerUnit;
			if (std::fabs(factor - 1.0) > 1e-12)
			{
				aiMatrix4x4 scaling;
				aiMatrix4x4::Scaling(aiVector3D(float(factor), float(factor), float(factor)), scaling);
				aiNode* child = copyScene->mRootNode->mChildren[i];
				child->mTransformation = scaling * child->mTransformation;
			}
			exportUnitMetres[i] = targetMetresPerUnit;
		}
		if (unknownUnitFiles > 0)
			qWarning().noquote() << QStringLiteral("[Export] %1 file(s) have no known unit and were written without conversion").arg(unknownUnitFiles);
	}

	if (exportSelectedOnly && copyScene->mNumMeshes == 0)
	{
		delete copyScene;
		QMessageBox::warning(this, tr("Nothing Selected"),
			tr("None of the selected items are exportable meshes."));
		return;
	}
	// ------------------------------------------------------------------------------

	// The autoOrient+autoScale correction is factored out inside buildExportScene()
	// via the importCorrection stored on each fileNode.

	// Collect punctual lights per exported file from their PARSED positions
	// and un-bake each file's importCorrection (the autoOrient/autoScale
	// transform applied at load).  The geometry exporter factors the exact
	// same per-fileNode correction out of the node tree, so lights stay
	// aligned with the geometry.  Using the per-file correction — instead of
	// ViewportWidget's global scene transform, which reflects only the LAST Assimp
	// load — also keeps MVF-restored sessions correct, where that global
	// transform is identity while the parsed light positions still carry the
	// baked-in correction.
	std::vector<GPULight> lights;
	QStringList lightNames;   // parallel to `lights`, so the exported lights keep their names
	{
		// Lights are written as root-level nodes of the exported scene. An imported light is un-baked with its own file's
		// correction, so it lines up with that file's geometry. The scene's own (user-added) lights are exported whatever file is
		// exported - they belong to the scene - with the correction of a reference file: the exported file, or the first loaded file
		// when the whole scene is exported (files with different corrections cannot all be matched by one).
		const auto addLights = [&](const GltfLightData& ld, const QString& correctionFile)
		{
			glm::mat4 inverseCorrection(1.0f);
			if (const SceneNode* fileNode = _sceneGraph->findFileNode(correctionFile))
			{
				if (!fileNode->importCorrection.IsIdentity())
					inverseCorrection = glm::inverse(
						SceneUtils::aiMatrixToGlm(fileNode->importCorrection));
			}

			const glm::vec3 invScale(
				glm::length(glm::vec3(inverseCorrection[0])),
				glm::length(glm::vec3(inverseCorrection[1])),
				glm::length(glm::vec3(inverseCorrection[2])));
			const float avgScale = (invScale.x + invScale.y + invScale.z) / 3.0f;

			for (const GltfLightEntry& entry : ld.lights)
			{
				GPULight light = entry.gpuLight;
				light.position = glm::vec3(
					inverseCorrection * glm::vec4(light.position, 1.0f));
				light.direction = glm::normalize(glm::vec3(
					inverseCorrection * glm::vec4(light.direction, 0.0f)));
				light.range *= avgScale;
				lights.push_back(light);
				lightNames << entry.name;
			}
		};

		// Only the exported file's lights - other loaded models' lights must not leak into the output.
		const QStringList filesWithLights = _sceneGraph->filesWithLights();
		QStringList lightFiles;
		if (selectedSourceFile.isEmpty())
			lightFiles = filesWithLights;
		else if (filesWithLights.contains(selectedSourceFile))
			lightFiles << selectedSourceFile;
		lightFiles.removeAll(SceneGraph::userLightsKey());
		for (const QString& file : lightFiles)
			addLights(_sceneGraph->lightDataForFile(file), file);

		const GltfLightData sceneLights = _sceneGraph->lightDataForFile(SceneGraph::userLightsKey());
		if (!sceneLights.isEmpty())
		{
			QString referenceFile = selectedSourceFile;
			if (referenceFile.isEmpty())
			{
				const QStringList loadedFiles = _sceneGraph->allSourceFiles();
				if (!loadedFiles.isEmpty())
					referenceFile = loadedFiles.first();
			}
			addLights(sceneLights, referenceFile);
		}
	}

	const QString exportFormatId = filterToFormatId.value(selectedFilter);
	// "OBJ without material file" writes no .mtl, so no textures are copied either.
	const bool formatSupportsTextures = (exportExt != "ply" && exportExt != "stl" && exportFormatId != QLatin1String("objnomtl"));
	AssImpMeshExporter::ExportSettings expSettings;
	expSettings.formatId = exportFormatId;
	expSettings.outputDirectory  = QFileInfo(fileName).absolutePath();
	expSettings.copyTextures     = formatSupportsTextures;
	expSettings.useRelativePaths = true;
	expSettings.deduplicateTextures = true;
	expSettings.verbose = true;
	expSettings.lights  = lights;
	expSettings.lightNames = lightNames;

	// Collect glTF cameras for all exported files.
	{
		const QStringList camFiles = _sceneGraph->filesWithGltfCameras();
		for (const QString& file : camFiles)
		{
			// Only include cameras from files that are part of this export.
			if (!selectedSourceFile.isEmpty() && file != selectedSourceFile)
				continue;
			const GltfCameraData camData = _sceneGraph->gltfCameraDataForFile(file);
			for (const GltfCameraEntry& cam : camData.cameras)
				expSettings.cameras.append(cam);
		}
	}

	// Note: user-captured views ("Capture View" in the Cameras tab) are
	// already included by the loop above - they're stored as regular
	// GltfCameraEntry data under SceneGraph's synthetic
	// capturedViewsSourceFileKey() bucket, which filesWithGltfCameras()
	// naturally picks up like any other file. See GltfCameraData.h.

	// Collect variant names so KHR_materials_variants is preserved on glTF export.
	{
		// Use variant data from the selected source file if known, else first available.
		QString variantFile = selectedSourceFile.isEmpty()
		                      ? (_sceneGraph->filesWithVariants().isEmpty()
		                         ? QString() : _sceneGraph->filesWithVariants().first())
		                      : selectedSourceFile;
		if (!variantFile.isEmpty())
		{
			GltfVariantData vd = _sceneGraph->variantDataForFile(variantFile);
			expSettings.variantNames = vd.variantNames;
			// Several sets, or variants that hide and show meshes (USD): the sets, what each has chosen and what the variants hide or show.
			if (!vd.sets.isEmpty())
			{
				expSettings.variantFile = variantFile;
				for (int s = 0; s < vd.sets.size(); ++s)
					expSettings.variantSets.append({ vd.sets[s].label, vd.sets[s].first, vd.sets[s].count, _sceneGraph->activeVariantInSet(variantFile, s) });
				expSettings.variantHiddenMeshes = vd.hiddenMeshes;
				expSettings.variantShownMeshes = vd.shownMeshes;
			}
		}
	}

	// Collect glTF animation data for Pointer-channel injection (KHR_animation_pointer).
	// Pointer channels (material texture-transform, node visibility) are stored in
	// GltfAnimationData but cannot be expressed as Assimp aiAnimation channels.
	// We pass them to GltfWriter via ExportSettings.
	{
		const QStringList animFiles = _sceneGraph->filesWithAnimations();
		for (const QString& file : animFiles)
		{
			if (!selectedSourceFile.isEmpty() && file != selectedSourceFile)
				continue;
			const GltfAnimationData animData = _sceneGraph->animationDataForFile(file);
			if (!animData.isEmpty() && (animData.hasPointerAnimations || animData.hasMorphAnimations))
				expSettings.animationDataList.append(animData);
		}

		// Remap pointer-animation targetMaterialIndex values to the actual indices used
		// in the exported aiScene.  The original material indices stored in
		// GltfAnimationChannel::targetMaterialIndex were assigned by the ORIGINAL glTF
		// loader and may not match the export-scene order (which depends on the DFS
		// traversal order of the scene graph).  Without this remap the injected
		// KHR_animation_pointer paths reference the wrong material on re-import.
		if (!animMatRemap.isEmpty())
		{
			for (GltfAnimationData& animData : expSettings.animationDataList)
			{
				for (GltfAnimationClip& clip : animData.clips)
				{
					for (GltfAnimationChannel& ch : clip.channels)
					{
						if (ch.targetPath != GltfAnimationTargetPath::Pointer)
							continue;
						if (ch.targetMaterialIndex < 0)
							continue;

						const QString remapKey =
							QString::number(ch.targetMaterialIndex)
							+ QLatin1Char('@')
							+ animData.sourceFile;
						const auto it = animMatRemap.constFind(remapKey);
						if (it != animMatRemap.constEnd())
						{
							const int newIdx = static_cast<int>(it.value());
							if (newIdx != ch.targetMaterialIndex)
							{
								qDebug() << "[EXPORT-ANIM-REMAP] sourceFile=" << animData.sourceFile
								         << "material" << ch.targetMaterialIndex << "->" << newIdx;
								ch.targetMaterialIndex = newIdx;
							}
						}
					}
				}
			}
		}
	}

	// Both "Export Whole Scene" and "Export Selected Meshes" use the same
	// hierarchy-aware path — copyScene/triMeshes were already built above with the
	// selection filter (if any) applied via the resolver, preserving node transforms
	// and tree structure for both modes.
	exportProfileTimer.restart();
	aiReturn res = aiReturn_FAILURE;
	QString ownWriterError;
	if (const IModelWriter* ownWriter = ExportFormatRegistry::ownWriterFor(exportFormatId))
	{
		// A format we write ourselves (glTF and GLB).
		ExportRequest request;
		request.scene = copyScene;
		request.meshes = &triMeshes;
		request.settings = &expSettings;
		request.outputPath = fileName;
		request.formatId = exportFormatId;
		request.metresPerSceneUnit = exportUnitMetres;
		request.worldTransform = exportUpRotation;
		request.upAxis = exportUpAxis;
		const ExportResult own = ownWriter->write(request);
		res = own.success ? aiReturn_SUCCESS : aiReturn_FAILURE;
		ownWriterError = own.message;
	}
	else
	{
		AssImpMeshExporter meshExporter(this);
		res = meshExporter.exportScene(copyScene, triMeshes, fileName.toStdString(), expSettings);
	}
	qDebug() << "Exporting scene result:" << res;
	qDebug().noquote() << QStringLiteral("[ExportProfile] exportScene total: %1 ms").arg(exportProfileTimer.elapsed());
	exportProfileTimer.restart();
	delete copyScene;
	qDebug().noquote() << QStringLiteral("[ExportProfile] delete export scene: %1 ms").arg(exportProfileTimer.elapsed());

	if (res == aiReturn_SUCCESS)
		QMessageBox::information(this, tr("Information"), tr("Exported %1").arg(QFileInfo(fileName).fileName()));
	else
		QMessageBox::critical(this, tr("Error"), ownWriterError.isEmpty() ? tr("Export failed!") : tr("Export failed: %1").arg(ownWriterError));
}


QString ModelViewer::declaredPartNumber() const
{
	if (!_restoredDrawingNumber.isEmpty())
		return _restoredDrawingNumber;
	if (!_viewportWidget)
		return QString();
	for (const SceneMesh* mesh : _viewportWidget->getMeshStore())
	{
		if (!mesh || !mesh->getNodeProperties())
			continue;
		const DeclaredPartNumber declared = NodeProperties::declaredPartNumber(*mesh->getNodeProperties());
		if (declared.valid())
			return declared.number;
	}
	return QString();
}

namespace
{

double printMillimetersPerWorldUnit(SceneMesh* mesh, SceneGraph* graph, const QJsonObject& viewerState)
{
	const ResolvedLengthUnit resolved = resolveEffectiveImportUnit(mesh, graph, viewerState);
	if (!resolved.wasExplicit)
		return 0.0;

	const SceneNode* file = graph ? graph->findFileNode(mesh->getSourceFile()) : nullptr;
	if (!file)
		return lengthUnitToMillimeters(resolved.unit);

	// Viewer coordinates already include the import correction. Remove its uniform scale
	// when translating a viewer distance back to the file's physical units.
	const glm::mat4 correction = SceneUtils::aiMatrixToGlm(file->importCorrection);
	const glm::vec3 x(correction[0]), y(correction[1]), z(correction[2]);
	const double scale = glm::length(x);
	if (!qIsFinite(scale) || scale <= 0.0 ||
		!qIsFinite(glm::length(y)) || !qIsFinite(glm::length(z)) ||
		qAbs(glm::length(y) - scale) > scale * 1e-5 || qAbs(glm::length(z) - scale) > scale * 1e-5 ||
		qAbs(glm::dot(x, y)) > scale * scale * 1e-5 || qAbs(glm::dot(x, z)) > scale * scale * 1e-5 ||
		qAbs(glm::dot(y, z)) > scale * scale * 1e-5)
		return 0.0;

	return lengthUnitToMillimeters(resolved.unit) / scale;
}

const auto kOpenSavedSheetKey = QStringLiteral("Export/openSavedSheet");

bool openSavedSheetByDefault()
{
	return QSettings().value(kOpenSavedSheetKey, false).toBool();
}

void handleSavedSheet(QWidget* parent, const QString& path, QLatin1String extension, bool open)
{
	QSettings().setValue(kOpenSavedSheetKey, open);
	if (!open)
		return;

	const QFileInfo file(path);
	if (file.suffix().compare(extension, Qt::CaseInsensitive) == 0 &&
		QDesktopServices::openUrl(QUrl::fromLocalFile(file.absoluteFilePath())))
		return;

	QMessageBox::warning(parent, QCoreApplication::translate("ModelViewer", "Open saved file"),
		QCoreApplication::translate("ModelViewer", "Saved %1, but it could not be opened automatically.").arg(file.fileName()));
}

} // namespace

void ModelViewer::printView(bool publish)
{
	if (!_viewportWidget || _viewportWidget->getMeshStore().empty())
		return;

	std::unique_ptr<QWidget> selectionPage;
	PrintDialog::PublishSteps publishSteps;
	QVector<GltfCameraEntry> cameras;
	QHash<int, ViewOverlayVisibility> overlayOverrides;
	if (publish)
	{
		cameras = _sceneGraph
			? _sceneGraph->gltfCameraDataForFile(capturedViewsSourceFileKey()).cameras : QVector<GltfCameraEntry>();
		if (cameras.isEmpty())
		{
			QMessageBox::information(this, tr("Publish Sheets"), tr("Capture a view in the Cameras panel first."));
			return;
		}

		selectionPage = std::make_unique<QWidget>();
		auto* selection = selectionPage.get();
		auto* layout = new QVBoxLayout(selection);
		auto* hint = new QLabel(tr("Check the saved views to publish. Drag them to set the sheet order."), selection);
		hint->setWordWrap(true);
		layout->addWidget(hint);
		auto* views = new QListWidget(selection);
		views->setDragDropMode(QAbstractItemView::InternalMove);
		for (int i = 0; i < cameras.size(); ++i)
		{
			auto* item = new QListWidgetItem(cameras.at(i).name, views);
			item->setFlags((item->flags() | Qt::ItemIsUserCheckable) & ~Qt::ItemIsDropEnabled);
			item->setData(Qt::UserRole, i);
			item->setCheckState(Qt::Unchecked);
		}
		auto* columns = new QHBoxLayout;
		columns->addWidget(views, 1);
		layout->addLayout(columns, 1);

		auto* overlayPanel = new QWidget(selection);
		auto* overlayLayout = new QVBoxLayout(overlayPanel);
		overlayLayout->setContentsMargins(0, 0, 0, 0);
		auto* overlayTitle = new QLabel(overlayPanel);
		overlayTitle->setTextFormat(Qt::PlainText);
		overlayTitle->setWordWrap(true);
		auto* checklist = new ViewOverlayChecklist(*this, overlayPanel);
		auto* resetOverlays = new QPushButton(overlayPanel);
		overlayLayout->addWidget(overlayTitle);
		overlayLayout->addWidget(checklist, 1);
		overlayLayout->addWidget(resetOverlays, 0, Qt::AlignLeft);
		columns->addWidget(overlayPanel, 1);

		const auto showViewOverlays = [&, overlayPanel, overlayTitle, checklist, resetOverlays](QListWidgetItem* item) {
			overlayPanel->setEnabled(item && checklist->hasOverlays());
			if (!item)
			{
				overlayTitle->setText(tr("Select a view to edit its overlays."));
				checklist->setVisibility(ViewOverlayVisibility{});
				return;
			}
			const int index = item->data(Qt::UserRole).toInt();
			const auto& camera = cameras.at(index);
			const auto existing = overlayOverrides.constFind(index);
			overlayTitle->setText(tr("Overlays for %1").arg(camera.name));
			checklist->setVisibility(existing != overlayOverrides.constEnd()
				? std::optional<ViewOverlayVisibility>(*existing) : camera.overlayVisibility);
			resetOverlays->setText(camera.overlayVisibility ? tr("Use Captured Visibility") : tr("Use Current Visibility"));
			resetOverlays->setEnabled(existing != overlayOverrides.constEnd());
		};
		connect(views, &QListWidget::currentItemChanged, selection, showViewOverlays);
		connect(checklist, &ViewOverlayChecklist::visibilityChanged, selection, [&, views, checklist, resetOverlays] {
			if (auto* item = views->currentItem())
			{
				const int index = item->data(Qt::UserRole).toInt();
				overlayOverrides.insert(index, checklist->visibility());
				item->setText(tr("%1 (custom visibility)").arg(cameras.at(index).name));
				resetOverlays->setEnabled(true);
			}
		});
		connect(resetOverlays, &QPushButton::clicked, selection, [&, views, showViewOverlays] {
			if (auto* item = views->currentItem())
			{
				const int index = item->data(Qt::UserRole).toInt();
				overlayOverrides.remove(index);
				item->setText(cameras.at(index).name);
				showViewOverlays(item);
			}
		});
		if (checklist->hasOverlays())
			views->setCurrentRow(0);
		else
			overlayPanel->hide();
		publishSteps.viewList = views;
		publishSteps.capture = [&, views] {
			QVector<Pdf3D::StaticSheet> sheets;
			QVector<int> selected;
			for (int row = 0; row < views->count(); ++row)
			{
				const auto* item = views->item(row);
				if (item->checkState() == Qt::Checked)
					selected.append(item->data(Qt::UserRole).toInt());
			}
			if (selected.isEmpty())
				return sheets;

			const auto previous = _viewportWidget->captureCurrentCameraEntry(QString());
			const QString cameraFile = _viewportWidget->activeGltfCameraFile();
			const int cameraIndex = _viewportWidget->activeGltfCameraIndex();
			const bool hadGltfCamera = _viewportWidget->isGltfCameraActive();
			QApplication::setOverrideCursor(Qt::WaitCursor);
			const auto restore = qScopeGuard([&] {
				_viewportWidget->activateCameraEntry(previous);
				if (hadGltfCamera)
				{
					_viewportWidget->activateGltfCamera(cameraFile, cameraIndex);
					if (previous.overlayVisibility)
						_sceneGraph->applyViewOverlayVisibility(*previous.overlayVisibility);
				}
				QApplication::restoreOverrideCursor();
			});
			// Bound the total size of the frozen page images for long sets of views.
			const int edge = qBound(256, static_cast<int>(std::sqrt(24000000.0 / selected.size())), 2200);
			for (const int index : selected)
			{
				auto camera = cameras.at(index);
				if (!camera.hasClipping)
				{
					camera.clipping = {};
					camera.hasClipping = true;
				}
				const auto overrideVisibility = overlayOverrides.constFind(index);
				if (overrideVisibility != overlayOverrides.constEnd())
					camera.overlayVisibility = *overrideVisibility;
				else if (!camera.overlayVisibility)
					camera.overlayVisibility = previous.overlayVisibility;
				_viewportWidget->activateCameraEntry(camera);
				QImage image = _viewportWidget->captureCleanRayTracedImage(/*whiteBackground=*/true);
				if (image.isNull())
					break;
				if (qMax(image.width(), image.height()) > edge)
					image = image.scaled(edge, edge, Qt::KeepAspectRatio, Qt::SmoothTransformation);
				if (image.isNull())
					break;
				sheets.append({camera.name, image, index});
			}
			if (sheets.size() != selected.size())
			{
				QMessageBox::warning(views->window(), tr("Publish Sheets"), tr("One of the saved views could not be captured."));
				sheets.clear();
			}
			return sheets;
		};
	}

	QString defaultTitle = _currentFile.isEmpty() ? QString() : QFileInfo(_currentFile).completeBaseName();
	if (defaultTitle.isEmpty() && _sceneGraph && _sceneGraph->root() && !_sceneGraph->root()->children.isEmpty())
		defaultTitle = QFileInfo(_sceneGraph->root()->children.first()->name).completeBaseName();

	const bool canRenderOffscreen = _viewportWidget->canCaptureSheetImage();
	const QSizeF orthographicSpan = publish ? QSizeF() : _viewportWidget->sheetOrthographicSpan();
	QJsonObject unitSettings;
	if (_defaultImportUnit != LengthUnit::Unknown)
		unitSettings.insert(QStringLiteral("defaultImportUnit"), lengthUnitToString(_defaultImportUnit));

	Pdf3D::PartSummaryBuilder partData;
	double mmPerWorldUnit = 0.0;
	bool consistentUnits = !orthographicSpan.isEmpty();
	for (const int id : _viewportWidget->currentVisibleObjectIds())
	{
		SceneMesh* mesh = _viewportWidget->getMeshByIndex(id);
		if (!mesh)
			continue;

		partData.addPart(mesh->declaredMaterialName(), mesh->declaredMassKg(), mesh->declaredMassGroup());
		if (consistentUnits)
		{
			const double next = printMillimetersPerWorldUnit(mesh, _sceneGraph, unitSettings);
			consistentUnits = next > 0.0 && qIsFinite(next) &&
				(mmPerWorldUnit == 0.0 || qAbs(next - mmPerWorldUnit) <= mmPerWorldUnit * 1e-5);
			mmPerWorldUnit = next;
		}
	}
	const Pdf3D::PartSummary parts = partData.summary();

	// A calibrated image must cover the entire camera span, including on HiDPI screens.
	QImage view;
	QSizeF orthographicSizeMm;
	if (consistentUnits && mmPerWorldUnit > 0.0)
	{
		QSize previewPixels = _viewportWidget->size();
		if (qMax(previewPixels.width(), previewPixels.height()) > 2048)
			previewPixels.scale(QSize(2048, 2048), Qt::KeepAspectRatio);
		view = _viewportWidget->captureSheetImage(previewPixels);
		if (!view.isNull())
			orthographicSizeMm = orthographicSpan * mmPerWorldUnit;
	}
	if (!publish && view.isNull())
		view = _viewportWidget->captureCleanRayTracedImage(/*whiteBackground=*/true);
	if (!publish && view.isNull())
	{
		QMessageBox::warning(this, tr("Print"), tr("The page could not be prepared for printing."));
		return;
	}
	const int partCount = parts.parts;
	QPrinter previewPrinter(QPrinter::HighResolution);
	previewPrinter.setOutputFormat(QPrinter::PdfFormat);
	if (publish)
	{
		const QString suggestedFolder = !_lastOpenedDir.isEmpty() && QDir(_lastOpenedDir).exists()
			? _lastOpenedDir : QDir::homePath();
		publishSteps.suggestedPath = QDir(suggestedFolder).absoluteFilePath(
			(defaultTitle.isEmpty() ? tr("Model") : defaultTitle) + QStringLiteral(".pdf"));
		publishSteps.views = selectionPage.release();
	}
	PrintDialog dialog(previewPrinter, view, parts, defaultTitle, declaredPartNumber(), orthographicSizeMm,
		openSavedSheetByDefault(), this, std::move(publishSteps));
	for (;;)
	{
		if (dialog.exec() != QDialog::Accepted)
			return;
		if (dialog.output() != PrintDialog::Output::Pdf3D)
			break;
		if (exportAs3DPdf(QString(), &dialog.sheets()))
		{
			dialog.rememberPublishedOutput();
			return;
		}
	}
	const auto& sheets = dialog.sheets();
	const QPageLayout layout = previewPrinter.pageLayout();
	const Pdf3D::Pdf3DOptions options = dialog.options(layout.orientation());
	const QSizeF modelSizeMm = dialog.modelSizeMm();
	bool usedViewportFallback = false;
	const auto outputImage = [&](const QPageLayout& paper, const Pdf3D::Pdf3DOptions& sheetOptions) {
		const QSize pixels = PrintPage::rasterSize(paper.paintRect(QPageLayout::Point).size(), dialog.imageDpi(),
			dialog.useTemplate(), sheetOptions, partCount, view.size(), modelSizeMm);
		if (pixels.isEmpty())
			return QImage();
		if (pixels == view.size())
			return view;
		if (pixels.width() <= view.width() && pixels.height() <= view.height())
			return view.scaled(pixels, Qt::KeepAspectRatio, Qt::SmoothTransformation);
		if (canRenderOffscreen && (modelSizeMm.isEmpty() || _viewportWidget->sheetOrthographicSpan() == orthographicSpan))
		{
			const QImage captured = _viewportWidget->captureSheetImage(pixels);
			if (!captured.isNull())
				return captured;
		}
		usedViewportFallback = true;
		return view;
	};

	if (dialog.output() != PrintDialog::Output::Printer)
	{
		const QString suggestedName = defaultTitle.isEmpty() ? tr("Model") : defaultTitle;
		const bool svg = dialog.output() == PrintDialog::Output::Svg;
		const QString caption = svg ? tr("Save as SVG") : tr("Save as PDF");
		if (publish && svg)
		{
			QString error;
			QApplication::setOverrideCursor(Qt::WaitCursor);
			const QString folder = PrintPage::saveSvgSheets(dialog.outputPath(), layout, dialog.useTemplate(), options, partCount, sheets, &error);
			QApplication::restoreOverrideCursor();
			if (folder.isEmpty())
			{
				QMessageBox::warning(this, caption, error);
				return;
			}
			dialog.rememberPublishedOutput();
			MainWindow::showStatusMessage(tr("Saved SVG sheets to %1").arg(QDir::toNativeSeparators(folder)), 6000);
			const bool open = dialog.openAfterSaving();
			QSettings().setValue(kOpenSavedSheetKey, open);
			if (open && !QDesktopServices::openUrl(QUrl::fromLocalFile(folder)))
				QMessageBox::warning(this, caption, tr("The sheets were saved to %1, but the folder could not be opened.").arg(folder));
			return;
		}
		QString path = dialog.outputPath();
		if (!publish)
		{
			QFileDialog saveDialog(this, caption, QString(), svg ? tr("SVG files (*.svg)") : tr("PDF files (*.pdf)"));
			saveDialog.setAcceptMode(QFileDialog::AcceptSave);
			saveDialog.setDefaultSuffix(svg ? QStringLiteral("svg") : QStringLiteral("pdf"));
			saveDialog.selectFile(suggestedName);
			if (saveDialog.exec() != QDialog::Accepted || saveDialog.selectedFiles().isEmpty())
				return;
			path = saveDialog.selectedFiles().first();
		}

		QString error;
		const auto format = svg ? PrintPage::FileFormat::Svg : PrintPage::FileFormat::Pdf;
		QApplication::setOverrideCursor(Qt::WaitCursor);
		const bool saved = publish
			? PrintPage::saveSheets(path, layout, dialog.useTemplate(), options, partCount, sheets, &error)
			: PrintPage::saveFile(path, format, layout, dialog.useTemplate(), options, partCount,
				outputImage(layout, options), &error, modelSizeMm);
		QApplication::restoreOverrideCursor();
		if (!saved)
		{
			QMessageBox::warning(this, caption, error);
			return;
		}
		if (publish)
			dialog.rememberPublishedOutput();
		const QString status = svg ? tr("Saved SVG") : tr("Saved PDF");
		MainWindow::showStatusMessage(usedViewportFallback ? tr("%1 using viewport resolution").arg(status) : status, 4000);
		handleSavedSheet(this, path, svg ? QLatin1String("svg") : QLatin1String("pdf"), dialog.openAfterSaving());
		return;
	}

	QPrinter printer(QPrinter::HighResolution);
	if (!printer.isValid() || printer.outputFormat() != QPrinter::NativeFormat)
	{
		QMessageBox::warning(this, tr("Print"), tr("No printer is available. Use Save as PDF to create a copy."));
		return;
	}
	printer.setDocName(options.title.isEmpty() ? defaultTitle : options.title);
	printer.setPageSize(layout.pageSize());
	printer.setPageOrientation(layout.orientation());
	printer.setPageMargins(layout.margins(), layout.units());

	QPrintDialog printDialog(&printer, this);
	printDialog.setWindowTitle(tr("Print"));
	if (publish)
	{
		printDialog.setMinMax(1, static_cast<int>(sheets.size()));
		printDialog.setOption(QAbstractPrintDialog::PrintPageRange);
	}
	if (printDialog.exec() != QDialog::Accepted)
		return;

#ifdef Q_OS_WIN
	// Use Qt's glyph-outline fallback for native Windows printing. Sending glyph IDs
	// through GDI can produce the wrong characters when the driver resolves the font.
	if (printer.outputFormat() == QPrinter::NativeFormat)
		printer.setFontEmbeddingEnabled(false);
#endif

	QApplication::setOverrideCursor(Qt::WaitCursor);
	const QPageLayout printerLayout = printer.pageLayout();
	const Pdf3D::Pdf3DOptions printerOptions = dialog.options(printerLayout.orientation());
	if (publish)
	{
		const bool ranged = printer.printRange() == QPrinter::PageRange;
		const int first = ranged ? qMax(1, printer.fromPage()) : 1;
		const int last = ranged ? printer.toPage() : 0;
		const bool printed = PrintPage::paintSheets(printer, printer.resolution(), dialog.useTemplate(),
			printerOptions, partCount, sheets, first, last);
		QApplication::restoreOverrideCursor();
		if (printed)
		{
			dialog.rememberPublishedOutput();
			MainWindow::showStatusMessage(tr("Sent to the printer"), 4000);
		}
		else
			QMessageBox::warning(this, tr("Print"), tr("The sheets could not be printed."));
		return;
	}
	const QImage image = outputImage(printerLayout, printerOptions);
	if (image.isNull())
	{
		QApplication::restoreOverrideCursor();
		QMessageBox::warning(this, tr("Print"), modelSizeMm.isEmpty() ? tr("The page could not be prepared for printing.")
			: tr("The current view does not fit the printer's paper at the selected scale."));
		return;
	}
	QPainter painter(&printer);
	const bool drawn = PrintPage::paint(painter, printerLayout.paintRect(QPageLayout::Point).size(),
		printer.resolution(), dialog.useTemplate(), printerOptions, partCount, image, modelSizeMm);
	if (!drawn && painter.isActive())
		printer.abort();
	const bool finished = painter.isActive() && painter.end();
	QApplication::restoreOverrideCursor();
	if (!drawn || !finished)
	{
		QMessageBox::warning(this, tr("Print"), tr("The page could not be printed."));
		return;
	}
	MainWindow::showStatusMessage(usedViewportFallback ? tr("Sent to the printer using viewport resolution")
		: tr("Sent to the printer"), 4000);
}

bool ModelViewer::exportAs3DPdf(const QString& presetFileName, const QVector<Pdf3D::StaticSheet>* companionSheets)
{
	if (!_sceneGraph || !_sceneGraph->root() || !_viewportWidget)
		return false;

	// The u3d library needs its four run-time modules next to the executable; a missing one would crash it.
	QStringList missingModules;
	if (!Pdf3D::U3dWriter::modulesAvailable(&missingModules))
	{
		QMessageBox::critical(this, tr("Save as 3D PDF"),
			tr("The 3D PDF export modules are missing next to the application:\n%1\n\nReinstall the application or rebuild it.")
				.arg(missingModules.join(QStringLiteral("\n"))));
		return false;
	}

	// The export scene is built next: the views the document can offer (scene states, exploded views, ...) are described in terms
	// of its parts, and the options dialog lists them all so the user can pick.
	QApplication::setOverrideCursor(Qt::WaitCursor);

	// Visible parts only (the owner's export policy): a mesh is exported only when the viewer displays it.
	auto resolver = [this](const QUuid& uuid) -> SceneMesh* {
		SceneMesh* mesh = _viewportWidget->getMeshByUuid(uuid);
		return (mesh && _viewportWidget->isMeshShown(uuid)) ? mesh : nullptr;
	};
	QHash<QUuid, QString> meshNodeNames;   // mesh uuid -> export node name, for the per-scene-state visibility
	aiScene* exportScene = SceneGraphExporter::buildExportScene(_sceneGraph, resolver, false, QStringList(), nullptr, nullptr, &meshNodeNames);
	if (!exportScene)
	{
		QApplication::restoreOverrideCursor();
		QMessageBox::critical(this, tr("Save as 3D PDF"), tr("Failed to build the export scene."));
		return false;
	}

	// buildExportScene() factors each file's import correction (auto orient / auto scale) out of the scene; put it back so the
	// model is in the space the viewer shows it in. The export scene's root children are the file nodes, in order.
	QVector<QMatrix4x4> corrections;
	QStringList sourceNames;
	for (const SceneNode* fileNode : _sceneGraph->root()->children)
	{
		const aiMatrix4x4& c = fileNode->importCorrection;
		corrections.append(QMatrix4x4(c.a1, c.a2, c.a3, c.a4, c.b1, c.b2, c.b3, c.b4, c.c1, c.c2, c.c3, c.c4, c.d1, c.d2, c.d3, c.d4));
		sourceNames << fileNode->name;
	}

	Pdf3DExportDialog::GeometrySummary geometry;
	for (unsigned int i = 0; i < exportScene->mNumMeshes; ++i)
	{
		if (exportScene->mMeshes[i]->mPrimitiveTypes & (aiPrimitiveType_LINE | aiPrimitiveType_POINT))
		{
			geometry.omitsWireGeometry = true;
			break;
		}
	}
	for (unsigned int i = 0; i < exportScene->mNumMaterials && !geometry.omitsTextures; ++i)
	{
		const aiMaterial* material = exportScene->mMaterials[i];
		for (int type = aiTextureType_DIFFUSE; material && type <= AI_TEXTURE_TYPE_MAX; ++type)
		{
			if (material->GetTextureCount(static_cast<aiTextureType>(type)) > 0)
			{
				geometry.omitsTextures = true;
				break;
			}
		}
	}
	Pdf3D::U3dScene u3dScene = Pdf3D::SceneToU3d::build(exportScene, corrections);
	delete exportScene;
	if (u3dScene.isEmpty())
	{
		QApplication::restoreOverrideCursor();
		QMessageBox::warning(this, tr("Save as 3D PDF"), geometry.omitsWireGeometry
			? tr("The visible model contains only lines or points. 3D PDF export requires triangle meshes.")
			: tr("There is no visible geometry to export."));
		return false;
	}

	geometry.meshInstances = u3dScene.nodes.size();
	geometry.meshResources = u3dScene.meshes.size();
	for (const Pdf3D::U3dMesh& mesh : u3dScene.meshes)
		geometry.triangles += mesh.indices.size() / 3;

	// Measurements and annotations are captured for the view they were made from. The options
	// dialog lists them and the ticked ones are written into the 3D model as nodes of their own.
	const QVector<OverlayGraphic> overlayGraphics = _viewportWidget->captureOverlayGraphics();
	QVector<Pdf3DExportDialog::OverlayItem> overlayItems;
	for (const OverlayGraphic& graphic : overlayGraphics)
		overlayItems.append({ graphic.annotation ? tr("Annotations") : tr("Measurements"), graphic.name, graphic.visibleInViewer });

	// The animations of the model (a PDF plays one): the Animations panel's clips with node transforms.
	const QVector<ViewportWidget::ExportableAnimation> animations = _viewportWidget->exportableAnimations();
	QVector<Pdf3DExportDialog::AnimationItem> animationItems;
	for (const ViewportWidget::ExportableAnimation& animation : animations)
		animationItems.append({ animation.name, animation.durationSeconds });

	// ---- the views the document can offer ----------------------------------------------------------------------------------
	struct ViewEntry
	{
		Pdf3DExportDialog::ViewItem item;
		bool                        standard = false;   // a standard view (named only: the exporter builds it)
		Pdf3D::CameraViewSpec       spec;               // otherwise
		int                         savedViewIndex = -1;
		std::optional<ViewOverlayVisibility> overlayVisibility;
	};
	QVector<ViewEntry> entries;
	bool anySplit = false;     // a saved view with several clipping planes was listed once per plane
	bool anyBox = false;       // a saved view uses the box clip, which a PDF cannot show

	for (const QString& name : Pdf3D::standardViewNames())
	{
		ViewEntry entry;
		entry.standard = true;
		entry.item.group = tr("Standard views");
		entry.item.name = name;
		entries.append(entry);
	}

	// Saved camera views (Cameras panel, cameras of the model files) and scene states become named PDF views. Cameras are in the
	// space of their file; the viewer-space correction put back above maps them into the exported scene.
	const auto specFromEntry = [](const GltfCameraEntry& cam, const QString& name, const QMatrix4x4& toScene, bool* boxClip) {
		Pdf3D::CameraViewSpec spec;
		spec.name = name;
		spec.eye = toScene.map(cam.worldPosition);
		spec.direction = toScene.mapVector(cam.worldDirection);
		spec.up = toScene.mapVector(cam.worldUp);
		spec.orthographic = (cam.type == GltfCameraType::Orthographic);
		spec.fovDegrees = qRadiansToDegrees(cam.fovYRadians);
		spec.orthoRange = (cam.capturedViewRange >= 0.0f) ? cam.capturedViewRange : std::max(cam.xMag, cam.yMag) * 2.0f;
		if (boxClip)
			*boxClip = false;

		// A captured section view (Clipping Planes) becomes the view's PDF cross section. A PDF has no box clip.
		if (cam.hasClipping && cam.clipping.isActive())
		{
			if (cam.clipping.boxEnabled)
			{
				if (boxClip)
					*boxClip = true;
			}
			else
			{
				for (const ClippingState::Plane& plane : cam.clipping.planes)
				{
					Pdf3D::SectionPlane section;
					section.axis = plane.axis;
					section.position = plane.position;
					section.keepPositive = plane.keepPositive;
					spec.sections.append(section);
				}
			}
		}
		return spec;
	};

	// Adds a view to the list. Acrobat shows ONE section per view (verified), so a view with several planes is listed once per plane
	// ("<name> (plane 1 of 2)", ...); the user ticks the ones to export.
	const auto addView = [&entries, &anySplit, &anyBox](const QString& group, const Pdf3D::CameraViewSpec& spec, bool boxClip, int savedViewIndex = -1,
		const std::optional<ViewOverlayVisibility>& overlayVisibility = std::nullopt) {
		if (spec.sections.size() > 1)
		{
			anySplit = true;
			for (int k = 0; k < spec.sections.size(); ++k)
			{
				ViewEntry entry;
				entry.item.group = group;
				entry.spec = spec;
				entry.overlayVisibility = overlayVisibility;
				entry.spec.sections = { spec.sections[k] };
				entry.spec.name = tr("%1 (plane %2 of %3)").arg(spec.name).arg(k + 1).arg(spec.sections.size());
				entry.item.name = entry.spec.name;
				entry.item.note = tr("One plane from a multi-plane section");
				entry.item.warning = true;
				entries.append(entry);
			}
			return;
		}
		ViewEntry entry;
		entry.item.group = group;
		entry.item.name = spec.name;
		entry.spec = spec;
		entry.savedViewIndex = boxClip ? -1 : savedViewIndex;
		entry.overlayVisibility = overlayVisibility;
		if (!spec.sections.isEmpty())
			entry.item.note = tr("with section");
		if (spec.renderMode != "Solid")
		{
			const QString mode = spec.renderMode == "HiddenWireframe" ? tr("hollow mesh") : spec.renderMode == "SolidWireframe" ? tr("shaded with mesh edges")
				: spec.renderMode == "Wireframe" ? tr("wireframe") : tr("shaded with edges");
			entry.item.note = entry.item.note.isEmpty() ? mode : entry.item.note + QStringLiteral(", ") + mode;
		}
		if (boxClip)
		{
			anyBox = true;
			entry.item.note = tr("Box clipping is omitted from the interactive view.");
			entry.item.warning = true;
		}
		entries.append(entry);
	};

	const QVector<SceneNode*> fileNodes = QVector<SceneNode*>(_sceneGraph->root()->children.begin(), _sceneGraph->root()->children.end());
	for (int i = 0; i < fileNodes.size() && i < corrections.size(); ++i)
	{
		const GltfCameraData data = _sceneGraph->gltfCameraDataForFile(fileNodes[i]->sourceFile);
		for (const GltfCameraEntry& cam : data.cameras)
		{
			bool box = false;
			const Pdf3D::CameraViewSpec spec = specFromEntry(cam, cam.name, corrections[i], &box);
			addView(tr("Cameras in the model files"), spec, box);
		}
	}
	const auto savedCameras = _sceneGraph->gltfCameraDataForFile(capturedViewsSourceFileKey()).cameras;
	for (int index = 0; index < savedCameras.size(); ++index)
	{
		const auto& cam = savedCameras.at(index);
		bool box = false;
		const Pdf3D::CameraViewSpec spec = specFromEntry(cam, cam.name, QMatrix4x4(), &box);
		addView(tr("Saved camera views"), spec, box, index, cam.overlayVisibility);
	}

	// Scene states: the camera plus the visibility of every exported part (a part the state does not list is hidden).
	QHash<QString, QUuid> uuidByNodeName;
	for (auto it = meshNodeNames.constBegin(); it != meshNodeNames.constEnd(); ++it)
		uuidByNodeName.insert(it.value(), it.key());
	for (const SceneState& state : _sceneGraph->sceneStates())
	{
		bool box = false;
		Pdf3D::CameraViewSpec spec = specFromEntry(state.camera, tr("State: %1").arg(state.name), QMatrix4x4(), &box);
		// the display mode the state was saved with becomes the view's render mode
		switch (static_cast<DisplayMode>(state.displayMode))
		{
		case DisplayMode::HOLLOW_MESH:       spec.renderMode = "HiddenWireframe"; break;   // mesh edges, hidden lines removed
		case DisplayMode::MESH_EDGES:        spec.renderMode = "SolidWireframe"; break;    // shaded with the mesh edges
		case DisplayMode::WIREFRAME:         spec.renderMode = "Wireframe"; break;
		case DisplayMode::SHADED_WITH_EDGES: spec.renderMode = "SolidOutline"; break;     // shaded with outline edges
		case DisplayMode::SHADED:
		default:                             spec.renderMode = "Solid"; break;
		}
		for (const Pdf3D::U3dNode& node : u3dScene.nodes)
		{
			const QUuid uuid = uuidByNodeName.value(node.displayName);
			spec.nodes.append({node.name, uuid.isNull() ? true : state.visibleMeshUuids.contains(uuid)});
		}
		addView(tr("Scene states"), spec, box, -1, state.camera.overlayVisibility);
	}

	// Exploded views: the export always holds the assembled model (explosion offsets and manual placement are viewport state, not
	// part of the scene graph). Every stored exploded view of the Exploded View panel becomes a view with per-part transforms
	// ("Exploded: <name>"), plus one "Assembled" view with explicit assembled transforms, all from the current camera. The poses are
	// evaluated without changing the viewport (ExplodedViewPanel::computePresetPoses()).
	if (ExplodedViewPanel* explodedPanel = _viewportWidget->getExplodedViewPanel())
	{
		const QVector<ExplodedViewPanel::PresetPose> poses = explodedPanel->computePresetPoses();
		if (!poses.isEmpty())
		{
			const GltfCameraEntry currentCamera = _viewportWidget->captureCurrentCameraEntry(QString());
			Pdf3D::CameraViewSpec assembled = specFromEntry(currentCamera, tr("Assembled"), QMatrix4x4(), nullptr);
			assembled.sections.clear();   // the camera snapshot carries the current clipping; an assembled/exploded view has none
			for (const Pdf3D::U3dNode& node : u3dScene.nodes)
				assembled.nodes.append({node.name, true, true, node.world});
			addView(tr("Exploded views"), assembled, false);

			for (const ExplodedViewPanel::PresetPose& pose : poses)
			{
				Pdf3D::CameraViewSpec exploded = specFromEntry(currentCamera, tr("Exploded: %1").arg(pose.name), QMatrix4x4(), nullptr);
				exploded.sections.clear();
				for (const Pdf3D::U3dNode& node : u3dScene.nodes)
				{
					const QUuid uuid = uuidByNodeName.value(node.displayName);
					const QMatrix4x4 explosion = uuid.isNull() ? QMatrix4x4() : pose.matrices.value(uuid);
					exploded.nodes.append({node.name, true, true, explosion * node.world});
				}
				addView(tr("Exploded views"), exploded, false);
			}
		}
	}

	QStringList info;
	if (anySplit)
		info << tr("A PDF view can show one section plane only, so a saved view with several clipping planes is listed once per plane.");
	if (anyBox)
		info << tr("The box clip has no equivalent in a PDF: those views are exported without a section.");

	QVector<Pdf3DExportDialog::ViewItem> items;
	for (const ViewEntry& entry : std::as_const(entries))
		items.append(entry.item);

	// ---- options dialog and file name ----------------------------------------------------------------------------------------
	QApplication::restoreOverrideCursor();
	// Title block fields, the parts list option and the views; the title defaults to the first file's name.
	QString defaultTitle;
	if (!_sceneGraph->root()->children.isEmpty())
		defaultTitle = QFileInfo(_sceneGraph->root()->children.first()->name).completeBaseName();
	const bool hasCapturedVisibility = std::any_of(entries.cbegin(), entries.cend(),
		[](const ViewEntry& entry) { return entry.overlayVisibility.has_value(); });
	Pdf3DExportDialog optionsDialog(defaultTitle, items, info.join(QLatin1Char(' ')), overlayItems, animationItems, geometry,
		openSavedSheetByDefault(), companionSheets ? static_cast<int>(companionSheets->size()) : 0, hasCapturedVisibility, this);
	QString suggestedName = QFileInfo(_currentFile).completeBaseName();
	if (suggestedName.isEmpty())
		suggestedName = defaultTitle.isEmpty() ? tr("Model") : defaultTitle;
	const QString suggestedFolder = !_lastOpenedDir.isEmpty() && QDir(_lastOpenedDir).exists()
		? _lastOpenedDir : QDir::homePath();
	optionsDialog.setSuggestedOutputPath(presetFileName.isEmpty()
		? QDir(suggestedFolder).absoluteFilePath(suggestedName + QStringLiteral(".pdf"))
		: presetFileName);
	optionsDialog.setDeclaredDrawingNumber(declaredPartNumber());   // the model's own part number, when its format has one
	{
		// What each exported part declares about its mass and material (the viewer's meshes carry what the source file declared),
		// so the sheet can show {material} and {mass}; the export node of a mesh is named like its mesh node.
		QHash<QString, QVector<int>> nodesByExportName;
		for (int i = 0; i < u3dScene.nodes.size(); ++i)
			if (!u3dScene.nodes[i].overlay)
				nodesByExportName[u3dScene.nodes[i].displayName].append(i);
		for (auto it = meshNodeNames.constBegin(); it != meshNodeNames.constEnd(); ++it)
		{
			const SceneMesh* mesh = _viewportWidget->getMeshByUuid(it.key());
			if (!mesh || (!mesh->hasDeclaredMass() && !mesh->hasDeclaredMaterial()))
				continue;
			for (int index : nodesByExportName.value(it.value()))
			{
				Pdf3D::U3dNode& node = u3dScene.nodes[index];
				if (mesh->hasDeclaredMass())
				{
					node.declaredMassKg = mesh->declaredMassKg();
					node.declaredMassGroup = mesh->declaredMassGroup();
				}
				if (mesh->hasDeclaredMaterial())
					node.declaredMaterial = mesh->declaredMaterialName();
			}
		}
		const Pdf3D::PartSummary summary = Pdf3D::summarisePartData(u3dScene);
		// what the sheet preview shows for {parts}, {subtitle}, {material} and {mass}
		optionsDialog.setSheetSample(summary.parts, sourceNames.join(QStringLiteral(", ")), summary.material, summary.mass);
	}
	QImage currentPoster;
	const auto captureCurrentPoster = [&]() -> QImage {
		if (currentPoster.isNull())
			currentPoster = _viewportWidget->captureCleanRayTracedImage();
		return currentPoster;
	};
	optionsDialog.setCoverPreviewProvider([&, this](int index) -> QImage {
		const int openingSavedView = index >= 0 && index < entries.size() ? entries.at(index).savedViewIndex : -1;
		if (openingSavedView < 0)
			return captureCurrentPoster();

		if (companionSheets)
		{
			for (const auto& sheet : *companionSheets)
			{
				if (sheet.savedViewIndex == openingSavedView && !sheet.image.isNull())
					return sheet.image;
			}
		}

		QApplication::setOverrideCursor(Qt::WaitCursor);
		const auto restoreCursor = qScopeGuard([] { QApplication::restoreOverrideCursor(); });
		const QImage poster = [&] {
			const auto previous = _viewportWidget->captureCurrentCameraEntry(QString());
			const QString cameraFile = _viewportWidget->activeGltfCameraFile();
			const int cameraIndex = _viewportWidget->activeGltfCameraIndex();
			const auto restore = qScopeGuard([&] {
				_viewportWidget->activateCameraEntry(previous);
				if (cameraIndex >= 0)
				{
					_viewportWidget->activateGltfCamera(cameraFile, cameraIndex);
					if (previous.overlayVisibility)
						_sceneGraph->applyViewOverlayVisibility(*previous.overlayVisibility);
				}
			});
			auto camera = savedCameras.at(openingSavedView);
			if (!camera.hasClipping)
			{
				camera.clipping = {};
				camera.hasClipping = true;
			}
			_viewportWidget->activateCameraEntry(camera);
			return _viewportWidget->captureCleanRayTracedImage(/*whiteBackground=*/true);
		}();
		return poster.isNull() ? captureCurrentPoster() : poster;
	});
	if (optionsDialog.exec() != QDialog::Accepted)
		return false;
	const QString fileName = optionsDialog.outputPath();
	Pdf3D::Pdf3DOptions options;
	optionsDialog.applyTo(options);
	options.openingView = optionsDialog.openingViewIndex();
	if (companionSheets)
		options.companionSheets = *companionSheets;

	if (options.title.isEmpty())
		options.title = QFileInfo(fileName).completeBaseName();

	QApplication::setOverrideCursor(Qt::WaitCursor);

	options.subtitle = sourceNames.join(QStringLiteral(", "));

	QVector<int> overlayItemIds(overlayGraphics.size(), -1);
	// Ticked measurements and annotations become nodes of the 3D model. The ribbon width of a line is a fixed fraction of the model's
	// size, so lines read at the same weight whatever the units.
	{
		const QVector<bool> overlaySelection = optionsDialog.overlaySelection();
		QVector3D lo, hi;
		const float diagonal = u3dScene.computeBounds(&lo, &hi) ? (hi - lo).length() : 1.0f;
		const float lineWidth = std::max(diagonal * 0.0015f, 1.0e-6f);

		// the part nodes of each export node name, so an item can name the parts it is attached to
		QHash<QString, QStringList> partNodesByExportName;
		for (const Pdf3D::U3dNode& node : u3dScene.nodes)
		{
			if (!node.overlay)
				partNodesByExportName[node.displayName].append(node.name);
		}
		for (int i = 0; i < overlayGraphics.size() && i < overlaySelection.size(); ++i)
		{
			if (!overlaySelection[i])
				continue;
			Pdf3D::OverlayGraphicData data;
			for (const QUuid& meshUuid : overlayGraphics[i].meshUuids)
			{
				for (const QString& partNode : partNodesByExportName.value(meshNodeNames.value(meshUuid)))
				{
					if (!data.followsNodes.contains(partNode))
						data.followsNodes.append(partNode);
				}
			}
			data.name = overlayGraphics[i].name;
			data.folder = overlayGraphics[i].annotation ? QStringLiteral("Annotations") : QStringLiteral("Measurements");
			data.viewDirection = overlayGraphics[i].viewDirection;
			data.lines = overlayGraphics[i].lines;
			data.triangles = overlayGraphics[i].triangles;
			const int itemId = u3dScene.overlayItems;
			if (Pdf3D::OverlayToU3d::append(u3dScene, data, lineWidth) > 0)
				overlayItemIds[i] = itemId;
		}
	}

	// The chosen animation: sampled from the clip (nothing is applied to the viewport) and written as key frames for the parts that move.
	// Acrobat applies a key frame BEFORE the node's own transform, so a part that follows the pose rest*delta(t) gets the key
	// rest^-1 * delta(t) * rest (see U3dScene.h).
	const int animationIndex = optionsDialog.selectedAnimation();
	QString animationNote;   // what became of the chosen animation, when it did not make it into the PDF
	Logger::instance().info(QStringLiteral("[3DPDF] animations offered: %1, chosen index: %2").arg(animations.size()).arg(animationIndex),
		QStringLiteral("Export"));
	if (animationIndex >= 0 && animationIndex < animations.size())
	{
		ViewportWidget::AnimationPoses poses;
		if (!_viewportWidget->sampleAnimationPoses(animations[animationIndex].sourceFile, animations[animationIndex].clipIndex, &poses))
			animationNote = tr("The animation \"%1\" could not be evaluated, so the PDF has no animation.").arg(animations[animationIndex].name);
		else
		{
			Logger::instance().info(QStringLiteral("[3DPDF] animation '%1': %2 samples, %3 meshes with poses")
				.arg(animations[animationIndex].name).arg(poses.times.size()).arg(poses.worldDeltas.size()), QStringLiteral("Export"));
			QHash<QString, QStringList> partNodesByExportName;
			for (const Pdf3D::U3dNode& node : u3dScene.nodes)
			{
				if (!node.overlay)
					partNodesByExportName[node.displayName].append(node.name);
			}
			QHash<QString, const Pdf3D::U3dNode*> partByName;
			for (const Pdf3D::U3dNode& node : u3dScene.nodes)
				partByName.insert(node.name, &node);

			u3dScene.animation.name = animations[animationIndex].name;
			for (auto it = poses.worldDeltas.cbegin(); it != poses.worldDeltas.cend(); ++it)
			{
				const QVector<QMatrix4x4>& deltas = it.value();
				if (deltas.size() != poses.times.size())
					continue;
				bool moves = false;
				for (const QMatrix4x4& d : deltas)
					moves = moves || !d.isIdentity();
				if (!moves)
					continue;
				for (const QString& partName : partNodesByExportName.value(meshNodeNames.value(it.key())))
				{
					const Pdf3D::U3dNode* part = partByName.value(partName);
					bool invertible = false;
					const QMatrix4x4 worldInverse = part ? part->world.inverted(&invertible) : QMatrix4x4();
					if (!part || !invertible)
						continue;
					Pdf3D::U3dMotionTrack track;
					track.node = partName;
					track.times = poses.times;
					for (const QMatrix4x4& d : deltas)
						track.keys.append(worldInverse * d * part->world);   // the key, in the part's own frame
					u3dScene.animation.tracks.append(track);
				}
			}
			Logger::instance().info(QStringLiteral("[3DPDF] animation '%1': %2 tracks written").arg(animations[animationIndex].name)
				.arg(u3dScene.animation.tracks.size()), QStringLiteral("Export"));
			if (u3dScene.animation.tracks.isEmpty())
				animationNote = tr("The animation \"%1\" does not move any part that is in the export (hidden parts are not exported), so the PDF has no animation.")
					.arg(animations[animationIndex].name);
			options.animationPlayback = (optionsDialog.playbackIndex() == 1) ? Pdf3D::AnimationPlayback::BackAndForth
				: (optionsDialog.playbackIndex() == 2) ? Pdf3D::AnimationPlayback::Once : Pdf3D::AnimationPlayback::Loop;
			options.animationAutoStart = optionsDialog.animationAutoStart();
		}
	}

	const QVector<bool> selection = optionsDialog.viewSelection();
	const QVector<bool> viewOverlays = optionsDialog.viewOverlaySelection();
	for (int i = 0; i < entries.size() && i < selection.size(); ++i)
	{
		const bool showOverlays = viewOverlays.value(i, true);
		if (entries[i].standard)
		{
			if (!selection[i])
				options.excludedStandardViews.insert(entries[i].item.name);
			else if (!showOverlays)
				options.standardViewsWithoutOverlays.insert(entries[i].item.name);
		}
		else if (selection[i])
		{
			Pdf3D::CameraViewSpec spec = entries[i].spec;
			spec.showOverlays = showOverlays;
			const auto& visibility = entries[i].overlayVisibility;
			if (showOverlays && visibility && optionsDialog.useCapturedOverlayVisibility())
			{
				auto& visibleItems = spec.visibleOverlayItems.emplace();
				for (int overlay = 0; overlay < overlayGraphics.size(); ++overlay)
				{
					const auto& graphic = overlayGraphics[overlay];
					const auto& visibleIds = graphic.annotation ? visibility->annotations : visibility->measurements;
					if (overlayItemIds[overlay] >= 0 && visibleIds.contains(graphic.id))
						visibleItems.insert(overlayItemIds[overlay]);
				}
			}
			options.extraViews.append(spec);
		}
	}
	// The scene is exported in file space; the viewer's camera mode follows the file's up axis (STEP opens Z Up), so the
	// standard views (Front/Top/...) use the same convention as the viewport.
	options.upAxis = _viewportWidget->isCameraUpAxisZUp() ? Pdf3D::UpAxis::Z : Pdf3D::UpAxis::Y;
	options.poster = optionsDialog.coverPreview();

	QApplication::restoreOverrideCursor();
	const Pdf3D::Pdf3DResult result = Pdf3D::exportWithProgress(this, u3dScene, options, fileName);
	if (result.canceled)
	{
		MainWindow::showStatusMessage(tr("3D PDF export canceled"), 3000);
		return false;
	}

	if (result.ok)
	{
		const QString message = tr("Saved %1").arg(QFileInfo(fileName).fileName());
		const bool open = optionsDialog.openAfterSaving();
		if (open && animationNote.isEmpty())
			MainWindow::showStatusMessage(message, 4000);
		else
			QMessageBox::information(this, tr("Save as 3D PDF"),
				animationNote.isEmpty() ? message : message + QStringLiteral("\n\n") + animationNote);
		handleSavedSheet(this, fileName, QLatin1String("pdf"), open);
	}
	else
		QMessageBox::critical(this, tr("Save as 3D PDF"), tr("Saving the 3D PDF failed:\n%1").arg(result.error));
	return result.ok;
}


bool ModelViewer::loadFile(const QString& fileName)
{
	_lastOpenedDir = QFileInfo(fileName).path(); // store path for next time

	if (isSupportedResultFile(fileName))
	{
		// A simulation result: read off-thread and shown as a coloured surface (see openSimulationResultFile()),
		// so this returns as soon as the read has started. A document that File > Open just created for this file
		// is closed again if the read fails; a Shift+recent import into a document with content is not.
		// Only a document that is still brand new (nothing displayed, nothing edited, not modified, no load already
		// running) may be closed again on a failed read or left unmodified after a successful one; an import into
		// a document with unsaved changes must never touch its state.
		if (!_simulationLoadInFlight)
			_closeOnSimulationLoadFailure = _simulationSessions.empty() && _viewportWidget->getMeshStore().empty()
				&& !_documentModified && _undoStack && _undoStack->count() == 0;
		if (!openSimulationResultFile(fileName))
		{
			_closeOnSimulationLoadFailure = false;
			return false;
		}
		return true;
	}

	QString errMsg;
	bool success = false;
	const QString suffix = QFileInfo(fileName).suffix().toLower();
	const bool isNativeSession = (suffix == "mvf");
	if (isNativeSession)
	{
		// An .mvf is a whole session, not content to add: loading it clears every mesh and every plot / simulation
		// session on the document it is loaded into, with no unsaved-changes prompt. So it is only ever loaded into an
		// EMPTY document (the fresh one MainWindow::loadFile() creates for File > Open); anywhere else - Shift+click on
		// a recent file ("import into active document"), or any future caller - it opens as its own document instead.
		// "Has content" is more than meshes: a document whose meshes were all deleted can still hold unsaved changes, an
		// undo history, measurements or plot / simulation sessions, and the load below clears all of it (including the
		// undo stack). The same freshness test the simulation-result path above uses.
		const bool hasContent = (_viewportWidget && !_viewportWidget->getMeshStore().empty()) || _documentModified
			|| (_undoStack && _undoStack->count() > 0) || !_simulationSessions.empty() || !_plot3DSessions.isEmpty();
		// Backstop: the document openFile() creates is fresh by construction, but if it ever were not, redirecting again
		// would recurse forever - so while a redirect is in flight, load into the document in hand.
		static bool redirectingToNewDocument = false;
		if (hasContent && !redirectingToNewDocument)
		{
			redirectingToNewDocument = true;
			const bool opened = MainWindow::mainWindow()->openFile(fileName); // nothing is loaded into THIS document
			redirectingToNewDocument = false;
			return opened;
		}
		// Load native ModelViewer session file
		success = loadFromFile(fileName);
	}
	else
	{
		UVMethod method;
		QSettings settings(QCoreApplication::organizationName(), QCoreApplication::applicationName());
		bool remember = settings.value("RememberUVMethod", false).toBool();
		if (remember)
		{
			int value = settings.value("UVMethod", static_cast<int>(UVMethod::None)).toInt();
			method = static_cast<UVMethod>(value);
		}
		else
			method = askUserForUVMethod(this).method;

		_progressiveLoadingEnabled = settings.value("checkProgressiveLoading", true).toBool();
		_animateProgressiveFitEnabled = settings.value("checkAnimateProgressiveFit", true).toBool();
		success = _viewportWidget->loadAssImpModel(fileName, method, errMsg, _progressiveLoadingEnabled);
	}

	ImportDiagnostics::checkpoint("viewer.load-returned", -1, success ? 1 : 0, 0);
	if (success && !_viewportWidget->getMeshStore().empty())
	{
		if (!isNativeSession)
		{
			updateDisplayList();
			ImportDiagnostics::checkpoint("viewer.post-load-display-list-end");
			markNonUndoDocumentModified();
			ImportDiagnostics::checkpoint("viewer.post-load-modified-end");
		}

		treeWidgetModel->scrollToTop();

		MainWindow::showStatusMessage(tr("File loaded"), 2000);

		return success;
	}
	else
	{
		if (errMsg == "Model loading cancelled by user.")
		{
			return false;
		}

		QApplication::restoreOverrideCursor();
		QMessageBox::critical(this, tr("Error"), QString(tr("Failed to load model %1")).arg(fileName) + "\n" + errMsg);
		QApplication::setOverrideCursor(Qt::WaitCursor);

		return false;
	}


	return false;
}

namespace
{
// Files a saved scene state embedded in the IMGS chunk (a custom skybox folder, a floor texture), written back out for the viewer
// to load by path. Kept for the life of the process; the same state is restored from the same files more than once per load.
struct EmbeddedStateFiles
{
	QMutex mutex;
	QTemporaryDir dir;
	QHash<QString, QString> pathBySignature;
};

EmbeddedStateFiles& embeddedStateFiles()
{
	static EmbeddedStateFiles files;
	return files;
}

QByteArray embeddedBufferViewBytes(const Mvf::Document& document, const QByteArray& imageChunk, int bufferViewIndex)
{
	if (bufferViewIndex < 0 || bufferViewIndex >= document.bufferViews.size())
		return QByteArray();
	const QJsonObject bufferView = document.bufferViews[bufferViewIndex].toObject();
	if (bufferView[QStringLiteral("buffer")].toInt(-1) != 1)
		return QByteArray();
	const qint64 offset = static_cast<qint64>(bufferView[QStringLiteral("byteOffset")].toDouble(0));
	const qint64 length = static_cast<qint64>(bufferView[QStringLiteral("byteLength")].toDouble(0));
	if (offset < 0 || length <= 0 || offset + length > imageChunk.size())
		return QByteArray();
	return QByteArray(imageChunk.constData() + offset, static_cast<int>(length));
}

// A file name read from the session is data, not a path: only its last component is used, never a separator or "..".
QString safeEmbeddedFileName(const QString& name)
{
	const QString leaf = QFileInfo(name).fileName();
	if (leaf.isEmpty() || leaf == QLatin1String(".") || leaf == QLatin1String(".."))
		return QString();
	return leaf;
}

// Restores a scene state's custom skybox folder and floor texture from the embedded copies when the original path is no longer
// there. A path that still exists is kept, so a texture edited on disk is still the one shown.
void restoreEmbeddedSceneStateFiles(const QJsonObject& stateObj, const Mvf::Document& document, const QByteArray& imageChunk, SceneState& st)
{
	EmbeddedStateFiles& store = embeddedStateFiles();

	const QJsonObject floorObj = stateObj[QStringLiteral("floorTextureEmbedded")].toObject();
	if (!floorObj.isEmpty() && (st.floorTexturePath.isEmpty() || !QFileInfo::exists(st.floorTexturePath)))
	{
		const int bufferView = floorObj[QStringLiteral("bufferView")].toInt(-1);
		const QString name = safeEmbeddedFileName(floorObj[QStringLiteral("name")].toString());
		const QString signature = QStringLiteral("floor|%1").arg(bufferView);
		QMutexLocker lock(&store.mutex);
		if (store.pathBySignature.contains(signature))
			st.floorTexturePath = store.pathBySignature.value(signature);
		else if (!name.isEmpty() && store.dir.isValid())
		{
			const QByteArray bytes = embeddedBufferViewBytes(document, imageChunk, bufferView);
			const QString folder = store.dir.filePath(QStringLiteral("floor_%1").arg(bufferView));
			QDir().mkpath(folder);
			const QString path = QDir(folder).filePath(name);
			QFile out(path);
			if (!bytes.isEmpty() && out.open(QIODevice::WriteOnly) && out.write(bytes) == bytes.size())
			{
				out.close();
				store.pathBySignature.insert(signature, path);
				st.floorTexturePath = path;
			}
		}
	}

	const QJsonObject skyObj = stateObj[QStringLiteral("skyBoxEmbedded")].toObject();
	const QJsonArray skyFiles = skyObj[QStringLiteral("files")].toArray();
	if (!skyFiles.isEmpty() && (st.skyBoxFolderPath.isEmpty() || !QDir(st.skyBoxFolderPath).exists()))
	{
		QString signature = QStringLiteral("sky");
		for (const QJsonValue& fileVal : skyFiles)
			signature += QLatin1Char('|') + QString::number(fileVal.toObject()[QStringLiteral("bufferView")].toInt(-1));
		QMutexLocker lock(&store.mutex);
		if (store.pathBySignature.contains(signature))
			st.skyBoxFolderPath = store.pathBySignature.value(signature);
		else if (store.dir.isValid())
		{
			const QString folder = store.dir.filePath(QStringLiteral("sky_%1").arg(store.pathBySignature.size()));
			QDir().mkpath(folder);
			bool wroteAny = false;
			for (const QJsonValue& fileVal : skyFiles)
			{
				const QJsonObject fileObj = fileVal.toObject();
				const QString name = safeEmbeddedFileName(fileObj[QStringLiteral("name")].toString());
				const QByteArray bytes = embeddedBufferViewBytes(document, imageChunk, fileObj[QStringLiteral("bufferView")].toInt(-1));
				if (name.isEmpty() || bytes.isEmpty())
					continue;
				QFile out(QDir(folder).filePath(name));
				if (out.open(QIODevice::WriteOnly) && out.write(bytes) == bytes.size())
					wroteAny = true;
			}
			if (wroteAny)
			{
				store.pathBySignature.insert(signature, folder);
				st.skyBoxFolderPath = folder;
			}
		}
	}
}
} // namespace

bool ModelViewer::loadFromFile(const QString& fileName)
{
	// no view-state checks while an MVF loads (the state is restored in steps): the baseline is taken once it is complete
	struct LoadingScope
	{
		bool& flag;
		explicit LoadingScope(bool& f) : flag(f) { flag = true; }
		~LoadingScope() { flag = false; }
	} loadingScope(_documentLoading);

	rememberFileOnDisk(fileName);   // the file as it is when this document reads it
	// -- Show progress bar (no cancel button for MVF) ------------------
	QString displayFileName = QFileInfo(fileName).fileName();
	MainWindow::showStatusMessage(tr("Reading file: ") + displayFileName);
	MainWindow::showProgressBar(false);
	MainWindow::setProgressValue(0);

	// Ensure the GL context / shader is ready before the worker starts.
	_viewportWidget->makeCurrent();
	if (!_viewportWidget->getShader())
	{
		_viewportWidget->update();
		QApplication::processEvents(QEventLoop::ExcludeUserInputEvents);
		_viewportWidget->makeCurrent();
	}
	if (!_viewportWidget->getShader())
	{
		MainWindow::hideProgressBar();
		return false;
	}

	// ---------------------------------------------------------------
	// Single worker thread mirrors the AssImp pattern:
	//   • File I/O, JSON parse, vertex assembly run on the worker.
	//   • Each mesh's GL upload is dispatched to the main thread via
	//     BlockingQueuedConnection, so the main event loop stays
	//     fully alive between uploads — exactly like
	//     AssImpModelLoader::meshBatchReady → onMeshBatchReady.
	// ---------------------------------------------------------------
	struct LoadResult
	{
		Mvf::Document document;
		std::vector<GPULight> lights;
		QVector<GltfVariantData> variantDataByFile;
		QHash<QString, int> activeVariantByFile;
		QHash<QString, QHash<int, int>> activeVariantsBySetByFile; // variant sets (V2a)
		QVector<GltfAnimationData> animationDataByFile;
		QHash<QString, int> activeAnimationByFile;
		QVector<GltfCameraData> cameraDataByFile;
		QVector<PendingSimulationRestore> simulationRestores;
		QVector<PendingPlot3DRestore> plot3DRestores;
		QUuid plot3DActiveMesh;
		QJsonArray    explodedViews;
		QString       activeExplodedViewId;
		int           activeExplodedViewStepIndex = -1;
		QString       activeGltfCameraFile;
		int           activeGltfCameraIndex = -1;
		QJsonObject   viewerState;
		QVector<Measurement> measurements;
		QVector<Annotation> annotations;
		QVector<SelectionSet> selectionSets;
		QVector<SceneState> sceneStates;
		bool          ok       = false;
		bool          badMagic = false;
	};

	LoadResult result;
	QEventLoop waitLoop;
	QThread    workerThread;
	PhaseLog mvfProfile(QStringLiteral("MVF load"));
	// Phase 3 splits the time of its loop between the GL upload of the meshes and the display list updates (progressive mode).
	double uploadMs = 0.0, displayListMs = 0.0;
	int displayListCalls = 0;

	auto* worker = new QObject();
	worker->moveToThread(&workerThread);

	connect(&workerThread, &QThread::started, worker,
		[&result, &fileName, &waitLoop, this, &displayFileName, &mvfProfile, &uploadMs, &displayListMs, &displayListCalls,
		 progressiveMode = _progressiveLoadingEnabled]()
	{
		// --- Phase 1: File I/O ----------------------------------------
		QFile file(fileName);
		if (!file.open(QIODevice::ReadOnly))
		{
			waitLoop.quit();
			return;
		}
		QDataStream in(&file);

		quint32 magic = 0;
		in >> magic;
		if (in.status() != QDataStream::Ok)       { waitLoop.quit(); return; }
		if (magic != Mvf::Magic)                   { result.badMagic = true; waitLoop.quit(); return; }

		file.seek(0);
		in.device()->seek(0);

		Mvf::Header header;
		if (!Mvf::readHeader(in, header) || !Mvf::isSupportedHeader(header))
		{
			waitLoop.quit();
			return;
		}

		QByteArray jsonPayload, geomChunk, imgChunk;
		while (in.status() == QDataStream::Ok && !in.atEnd())
		{
			Mvf::ChunkHeader chunkHeader;
			if (!Mvf::readChunkHeader(in, chunkHeader))
				break;
			const QByteArray chunkPayload = Mvf::readChunkPayload(in, chunkHeader);
			switch (chunkHeader.type)
			{
			case Mvf::ChunkType::Json:     jsonPayload = chunkPayload; break;
			case Mvf::ChunkType::Geometry: geomChunk   = chunkPayload; break;
			case Mvf::ChunkType::Images:   imgChunk    = chunkPayload; break;
			default: break;
			}
		}
		if (jsonPayload.isEmpty()) { waitLoop.quit(); return; }

		mvfProfile.mark(QStringLiteral("phase 1: read the chunks from disk"));
		// --- Phase 2: JSON parse + vertex/material assembly (CPU) ------
		QMetaObject::invokeMethod(_viewportWidget, [&displayFileName]() {
			MainWindow::showStatusMessage(
				QObject::tr("Preparing meshes: ") + displayFileName);
			MainWindow::setProgressValue(10);
		}, Qt::BlockingQueuedConnection);

		result.document = Mvf::fromJsonBytes(jsonPayload);
		mvfProfile.mark(QStringLiteral("phase 2: JSON parse (Mvf::fromJsonBytes)"));
		const QJsonObject session = result.document.mvfSession;

		auto jsonArrayToVec3 = [](const QJsonArray& arr, const QVector3D& fallback = QVector3D()) {
			if (arr.size() < 3)
				return fallback;
			return QVector3D(
				static_cast<float>(arr[0].toDouble()),
				static_cast<float>(arr[1].toDouble()),
				static_cast<float>(arr[2].toDouble()));
		};

		auto jsonArrayToGlmVec3 = [&](const QJsonArray& arr, const glm::vec3& fallback = glm::vec3(0.0f)) {
			const QVector3D vec = jsonArrayToVec3(
				arr, QVector3D(fallback.x, fallback.y, fallback.z));
			return glm::vec3(vec.x(), vec.y(), vec.z());
		};

		for (const QJsonValue& lightValue : session[QStringLiteral("lights")].toArray())
		{
			const QJsonObject lightObj = lightValue.toObject();
			GPULight light{};
			light.type = lightObj[QStringLiteral("type")].toInt(static_cast<int>(LightType::Point));
			light.range = static_cast<float>(lightObj[QStringLiteral("range")].toDouble(0.0));
			light.intensity = static_cast<float>(lightObj[QStringLiteral("intensity")].toDouble(1.0));
			light.direction = jsonArrayToGlmVec3(lightObj[QStringLiteral("direction")].toArray());
			light.color = jsonArrayToGlmVec3(lightObj[QStringLiteral("color")].toArray(), glm::vec3(1.0f));
			light.position = jsonArrayToGlmVec3(lightObj[QStringLiteral("position")].toArray());
			light.innerConeCos = static_cast<float>(lightObj[QStringLiteral("innerConeCos")].toDouble(0.0));
			light.outerConeCos = static_cast<float>(lightObj[QStringLiteral("outerConeCos")].toDouble(0.0));
			result.lights.push_back(light);
		}

		for (const QJsonValue& fileValue : session[QStringLiteral("variantFiles")].toArray())
		{
			const QJsonObject fileObj = fileValue.toObject();
			const QString sourceFile = fileObj[QStringLiteral("sourceFile")].toString();
			if (sourceFile.isEmpty())
				continue;

			GltfVariantData variantData;
			variantData.sourceFile = sourceFile;

			for (const QJsonValue& nameValue : fileObj[QStringLiteral("variantNames")].toArray())
				variantData.variantNames.append(nameValue.toString());

			for (const QJsonValue& mappingValue : fileObj[QStringLiteral("meshVariantMappings")].toArray())
			{
				const QJsonObject mappingObj = mappingValue.toObject();
				const int sceneIndex = mappingObj[QStringLiteral("sceneIndex")].toInt(-1);
				if (sceneIndex < 0)
					continue;

				QVector<GltfVariantMapping> mappings;
				for (const QJsonValue& variantMappingValue : mappingObj[QStringLiteral("variantMappings")].toArray())
				{
					const QJsonObject variantMappingObj = variantMappingValue.toObject();
					GltfVariantMapping mapping;
					mapping.materialIndex = variantMappingObj[QStringLiteral("materialIndex")].toInt(-1);
					for (const QJsonValue& variantIndexValue : variantMappingObj[QStringLiteral("variantIndices")].toArray())
						mapping.variantIndices.append(variantIndexValue.toInt(-1));
					mappings.append(mapping);
				}
				variantData.meshVariantMappings.insert(sceneIndex, mappings);
			}

			for (const QJsonValue& setValue : fileObj[QStringLiteral("variantSets")].toArray())
			{
				const QJsonObject setObj = setValue.toObject();
				variantData.sets.append({ setObj[QStringLiteral("label")].toString(), setObj[QStringLiteral("first")].toInt(), setObj[QStringLiteral("count")].toInt() });
			}
			const auto readMeshLists = [&fileObj](const QString& key, QHash<int, QVector<int>>& into) {
				for (const QJsonValue& entryValue : fileObj[key].toArray())
				{
					const QJsonObject entry = entryValue.toObject();
					const int variant = entry[QStringLiteral("variant")].toInt(-1);
					if (variant < 0)
						continue;
					QVector<int> meshes;
					for (const QJsonValue& meshValue : entry[QStringLiteral("meshes")].toArray())
						meshes.append(meshValue.toInt(-1));
					into.insert(variant, meshes);
				}
			};
			readMeshLists(QStringLiteral("hiddenMeshes"), variantData.hiddenMeshes);
			readMeshLists(QStringLiteral("shownMeshes"), variantData.shownMeshes);
			QHash<int, int> activeBySet;
			const QJsonObject activeBySetObj = fileObj[QStringLiteral("activeVariantsBySet")].toObject();
			for (auto it = activeBySetObj.constBegin(); it != activeBySetObj.constEnd(); ++it)
				activeBySet.insert(it.key().toInt(), it.value().toInt(-1));
			if (!activeBySet.isEmpty())
				result.activeVariantsBySetByFile.insert(sourceFile, activeBySet);

			result.variantDataByFile.append(variantData);
			result.activeVariantByFile.insert(
				sourceFile,
				fileObj[QStringLiteral("activeVariant")].toInt(-1));
		}

		for (const QJsonValue& fileValue : session[QStringLiteral("cameraFiles")].toArray())
		{
			const QJsonObject fileObj = fileValue.toObject();
			const QString sourceFile = fileObj[QStringLiteral("sourceFile")].toString();
			if (sourceFile.isEmpty())
				continue;

			GltfCameraData cameraData;
			cameraData.sourceFile = sourceFile;
			const QString cameraSourceSuffix = QFileInfo(sourceFile).suffix().toLower();
			const bool isDirectGltfCameraSource =
				(cameraSourceSuffix == QLatin1String("gltf") || cameraSourceSuffix == QLatin1String("glb"));

			for (const QJsonValue& cameraValue : fileObj[QStringLiteral("cameras")].toArray())
			{
				const QJsonObject cameraObj = cameraValue.toObject();
				GltfCameraEntry camera;
				camera.name = cameraObj[QStringLiteral("name")].toString();
				camera.nodeName = cameraObj[QStringLiteral("nodeName")].toString();
				camera.nodeIndex = cameraObj[QStringLiteral("nodeIndex")].toInt(-1);
				camera.hasAiChildPath = cameraObj[QStringLiteral("hasAiChildPath")].toBool(false);
				for (const QJsonValue& pathValue : cameraObj[QStringLiteral("aiChildPath")].toArray())
					camera.aiChildPath.append(pathValue.toInt(-1));
				camera.type = cameraObj[QStringLiteral("type")].toString() == QLatin1String("orthographic")
					? GltfCameraType::Orthographic
					: GltfCameraType::Perspective;
				camera.fovYRadians = static_cast<float>(cameraObj[QStringLiteral("fovYRadians")].toDouble(camera.fovYRadians));
				camera.zNear = static_cast<float>(cameraObj[QStringLiteral("zNear")].toDouble(camera.zNear));
				camera.zFar = static_cast<float>(cameraObj[QStringLiteral("zFar")].toDouble(camera.zFar));
				camera.xMag = static_cast<float>(cameraObj[QStringLiteral("xMag")].toDouble(camera.xMag));
				camera.yMag = static_cast<float>(cameraObj[QStringLiteral("yMag")].toDouble(camera.yMag));
				camera.worldPosition = jsonArrayToVec3(cameraObj[QStringLiteral("worldPosition")].toArray());
				camera.worldDirection = jsonArrayToVec3(
					cameraObj[QStringLiteral("worldDirection")].toArray(), QVector3D(0.0f, 0.0f, -1.0f));
				camera.worldUp = jsonArrayToVec3(
					cameraObj[QStringLiteral("worldUp")].toArray(), QVector3D(0.0f, 1.0f, 0.0f));
				camera.needsModelTransformCompensation =
					cameraObj[QStringLiteral("needsModelTransformCompensation")].toBool(false);
				if (isDirectGltfCameraSource)
					camera.needsModelTransformCompensation = false;
				camera.capturedViewRange = static_cast<float>(
					cameraObj[QStringLiteral("capturedViewRange")].toDouble(-1.0));
				if (cameraObj.contains(QStringLiteral("clipping")))
				{
					camera.hasClipping = true;
					camera.clipping = clippingStateFromJson(cameraObj[QStringLiteral("clipping")].toObject());
				}
				camera.overlayVisibility = viewOverlayVisibilityFromJson(cameraObj.value(QStringLiteral("overlayVisibility")));

				// needsNewNode isn't itself persisted - every camera in the
				// captured-views bucket is synthetic by construction (no
				// authored glTF node backs it), so re-derive the flag from
				// which bucket it's loading into rather than needing a new
				// JSON field. Without this, a captured view would still
				// export after an MVF round-trip, but as an orphaned camera
				// definition unwired to any node (writeGltfCameras() would
				// try - and fail - to name-match it like an authored one).
				camera.needsNewNode = (sourceFile == capturedViewsSourceFileKey());

				cameraData.cameras.append(camera);
			}

			result.cameraDataByFile.append(cameraData);
		}

		result.activeGltfCameraFile = session[QStringLiteral("activeGltfCameraFile")].toString();
		result.activeGltfCameraIndex = session[QStringLiteral("activeGltfCameraIndex")].toInt(-1);
		result.explodedViews = session[QStringLiteral("explodedViews")].toArray();
		result.activeExplodedViewId = session[QStringLiteral("activeExplodedViewId")].toString();
		result.activeExplodedViewStepIndex = session[QStringLiteral("activeExplodedViewStepIndex")].toInt(-1);
		result.viewerState = session[QStringLiteral("viewerState")].toObject();

		auto jsonArrayToVec3Measurement = [](const QJsonArray& arr) {
			if (arr.size() < 3)
				return QVector3D();
			return QVector3D(static_cast<float>(arr[0].toDouble()),
			                  static_cast<float>(arr[1].toDouble()),
			                  static_cast<float>(arr[2].toDouble()));
		};
		const QJsonArray measurementsArr = session[QStringLiteral("measurements")].toArray();
		result.measurements.reserve(measurementsArr.size());
		for (const QJsonValue& measurementVal : measurementsArr)
		{
			const QJsonObject measurementObj = measurementVal.toObject();

			Measurement m;
			m.id = QUuid(measurementObj[QStringLiteral("id")].toString());
			m.name = measurementObj[QStringLiteral("name")].toString();
			m.type = static_cast<MeasurementType>(measurementObj[QStringLiteral("type")].toInt(
				static_cast<int>(MeasurementType::Point)));
			m.visible = measurementObj[QStringLiteral("visible")].toBool(true);
			m.offsetReferenceDir = jsonArrayToVec3Measurement(measurementObj[QStringLiteral("offsetReferenceDir")].toArray());
			m.offsetDistance = static_cast<float>(measurementObj[QStringLiteral("offsetDistance")].toDouble());
			m.offsetVector = jsonArrayToVec3Measurement(measurementObj[QStringLiteral("offsetVector")].toArray());
			m.reflexAngle = measurementObj[QStringLiteral("reflexAngle")].toBool(false);
			m.orientation = static_cast<LabelOrientation>(measurementObj[QStringLiteral("labelOrientation")].toInt(
				static_cast<int>(LabelOrientation::FaceCamera)));  // sessions from before the setting looked screen-facing
			if (measurementObj[QStringLiteral("origin")].toString() == QLatin1String("recorded"))
			{
				m.origin = MeasurementOrigin::Recorded;
				m.recordedValue = measurementObj[QStringLiteral("recordedValue")].toDouble();
				m.recordedUnit = measurementObj[QStringLiteral("recordedUnit")].toString();
				m.recordedPrecision = qBound(0, measurementObj[QStringLiteral("recordedPrecision")].toInt(2), 8);
				m.recordedSource = measurementObj[QStringLiteral("recordedSource")].toString();
				const int kind = measurementObj[QStringLiteral("recordedKind")].toInt(0);
				m.recordedKind = (kind >= 0 && kind <= static_cast<int>(RecordedKind::Angle)) ? static_cast<RecordedKind>(kind) : RecordedKind::Distance;
				m.recordedTextInside = measurementObj[QStringLiteral("recordedTextInside")].toBool(false);
				m.recordedDrawing = RecordedPmi::drawingFromJson(measurementObj[QStringLiteral("drawing")].toObject());
			}

			const QJsonArray anchorsArr = measurementObj[QStringLiteral("anchors")].toArray();
			m.anchors.reserve(anchorsArr.size());
			for (const QJsonValue& anchorVal : anchorsArr)
			{
				const QJsonObject anchorObj = anchorVal.toObject();

				MeasurementAnchorRef ref;
				ref.meshUuid = QUuid(anchorObj[QStringLiteral("meshUuid")].toString());
				ref.triangleIndex = anchorObj[QStringLiteral("triangleIndex")].toInt(-1);
				ref.barycentric = jsonArrayToVec3Measurement(anchorObj[QStringLiteral("barycentric")].toArray());
				ref.snappedVertexIndex = anchorObj[QStringLiteral("snappedVertexIndex")].toInt(-1);
				ref.edgeIndex = anchorObj[QStringLiteral("edgeIndex")].toInt(-1);
				m.anchors.append(ref);
			}

			if (!m.id.isNull() && !m.anchors.isEmpty())
				result.measurements.append(m);
		}

		const QJsonArray annotationsArr = session[QStringLiteral("annotations")].toArray();
		result.annotations.reserve(annotationsArr.size());
		for (const QJsonValue& annotationVal : annotationsArr)
		{
			const QJsonObject annotationObj = annotationVal.toObject();

			Annotation a;
			a.id = QUuid(annotationObj[QStringLiteral("id")].toString());
			a.text = annotationObj[QStringLiteral("text")].toString();
			a.visible = annotationObj[QStringLiteral("visible")].toBool(true);
			a.offsetReferenceDir = jsonArrayToVec3Measurement(annotationObj[QStringLiteral("offsetReferenceDir")].toArray());
			a.leaderOffset = jsonArrayToVec3Measurement(annotationObj[QStringLiteral("leaderOffset")].toArray());
			a.orientation = static_cast<LabelOrientation>(annotationObj[QStringLiteral("labelOrientation")].toInt(
				static_cast<int>(LabelOrientation::FaceCamera)));  // sessions from before the setting looked screen-facing
			a.recordedKind = annotationObj[QStringLiteral("recordedKind")].toString();
			a.recordedSource = annotationObj[QStringLiteral("recordedSource")].toString();
			a.recordedDrawing = RecordedPmi::drawingFromJson(annotationObj[QStringLiteral("drawing")].toObject());

			const QJsonObject anchorObj = annotationObj[QStringLiteral("anchor")].toObject();
			a.anchor.meshUuid = QUuid(anchorObj[QStringLiteral("meshUuid")].toString());
			a.anchor.triangleIndex = anchorObj[QStringLiteral("triangleIndex")].toInt(-1);
			a.anchor.barycentric = jsonArrayToVec3Measurement(anchorObj[QStringLiteral("barycentric")].toArray());
			a.anchor.snappedVertexIndex = anchorObj[QStringLiteral("snappedVertexIndex")].toInt(-1);
			a.anchor.edgeIndex = anchorObj[QStringLiteral("edgeIndex")].toInt(-1);

			if (!a.id.isNull() && a.anchor.isValid())
				result.annotations.append(a);
		}

		const QJsonArray selectionSetsArr = session[QStringLiteral("selectionSets")].toArray();
		result.selectionSets.reserve(selectionSetsArr.size());
		for (const QJsonValue& setVal : selectionSetsArr)
		{
			const QJsonObject setObj = setVal.toObject();

			SelectionSet s;
			s.id = QUuid(setObj[QStringLiteral("id")].toString());
			s.name = setObj[QStringLiteral("name")].toString();
			for (const QJsonValue& uv : setObj[QStringLiteral("meshUuids")].toArray())
				s.meshUuids.insert(QUuid(uv.toString()));

			if (!s.id.isNull())
				result.selectionSets.append(s);
		}

		const QJsonArray sceneStatesArr = session[QStringLiteral("sceneStates")].toArray();
		result.sceneStates.reserve(sceneStatesArr.size());
		for (const QJsonValue& stateVal : sceneStatesArr)
		{
			const QJsonObject stateObj = stateVal.toObject();

			SceneState st;
			st.id = QUuid(stateObj[QStringLiteral("id")].toString());
			st.name = stateObj[QStringLiteral("name")].toString();

			const QJsonObject cameraObj = stateObj[QStringLiteral("camera")].toObject();
			GltfCameraEntry& cam = st.camera;
			cam.name = cameraObj[QStringLiteral("name")].toString();
			cam.type = cameraObj[QStringLiteral("type")].toString() == QLatin1String("orthographic")
				? GltfCameraType::Orthographic
				: GltfCameraType::Perspective;
			cam.fovYRadians = static_cast<float>(cameraObj[QStringLiteral("fovYRadians")].toDouble(cam.fovYRadians));
			cam.zNear = static_cast<float>(cameraObj[QStringLiteral("zNear")].toDouble(cam.zNear));
			cam.zFar = static_cast<float>(cameraObj[QStringLiteral("zFar")].toDouble(cam.zFar));
			cam.xMag = static_cast<float>(cameraObj[QStringLiteral("xMag")].toDouble(cam.xMag));
			cam.yMag = static_cast<float>(cameraObj[QStringLiteral("yMag")].toDouble(cam.yMag));
			cam.worldPosition = jsonArrayToVec3(cameraObj[QStringLiteral("worldPosition")].toArray());
			cam.worldDirection = jsonArrayToVec3(
				cameraObj[QStringLiteral("worldDirection")].toArray(), QVector3D(0.0f, 0.0f, -1.0f));
			cam.worldUp = jsonArrayToVec3(
				cameraObj[QStringLiteral("worldUp")].toArray(), QVector3D(0.0f, 1.0f, 0.0f));
			cam.needsModelTransformCompensation = false; // always false for a live-captured snapshot - see captureCurrentCameraEntry()
			cam.needsNewNode = true; // synthetic, same as any captured view - see GltfCameraData.h
			cam.capturedViewRange = static_cast<float>(
				cameraObj[QStringLiteral("capturedViewRange")].toDouble(-1.0));
			if (cameraObj.contains(QStringLiteral("clipping")))
			{
				cam.hasClipping = true;
				cam.clipping = clippingStateFromJson(cameraObj[QStringLiteral("clipping")].toObject());
			}
			cam.overlayVisibility = viewOverlayVisibilityFromJson(cameraObj.value(QStringLiteral("overlayVisibility")));

			for (const QJsonValue& uv : stateObj[QStringLiteral("visibleMeshUuids")].toArray())
				st.visibleMeshUuids.insert(QUuid(uv.toString()));
			for (const QJsonValue& uv : stateObj[QStringLiteral("selectedMeshUuids")].toArray())
				st.selectedMeshUuids.insert(QUuid(uv.toString()));
			for (const QJsonValue& vv : stateObj[QStringLiteral("variantSelections")].toArray())
			{
				const QJsonObject entry = vv.toObject();
				st.variantSelections[entry[QStringLiteral("file")].toString()][entry[QStringLiteral("set")].toInt()] = entry[QStringLiteral("variant")].toInt(-1);
			}

			// Presentation state (see SceneStateData.h) - local jsonToColor
			// copy since the shared one below is defined later in this same
			// function, out of scope here (same per-block duplication
			// convention the vec3ToJson/jsonArrayToVec3 lambdas already use
			// throughout this function).
			st.displayMode = stateObj[QStringLiteral("displayMode")].toInt(st.displayMode);
			st.renderingMode = stateObj[QStringLiteral("renderingMode")].toString(st.renderingMode);
			st.groundMode = stateObj[QStringLiteral("groundMode")].toInt(st.groundMode);
			st.skyBoxShown = stateObj[QStringLiteral("skyBoxShown")].toBool(st.skyBoxShown);
			st.skyBoxHDRIEnabled = stateObj[QStringLiteral("skyBoxHDRIEnabled")].toBool(st.skyBoxHDRIEnabled);
			st.skyBoxFolderPath = stateObj[QStringLiteral("skyBoxFolderPath")].toString(st.skyBoxFolderPath);
			st.skyBoxBlurPercent = stateObj[QStringLiteral("skyBoxBlurPercent")].toInt(st.skyBoxBlurPercent);
			st.skyBoxFOV = stateObj[QStringLiteral("skyBoxFOV")].toDouble(st.skyBoxFOV);
			st.skyBoxZRotationDegrees = stateObj[QStringLiteral("skyBoxZRotationDegrees")].toDouble(st.skyBoxZRotationDegrees);

			st.floorTextureShown = stateObj[QStringLiteral("floorTextureShown")].toBool(st.floorTextureShown);
			st.floorTexturePath = stateObj[QStringLiteral("floorTexturePath")].toString(st.floorTexturePath);
			st.floorTexRepeatS = stateObj[QStringLiteral("floorTexRepeatS")].toDouble(st.floorTexRepeatS);
			st.floorTexRepeatT = stateObj[QStringLiteral("floorTexRepeatT")].toDouble(st.floorTexRepeatT);
			st.floorOffsetPercent = stateObj[QStringLiteral("floorOffsetPercent")].toDouble(st.floorOffsetPercent);
			// A custom skybox folder or floor texture is embedded in the file; use the copy when the original is gone.
			restoreEmbeddedSceneStateFiles(stateObj, result.document, imgChunk, st);
			st.shadowQuality = stateObj[QStringLiteral("shadowQuality")].toInt(st.shadowQuality);
			st.reflectionsEnabled = stateObj[QStringLiteral("reflectionsEnabled")].toBool(st.reflectionsEnabled);
			st.shadowsEnabled = stateObj[QStringLiteral("shadowsEnabled")].toBool(st.shadowsEnabled);
			st.selfShadowsEnabled = stateObj[QStringLiteral("selfShadowsEnabled")].toBool(st.selfShadowsEnabled);
			st.shadowCatcherDarkness = static_cast<float>(stateObj[QStringLiteral("shadowCatcherDarkness")].toDouble(st.shadowCatcherDarkness));
			st.shadowCatcherMetalness = static_cast<float>(stateObj[QStringLiteral("shadowCatcherMetalness")].toDouble(st.shadowCatcherMetalness));
			st.shadowCatcherRoughness = static_cast<float>(stateObj[QStringLiteral("shadowCatcherRoughness")].toDouble(st.shadowCatcherRoughness));

			st.environmentEnabled = stateObj[QStringLiteral("environmentEnabled")].toBool(st.environmentEnabled);
			st.iblEnabled = stateObj[QStringLiteral("iblEnabled")].toBool(st.iblEnabled);
			st.envMapExposureStops = stateObj[QStringLiteral("envMapExposureStops")].toDouble(st.envMapExposureStops);
			st.iblExposureStops = stateObj[QStringLiteral("iblExposureStops")].toDouble(st.iblExposureStops);

			st.defaultLightsEnabled = stateObj[QStringLiteral("defaultLightsEnabled")].toBool(st.defaultLightsEnabled);
			st.punctualLightsEnabled = stateObj[QStringLiteral("punctualLightsEnabled")].toBool(st.punctualLightsEnabled);
			st.showLights = stateObj[QStringLiteral("showLights")].toBool(st.showLights);

			st.hdrToneMapping = stateObj[QStringLiteral("hdrToneMapping")].toBool(st.hdrToneMapping);
			st.hdrToneMappingMode = stateObj[QStringLiteral("hdrToneMappingMode")].toInt(st.hdrToneMappingMode);
			st.gammaCorrection = stateObj[QStringLiteral("gammaCorrection")].toBool(st.gammaCorrection);
			st.screenGamma = stateObj[QStringLiteral("screenGamma")].toDouble(st.screenGamma);

			auto stateJsonToColor = [](const QJsonArray& arr, const QColor& fallback) {
				if (arr.size() < 4)
					return fallback;
				return QColor(arr[0].toInt(fallback.red()),
				              arr[1].toInt(fallback.green()),
				              arr[2].toInt(fallback.blue()),
				              arr[3].toInt(fallback.alpha()));
			};
			st.bgTopColor = stateJsonToColor(stateObj[QStringLiteral("bgTopColor")].toArray(), st.bgTopColor);
			st.bgBotColor = stateJsonToColor(stateObj[QStringLiteral("bgBotColor")].toArray(), st.bgBotColor);

			const QJsonArray stateCatcherColorArr = stateObj[QStringLiteral("shadowCatcherBaseColor")].toArray();
			if (stateCatcherColorArr.size() >= 3)
			{
				st.shadowCatcherBaseColor = QVector3D(
					static_cast<float>(stateCatcherColorArr[0].toDouble()),
					static_cast<float>(stateCatcherColorArr[1].toDouble()),
					static_cast<float>(stateCatcherColorArr[2].toDouble()));
			}

			const QJsonArray stateLightColorArr = stateObj[QStringLiteral("defaultLightColor")].toArray();
			if (stateLightColorArr.size() == 4)
			{
				st.defaultLightColor = QVector4D(
					static_cast<float>(stateLightColorArr[0].toDouble(1.0)),
					static_cast<float>(stateLightColorArr[1].toDouble(1.0)),
					static_cast<float>(stateLightColorArr[2].toDouble(1.0)),
					static_cast<float>(stateLightColorArr[3].toDouble(1.0)));
			}

			const QJsonArray stateLightOffsetArr = stateObj[QStringLiteral("defaultLightOffset")].toArray();
			if (stateLightOffsetArr.size() == 3)
			{
				st.defaultLightOffset = QVector3D(
					static_cast<float>(stateLightOffsetArr[0].toDouble(0.0)),
					static_cast<float>(stateLightOffsetArr[1].toDouble(0.0)),
					static_cast<float>(stateLightOffsetArr[2].toDouble(0.0)));
			}

			if (!st.id.isNull())
				result.sceneStates.append(st);
		}

		auto jsonArrayToQuat = [](const QJsonArray& arr, const QQuaternion& fallback = QQuaternion()) {
			if (arr.size() < 4)
				return fallback;
			return QQuaternion(
				static_cast<float>(arr[0].toDouble()),
				static_cast<float>(arr[1].toDouble()),
				static_cast<float>(arr[2].toDouble()),
				static_cast<float>(arr[3].toDouble()));
		};

		auto jsonToAiMatrix = [](const QJsonArray& mat) {
			aiMatrix4x4 m;
			if (mat.size() == 16)
			{
				m.a1 = static_cast<float>(mat[0].toDouble());  m.a2 = static_cast<float>(mat[1].toDouble());
				m.a3 = static_cast<float>(mat[2].toDouble());  m.a4 = static_cast<float>(mat[3].toDouble());
				m.b1 = static_cast<float>(mat[4].toDouble());  m.b2 = static_cast<float>(mat[5].toDouble());
				m.b3 = static_cast<float>(mat[6].toDouble());  m.b4 = static_cast<float>(mat[7].toDouble());
				m.c1 = static_cast<float>(mat[8].toDouble());  m.c2 = static_cast<float>(mat[9].toDouble());
				m.c3 = static_cast<float>(mat[10].toDouble()); m.c4 = static_cast<float>(mat[11].toDouble());
				m.d1 = static_cast<float>(mat[12].toDouble()); m.d2 = static_cast<float>(mat[13].toDouble());
				m.d3 = static_cast<float>(mat[14].toDouble()); m.d4 = static_cast<float>(mat[15].toDouble());
			}
			return m;
		};

		for (const QJsonValue& fileValue : session[QStringLiteral("animationFiles")].toArray())
		{
			const QJsonObject fileObj = fileValue.toObject();
			const QString sourceFile = fileObj[QStringLiteral("sourceFile")].toString();
			if (sourceFile.isEmpty())
				continue;

			GltfAnimationData animationData;
			animationData.sourceFile = sourceFile;
			animationData.hasNodeAnimations = fileObj[QStringLiteral("hasNodeAnimations")].toBool(false);
			animationData.hasSkinning = fileObj[QStringLiteral("hasSkinning")].toBool(false);
			animationData.hasMorphAnimations = fileObj[QStringLiteral("hasMorphAnimations")].toBool(false);
			animationData.hasPointerAnimations = fileObj[QStringLiteral("hasPointerAnimations")].toBool(false);
			animationData.rootInverseTransform = jsonToAiMatrix(
				fileObj[QStringLiteral("rootInverseTransform")].toArray());

			for (const QJsonValue& bindingValue : fileObj[QStringLiteral("nodeBindings")].toArray())
			{
				const QJsonObject bindingObj = bindingValue.toObject();
				GltfAnimationNodeBinding binding;
				binding.nodeIndex = bindingObj[QStringLiteral("nodeIndex")].toInt(-1);
				binding.nodeName = bindingObj[QStringLiteral("nodeName")].toString();
				binding.hasAiChildPath = bindingObj[QStringLiteral("hasAiChildPath")].toBool(false);
				for (const QJsonValue& pathValue : bindingObj[QStringLiteral("aiChildPath")].toArray())
					binding.aiChildPath.append(pathValue.toInt(-1));
				animationData.nodeBindings.append(binding);
			}

			for (const QJsonValue& stateValue : fileObj[QStringLiteral("nodeVisibilityStates")].toArray())
			{
				const QJsonObject stateObj = stateValue.toObject();
				GltfAnimationNodeVisibilityState state;
				state.nodeIndex = stateObj[QStringLiteral("nodeIndex")].toInt(-1);
				state.parentNodeIndex = stateObj[QStringLiteral("parentNodeIndex")].toInt(-1);
				state.nodeName = stateObj[QStringLiteral("nodeName")].toString();
				state.defaultVisible = stateObj[QStringLiteral("defaultVisible")].toBool(true);
				animationData.nodeVisibilityStates.append(state);
			}

			for (const QJsonValue& bindingValue : fileObj[QStringLiteral("lightBindings")].toArray())
			{
				const QJsonObject bindingObj = bindingValue.toObject();
				GltfAnimationLightBinding binding;
				binding.parsedLightIndex = bindingObj[QStringLiteral("parsedLightIndex")].toInt(-1);
				binding.lightDefinitionIndex = bindingObj[QStringLiteral("lightDefinitionIndex")].toInt(-1);
				binding.nodeIndex = bindingObj[QStringLiteral("nodeIndex")].toInt(-1);
				binding.nodeName = bindingObj[QStringLiteral("nodeName")].toString();
				animationData.lightBindings.append(binding);
			}

			for (const QJsonValue& clipValue : fileObj[QStringLiteral("clips")].toArray())
			{
				const QJsonObject clipObj = clipValue.toObject();
				GltfAnimationClip clip;
				clip.name = clipObj[QStringLiteral("name")].toString();
				clip.durationSeconds = clipObj[QStringLiteral("durationSeconds")].toDouble(0.0);
				clip.hasNodeTransforms = clipObj[QStringLiteral("hasNodeTransforms")].toBool(false);
				clip.hasSkinning = clipObj[QStringLiteral("hasSkinning")].toBool(false);
				clip.hasMorphAnimations = clipObj[QStringLiteral("hasMorphAnimations")].toBool(false);
				clip.hasPointerAnimations = clipObj[QStringLiteral("hasPointerAnimations")].toBool(false);

				for (const QJsonValue& channelValue : clipObj[QStringLiteral("channels")].toArray())
				{
					const QJsonObject channelObj = channelValue.toObject();
					GltfAnimationChannel channel;
					channel.targetKind = static_cast<GltfAnimationBindingTargetKind>(
						channelObj[QStringLiteral("targetKind")].toInt(static_cast<int>(GltfAnimationBindingTargetKind::Node)));
					channel.targetNodeName = channelObj[QStringLiteral("targetNodeName")].toString();
					channel.targetNodeIndex = channelObj[QStringLiteral("targetNodeIndex")].toInt(-1);
					channel.targetMeshUuid = QUuid(channelObj[QStringLiteral("targetMeshUuid")].toString());
					channel.targetPath = static_cast<GltfAnimationTargetPath>(
						channelObj[QStringLiteral("targetPath")].toInt(static_cast<int>(GltfAnimationTargetPath::Translation)));
					channel.targetPointer = channelObj[QStringLiteral("targetPointer")].toString();
					channel.pointerTargetKind = static_cast<GltfAnimationPointerTargetKind>(
						channelObj[QStringLiteral("pointerTargetKind")].toInt(static_cast<int>(GltfAnimationPointerTargetKind::None)));
					channel.targetMaterialIndex = channelObj[QStringLiteral("targetMaterialIndex")].toInt(-1);
					channel.textureTarget = static_cast<GltfAnimationTextureTarget>(
						channelObj[QStringLiteral("textureTarget")].toInt(static_cast<int>(GltfAnimationTextureTarget::Unknown)));
					channel.pointerProperty = static_cast<GltfAnimationPointerProperty>(
						channelObj[QStringLiteral("pointerProperty")].toInt(static_cast<int>(GltfAnimationPointerProperty::None)));

					for (const QJsonValue& keyValue : channelObj[QStringLiteral("vec3Keys")].toArray())
					{
						const QJsonObject keyObj = keyValue.toObject();
						channel.vec3Keys.append(GltfAnimationVec3Key{
							keyObj[QStringLiteral("timeSeconds")].toDouble(0.0),
							jsonArrayToVec3(keyObj[QStringLiteral("value")].toArray())
						});
					}

					for (const QJsonValue& keyValue : channelObj[QStringLiteral("vec4Keys")].toArray())
					{
						const QJsonObject keyObj = keyValue.toObject();
						const QJsonArray value = keyObj[QStringLiteral("value")].toArray();
						channel.vec4Keys.append(GltfAnimationVec4Key{
							keyObj[QStringLiteral("timeSeconds")].toDouble(0.0),
							value.size() >= 4 ? QVector4D(
								static_cast<float>(value[0].toDouble()),
								static_cast<float>(value[1].toDouble()),
								static_cast<float>(value[2].toDouble()),
								static_cast<float>(value[3].toDouble())) : QVector4D()
						});
					}

					for (const QJsonValue& keyValue : channelObj[QStringLiteral("quatKeys")].toArray())
					{
						const QJsonObject keyObj = keyValue.toObject();
						channel.quatKeys.append(GltfAnimationQuatKey{
							keyObj[QStringLiteral("timeSeconds")].toDouble(0.0),
							jsonArrayToQuat(keyObj[QStringLiteral("value")].toArray())
						});
					}

					for (const QJsonValue& keyValue : channelObj[QStringLiteral("vec2Keys")].toArray())
					{
						const QJsonObject keyObj = keyValue.toObject();
						const QJsonArray value = keyObj[QStringLiteral("value")].toArray();
						channel.vec2Keys.append(GltfAnimationVec2Key{
							keyObj[QStringLiteral("timeSeconds")].toDouble(0.0),
							value.size() >= 2 ? QVector2D(
								static_cast<float>(value[0].toDouble()),
								static_cast<float>(value[1].toDouble())) : QVector2D()
						});
					}

					for (const QJsonValue& keyValue : channelObj[QStringLiteral("floatKeys")].toArray())
					{
						const QJsonObject keyObj = keyValue.toObject();
						channel.floatKeys.append(GltfAnimationFloatKey{
							keyObj[QStringLiteral("timeSeconds")].toDouble(0.0),
							static_cast<float>(keyObj[QStringLiteral("value")].toDouble(0.0))
						});
					}

					for (const QJsonValue& keyValue : channelObj[QStringLiteral("boolKeys")].toArray())
					{
						const QJsonObject keyObj = keyValue.toObject();
						channel.boolKeys.append(GltfAnimationBoolKey{
							keyObj[QStringLiteral("timeSeconds")].toDouble(0.0),
							keyObj[QStringLiteral("value")].toBool(false)
						});
					}

					for (const QJsonValue& keyValue : channelObj[QStringLiteral("weightKeys")].toArray())
					{
						const QJsonObject keyObj = keyValue.toObject();
						QVector<float> weights;
						for (const QJsonValue& weightValue : keyObj[QStringLiteral("values")].toArray())
							weights.append(static_cast<float>(weightValue.toDouble(0.0)));
						channel.weightKeys.append(GltfAnimationWeightsKey{
							keyObj[QStringLiteral("timeSeconds")].toDouble(0.0),
							weights
						});
					}

					clip.channels.append(channel);
				}

				animationData.clips.append(clip);
			}

			result.animationDataByFile.append(animationData);
			result.activeAnimationByFile.insert(
				sourceFile,
				fileObj[QStringLiteral("activeClip")].toInt(animationData.clips.isEmpty() ? -1 : 0));
		}

		mvfProfile.mark(QStringLiteral("phase 2: session sections (lights, variants, animations, cameras)"));
		QVector<PreparedMvfMesh> prepared =
			MvfMeshPreparationWorker::prepare(result.document, geomChunk, imgChunk);
		mvfProfile.mark(QStringLiteral("phase 2: mesh preparation (MvfMeshPreparationWorker::prepare)"));
		mvfProfile.note(QStringLiteral("%1 meshes prepared, geometry chunk %2 bytes").arg(prepared.size()).arg(geomChunk.size()));

		// Simulation result snapshots (see docs/simulation_mvf_persistence_design.md): decoded here, off the UI
		// thread, against the prepared meshes' vertex/triangle counts, then attached to their meshes at the end.
		for (const QJsonValue& entryValue : session[QStringLiteral("simulationResults")].toArray())
		{
			const QJsonObject entry = entryValue.toObject();
			PendingSimulationRestore pending;
			pending.meshUuid = QUuid(entry[QStringLiteral("meshUuid")].toString());
			const PreparedMvfMesh* target = nullptr;
			for (const PreparedMvfMesh& pm : std::as_const(prepared))
				if (pm.uuid == pending.meshUuid)
					target = &pm;
			if (!target)
				continue; // the mesh is not in the file any more
			std::vector<QByteArray> blobs;
			bool inRange = true;
			for (const QJsonValue& viewIndex : entry[QStringLiteral("blobViews")].toArray())
			{
				const int viewNumber = viewIndex.toInt(-1);
				const QJsonObject view = (viewNumber >= 0 && viewNumber < result.document.bufferViews.size())
					? result.document.bufferViews.at(viewNumber).toObject() : QJsonObject();
				const qint64 offset = static_cast<qint64>(view[QStringLiteral("byteOffset")].toDouble(-1));
				const qint64 length = static_cast<qint64>(view[QStringLiteral("byteLength")].toDouble(-1));
				if (offset < 0 || length < 0 || offset + length > geomChunk.size())
				{
					inRange = false;
					break;
				}
				blobs.push_back(geomChunk.mid(offset, length));
			}
			if (!inRange)
				pending.error = QStringLiteral("The stored result data lies outside the file.");
			else
			{
				const std::vector<std::uint32_t> triangles(target->indices.begin(), target->indices.end());
				decodeResultSnapshot(entry[QStringLiteral("snapshot")].toObject(), blobs, target->vertices.size(), triangles,
				                     pending.decoded, &pending.error);
			}
			result.simulationRestores.append(std::move(pending));
		}

		// 3D Plot sessions (src/Plot3D/UI/ModelViewerPlot3DPersistence.cpp): each plot's JSON plus its compressed blobs, read
		// here off the UI thread; attached to its already-uploaded mesh at the end, like the simulation results above. A
		// plot whose data is damaged is dropped (its mesh still loads as ordinary scene content) rather than half-restored.
		for (const QJsonValue& entryValue : session[QStringLiteral("plot3dPlots")].toArray())
		{
			const QJsonObject entry = entryValue.toObject();
			std::vector<QByteArray> blobs;
			bool inRange = true;
			for (const QJsonValue& viewIndex : entry[QStringLiteral("blobViews")].toArray())
			{
				const int viewNumber = viewIndex.toInt(-1);
				const QJsonObject view = (viewNumber >= 0 && viewNumber < result.document.bufferViews.size())
					? result.document.bufferViews.at(viewNumber).toObject() : QJsonObject();
				const qint64 offset = static_cast<qint64>(view[QStringLiteral("byteOffset")].toDouble(-1));
				const qint64 length = static_cast<qint64>(view[QStringLiteral("byteLength")].toDouble(-1));
				if (offset < 0 || length < 0 || offset + length > geomChunk.size())
				{
					inRange = false;
					break;
				}
				blobs.push_back(geomChunk.mid(offset, length));
			}
			PendingPlot3DRestore pending;
			QString plotError;
			if (!inRange || !plot3DSessionFromJson(entry, blobs, pending.session, pending.payload, &plotError))
			{
				qWarning() << "3D Plot session not restored:" << (inRange ? plotError : QStringLiteral("its data lies outside the file."));
				continue;
			}
			result.plot3DRestores.append(std::move(pending));
		}
		result.plot3DActiveMesh = QUuid(session[QStringLiteral("plot3dActiveMesh")].toString());

		// Extract mesh UUIDs and visibility
		QList<QUuid> allMeshUuids;
		for (const auto& pm : prepared)
			allMeshUuids.append(pm.uuid);

		QSet<QUuid> visibleUuids;
		const QJsonArray visArr = result.document.mvfSession[QStringLiteral("visibleMeshUuids")].toArray();
		for (const QJsonValue& v : visArr)
		{
			const QUuid uuid = QUuid::fromString(v.toString());
			if (!uuid.isNull())
				visibleUuids.insert(uuid);
		}
		if (visibleUuids.isEmpty())
		{
			for (const QUuid& uuid : allMeshUuids)
				visibleUuids.insert(uuid);
		}

		if (!result.viewerState.isEmpty())
		{
			QMetaObject::invokeMethod(_viewportWidget, [this, viewerState = result.viewerState]() {
				_viewportWidget->setCameraUpAxisZUp(
					viewerState[QStringLiteral("cameraUpAxisZUp")].toBool(_viewportWidget->isCameraUpAxisZUp()));
				_viewportWidget->setProjection(static_cast<ViewProjection>(
					viewerState[QStringLiteral("projection")].toInt(static_cast<int>(_viewportWidget->projection()))));

				const int savedCameraMode =
					viewerState[QStringLiteral("cameraMode")].toInt(static_cast<int>(_viewportWidget->cameraMode()));
				switch (savedCameraMode)
				{
				case static_cast<int>(Camera::CameraMode::Fly):
					_viewportWidget->setCameraMode(Camera::CameraMode::Fly);
					break;
				case static_cast<int>(Camera::CameraMode::FirstPerson):
					_viewportWidget->setCameraMode(Camera::CameraMode::FirstPerson);
					break;
				case static_cast<int>(Camera::CameraMode::Orbit):
				default:
					_viewportWidget->setCameraMode(Camera::CameraMode::Orbit);
					break;
				}
			}, Qt::BlockingQueuedConnection);
		}

		QHash<QUuid, QMatrix4x4> preparedMeshWorldByUuid;
		const int mvfSceneIndex = result.document.scene;
		const QJsonArray sceneRootNodes =
			(mvfSceneIndex >= 0 && mvfSceneIndex < result.document.scenes.size())
				? result.document.scenes[mvfSceneIndex][QStringLiteral("nodes")].toArray()
				: QJsonArray{};
		QMetaObject::invokeMethod(this, [this, &result, &sceneRootNodes, &preparedMeshWorldByUuid]() {
			if (!_sceneGraph)
				return;
			_sceneGraph->rebuildFromMvf(result.document.nodes, sceneRootNodes);
			preparedMeshWorldByUuid = _sceneGraph->evaluateWorldTransforms().meshWorldByUuid;
		}, Qt::BlockingQueuedConnection);
		for (PreparedMvfMesh& pm : prepared)
		{
			const auto it = preparedMeshWorldByUuid.constFind(pm.uuid);
			if (it != preparedMeshWorldByUuid.constEnd())
			{
				pm.sceneRenderTransform = it.value();
				pm.hasSceneRenderTransform = true;
			}
		}

		mvfProfile.mark(QStringLiteral("phase 2: simulation/plot restores, visibility, scene graph rebuild and world transforms"));
		// --- Phase 3: GL upload — dispatched one mesh at a time --------
		//     BlockingQueuedConnection blocks the worker while the main
		//     thread uploads, then returns control to waitLoop.exec()
		//     which processes ALL events (paint, timers, user input)
		//     before the next mesh is dispatched.

		// Clear old meshes and set visibility before uploading
		// uploadOneMvfMesh() adds each mesh to the displayed set at once, and the event loop repaints the viewport between two meshes: with
		// the progressive-loading setting off the viewport would still draw the growing set after every mesh (9k meshes: most of the
		// load time, and the meshes appeared one by one). Without progressive loading the viewport does not repaint until Phase 3.5.
		QMetaObject::invokeMethod(_viewportWidget, [this, &visibleUuids, progressiveMode]() {
			_viewportWidget->clearMeshStore();
			_visibleMeshUuids = visibleUuids;
			if (!progressiveMode)
				_viewportWidget->setUpdatesEnabled(false);
		}, Qt::BlockingQueuedConnection);

		const int totalMeshes = prepared.size();
		for (int i = 0; i < totalMeshes; ++i)
		{
			QMetaObject::invokeMethod(_viewportWidget,
				[this, &prepared, i, totalMeshes, &displayFileName, progressiveMode, &uploadMs, &displayListMs, &displayListCalls]()
			{
				const PreparedMvfMesh& pm = prepared[i];
				QElapsedTimer stepTimer;
				stepTimer.start();
				_viewportWidget->uploadOneMvfMesh(pm);
				uploadMs += stepTimer.nsecsElapsed() / 1.0e6;

				// the progress bar and the status line are repainted by the event loop: every 20 meshes is plenty
				if ((i + 1) % 20 == 0 || (i + 1) == totalMeshes)
				{
					const int pct = 15 + (i + 1) * 75 / totalMeshes;
					MainWindow::setProgressValue(pct);
					MainWindow::showStatusMessage(
						tr("Loading mesh %1 / %2").arg(i + 1).arg(totalMeshes));
				}

				// In progressive mode, update display every 20 meshes (matching AssImp's
				// batchSize) so user sees meshes appearing as they load. In non-progressive
				// mode, defer until Phase 3.5 so all meshes appear together after loading completes.
				if (progressiveMode && ((i + 1) % 20 == 0 || (i + 1) == totalMeshes))
				{
					stepTimer.restart();
					updateDisplayList();
					displayListMs += stepTimer.nsecsElapsed() / 1.0e6;
					++displayListCalls;
				}
			}, Qt::BlockingQueuedConnection);
		}
		mvfProfile.mark(QStringLiteral("phase 3: GL upload loop (all meshes, including event processing between them)"));
		mvfProfile.note(QStringLiteral("inside the loop: uploadOneMvfMesh %1 ms, updateDisplayList %2 ms in %3 calls (progressive mode %4)")
			.arg(uploadMs, 0, 'f', 0).arg(displayListMs, 0, 'f', 0).arg(displayListCalls).arg(progressiveMode ? QStringLiteral("on") : QStringLiteral("off")));

		// --- Phase 3.5: Finalize session (still in event loop) ---
		//     Update display to show all pending meshes (either progressively
		//     during Phase 3, or all at once if non-progressive).
		QMetaObject::invokeMethod(this,
			[this, &result, &visibleUuids, &fileName]()
		{
			// Wrap flat MVF light list into a GltfLightData with unnamed entries.
			// Source file is not tracked per-light in the MVF format yet, so the
			// panel won't show these; they still render correctly via the parsed light baseline.
			{
				GltfLightData ld;
				for (const GPULight& gl : result.lights)
				{
					GltfLightEntry e;
					e.gpuLight = gl;
					e.enabled  = true;
					ld.lights.append(e);
				}
				_viewportWidget->setParsedLights(ld);
			}

			// Ensure all mesh UUIDs in _pendingSceneUuids are marked visible
			// In progressive mode, this was already called during Phase 3.
			// In non-progressive mode, this is the first call, so all meshes appear together.
			updateDisplayList();

			// Apply visibility
			_visibleMeshUuids = visibleUuids;
			const bool shouldAutoFit = _viewportWidget->autoFitViewOnUpdate();
			_viewportWidget->setAutoFitViewOnUpdate(false);
			_viewportWidget->setDisplayList(visibleIndicesFromState());
			_viewportWidget->setAutoFitViewOnUpdate(shouldAutoFit);
			updateVisibilityUiFromState();
			// updateDisplayList() above started a tree rebuild with every mesh visible; the saved visible set was applied to the viewport
			// directly, so the tree gets it here (now, or when the running rebuild completes).
			if (treeWidgetModel->isRebuildInProgress())
				_syncTreeVisibilityAfterRebuild = true;
			else
				syncTreeVisibilityFromModel();

			// Restore selection
			const QJsonArray selArr = result.document.mvfSession[QStringLiteral("selectedMeshUuids")].toArray();
			QSet<QUuid> selectedUuids;
			for (const QJsonValue& v : selArr)
				selectedUuids.insert(QUuid::fromString(v.toString()));
			setSelectionWithoutUndo(selectedUuids);

			// Clear undo/redo history
			if (_undoStack)
				_undoStack->clear();
			_cachedReferencedUuids.clear();
			_lastUndoIndex = 0;
			_savedUndoIndex = 0;
			_lastStackCount = 0;

			_currentFile = fileName;
			_documentSaved = true;
			_nonUndoDocumentDirty = false;
			resetViewerStateBaseline();
			setDocumentModified(false);

			_viewportWidget->setUpdatesEnabled(true);
			MainWindow::setProgressValue(100);
		}, Qt::BlockingQueuedConnection);
		mvfProfile.mark(QStringLiteral("phase 3.5: finalize (display list, visibility, selection)"));

		result.ok = true;
		waitLoop.quit();
	});

	workerThread.start();
	waitLoop.exec();          // main event loop fully alive the ENTIRE time

	workerThread.quit();
	workerThread.wait();
	delete worker;

	if (result.badMagic)
	{
		MainWindow::hideProgressBar();
		QMessageBox::critical(this, tr("Error"),
			tr("Unrecognized file format: %1").arg(fileName));
		return false;
	}
	if (!result.ok)
	{
		MainWindow::hideProgressBar();
		return false;
	}

	_viewportWidget->setUpdatesEnabled(true);   // idempotent; makes sure a failed load never leaves the viewport frozen
	mvfProfile.mark(QStringLiteral("worker thread joined"));
	_viewportWidget->updateView();
	mvfProfile.mark(QStringLiteral("first updateView"));

	// --- Phase 4: Build tree structure (after event loop exits) ---
	//     All meshes are loaded and visible. Build the tree now.
	//     The logger can still output asynchronously in the background.
	//     For MVF files, reconstruct the original hierarchy from the saved node structure.
	const int sceneIndex = result.document.scene;
	const QJsonArray sceneRootNodes =
		result.document.scenes[sceneIndex][QStringLiteral("nodes")].toArray();
	_sceneGraph->rebuildFromMvf(result.document.nodes, sceneRootNodes);
	_restoredDrawingNumber = result.document.mvfSession.value(QStringLiteral("declaredDrawingNumber")).toString();
	// Restore punctual light data.  New MVF files store a per-file structure
	// ("punctualLightsByFile") with display names, enabled flags, and the
	// user's repositioned positions.  Older files fall back to the flat
	// "lights" array under a synthetic "__mvf__" key so they still render.
	{
		const QJsonArray perFileArr =
			result.document.mvfSession[QStringLiteral("punctualLightsByFile")].toArray();

		if (!perFileArr.isEmpty())
		{
			// New format: restore per-file GltfLightData so PunctualLightsPanel
			// can show names and per-light checkboxes.
			auto jsonToVec3 = [](const QJsonArray& a) -> glm::vec3 {
				return glm::vec3(
					static_cast<float>(a[0].toDouble()),
					static_cast<float>(a[1].toDouble()),
					static_cast<float>(a[2].toDouble()));
			};

			for (const QJsonValue& fileVal : perFileArr)
			{
				const QJsonObject fileObj = fileVal.toObject();
				const QString sourceFile  = fileObj[QStringLiteral("sourceFile")].toString();
				if (sourceFile.isEmpty())
					continue;

				GltfLightData ld;
				ld.sourceFile = sourceFile;

				const QJsonArray lightsArr = fileObj[QStringLiteral("lights")].toArray();
				for (const QJsonValue& lightVal : lightsArr)
				{
					const QJsonObject lightObj = lightVal.toObject();
					const QJsonObject gpuObj   = lightObj[QStringLiteral("gpuLight")].toObject();

					GltfLightEntry entry;
					entry.name    = lightObj[QStringLiteral("name")].toString();
					entry.enabled = lightObj[QStringLiteral("enabled")].toBool(true);

					entry.gpuLight.type         = gpuObj[QStringLiteral("type")].toInt();
					entry.gpuLight.range        = static_cast<float>(gpuObj[QStringLiteral("range")].toDouble());
					entry.gpuLight.intensity    = static_cast<float>(gpuObj[QStringLiteral("intensity")].toDouble());
					entry.gpuLight.innerConeCos = static_cast<float>(gpuObj[QStringLiteral("innerConeCos")].toDouble());
					entry.gpuLight.outerConeCos = static_cast<float>(gpuObj[QStringLiteral("outerConeCos")].toDouble());
					entry.gpuLight.color     = jsonToVec3(gpuObj[QStringLiteral("color")].toArray());
					entry.gpuLight.position  = jsonToVec3(gpuObj[QStringLiteral("position")].toArray());
					entry.gpuLight.direction = jsonToVec3(gpuObj[QStringLiteral("direction")].toArray());

					ld.lights.append(entry);
				}

				_sceneGraph->setLightData(sourceFile, ld);
			}
		}
		else if (!result.lights.empty())
		{
			// Legacy flat list: store under a synthetic key.  Lights render correctly
			// but PunctualLightsPanel won't show per-file names or checkboxes.
			GltfLightData ld;
			ld.sourceFile = QStringLiteral("__mvf__");
			for (const GPULight& gl : result.lights)
			{
				GltfLightEntry e;
				e.gpuLight = gl;
				e.enabled  = true;
				ld.lights.append(e);
			}
			_sceneGraph->setLightData(ld.sourceFile, ld);
		}
	}

	for (const GltfVariantData& variantData : result.variantDataByFile)
	{
		if (variantData.sourceFile.isEmpty())
			continue;

		_sceneGraph->setVariantData(variantData.sourceFile, variantData);
		const int activeVariant = result.activeVariantByFile.value(variantData.sourceFile, -1);
		const QHash<int, int> activeBySet = result.activeVariantsBySetByFile.value(variantData.sourceFile);
		if (!activeBySet.isEmpty())
		{
			// Variant sets: each set's saved choice (the saved visibility already carries their effects).
			for (auto it = activeBySet.cbegin(); it != activeBySet.cend(); ++it)
				if (it.value() >= 0)
					applyVariantInSet(variantData.sourceFile, it.key(), it.value());
			continue;
		}
		_sceneGraph->setActiveVariant(variantData.sourceFile, activeVariant);
		if (activeVariant >= 0)
			applyVariant(variantData.sourceFile, activeVariant);
	}

	for (const GltfAnimationData& animationData : result.animationDataByFile)
	{
		if (animationData.sourceFile.isEmpty())
			continue;

		_sceneGraph->setAnimationData(animationData.sourceFile, animationData);
		_sceneGraph->setActiveAnimationClip(
			animationData.sourceFile,
			result.activeAnimationByFile.value(animationData.sourceFile, -1));
	}

	for (const GltfCameraData& cameraData : result.cameraDataByFile)
	{
		if (!cameraData.sourceFile.isEmpty())
			_sceneGraph->setGltfCameraData(cameraData.sourceFile, cameraData);
	}

	// Not undoable (SceneGraph::addMeasurement(), not ModelViewer::
	// addMeasurement()) - a fresh load shouldn't seed the undo stack with
	// "create" entries for measurements that already existed in the file.
	for (const Measurement& measurement : result.measurements)
		_sceneGraph->addMeasurement(measurement);

	// Same non-undoable reasoning as the measurements loop above.
	for (const Annotation& annotation : result.annotations)
		_sceneGraph->addAnnotation(annotation);

	// Same non-undoable reasoning as the measurements loop above.
	for (const SelectionSet& set : result.selectionSets)
		_sceneGraph->addSelectionSet(set);

	// Same non-undoable reasoning as the measurements loop above.
	for (const SceneState& state : result.sceneStates)
		_sceneGraph->addSceneState(state);

	for (SceneNode* fileNode : _sceneGraph->root()->children)
	{
		if (fileNode && fileNode->isSynthetic && !fileNode->sourceFile.isEmpty())
			_viewportWidget->syncRuntimeNodeTransforms(fileNode->sourceFile);
	}

	for (const GltfAnimationData& animationData : result.animationDataByFile)
	{
		if (animationData.sourceFile.isEmpty())
			continue;

		const int activeClip = result.activeAnimationByFile.value(animationData.sourceFile, -1);
		if (activeClip >= 0 && activeClip < animationData.clips.size())
			_viewportWidget->setActiveAnimation(animationData.sourceFile, activeClip);
	}

	if (ExplodedViewPanel* explodedViewPanel = _viewportWidget ? _viewportWidget->getExplodedViewPanel() : nullptr)
	{
		explodedViewPanel->restorePresetsFromJson(
			result.explodedViews,
			QUuid(result.activeExplodedViewId),
			result.activeExplodedViewStepIndex);

		// An explosion only shows while the Exploded View panel is open (closing it hides the explosion and keeps the manual poses
		// for when it opens again). Restoring the presets applies the active one to the meshes, so a session that was saved with the
		// panel closed came back exploded. Put the closed state back: the saved views are all there, the model starts assembled.
		// A document saved with the panel open (explosion showing) opens it again; older files have no flag and keep the closed start.
		if (result.viewerState.value(QStringLiteral("explodedViewShown")).toBool(false))
			_viewportWidget->showExplodedViewPanel(true);
		else if (!explodedViewPanel->isVisible())
			_viewportWidget->showExplodedViewPanel(false);
	}

	// Refit from the authoritative restored scene-graph state. During MVF load
	// the initial Phase 3.5 display list is built before rebuildFromMvf() and
	// syncRuntimeNodeTransforms(), so preserved-node-transform assets can have
	// incorrect bounds/camera framing until we recompute after the hierarchy is
	// restored.
	const bool shouldAutoFit = _viewportWidget->autoFitViewOnUpdate();
	_viewportWidget->setAutoFitViewOnUpdate(shouldAutoFit);
	_viewportWidget->setDisplayList(visibleIndicesFromState());
	_viewportWidget->setAutoFitViewOnUpdate(shouldAutoFit);

	auto jsonToColor = [](const QJsonArray& arr, const QColor& fallback = QColor()) {
		if (arr.size() < 4)
			return fallback;
		return QColor(arr[0].toInt(fallback.red()),
		              arr[1].toInt(fallback.green()),
		              arr[2].toInt(fallback.blue()),
		              arr[3].toInt(fallback.alpha()));
	};

	if (!result.viewerState.isEmpty())
	{
		const QJsonObject& viewerState = result.viewerState;
		// Older MVF files simply lack this key, correctly yielding Unknown -
		// resolveEffectiveImportUnit() then falls through to the hardcoded
		// Millimeter default, same as today's behavior for every such file.
		_defaultImportUnit = lengthUnitFromString(
			viewerState[QStringLiteral("defaultImportUnit")].toString(), LengthUnit::Unknown);
		_viewportWidget->setCameraUpAxisZUp(
			viewerState[QStringLiteral("cameraUpAxisZUp")].toBool(_viewportWidget->isCameraUpAxisZUp()));
		_viewportWidget->setProjection(static_cast<ViewProjection>(
			viewerState[QStringLiteral("projection")].toInt(static_cast<int>(_viewportWidget->projection()))));
		const int savedCameraMode =
			viewerState[QStringLiteral("cameraMode")].toInt(static_cast<int>(_viewportWidget->cameraMode()));
		{
			// Migration: old REALSHADED=5, old FLATSHADED=6 (pre-refactor enum values)
			const int savedMode = viewerState[QStringLiteral("displayMode")].toInt(
				static_cast<int>(_viewportWidget->getDisplayMode()));
			if (savedMode == 5)
			{
				_viewportWidget->setDisplayMode(DisplayMode::SHADED);
				_viewportWidget->setRealismEnabled(true);
			}
			else if (savedMode == 6)
			{
				_viewportWidget->setDisplayMode(DisplayMode::SHADED);
				_viewportWidget->setShadingNormalMode(ShadingNormalMode::FLAT);
			}
			else
			{
				_viewportWidget->setDisplayMode(static_cast<DisplayMode>(savedMode));
			}
			// New sessions store realismEnabled explicitly; old sessions rely on migration above.
			if (viewerState.contains(QStringLiteral("realismEnabled")))
				_viewportWidget->setRealismEnabled(viewerState[QStringLiteral("realismEnabled")].toBool());
		}
		_viewportWidget->setRenderingMode(static_cast<RenderingMode>(
			viewerState[QStringLiteral("renderingMode")].toInt(static_cast<int>(_viewportWidget->getRenderingMode()))));
		{
			GroundMode loadedGroundMode = static_cast<GroundMode>(
				viewerState[QStringLiteral("groundMode")].toInt(static_cast<int>(_viewportWidget->groundMode())));
			// Migration: documents saved before GroundMode::InfinitePlane
			// existed persisted "shadow catcher" as a separate bool layered
			// on top of GroundMode::Floor (Visualization panel's old
			// checkBoxShadowCatcher) instead of its own ground mode - fold
			// that combination into the new dedicated mode so old documents
			// keep opening with the same effective look.
			if (loadedGroundMode == GroundMode::Floor
				&& viewerState[QStringLiteral("shadowCatcherEnabled")].toBool(false))
				loadedGroundMode = GroundMode::InfinitePlane;
			_viewportWidget->setGroundMode(loadedGroundMode);
		}
		_viewportWidget->showFloorTexture(
			viewerState[QStringLiteral("floorTextureShown")].toBool(_viewportWidget->isFloorTextureShown()));
		// floorTexturePath/floorTexRepeatS/T/floorOffsetPercent/shadowQuality
		// were a genuine pre-existing gap in this block - floorTextureShown
		// only ever persisted WHETHER a floor texture is shown, never which
		// image file, its UV repeat, the floor's vertical offset, or the
		// shadow quality preset, so a document reload silently lost all four
		// even though the panel/viewport have always supported changing them.
		const QString floorTexPath =
			viewerState[QStringLiteral("floorTexturePath")].toString(_viewportWidget->getFloorTexturePath());
		if (!floorTexPath.isEmpty())
			_viewportWidget->setFloorTextureFromPath(floorTexPath);
		_viewportWidget->setFloorTexRepeatS(
			viewerState[QStringLiteral("floorTexRepeatS")].toDouble(static_cast<double>(_viewportWidget->getFloorTexRepeatS())));
		_viewportWidget->setFloorTexRepeatT(
			viewerState[QStringLiteral("floorTexRepeatT")].toDouble(static_cast<double>(_viewportWidget->getFloorTexRepeatT())));
		_viewportWidget->setFloorOffsetPercent(
			viewerState[QStringLiteral("floorOffsetPercent")].toDouble(static_cast<double>(_viewportWidget->getFloorOffsetPercent())));
		_viewportWidget->setShadowQuality(static_cast<AdaptiveShadowMapper::QualityLevel>(
			viewerState[QStringLiteral("shadowQuality")].toInt(static_cast<int>(_viewportWidget->getShadowQuality()))));
		_viewportWidget->showReflections(
			viewerState[QStringLiteral("reflectionsEnabled")].toBool(_viewportWidget->areReflectionsEnabled()));
		_viewportWidget->setShadowCatcherDarkness(static_cast<float>(
			viewerState[QStringLiteral("shadowCatcherDarkness")].toDouble(static_cast<double>(_viewportWidget->shadowCatcherDarkness()))));
		{
			const QJsonArray catcherColorArr = viewerState[QStringLiteral("shadowCatcherBaseColor")].toArray();
			QVector3D catcherColor = _viewportWidget->shadowCatcherBaseColor();
			if (catcherColorArr.size() >= 3)
			{
				catcherColor = QVector3D(
					static_cast<float>(catcherColorArr[0].toDouble()),
					static_cast<float>(catcherColorArr[1].toDouble()),
					static_cast<float>(catcherColorArr[2].toDouble()));
			}
			_viewportWidget->setShadowCatcherBaseColor(catcherColor);
		}
		_viewportWidget->setShadowCatcherMetalness(static_cast<float>(
			viewerState[QStringLiteral("shadowCatcherMetalness")].toDouble(static_cast<double>(_viewportWidget->shadowCatcherMetalness()))));
		_viewportWidget->setShadowCatcherRoughness(static_cast<float>(
			viewerState[QStringLiteral("shadowCatcherRoughness")].toDouble(static_cast<double>(_viewportWidget->shadowCatcherRoughness()))));
		_viewportWidget->showShadows(
			viewerState[QStringLiteral("shadowsEnabled")].toBool(_viewportWidget->areShadowsEnabled()));
		_viewportWidget->showSelfShadows(
			viewerState[QStringLiteral("selfShadowsEnabled")].toBool(_viewportWidget->areSelfShadowsEnabled()));
		_viewportWidget->showEnvironment(
			viewerState[QStringLiteral("environmentEnabled")].toBool(_viewportWidget->isEnvironmentMapEnabled()));
		_viewportWidget->useIBL(
			viewerState[QStringLiteral("iblEnabled")].toBool(_viewportWidget->isIBLEnabled()));
		_viewportWidget->showSkyBox(
			viewerState[QStringLiteral("skyBoxEnabled")].toBool(_viewportWidget->isSkyBoxShown()));
		_viewportWidget->setSkyBoxTextureHDRI(
			viewerState[QStringLiteral("skyBoxHDRIEnabled")].toBool(_viewportWidget->isSkyBoxHDRIEnabled()));
		_viewportWidget->setSkyBoxBlurPercent(
			viewerState[QStringLiteral("skyBoxBlurPercent")].toInt(_viewportWidget->getSkyBoxBlurPercent()));
		_viewportWidget->setSkyBoxFOV(
			viewerState[QStringLiteral("skyBoxFOV")].toDouble(_viewportWidget->getSkyBoxFOV()));
		_viewportWidget->useDefaultLights(
			viewerState[QStringLiteral("defaultLightsEnabled")].toBool(_viewportWidget->areDefaultLightsEnabled()));
		_viewportWidget->usePunctualLights(
			viewerState[QStringLiteral("punctualLightsEnabled")].toBool(_viewportWidget->arePunctualLightsEnabled()));
		_viewportWidget->showLights(
			viewerState[QStringLiteral("showLights")].toBool(_viewportWidget->areLightsShown()));
		_viewportWidget->enableHDRToneMapping(
			viewerState[QStringLiteral("hdrToneMapping")].toBool(_viewportWidget->getHdrToneMapping()));
		_viewportWidget->setHDRToneMappingMode(static_cast<HDRToneMapMode>(
			viewerState[QStringLiteral("hdrToneMappingMode")].toInt(static_cast<int>(_viewportWidget->getHDRToneMappingMode()))));
		_viewportWidget->enableGammaCorrection(
			viewerState[QStringLiteral("gammaCorrection")].toBool(_viewportWidget->getGammaCorrection()));
		_viewportWidget->setScreenGamma(
			viewerState[QStringLiteral("screenGamma")].toDouble(_viewportWidget->getScreenGamma()));
		_viewportWidget->setEnvMapExposure(
			viewerState[QStringLiteral("envMapExposureStops")].toDouble(std::log2(std::max(_viewportWidget->getEnvMapExposure(), 1.0e-6f))));
		_viewportWidget->setIBLExposure(
			viewerState[QStringLiteral("iblExposureStops")].toDouble(std::log2(std::max(_viewportWidget->getIBLExposure(), 1.0e-6f))));

		const QJsonArray defaultLightColor = viewerState[QStringLiteral("defaultLightColor")].toArray();
		if (defaultLightColor.size() == 4)
		{
			_viewportWidget->setDefaultLightColor(QVector4D(
				static_cast<float>(defaultLightColor[0].toDouble(1.0)),
				static_cast<float>(defaultLightColor[1].toDouble(1.0)),
				static_cast<float>(defaultLightColor[2].toDouble(1.0)),
				static_cast<float>(defaultLightColor[3].toDouble(1.0))));
		}

		const QJsonArray lightOffset = viewerState[QStringLiteral("defaultLightOffset")].toArray();
		if (lightOffset.size() == 3)
		{
			const QVector3D off(
				static_cast<float>(lightOffset[0].toDouble(0.0)),
				static_cast<float>(lightOffset[1].toDouble(0.0)),
				static_cast<float>(lightOffset[2].toDouble(0.0)));
			_viewportWidget->setLightOffset(off);
			// Also push the value back into the panel sliders — updateLightPositionRanges
			// (called earlier via setDisplayList) resets them to defaults, so we need
			// an explicit override here to keep the UI in sync with the restored state.
			visualizationEnvironmentPanel->restoreDefaultLightOffset(off);
		}

		QString skyboxFolder =
			viewerState[QStringLiteral("skyBoxFolder")].toString(_viewportWidget->getCurrentSkyboxFolder());
		// The saved folder is an absolute path of the machine (or install) that saved the file. When it does not exist here, the preset of the
		// same name in this installation's data folder is the same skybox: use it, so the viewport and the preset combo show it.
		if (!skyboxFolder.isEmpty() && !QDir(skyboxFolder).exists())
		{
			const bool savedHdri = viewerState[QStringLiteral("skyBoxHDRIEnabled")].toBool(_viewportWidget->isSkyBoxHDRIEnabled());
			const QString localFolder = PathUtils::getDataDirectory()
				+ (savedHdri ? QStringLiteral("/textures/envmap/skyboxes/HDRI/") : QStringLiteral("/textures/envmap/skyboxes/LDRI/"))
				+ QFileInfo(skyboxFolder).fileName();
			if (QDir(localFolder).exists())
				skyboxFolder = localFolder;
		}
		if (!skyboxFolder.isEmpty() && skyboxFolder != _viewportWidget->getCurrentSkyboxFolder())
			_viewportWidget->setSkyBoxTextureFolder(skyboxFolder);

		const double skyBoxZRotation = viewerState[QStringLiteral("skyBoxZRotationDegrees")]
			.toDouble(_viewportWidget->getSkyBoxZRotationDegrees());
		// Decomposes the saved angle back into the panel's preset combo +
		// fine offset slider (now that the rotation control is a preset PLUS
		// a +/-45 degree slider, not just the 4 fixed presets alone) and
		// applies it - see VisualizationEnvironmentPanel::restoreSkyBoxRotationDegrees()'s
		// doc comment. This also fixes a pre-existing gap where this call
		// site applied the rotation directly to the viewport without ever
		// updating comboBoxSkyBoxRotation's displayed selection, leaving the
		// panel showing a stale/default preset after a viewerState load.
		visualizationEnvironmentPanel->restoreSkyBoxRotationDegrees(static_cast<float>(skyBoxZRotation));

		const QJsonArray bgTop = viewerState[QStringLiteral("bgTopColor")].toArray();
		if (bgTop.size() == 4)
			_viewportWidget->setBgTopColor(jsonToColor(bgTop, _viewportWidget->getBgTopColor()));

		const QJsonArray bgBot = viewerState[QStringLiteral("bgBotColor")].toArray();
		if (bgBot.size() == 4)
			_viewportWidget->setBgBotColor(jsonToColor(bgBot, _viewportWidget->getBgBotColor()));

		switch (savedCameraMode)
		{
		case static_cast<int>(Camera::CameraMode::Fly):
			_viewportWidget->setCameraMode(Camera::CameraMode::Fly);
			break;
		case static_cast<int>(Camera::CameraMode::FirstPerson):
			_viewportWidget->setCameraMode(Camera::CameraMode::FirstPerson);
			break;
		case static_cast<int>(Camera::CameraMode::Orbit):
		default:
			_viewportWidget->setCameraMode(Camera::CameraMode::Orbit);
			break;
		}

		// View state saved since later than the rest (a file without a key keeps the viewport's current value). After the projection and the
		// camera mode, which the oblique mode builds on, and after the display list, which the clipping positions are relative to.
		_viewportWidget->makeCurrent();
		{
			// the view: orientation at once, then the load's own fit (which keeps it) frames the model
			const QJsonArray viewDirection = viewerState[QStringLiteral("viewDirection")].toArray();
			const QJsonArray viewUp = viewerState[QStringLiteral("viewUp")].toArray();
			const QJsonArray cameraPosition = viewerState[QStringLiteral("cameraPosition")].toArray();
			if (viewDirection.size() == 3 && viewUp.size() == 3 && cameraPosition.size() == 3 && viewerState.contains(QStringLiteral("cameraViewRange")))
			{
				// the load fits the model to the view while it runs; this pose replaces that fit once the load is complete
				_savedCameraPose = QJsonObject{
					{ QStringLiteral("position"), cameraPosition },
					{ QStringLiteral("direction"), viewDirection },
					{ QStringLiteral("up"), viewUp },
					{ QStringLiteral("viewRange"), viewerState[QStringLiteral("cameraViewRange")] } };
			}
			if (viewDirection.size() == 3 && viewUp.size() == 3)
			{
				_viewportWidget->restoreViewOrientation(
					QVector3D(static_cast<float>(viewDirection[0].toDouble()), static_cast<float>(viewDirection[1].toDouble()), static_cast<float>(viewDirection[2].toDouble())),
					QVector3D(static_cast<float>(viewUp[0].toDouble()), static_cast<float>(viewUp[1].toDouble()), static_cast<float>(viewUp[2].toDouble())),
					static_cast<ViewMode>(qBound(0, viewerState[QStringLiteral("viewMode")].toInt(static_cast<int>(ViewMode::NONE)), static_cast<int>(ViewMode::NONE))),
					static_cast<IsoCorner>(qBound(0, viewerState[QStringLiteral("isoCorner")].toInt(0), 3)));
			}
		}
		if (viewerState.contains(QStringLiteral("debugOverlayMode")))
		{
			_viewportWidget->setDebugOverlayMode(static_cast<DebugOverlayMode>(qBound(0, viewerState[QStringLiteral("debugOverlayMode")].toInt(0), 2)));
			_viewportWidget->setDebugOverlayEnabled(viewerState[QStringLiteral("debugOverlayEnabled")].toBool(false));
		}
		if (viewerState.contains(QStringLiteral("shadingNormalMode")))
		{
			const int mode = qBound(0, viewerState[QStringLiteral("shadingNormalMode")].toInt(0), 1);
			_viewportWidget->setShadingNormalMode(static_cast<ShadingNormalMode>(mode));
		}
		if (viewerState.contains(QStringLiteral("showAxis")))
			_viewportWidget->showAxis(viewerState[QStringLiteral("showAxis")].toBool(true));
		// The four-view layout: the layout only. The toolbar also turns the camera to the isometric view when it is switched on, but the saved
		// camera (restored when the load is complete) is that view already, or whatever the user turned it to since.
		if (viewerState.contains(QStringLiteral("multiView")))
			_viewportWidget->setMultiView(viewerState[QStringLiteral("multiView")].toBool(false));
		// The swap only changes which of the two sets is shown. Any display-list update turns it off (setDisplayList()), and the load runs
		// several after this point, so it is applied in the last step of the load, below.
		_savedVisibleSwapped = viewerState[QStringLiteral("visibleSwapped")].toBool(false);
		if (viewerState.contains(QStringLiteral("obliqueMode")))
		{
			const ObliqueMode oblique = static_cast<ObliqueMode>(qBound(0, viewerState[QStringLiteral("obliqueMode")].toInt(0), 2));
			if (oblique != ObliqueMode::NONE && oblique != _viewportWidget->obliqueMode())
				_viewportWidget->setObliqueMode(oblique);
		}
		if (viewerState.contains(QStringLiteral("clipping")))
		{
			const ClippingState clipping = clippingStateFromJson(viewerState[QStringLiteral("clipping")].toObject());
			if (clipping.isActive())
				_viewportWidget->applyClippingState(clipping);
		}
		// Ray tracing is armed last. Only the arming: the PBR setup, the ground and the lights it needs were saved with the rest of the
		// state above (onRenderingModeSelected("RayTraced") would re-apply the mode's defaults over them).
		if (viewerState[QStringLiteral("rayTracedArmed")].toBool(false) && !_viewportWidget->isRayTracedRenderingModeArmed())
		{
			_viewportWidget->armRayTracedRenderingMode();
			if (_viewportWidget->getViewToolbar())
				_viewportWidget->getViewToolbar()->updateRenderingModeButton(QStringLiteral("RayTraced"));
		}
	}

	if (!result.activeGltfCameraFile.isEmpty() && result.activeGltfCameraIndex >= 0)
		_viewportWidget->activateGltfCamera(result.activeGltfCameraFile, result.activeGltfCameraIndex);

	restoreSimulationSessions(result.simulationRestores);
	restorePlot3DSessions(result.plot3DRestores, result.plot3DActiveMesh);
	// No automatic purge here: a restored session keeps the hierarchy it was saved with (exploded views and
	// other saved data refer to its nodes by UUID, and the user may have deliberately undone an earlier purge).

	// The saved view state is applied to the viewport directly: show it in the panel (skybox preset, exposures, shadow quality, ...) and let the
	// toolbars and menus refresh from it, then take the baseline the view-state dirty check compares against.
	visualizationEnvironmentPanel->syncFromViewport();
	emit _viewportWidget->viewStateChanged();
	resetViewerStateBaseline();
	emit documentStateRestored();

	// A file that carries the camera pose (orientation, pan, zoom) restores it below; older files fit to view.
	// The load starts several animated fits (Phase 3.5, the refit above, setCameraMode()). An animated fit takes its pan from the camera
	// position at the animation's start and only updates that baseline when it completes; setCameraMode()/setProjection() reset the zoom
	// baseline in the middle of one, and a later fitAll() retargets the running animation instead of restarting it, so the camera ends
	// wherever the steps taken against the changing baselines add up to: sometimes a tiny model (the fit targets themselves were identical in
	// every run). Finish with one immediate fit once the load is done: it stops the animation and sets the camera directly. The camera is not
	// part of the MVF, so the load's own framing is the intended one.
	QPointer<ModelViewer> fitSelf(this);
	const QJsonObject savedPose = _savedCameraPose;
	_savedCameraPose = QJsonObject();
	const bool savedSwapped = _savedVisibleSwapped;
	_savedVisibleSwapped = false;
	QTimer::singleShot(0, this, [fitSelf, savedPose, savedSwapped]() {
		// the load is complete once the camera is final: the baselines of the "modified" checks are taken from this state
		const auto rebase = qScopeGuard([fitSelf]() {
			if (fitSelf)
				fitSelf->resetViewerStateBaseline();
		});
		if (!fitSelf || !fitSelf->_viewportWidget)
			return;
		ViewportWidget* viewport = fitSelf->_viewportWidget;
		if (viewport->getMeshStore().empty() || viewport->isGltfCameraActive())
			return;
		// before the camera: swapping fits the view to the newly shown set, and the saved pose is applied over that
		if (savedSwapped && !viewport->isVisibleSwapped())
			viewport->swapVisible(true);
		if (!savedPose.isEmpty())
		{
			// the exact saved view (orientation, pan and zoom), applied after every fit the load started
			const auto vector = [](const QJsonArray& a) {
				return QVector3D(static_cast<float>(a[0].toDouble()), static_cast<float>(a[1].toDouble()), static_cast<float>(a[2].toDouble()));
			};
			ViewportWidget::CameraPose pose;
			pose.position = vector(savedPose[QStringLiteral("position")].toArray());
			pose.viewDir = vector(savedPose[QStringLiteral("direction")].toArray());
			pose.upVector = vector(savedPose[QStringLiteral("up")].toArray());
			pose.rightVector = QVector3D::crossProduct(pose.viewDir, pose.upVector).normalized();
			pose.viewRange = static_cast<float>(savedPose[QStringLiteral("viewRange")].toDouble());
			viewport->restoreSavedView(pose);
			return;
		}
		if (!viewport->autoFitViewOnUpdate() || viewport->cameraMode() != Camera::CameraMode::Orbit)
			return;
		viewport->fitAllImmediate();
	});

	MainWindow::hideProgressBar();
	mvfProfile.mark(QStringLiteral("phase 4: scene graph, session restore and UI state"));
	return true;
}

// Everything about the view that the MVF saves ("viewerState"): camera mode and projection, display and rendering mode, ground, floor, shadows,
// environment, skybox, lights, tone mapping, background. Also what checkViewerStateDirty() compares against the state at the last load or save.
QJsonObject ModelViewer::buildViewerStateJson(bool forDirtyCheck) const
{
	QJsonObject viewerState;
	if (!_viewportWidget)
		return viewerState;
	auto colorToJson = [](const QColor& color) {
		return QJsonArray{ color.red(), color.green(), color.blue(), color.alpha() };
	};

	// Navigation and projection are saved with the document but are not an edit, so they are not part of the dirty comparison: the camera
	// orientation, pan and zoom (below), the camera mode (how the camera navigates) and the projection with its oblique form. Everything else
	// here changes what the scene shows (the up axis too) and counts as a change.
	viewerState.insert(QStringLiteral("cameraUpAxisZUp"), _viewportWidget->isCameraUpAxisZUp());
	if (!forDirtyCheck)
	{
		viewerState.insert(QStringLiteral("projection"), static_cast<int>(_viewportWidget->projection()));
		viewerState.insert(QStringLiteral("cameraMode"), static_cast<int>(_viewportWidget->cameraMode()));
		viewerState.insert(QStringLiteral("obliqueMode"), static_cast<int>(_viewportWidget->obliqueMode()));
	}
	viewerState.insert(QStringLiteral("displayMode"), static_cast<int>(_viewportWidget->getDisplayMode()));
	viewerState.insert(QStringLiteral("realismEnabled"), _viewportWidget->isRealismEnabled());
	viewerState.insert(QStringLiteral("renderingMode"), static_cast<int>(_viewportWidget->getRenderingMode()));
	viewerState.insert(QStringLiteral("groundMode"), static_cast<int>(_viewportWidget->groundMode()));
	viewerState.insert(QStringLiteral("floorTextureShown"), _viewportWidget->isFloorTextureShown());
	viewerState.insert(QStringLiteral("floorTexturePath"), _viewportWidget->getFloorTexturePath());
	viewerState.insert(QStringLiteral("floorTexRepeatS"), _viewportWidget->getFloorTexRepeatS());
	viewerState.insert(QStringLiteral("floorTexRepeatT"), _viewportWidget->getFloorTexRepeatT());
	viewerState.insert(QStringLiteral("floorOffsetPercent"), _viewportWidget->getFloorOffsetPercent());
	viewerState.insert(QStringLiteral("shadowQuality"), static_cast<int>(_viewportWidget->getShadowQuality()));
	viewerState.insert(QStringLiteral("reflectionsEnabled"), _viewportWidget->areReflectionsEnabled());
	viewerState.insert(QStringLiteral("shadowCatcherEnabled"), _viewportWidget->isShadowCatcherEnabled());
	viewerState.insert(QStringLiteral("shadowCatcherDarkness"), static_cast<double>(_viewportWidget->shadowCatcherDarkness()));
	{
		const QVector3D catcherColor = _viewportWidget->shadowCatcherBaseColor();
		viewerState.insert(QStringLiteral("shadowCatcherBaseColor"),
			QJsonArray{ static_cast<double>(catcherColor.x()), static_cast<double>(catcherColor.y()), static_cast<double>(catcherColor.z()) });
	}
	viewerState.insert(QStringLiteral("shadowCatcherMetalness"), static_cast<double>(_viewportWidget->shadowCatcherMetalness()));
	viewerState.insert(QStringLiteral("shadowCatcherRoughness"), static_cast<double>(_viewportWidget->shadowCatcherRoughness()));
	viewerState.insert(QStringLiteral("shadowsEnabled"), _viewportWidget->areShadowsEnabled());
	viewerState.insert(QStringLiteral("selfShadowsEnabled"), _viewportWidget->areSelfShadowsEnabled());
	viewerState.insert(QStringLiteral("environmentEnabled"), _viewportWidget->isEnvironmentMapEnabled());
	viewerState.insert(QStringLiteral("iblEnabled"), _viewportWidget->isIBLEnabled());
	viewerState.insert(QStringLiteral("skyBoxEnabled"), _viewportWidget->isSkyBoxShown());
	viewerState.insert(QStringLiteral("skyBoxHDRIEnabled"), _viewportWidget->isSkyBoxHDRIEnabled());
	viewerState.insert(QStringLiteral("skyBoxBlurPercent"), _viewportWidget->getSkyBoxBlurPercent());
	viewerState.insert(QStringLiteral("skyBoxFOV"), _viewportWidget->getSkyBoxFOV());
	viewerState.insert(QStringLiteral("skyBoxZRotationDegrees"), _viewportWidget->getSkyBoxZRotationDegrees());
	viewerState.insert(QStringLiteral("skyBoxFolder"), _viewportWidget->getCurrentSkyboxFolder());
	viewerState.insert(QStringLiteral("defaultLightsEnabled"), _viewportWidget->areDefaultLightsEnabled());
	viewerState.insert(QStringLiteral("punctualLightsEnabled"), _viewportWidget->arePunctualLightsEnabled());
	viewerState.insert(QStringLiteral("showLights"), _viewportWidget->areLightsShown());
	viewerState.insert(QStringLiteral("hdrToneMapping"), _viewportWidget->getHdrToneMapping());
	viewerState.insert(QStringLiteral("hdrToneMappingMode"), static_cast<int>(_viewportWidget->getHDRToneMappingMode()));
	viewerState.insert(QStringLiteral("gammaCorrection"), _viewportWidget->getGammaCorrection());
	viewerState.insert(QStringLiteral("screenGamma"), _viewportWidget->getScreenGamma());
	viewerState.insert(QStringLiteral("envMapExposureStops"), std::log2(std::max(_viewportWidget->getEnvMapExposure(), 1.0e-6f)));
	viewerState.insert(QStringLiteral("iblExposureStops"), std::log2(std::max(_viewportWidget->getIBLExposure(), 1.0e-6f)));
	viewerState.insert(QStringLiteral("defaultLightColor"), QJsonArray{
		_viewportWidget->getDefaultLightColor().x(),
		_viewportWidget->getDefaultLightColor().y(),
		_viewportWidget->getDefaultLightColor().z(),
		_viewportWidget->getDefaultLightColor().w()});
	const QVector3D lightOffset = _viewportWidget->getLightOffset();
	viewerState.insert(QStringLiteral("defaultLightOffset"), QJsonArray{
		lightOffset.x(), lightOffset.y(), lightOffset.z()});
	viewerState.insert(QStringLiteral("bgTopColor"), colorToJson(_viewportWidget->getBgTopColor()));
	viewerState.insert(QStringLiteral("bgBotColor"), colorToJson(_viewportWidget->getBgBotColor()));
	// Saved since later than the settings above (a file without them keeps the viewport's current value when it loads).
	viewerState.insert(QStringLiteral("shadingNormalMode"), static_cast<int>(_viewportWidget->shadingNormalMode()));
	viewerState.insert(QStringLiteral("showAxis"), _viewportWidget->isAxisShown());
	viewerState.insert(QStringLiteral("multiView"), _viewportWidget->isMultiViewActive());   // the four-view layout
	// "Swap visible" shows the hidden meshes instead of the visible ones. The visibility itself (visibleMeshUuids) is saved as it is
	// whatever this mode, so this is only the mode.
	viewerState.insert(QStringLiteral("visibleSwapped"), _viewportWidget->isVisibleSwapped());
	viewerState.insert(QStringLiteral("rayTracedArmed"), _viewportWidget->isRayTracedRenderingModeArmed());
	viewerState.insert(QStringLiteral("clipping"), clippingStateToJson(_viewportWidget->currentClippingState()));
	// Whatever else changes what the scene shows is part of the document too: the Exploded View panel being open (the explosion shows only
	// then) and the debug overlay (bounding boxes, vertex or face normals).
	viewerState.insert(QStringLiteral("explodedViewShown"), _viewportWidget->isExplodedViewPanelShown());
	viewerState.insert(QStringLiteral("debugOverlayEnabled"), _viewportWidget->isDebugOverlayEnabled());
	viewerState.insert(QStringLiteral("debugOverlayMode"), static_cast<int>(_viewportWidget->debugOverlayMode()));
	if (!forDirtyCheck)
	{
		// the view: the camera orientation (any orbit, not only a standard view) and the standard view / axonometric corner it came from
		const QVector3D viewDirection = _viewportWidget->cameraViewDirection();
		const QVector3D viewUp = _viewportWidget->cameraUpVector();
		viewerState.insert(QStringLiteral("viewDirection"), QJsonArray{ viewDirection.x(), viewDirection.y(), viewDirection.z() });
		viewerState.insert(QStringLiteral("viewUp"), QJsonArray{ viewUp.x(), viewUp.y(), viewUp.z() });
		viewerState.insert(QStringLiteral("viewMode"), static_cast<int>(_viewportWidget->currentViewMode()));
		viewerState.insert(QStringLiteral("isoCorner"), static_cast<int>(_viewportWidget->currentIsoCorner()));
		// with the orientation above: the pan (the orbit pivot, the eye in fly modes) and the zoom (the view range) make the exact view
		const ViewportWidget::CameraPose pose = _viewportWidget->saveCameraPose();
		viewerState.insert(QStringLiteral("cameraPosition"), QJsonArray{ pose.position.x(), pose.position.y(), pose.position.z() });
		viewerState.insert(QStringLiteral("cameraViewRange"), static_cast<double>(pose.viewRange));
	}
	// Only-write-if-non-default, same convention SceneNode::importUnit
	// uses on the per-node side - an old MVF reader/file simply lacks
	// this key, correctly falling through to the hardcoded Millimeter
	// default (see resolveEffectiveImportUnit()'s own doc comment).
	if (_defaultImportUnit != LengthUnit::Unknown)
		viewerState.insert(QStringLiteral("defaultImportUnit"), lengthUnitToString(_defaultImportUnit));
	return viewerState;
}

namespace
{
// Appends a file's bytes to the IMGS chunk and records a buffer view for it; returns the buffer view index, or -1 when the file cannot
// be read (it is then added to package.skippedImages so the save can tell the user).
int embedFileInImageChunk(Mvf::MVFPackage& package, const QString& path)
{
	QFile file(path);
	if (!file.open(QIODevice::ReadOnly))
	{
		package.skippedImages.append(path);
		return -1;
	}
	const QByteArray bytes = file.readAll();
	if (bytes.isEmpty())
	{
		package.skippedImages.append(path);
		return -1;
	}
	while (package.imageChunk.size() % 4 != 0)
		package.imageChunk.append(char(0));
	const qint64 offset = package.imageChunk.size();
	package.imageChunk.append(bytes);

	QJsonObject bufferView;
	bufferView.insert(QStringLiteral("buffer"), 1);
	bufferView.insert(QStringLiteral("byteOffset"), offset);
	bufferView.insert(QStringLiteral("byteLength"), static_cast<qint64>(bytes.size()));
	package.document.bufferViews.append(bufferView);
	return package.document.bufferViews.size() - 1;
}

// The built-in skybox presets live in the install; only a folder picked by the user ("Select Custom Map") needs embedding.
bool isCustomSkyboxFolder(const QString& folder)
{
	if (folder.isEmpty() || !QDir(folder).exists())
		return false;
	const QString presets = QDir::cleanPath(QDir(PathUtils::getDataDirectory()).filePath(QStringLiteral("textures/envmap/skyboxes")));
	const QString canonical = QDir::cleanPath(QFileInfo(folder).absoluteFilePath());
	return !canonical.startsWith(presets + QLatin1Char('/'), Qt::CaseInsensitive);
}
} // namespace

Mvf::MVFPackage ModelViewer::buildMVFPackage() const
{
	QSet<QUuid> selectedSet;
	for (const QUuid& uuid : treeWidgetModel->selectedMeshUuids())
		selectedSet.insert(uuid);

	QVector<GltfCameraData> cameraDataByFile;
	const QStringList cameraFiles = _sceneGraph->filesWithGltfCameras();
	cameraDataByFile.reserve(cameraFiles.size());
	for (const QString& sourceFile : cameraFiles)
	{
		const GltfCameraData cameraData = _sceneGraph->gltfCameraDataForFile(sourceFile);
		if (cameraData.isEmpty())
			continue;

		cameraDataByFile.append(
			_viewportWidget ? _viewportWidget->cameraDataForMvfSave(cameraData) : cameraData);
	}

	Mvf::MVFPackage package = Mvf::buildMVFPackage(*_sceneGraph,
	                                               _viewportWidget ? _viewportWidget->getMeshStore() : std::vector<SceneMesh*>(),
	                                               _visibleMeshUuids,
	                                               selectedSet,
	                                               cameraDataByFile,
	                                               simulationBakedColors());
	const QString drawingNumber = declaredPartNumber();
	if (!drawingNumber.isEmpty())
		package.document.mvfSession.insert(QStringLiteral("declaredDrawingNumber"), drawingNumber);
	appendSimulationSnapshots(package);
	appendPlot3DSessions(package);
	// Simulation snapshots and Plot3D sessions append their blobs to the GEOM chunk AFTER Mvf::buildMVFPackage() recorded
	// buffers[0].byteLength, so bring it back in line with the chunk actually written. (Readers use each bufferView's own
	// offset/length and the physical chunk, but the saved metadata should not contradict the file.)
	if (!package.document.buffers.isEmpty())
	{
		QJsonObject geometryBuffer = package.document.buffers.at(0).toObject();
		geometryBuffer.insert(QStringLiteral("byteLength"), package.geometryChunk.size());
		package.document.buffers.replace(0, geometryBuffer);
	}

	if (_viewportWidget)
	{
		if (ExplodedViewPanel* explodedViewPanel = _viewportWidget->getExplodedViewPanel())
		{
			package.document.mvfSession.insert(
				QStringLiteral("explodedViews"),
				explodedViewPanel->presetsToJson());
			package.document.mvfSession.insert(
				QStringLiteral("activeExplodedViewId"),
				explodedViewPanel->activePresetId().toString(QUuid::WithoutBraces));
			package.document.mvfSession.insert(
				QStringLiteral("activeExplodedViewStepIndex"),
				explodedViewPanel->activeCapturedStepIndex());
		}
	}

	if (_viewportWidget && _viewportWidget->isGltfCameraActive())
	{
		package.document.mvfSession.insert(
			QStringLiteral("activeGltfCameraFile"),
			_viewportWidget->activeGltfCameraFile());
		package.document.mvfSession.insert(
			QStringLiteral("activeGltfCameraIndex"),
			_viewportWidget->activeGltfCameraIndex());
	}

	// ---- Measurements ----
	// Document-level (see MeasurementData.h), same as the exploded-view
	// presets above - v1 scope is MVF-session-only (glTF has no native
	// concept of a measurement, unlike a camera), so this is the only
	// place they're persisted at all.
	if (_sceneGraph && !_sceneGraph->measurements().isEmpty())
	{
		auto vec3ToJson = [](const QVector3D& v) {
			return QJsonArray{ static_cast<double>(v.x()), static_cast<double>(v.y()), static_cast<double>(v.z()) };
		};

		QJsonArray measurementsJson;
		for (const Measurement& m : _sceneGraph->measurements())
		{
			QJsonArray anchorsJson;
			for (const MeasurementAnchorRef& ref : m.anchors)
			{
				QJsonObject anchorObj;
				anchorObj.insert(QStringLiteral("meshUuid"), ref.meshUuid.toString(QUuid::WithoutBraces));
				anchorObj.insert(QStringLiteral("triangleIndex"), ref.triangleIndex);
				anchorObj.insert(QStringLiteral("barycentric"), vec3ToJson(ref.barycentric));
				anchorObj.insert(QStringLiteral("snappedVertexIndex"), ref.snappedVertexIndex);
				anchorObj.insert(QStringLiteral("edgeIndex"), ref.edgeIndex);
				anchorsJson.append(anchorObj);
			}

			QJsonObject measurementObj;
			measurementObj.insert(QStringLiteral("id"), m.id.toString(QUuid::WithoutBraces));
			measurementObj.insert(QStringLiteral("name"), m.name);
			measurementObj.insert(QStringLiteral("type"), static_cast<int>(m.type));
			measurementObj.insert(QStringLiteral("visible"), m.visible);
			measurementObj.insert(QStringLiteral("offsetReferenceDir"), vec3ToJson(m.offsetReferenceDir));
			measurementObj.insert(QStringLiteral("offsetDistance"), static_cast<double>(m.offsetDistance));
			measurementObj.insert(QStringLiteral("offsetVector"), vec3ToJson(m.offsetVector));
			measurementObj.insert(QStringLiteral("labelOrientation"), static_cast<int>(m.orientation));
			if (m.reflexAngle)
				measurementObj.insert(QStringLiteral("reflexAngle"), true);
			if (m.origin == MeasurementOrigin::Recorded)
			{
				// Only recorded ones carry these; files written before them (or without any) read back as measured.
				measurementObj.insert(QStringLiteral("origin"), QStringLiteral("recorded"));
				measurementObj.insert(QStringLiteral("recordedValue"), m.recordedValue);
				measurementObj.insert(QStringLiteral("recordedUnit"), m.recordedUnit);
				measurementObj.insert(QStringLiteral("recordedPrecision"), m.recordedPrecision);
				measurementObj.insert(QStringLiteral("recordedSource"), m.recordedSource);
				measurementObj.insert(QStringLiteral("recordedKind"), static_cast<int>(m.recordedKind));
				if (m.recordedTextInside)
					measurementObj.insert(QStringLiteral("recordedTextInside"), true);
				if (m.recordedDrawing)
					measurementObj.insert(QStringLiteral("drawing"), RecordedPmi::drawingToJson(*m.recordedDrawing));
			}
			measurementObj.insert(QStringLiteral("anchors"), anchorsJson);
			measurementsJson.append(measurementObj);
		}
		package.document.mvfSession.insert(QStringLiteral("measurements"), measurementsJson);
	}

	// ---- Annotations ----
	// Document-level (see AnnotationData.h), same MVF-session-only v1 scope
	// as Measurements above - mirrors that block exactly, just with a single
	// anchor object (not an array) and text/leaderOffset instead of
	// anchors/offsetDistance/offsetVector.
	if (_sceneGraph && !_sceneGraph->annotations().isEmpty())
	{
		auto vec3ToJson = [](const QVector3D& v) {
			return QJsonArray{ static_cast<double>(v.x()), static_cast<double>(v.y()), static_cast<double>(v.z()) };
		};

		QJsonArray annotationsJson;
		for (const Annotation& a : _sceneGraph->annotations())
		{
			QJsonObject anchorObj;
			anchorObj.insert(QStringLiteral("meshUuid"), a.anchor.meshUuid.toString(QUuid::WithoutBraces));
			anchorObj.insert(QStringLiteral("triangleIndex"), a.anchor.triangleIndex);
			anchorObj.insert(QStringLiteral("barycentric"), vec3ToJson(a.anchor.barycentric));
			anchorObj.insert(QStringLiteral("snappedVertexIndex"), a.anchor.snappedVertexIndex);
			anchorObj.insert(QStringLiteral("edgeIndex"), a.anchor.edgeIndex);

			QJsonObject annotationObj;
			annotationObj.insert(QStringLiteral("id"), a.id.toString(QUuid::WithoutBraces));
			annotationObj.insert(QStringLiteral("text"), a.text);
			annotationObj.insert(QStringLiteral("anchor"), anchorObj);
			annotationObj.insert(QStringLiteral("visible"), a.visible);
			annotationObj.insert(QStringLiteral("offsetReferenceDir"), vec3ToJson(a.offsetReferenceDir));
			annotationObj.insert(QStringLiteral("leaderOffset"), vec3ToJson(a.leaderOffset));
			annotationObj.insert(QStringLiteral("labelOrientation"), static_cast<int>(a.orientation));
			if (a.isRecorded())
			{
				annotationObj.insert(QStringLiteral("recordedKind"), a.recordedKind);
				annotationObj.insert(QStringLiteral("recordedSource"), a.recordedSource);
				if (a.recordedDrawing)
					annotationObj.insert(QStringLiteral("drawing"), RecordedPmi::drawingToJson(*a.recordedDrawing));
			}
			annotationsJson.append(annotationObj);
		}
		package.document.mvfSession.insert(QStringLiteral("annotations"), annotationsJson);
	}

	// ---- Named Selection Sets ----
	// Document-level (see SelectionSetData.h), same MVF-session-only v1
	// scope as Measurements/Annotations above - a selection set has no
	// glTF-native concept either.
	if (_sceneGraph && !_sceneGraph->selectionSets().isEmpty())
	{
		QJsonArray setsJson;
		for (const SelectionSet& s : _sceneGraph->selectionSets())
		{
			QJsonArray uuidsArr;
			for (const QUuid& u : s.meshUuids)
				uuidsArr.append(u.toString(QUuid::WithoutBraces));

			QJsonObject setObj;
			setObj.insert(QStringLiteral("id"), s.id.toString(QUuid::WithoutBraces));
			setObj.insert(QStringLiteral("name"), s.name);
			setObj.insert(QStringLiteral("meshUuids"), uuidsArr);
			setsJson.append(setObj);
		}
		package.document.mvfSession.insert(QStringLiteral("selectionSets"), setsJson);
	}

	// ---- Named Scene States ----
	// Document-level (see SceneStateData.h), same MVF-session-only v1 scope
	// as Measurements/Annotations/Selection Sets above. A scene state's
	// camera field is its OWN private snapshot (not one of the per-file glTF
	// cameras cameraDataByFile collects below), so it needs its own small
	// field-by-field encoding here rather than reusing that collection.
	if (_sceneGraph && !_sceneGraph->sceneStates().isEmpty())
	{
		auto vec3ToJson = [](const QVector3D& v) {
			return QJsonArray{ static_cast<double>(v.x()), static_cast<double>(v.y()), static_cast<double>(v.z()) };
		};

		QJsonArray statesJson;
		QHash<QString, QJsonArray> embeddedSkyboxFiles;   // folder -> its embedded files (several states may share one)
		QHash<QString, int> embeddedFloorTextures;        // path -> buffer view, -1 when it could not be read
		for (const SceneState& s : _sceneGraph->sceneStates())
		{
			const GltfCameraEntry& cam = s.camera;
			QJsonObject cameraObj;
			cameraObj.insert(QStringLiteral("name"), cam.name);
			cameraObj.insert(QStringLiteral("type"),
				cam.type == GltfCameraType::Orthographic ? QStringLiteral("orthographic") : QStringLiteral("perspective"));
			cameraObj.insert(QStringLiteral("fovYRadians"), static_cast<double>(cam.fovYRadians));
			cameraObj.insert(QStringLiteral("zNear"), static_cast<double>(cam.zNear));
			cameraObj.insert(QStringLiteral("zFar"), static_cast<double>(cam.zFar));
			cameraObj.insert(QStringLiteral("xMag"), static_cast<double>(cam.xMag));
			cameraObj.insert(QStringLiteral("yMag"), static_cast<double>(cam.yMag));
			cameraObj.insert(QStringLiteral("worldPosition"), vec3ToJson(cam.worldPosition));
			cameraObj.insert(QStringLiteral("worldDirection"), vec3ToJson(cam.worldDirection));
			cameraObj.insert(QStringLiteral("worldUp"), vec3ToJson(cam.worldUp));
			cameraObj.insert(QStringLiteral("capturedViewRange"), static_cast<double>(cam.capturedViewRange));
			if (cam.hasClipping)
				cameraObj.insert(QStringLiteral("clipping"), clippingStateToJson(cam.clipping));
			if (cam.overlayVisibility)
				cameraObj.insert(QStringLiteral("overlayVisibility"), viewOverlayVisibilityToJson(*cam.overlayVisibility));

			QJsonArray visArr;
			for (const QUuid& u : s.visibleMeshUuids)
				visArr.append(u.toString(QUuid::WithoutBraces));
			QJsonArray selArr;
			for (const QUuid& u : s.selectedMeshUuids)
				selArr.append(u.toString(QUuid::WithoutBraces));

			// Local colorToJson copy - the shared one below is defined later
			// in this same function, out of scope here.
			auto stateColorToJson = [](const QColor& color) {
				return QJsonArray{ color.red(), color.green(), color.blue(), color.alpha() };
			};

			QJsonObject stateObj;
			stateObj.insert(QStringLiteral("id"), s.id.toString(QUuid::WithoutBraces));
			stateObj.insert(QStringLiteral("name"), s.name);
			stateObj.insert(QStringLiteral("camera"), cameraObj);
			stateObj.insert(QStringLiteral("visibleMeshUuids"), visArr);
			stateObj.insert(QStringLiteral("selectedMeshUuids"), selArr);
			if (!s.variantSelections.isEmpty())
			{
				QJsonArray variantArr;
				for (auto file = s.variantSelections.cbegin(); file != s.variantSelections.cend(); ++file)
					for (auto set = file.value().cbegin(); set != file.value().cend(); ++set)
						variantArr.append(QJsonObject{ { QStringLiteral("file"), file.key() }, { QStringLiteral("set"), set.key() }, { QStringLiteral("variant"), set.value() } });
				stateObj.insert(QStringLiteral("variantSelections"), variantArr);
			}
			// Presentation state (see SceneStateData.h).
			stateObj.insert(QStringLiteral("displayMode"), s.displayMode);
			stateObj.insert(QStringLiteral("renderingMode"), s.renderingMode);
			stateObj.insert(QStringLiteral("groundMode"), s.groundMode);
			stateObj.insert(QStringLiteral("skyBoxShown"), s.skyBoxShown);
			stateObj.insert(QStringLiteral("skyBoxHDRIEnabled"), s.skyBoxHDRIEnabled);
			stateObj.insert(QStringLiteral("skyBoxFolderPath"), s.skyBoxFolderPath);
			stateObj.insert(QStringLiteral("skyBoxBlurPercent"), s.skyBoxBlurPercent);
			stateObj.insert(QStringLiteral("skyBoxFOV"), s.skyBoxFOV);
			stateObj.insert(QStringLiteral("skyBoxZRotationDegrees"), s.skyBoxZRotationDegrees);

			// A custom skybox folder and a custom floor texture are files outside the session: embed them, so the session still
			// shows them on a machine (or after a move) where the original path is gone. Built-in presets are not embedded.
			if (isCustomSkyboxFolder(s.skyBoxFolderPath))
			{
				auto cached = embeddedSkyboxFiles.constFind(s.skyBoxFolderPath);
				if (cached == embeddedSkyboxFiles.constEnd())
				{
					static const QStringList kSkyboxImageSuffixes = {
						QStringLiteral("png"), QStringLiteral("jpg"), QStringLiteral("jpeg"), QStringLiteral("bmp"),
						QStringLiteral("tga"), QStringLiteral("hdr"), QStringLiteral("exr"), QStringLiteral("tif"),
						QStringLiteral("tiff"), QStringLiteral("webp") };
					QJsonArray files;
					const QFileInfoList entries = QDir(s.skyBoxFolderPath).entryInfoList(QDir::Files | QDir::Readable, QDir::Name);
					for (const QFileInfo& entry : entries)
					{
						if (!kSkyboxImageSuffixes.contains(entry.suffix().toLower()))
							continue;
						const int bufferView = embedFileInImageChunk(package, entry.absoluteFilePath());
						if (bufferView < 0)
							continue;
						QJsonObject fileObj;
						fileObj.insert(QStringLiteral("name"), entry.fileName());
						fileObj.insert(QStringLiteral("bufferView"), bufferView);
						files.append(fileObj);
					}
					cached = embeddedSkyboxFiles.insert(s.skyBoxFolderPath, files);
				}
				if (!cached.value().isEmpty())
					stateObj.insert(QStringLiteral("skyBoxEmbedded"), QJsonObject{ { QStringLiteral("files"), cached.value() } });
			}
			if (!s.floorTexturePath.isEmpty())
			{
				auto cached = embeddedFloorTextures.constFind(s.floorTexturePath);
				if (cached == embeddedFloorTextures.constEnd())
					cached = embeddedFloorTextures.insert(s.floorTexturePath, embedFileInImageChunk(package, s.floorTexturePath));
				if (cached.value() >= 0)
					stateObj.insert(QStringLiteral("floorTextureEmbedded"), QJsonObject{
						{ QStringLiteral("name"), QFileInfo(s.floorTexturePath).fileName() },
						{ QStringLiteral("bufferView"), cached.value() } });
			}

			stateObj.insert(QStringLiteral("floorTextureShown"), s.floorTextureShown);
			stateObj.insert(QStringLiteral("floorTexturePath"), s.floorTexturePath);
			stateObj.insert(QStringLiteral("floorTexRepeatS"), s.floorTexRepeatS);
			stateObj.insert(QStringLiteral("floorTexRepeatT"), s.floorTexRepeatT);
			stateObj.insert(QStringLiteral("floorOffsetPercent"), s.floorOffsetPercent);
			stateObj.insert(QStringLiteral("shadowQuality"), s.shadowQuality);
			stateObj.insert(QStringLiteral("reflectionsEnabled"), s.reflectionsEnabled);
			stateObj.insert(QStringLiteral("shadowsEnabled"), s.shadowsEnabled);
			stateObj.insert(QStringLiteral("selfShadowsEnabled"), s.selfShadowsEnabled);
			stateObj.insert(QStringLiteral("shadowCatcherDarkness"), static_cast<double>(s.shadowCatcherDarkness));
			stateObj.insert(QStringLiteral("shadowCatcherBaseColor"), QJsonArray{
				s.shadowCatcherBaseColor.x(), s.shadowCatcherBaseColor.y(), s.shadowCatcherBaseColor.z()});
			stateObj.insert(QStringLiteral("shadowCatcherMetalness"), static_cast<double>(s.shadowCatcherMetalness));
			stateObj.insert(QStringLiteral("shadowCatcherRoughness"), static_cast<double>(s.shadowCatcherRoughness));

			stateObj.insert(QStringLiteral("environmentEnabled"), s.environmentEnabled);
			stateObj.insert(QStringLiteral("iblEnabled"), s.iblEnabled);
			stateObj.insert(QStringLiteral("envMapExposureStops"), s.envMapExposureStops);
			stateObj.insert(QStringLiteral("iblExposureStops"), s.iblExposureStops);

			stateObj.insert(QStringLiteral("defaultLightsEnabled"), s.defaultLightsEnabled);
			stateObj.insert(QStringLiteral("punctualLightsEnabled"), s.punctualLightsEnabled);
			stateObj.insert(QStringLiteral("showLights"), s.showLights);
			stateObj.insert(QStringLiteral("defaultLightColor"), QJsonArray{
				s.defaultLightColor.x(), s.defaultLightColor.y(), s.defaultLightColor.z(), s.defaultLightColor.w()});
			stateObj.insert(QStringLiteral("defaultLightOffset"), QJsonArray{
				s.defaultLightOffset.x(), s.defaultLightOffset.y(), s.defaultLightOffset.z()});

			stateObj.insert(QStringLiteral("hdrToneMapping"), s.hdrToneMapping);
			stateObj.insert(QStringLiteral("hdrToneMappingMode"), s.hdrToneMappingMode);
			stateObj.insert(QStringLiteral("gammaCorrection"), s.gammaCorrection);
			stateObj.insert(QStringLiteral("screenGamma"), s.screenGamma);

			stateObj.insert(QStringLiteral("bgTopColor"), stateColorToJson(s.bgTopColor));
			stateObj.insert(QStringLiteral("bgBotColor"), stateColorToJson(s.bgBotColor));
			statesJson.append(stateObj);
		}
		package.document.mvfSession.insert(QStringLiteral("sceneStates"), statesJson);
	}

	// Note: user-captured views ("Capture View" in the Cameras tab) need no
	// separate save block - they're regular GltfCameraData under
	// SceneGraph's synthetic capturedViewsSourceFileKey() bucket, so the
	// cameraDataByFile collection above (built from filesWithGltfCameras())
	// already includes and saves them like any other file's cameras.

	// Whole block guarded, not each call individually (confirmed via
	// clang-analyzer: fixing the getMeshStore() null-deref above let its
	// path-sensitive analysis reach this far and flag every one of these
	// as the same unguarded-_viewportWidget bug) - viewerState only reads
	// _viewportWidget and writes into local/package objects, no other
	// side effects, so there's nothing meaningful to save here at all
	// without a viewport, matching the explodedViews/activeGltfCamera
	// blocks just above.
	if (_viewportWidget)
		package.document.mvfSession.insert(QStringLiteral("viewerState"), buildViewerStateJson());

	// ---- Per-file punctual light data ----
	// Save the ORIGINAL parsed positions together with each light's display
	// name and enabled flag, grouped by source file.  Mesh user TRS is saved
	// separately (meshTrs in primitive extras); on load the light positions
	// are re-derived from parsed positions + restored mesh TRS by
	// updatePunctualLights(), so baking the transform here would apply it
	// twice.  The flat "lights" key written by older versions is superseded.
	if (_viewportWidget && _sceneGraph)
	{
		const QStringList lightFiles = _sceneGraph->filesWithLights();

		if (!lightFiles.isEmpty())
		{
			// Helper to serialise one GPULight
			auto gpuLightToJson = [](const GPULight& gl) -> QJsonObject {
				return QJsonObject{
					{QStringLiteral("type"),         gl.type},
					{QStringLiteral("range"),        static_cast<double>(gl.range)},
					{QStringLiteral("intensity"),    static_cast<double>(gl.intensity)},
					{QStringLiteral("innerConeCos"), static_cast<double>(gl.innerConeCos)},
					{QStringLiteral("outerConeCos"), static_cast<double>(gl.outerConeCos)},
					{QStringLiteral("color"),        QJsonArray{gl.color.x, gl.color.y, gl.color.z}},
					{QStringLiteral("position"),     QJsonArray{gl.position.x, gl.position.y, gl.position.z}},
					{QStringLiteral("direction"),    QJsonArray{gl.direction.x, gl.direction.y, gl.direction.z}},
				};
			};

			QJsonArray fileArray;
			for (const QString& sourceFile : lightFiles)
			{
				const GltfLightData& ld = _sceneGraph->lightDataForFile(sourceFile);
				if (ld.isEmpty())
					continue;

				QJsonObject fileObj;
				fileObj.insert(QStringLiteral("sourceFile"), sourceFile);

				QJsonArray lightsArr;
				for (int li = 0; li < ld.lights.size(); ++li)
				{
					const GltfLightEntry& entry = ld.lights[li];

					QJsonObject lightObj;
					lightObj.insert(QStringLiteral("name"),    entry.name);
					lightObj.insert(QStringLiteral("enabled"), entry.enabled);
					lightObj.insert(QStringLiteral("gpuLight"), gpuLightToJson(entry.gpuLight));
					lightsArr.append(lightObj);
				}

				fileObj.insert(QStringLiteral("lights"), lightsArr);
				fileArray.append(fileObj);
			}

			if (!fileArray.isEmpty())
				package.document.mvfSession.insert(
					QStringLiteral("punctualLightsByFile"), fileArray);
		}
	}

	// Files embedded above grew the IMGS chunk after Mvf::buildMVFPackage() recorded its length: bring the metadata back in line.
	if (package.document.buffers.size() > 1 && !package.imageChunk.isEmpty())
	{
		QJsonObject imageBuffer = package.document.buffers.at(1).toObject();
		imageBuffer.insert(QStringLiteral("byteLength"), static_cast<qint64>(package.imageChunk.size()));
		package.document.buffers.replace(1, imageBuffer);
		package.document.mvfSession.insert(QStringLiteral("imageChunkPresent"), true);
	}

	return package;
}

bool ModelViewer::saveToFile(const QString& fileName)
{
	// Flush any unsaved material-panel changes to the mesh before building the MVF package.
	// The panel works on a copy of the mesh material; changes become visible in the viewport
	// via texture-cache warming but the mesh's stored material is only updated when the user
	// explicitly clicks Apply.  Silently committing the current panel state here ensures that
	// "save without clicking Apply" still captures the intended textures/properties.
	if (!_currentEditingMeshUuid.isNull())
	{
		const Material* panelMat = predefinedMaterialsPanel->material();
		if (panelMat && _viewportWidget)
		{
			SceneMesh* mesh = _viewportWidget->getMeshByUuid(_currentEditingMeshUuid);
			if (mesh)
			{
				_viewportWidget->makeCurrent();
				Material resolved = ViewportWidget::resolveMaterialTextures(_viewportWidget, *panelMat);
				resolved.setIsGLTFMaterial(true);
				mesh->setMaterial(resolved);
				mesh->setTextureMaps(resolved);
			}
		}
	}

	const Mvf::MVFPackage package = buildMVFPackage();
	const QByteArray jsonPayload = Mvf::toJsonBytes(package.document);
	const QByteArray& geometryPayload = package.geometryChunk;
	const QByteArray& imagePayload = package.imageChunk;

	Mvf::Header header;
	header.fileLength = static_cast<quint32>(
		sizeof(quint32) * 4 +
		sizeof(quint32) * 2 + jsonPayload.size() +
		sizeof(quint32) * 2 + geometryPayload.size() +
		sizeof(quint32) * 2 + imagePayload.size());

	const auto writeAll = [&](QIODevice& device) {
		QDataStream out(&device);
		return Mvf::writeHeader(out, header)
			&& Mvf::writeChunk(out, Mvf::ChunkType::Json, jsonPayload)
			&& Mvf::writeChunk(out, Mvf::ChunkType::Geometry, geometryPayload)
			&& Mvf::writeChunk(out, Mvf::ChunkType::Images, imagePayload)
			&& out.status() == QDataStream::Ok;
	};

	QSaveFile file(fileName);
	if (!file.open(QIODevice::WriteOnly))
		return false;
	if (!(writeAll(file) && file.commit()))
		return false;

	// Textures (and skybox / floor images) that could not be embedded stay as a path to the original only: say so, once, with
	// the first few names, so a missing texture on another machine does not come as a surprise.
	if (!package.skippedImages.isEmpty())
	{
		QStringList unique;
		for (const QString& path : package.skippedImages)
			if (!unique.contains(path))
				unique.append(path);
		qWarning() << "MVF save:" << unique.size() << "image file(s) could not be embedded:" << unique;
		QStringList shown;
		for (int i = 0; i < unique.size() && i < 8; ++i)
			shown.append(QFileInfo(unique.at(i)).fileName().isEmpty() ? unique.at(i) : QFileInfo(unique.at(i)).fileName());
		QString text = tr("The file was saved, but %n image file(s) could not be read and are not stored in it. "
			"They will be missing wherever the original files are not available.", nullptr, unique.size());
		text += QStringLiteral("\n\n") + shown.join(QLatin1Char('\n'));
		if (unique.size() > shown.size())
			text += QStringLiteral("\n") + tr("... and %1 more").arg(unique.size() - shown.size());
		QMessageBox::warning(this, tr("Some images were not embedded"), text);
	}
	return true;
}

void ModelViewer::setMaterialToSelectedItems(const Material& mat)
{
	_material = mat;
	std::vector<int> ids = getSelectedIDs();
	_viewportWidget->setMaterialToObjects(ids, mat);
	_viewportWidget->updateView();
	updateControls();
}

void ModelViewer::setTexturesToSelectedItems(const Material& mat)
{
	if (checkForActiveSelection())
	{
		_material = mat;
		std::vector<int> ids = getSelectedIDs();
		_viewportWidget->setTexturesToObjects(ids, mat);
		_viewportWidget->updateView();
	}
}

void ModelViewer::setTextureSamplersToSelectedItems(const Material* material, Material::TextureType type)
{
	if (!_viewportWidget) return;
	_viewportWidget->synchronizeTextureCache(material, type);
}

void ModelViewer::switchToRealisticRendering()
{
	_viewportWidget->setRealismEnabled(true);
}

void ModelViewer::onDisplayModeChanged(int mode)
{
	visualizationEnvironmentPanel->onDisplayModeChanged(mode);
}

// PBR and path tracing exist to show MODELS realistically (reflections, shadows, glass). A Simulation result or a 3D plot is drawn with flat,
// unlit colours in every mode - the colour map is what carries the data - so those modes change nothing about how it reads and only cost
// rendering time (and, for path tracing, noise and waiting). Say so in the status bar, without interrupting, when the user picks one of them
// in a document that has such data.
void ModelViewer::requestRenderingMode(const QString& mode)
{
	const bool realistic = mode == QLatin1String("PBR") || mode == QLatin1String("RayTraced");
	const bool hasAnalysisData = hasSimulationResults() || !_plot3DSessions.isEmpty();
	// Only when the mode actually changes: choosing PBR while already in PBR (or path tracing while it is armed) is not a switch.
	const bool changing = _viewportWidget
		&& (mode == QLatin1String("RayTraced") ? !_viewportWidget->isRayTracedRenderingModeArmed()
		                                        : (_viewportWidget->isRayTracedRenderingModeArmed()
		                                           || _viewportWidget->getRenderingMode() != RenderingMode::PHYSICALLY_BASED_RENDERING));
	onRenderingModeSelected(mode);
	if (realistic && hasAnalysisData && changing)
	{
		// The status bar holds one clipped line, so it gets the short version and a balloon above it the explanation.
		MainWindow::showStatusMessage(tr("This rendering mode adds little for Simulation results and 3D plots."), 15000);
		MainWindow::showStatusBalloon(mode == QLatin1String("RayTraced")
			? tr("Path tracing is meant for realistic images of models: reflections, shadows and glass. The colours of a Simulation result or a 3D plot "
			     "are drawn flat in every mode, so it does not change how they read - it only takes longer, and the image has to converge before it "
			     "is clean.\n\nStandard shading suits results and plots better.")
			: tr("Physically based rendering is meant for realistic views of models: reflections, shadows and glass. The colours of a Simulation "
			     "result or a 3D plot are drawn flat in every mode, so it does not change how they read - it only costs rendering time.\n\n"
			     "Standard shading suits results and plots better."));
	}
}

void ModelViewer::onRenderingModeSelected(const QString& mode)
{
	if (mode == "ADS")
	{
		_viewportWidget->disarmRayTracedRenderingMode();
		_viewportWidget->setRenderingMode(RenderingMode::ADS_BLINN_PHONG);
		visualizationEnvironmentPanel->setPBRLightingMode(false);

		// Explicitly switch Realistic rendering off - ADS is the one mode
		// that must NOT inherit whatever Floor/InfinitePlane +
		// shadows/reflections/env-map state PBR or Ray-Traced left behind.
		// This fires onDisplayModeChanged() with realShaded=false, which
		// (via its existing realShaded-gated defaults) forces GroundMode::
		// None and turns shadows/reflections/env-map/default-lights off, all
		// in one pass - restoreDefaultLightsForAds() right after then
		// overrides just the lights back on for ADS specifically (see its
		// own doc comment for why ADS needs lights but not the rest of
		// realism).
		_viewportWidget->setRealismEnabled(false);
		visualizationEnvironmentPanel->restoreDefaultLightsForAds();
	}
	else if (mode == "PBR")
	{
		_viewportWidget->disarmRayTracedRenderingMode();
		_viewportWidget->setRenderingMode(RenderingMode::PHYSICALLY_BASED_RENDERING);
		visualizationEnvironmentPanel->setPBRLightingMode(true);
		_viewportWidget->setSkyBoxTextureHDRI(true);
		switchToRealisticRendering();
	}
	else if (mode == "RayTraced")
	{
		// Ray-traced mode shows the same PBR raster feed while interacting
		// (identical setup to selecting PBR outright) and layers in a
		// progressively-converging ray-traced image once the camera settles
		// - see ViewportWidget::armRayTracedRenderingMode().
		_viewportWidget->setRenderingMode(RenderingMode::PHYSICALLY_BASED_RENDERING);
		visualizationEnvironmentPanel->setPBRLightingMode(true);
		_viewportWidget->setSkyBoxTextureHDRI(true);
		switchToRealisticRendering();

		// Mirrors onDisplayModeChanged()'s own mode-defining default (Floor +
		// default lights on, unconditionally re-asserted on every switch into
		// realistic shading) but for Ray-Traced mode specifically:
		// GroundMode::InfinitePlane (the shadow-catcher floor) instead of
		// Floor, plus default lights off - a shadow-catcher floor lit only by
		// the flat default headlight looks wrong compared to real
		// environment/skybox lighting. Called BEFORE armRayTracedRenderingMode()
		// (not after) so the FIRST interactive PT session/snapshot it builds
		// already reflects GroundMode::InfinitePlane - calling this after arm()
		// meant the first snapshot got built with whatever groundMode was
		// active before (Floor/None), and setGroundMode()'s own
		// notifyRayTracedSceneMutated() call then had to tear that
		// freshly-armed session down and rebuild it a moment later just to
		// pick up the shadow-catcher floor, instead of getting it right the
		// first time. radioButtonGroundInfinitePlane's own
		// isRayTracedRenderingModeArmed()-gated enablement is still correct
		// by the time this function returns - the unconditional
		// updateControlDependencies() call at the end of this whole function
		// re-evaluates it once armRayTracedRenderingMode() below has actually
		// run.
		visualizationEnvironmentPanel->applyRayTracedGroundDefaultsOnce();

		_viewportWidget->armRayTracedRenderingMode();
	}
	// Update toolbar button to reflect the new rendering mode
	_viewportWidget->getViewToolbar()->updateRenderingModeButton(mode);
	updateControls();
	// Explicit call (not just relying on ViewportWidget::renderingModeChanged) -
	// the "RayTraced" branch above calls armRayTracedRenderingMode() AFTER
	// setRenderingMode(), so a signal fired from setRenderingMode() would
	// re-evaluate radioButtonGroundInfinitePlane's isRayTracedRenderingModeArmed()
	// gate one step too early or on the previous state. This call happens
	// after every branch's arm/disarm has already run, so it's always correct.
	visualizationEnvironmentPanel->updateControlDependencies();
	_viewportWidget->update();
}

void ModelViewer::onTextureCacheCleared()
{
	if (_viewportWidget)
	{
		_viewportWidget->clearTextureCache();
	}
}

void ModelViewer::onPredefinedMaterialSelected(const Material& mat)
{
	// Material application is now handled by MaterialPropertiesPanel.
	Q_UNUSED(mat);
}

void ModelViewer::onCustomMaterialApplied(const Material& mat)
{
	if (!checkForActiveSelection())
		return;

	QApplication::setOverrideCursor(Qt::WaitCursor);

	QVector<QUuid> uuids;
	std::vector<int> ids = getSelectedIDs();
	for (int id : ids)
	{
		QUuid uuid = _viewportWidget->getUuidByIndex(id);
		if (!uuid.isNull())
			uuids.append(uuid);
	}

	QString materialName = "Custom Material";

	_undoStack->push(new ApplyMaterialCommand(
		this, _viewportWidget, uuids, mat, materialName
	));

	QApplication::restoreOverrideCursor();
	offerUvGenerationForTexturedMeshes(uuids);
}

void ModelViewer::applyMeshMaterial(const QUuid& meshUuid, const Material& material)
{
	Q_UNUSED(meshUuid);

	std::vector<int> selectedIds = getSelectedIDs();
	QVector<QUuid> selectedUuids;
	for (int id : selectedIds)
	{
		QUuid uuid = _viewportWidget->getUuidByIndex(id);
		if (!uuid.isNull())
			selectedUuids.append(uuid);
	}

	QString materialName = "Mesh Material";
	_undoStack->push(new ApplyMaterialCommand(
		this, _viewportWidget, selectedUuids, material, materialName));
	offerUvGenerationForTexturedMeshes(selectedUuids);

	_currentEditingMeshUuid = QUuid();

	QApplication::restoreOverrideCursor();
}

void ModelViewer::setEyedropperArmed(bool armed)
{
	_viewportWidget->setEyedropperArmed(armed);
}

void ModelViewer::onEyedropperMaterialSampled(const Material& material, const QString& sourceMeshName)
{
	// Unlike editMeshMaterial()'s createUnsavedMaterialFromMesh() flow, this
	// is deliberately volatile/in-memory only - no "Mesh Materials" tree
	// entry, no unsaved-material bookkeeping. The eyedropper is a quick
	// sample-and-apply gesture, not an invitation to start editing/saving a
	// library entry.
	predefinedMaterialsPanel->bindEyedropperSample(material, sourceMeshName);
	showPredefinedMaterialsPage();
}

void ModelViewer::applyEyedropperStroke(const QVector<QUuid>& targetUuids, const Material& material)
{
	if (targetUuids.isEmpty())
		return;

	// ApplyMaterialCommand already batch-applies a QVector<QUuid> in one
	// command, so this gives one undo entry per brush stroke with no new
	// command class needed - same as applyMeshMaterial() above.
	_undoStack->push(new ApplyMaterialCommand(
		this, _viewportWidget, targetUuids, material, material.name(), tr("Apply Material (Eyedropper)")));
	offerUvGenerationForTexturedMeshes(targetUuids);
}

void ModelViewer::replaceMaterial(const QVector<QUuid>& meshUuids, const Material& newMaterial)
{
	if (meshUuids.isEmpty())
		return;

	// Same ApplyMaterialCommand batching as applyEyedropperStroke() above -
	// every listed mesh gets the new material in one undo step. Called from
	// FilterByMaterialDialog's "Replace With..." context menu action.
	_undoStack->push(new ApplyMaterialCommand(
		this, _viewportWidget, meshUuids, newMaterial, newMaterial.name(), tr("Replace Material")));
	offerUvGenerationForTexturedMeshes(meshUuids);
}

void ModelViewer::onTexturesApplied(const Material* mat)
{
	Q_UNUSED(mat);
}

UVDialogResult ModelViewer::askUserForUVMethod(QWidget* parent)
{
	UVDialogResult result;

	UVPromptDialog dialog(parent);

	if (dialog.exec() == QDialog::Accepted)
	{
		UVPromptDialog::Choice choice = dialog.selectedChoice();
		if (choice == UVPromptDialog::Choice::Planar)
		{
			result.method = UVMethod::Planar;
		}
		else if (choice == UVPromptDialog::Choice::Cylindrical)
		{
			result.method = UVMethod::Cylindrical;
		}
		else if (choice == UVPromptDialog::Choice::Spherical)
		{
			result.method = UVMethod::Spherical;
		}
		else if (choice == UVPromptDialog::Choice::Angular)
		{
			result.method = UVMethod::AngleBased;
		}
		else if (choice == UVPromptDialog::Choice::Hybrid)
		{
			result.method = UVMethod::Hybrid;
		}
		else if (choice == UVPromptDialog::Choice::Smart)
		{
			result.method = UVMethod::AngleBasedSmartUV;
		}
		else if (choice == UVPromptDialog::Choice::SmartProject)
		{
			result.method = UVMethod::SmartProject;
		}
		else
		{
			result.method = UVMethod::None; // Skip UV generation			
		}
	}
	else
	{
		result.method = UVMethod::None; // User cancelled	
	}

	if (dialog.rememberChoiceChecked())
	{
		QSettings settings(QCoreApplication::organizationName(), QCoreApplication::applicationName());
		settings.setValue("RememberUVMethod", true);
		settings.setValue("UVMethod", static_cast<int>(result.method));
	}

	return result;
}

bool ModelViewer::hasUndo() const
{
	return _undoStack && _undoStack->canUndo();
}

bool ModelViewer::hasRedo() const
{
	return _undoStack && _undoStack->canRedo();
}

void ModelViewer::undo()
{
	if (_undoStack)
		_undoStack->undo();
}

void ModelViewer::redo()
{
	if (_undoStack)
		_undoStack->redo();
}

void ModelViewer::setSelectionWithUndo(const QSet<int>& newSelection, const void* mergeSource)
{
	// Create and push the undo command.
	// Note: push() automatically calls redo() on the command.
	const QString label = newSelection.isEmpty() ? tr("Deselect") : tr("Select");
	_undoStack->push(new SelectionCommand(this, _viewportWidget, newSelection, label, mergeSource));
}

void ModelViewer::setSelectionWithoutUndo(const QSet<int>& selection)
{
	treeWidgetModel->setSelectionByIndices(selection);
	handleTreeWidgetSelectionChanged();
}

void ModelViewer::setSelectionWithoutUndo(const QSet<QUuid>& uuids)
{
	treeWidgetModel->setSelectionByUuids(uuids);
	handleTreeWidgetSelectionChanged();
}

QSet<QUuid> ModelViewer::getVisibleUuids() const
{
	return _visibleMeshUuids;
}

void ModelViewer::setVisibilityWithUndo(const QSet<QUuid>& newVisibleUuids,
	const QString& commandText)
{
	// Create and push the undo command
	// Note: push() automatically calls redo() on the command
	_undoStack->push(new VisibilityCommand(this, _viewportWidget,
		newVisibleUuids, commandText));
}

void ModelViewer::setVisibilityWithoutUndo(const QSet<QUuid>& visibleUuids)
{
	QSet<QUuid> changedUuids = _visibleMeshUuids - visibleUuids;
	changedUuids.unite(visibleUuids - _visibleMeshUuids);
	_visibleMeshUuids = visibleUuids;
	applyVisibleMeshState(true, true, changedUuids);
	refreshPlot3DAxes();
}

QSet<QUuid> ModelViewer::collectVisibleUuidsFromDisplayList() const
{
	QSet<QUuid> visibleUuids;
	// The LOGICAL visible set: the primary list, which is what the document means by "visible" and what the MVF saves. While the View toolbar's
	// swap is on, what is on screen is the hidden list (currentVisibleObjectIds()); reading that here made updateDisplayList() (run after a mesh
	// tool) take the hidden meshes as the new visible set. setDisplayList() then turns swap off, so the swapped view was committed.
	for (int id : _viewportWidget->getDisplayedObjectsIds())
	{
		QUuid uuid = _viewportWidget->getUuidByIndex(id);
		if (!uuid.isNull())
			visibleUuids.insert(uuid);
	}

	if (visibleUuids.isEmpty() &&
	    !_viewportWidget->isVisibleSwapped() &&
	    _viewportWidget->getHiddenObjectsIds().empty())
	{
		const auto& store = _viewportWidget->getMeshStore();
		for (size_t i = 0; i < store.size(); ++i)
		{
			QUuid uuid = _viewportWidget->getUuidByIndex(static_cast<int>(i));
			if (!uuid.isNull())
				visibleUuids.insert(uuid);
		}
	}

	return visibleUuids;
}

void ModelViewer::refreshViewportDisplayList()
{
	const bool shouldAutoFit = _viewportWidget->autoFitViewOnUpdate();
	_viewportWidget->setAutoFitViewOnUpdate(false);
	_viewportWidget->setDisplayList(visibleIndicesFromState());
	_viewportWidget->setAutoFitViewOnUpdate(shouldAutoFit);
}

std::vector<int> ModelViewer::visibleIndicesFromState() const
{
	std::vector<int> ids;
	const auto& store = _viewportWidget->getMeshStore();
	ids.reserve(store.size());

	for (size_t i = 0; i < store.size(); ++i)
	{
		QUuid uuid = _viewportWidget->getUuidByIndex(static_cast<int>(i));
		if (_visibleMeshUuids.contains(uuid))
			ids.push_back(static_cast<int>(i));
	}

	return ids;
}

void ModelViewer::updateVisibilityUiFromState()
{
	float range = _viewportWidget->getBoundingSphere().getRadius() * 4.0f;
	float offset = _viewportWidget->getFloorSize() * 1.25f;
	visualizationEnvironmentPanel->updateLightPositionRanges(range, offset);

	const int count = static_cast<int>(_viewportWidget->currentVisibleObjectIds().size());
	labelMeshCount->setText(count > 0 ? tr("No of Meshes: %1").arg(count) : QString());
	emit visibleMeshCountChanged(count);
}

void ModelViewer::applyVisibleMeshState(bool syncTree,
                                        bool deferTreeSync,
                                        const QSet<QUuid>& changedUuids)
{
	if (!_viewportWidget)
		return;

	VisibilityLap lapApply("applyVisibleMeshState total");
	{
		std::vector<int> ids;
		{
			VisibilityLap lap("visibleIndicesFromState");
			ids = visibleIndicesFromState();
		}
		VisibilityLap lap("setDisplayList");
		_viewportWidget->setDisplayList(ids);
	}
	{
		VisibilityLap lap("updateVisibilityUiFromState");
		updateVisibilityUiFromState();
	}

	if (syncTree)
	{
		constexpr int kTargetedTreeSyncThreshold = 128;
		const bool useTargetedSync =
			!changedUuids.isEmpty() &&
			changedUuids.size() <= kTargetedTreeSyncThreshold;

		if (useTargetedSync)
		{
			++_treeVisibilitySyncGeneration; // invalidate any pending full sync
			_treeVisibilityDirty = false;
			treeWidgetModel->setVisibilityDelta(changedUuids, _visibleMeshUuids);
		}
		else if (deferTreeSync)
		{
			_treeVisibilityDirty = true;
			scheduleTreeVisibilitySync();
		}
		else
		{
			_treeVisibilityDirty = false;
			syncTreeVisibilityFromModel();
		}
		if (treeWidgetModel->isRebuildInProgress())
			_syncTreeVisibilityAfterRebuild = true;
	}
}

void ModelViewer::scheduleTreeRebuild(int delayMs)
{
	const int generation = ++_treeRebuildGeneration;
	_treeRebuildPending = true;
	QPointer<ModelViewer> self(this);
	QTimer::singleShot(delayMs, this, [self, generation]() {
		if (!self)
			return;
		if (self->_treeRebuildGeneration != generation)
			return;
		self->rebuildTreeFromCurrentState();
	});
}

void ModelViewer::rebuildTreeFromCurrentState()
{
	_treeRebuildPending = false;
	treeWidgetModel->rebuild();
	syncTreeVisibilityFromModel();
	// The rebuilt tree takes its checkboxes from the old tree, and checks every mesh when none of them was checked (all hidden). With some
	// meshes hidden, the document's visible set is applied again when the rebuild completes.
	if (_viewportWidget && static_cast<size_t>(_visibleMeshUuids.size()) < _viewportWidget->getMeshStore().size())
		_syncTreeVisibilityAfterRebuild = true;
	// updateMeshTools() deliberately NOT called here - rebuild() only starts
	// an async batched reconstruction, so the tree/selection aren't restored
	// yet at this point. It's connected to SceneTreeWidget::rebuildComplete
	// instead (see the constructor), which fires once the restore genuinely
	// finishes.
}

void ModelViewer::scheduleTreeVisibilitySync(int delayMs)
{
	const int generation = ++_treeVisibilitySyncGeneration;
	const QSet<QUuid> snapshot = _visibleMeshUuids;
	QPointer<ModelViewer> self(this);
	QTimer::singleShot(delayMs, this, [self, generation, snapshot]() {
		if (!self)
			return;
		if (self->_treeVisibilitySyncGeneration != generation)
			return;
		if (self->_visibleMeshUuids != snapshot)
			return;
		self->syncTreeVisibilityFromModel();
		});
}

void ModelViewer::syncTreeVisibilityFromModel()
{
	_treeVisibilityDirty = false;
	VisibilityLap lap("tree setVisibilityByUuids");
	treeWidgetModel->setVisibilityByUuids(_visibleMeshUuids);
}

void ModelViewer::editMeshMaterial()
{
	// Check for active selection (shows "Please select an object first" if none)
	if (!checkForActiveSelection())
		return;

	// Get selected mesh IDs
	std::vector<int> selectedIds = getSelectedIDs();
	if (selectedIds.empty())
		return;

	// Edit FIRST selected mesh (but Apply will apply to ALL selected)
	int firstMeshId = selectedIds[0];
	QUuid meshUuid = _viewportWidget->getUuidByIndex(firstMeshId);
	if (meshUuid.isNull())
		return;

	// Get the mesh and its material
	SceneMesh* mesh = _viewportWidget->getMeshByUuid(meshUuid);
	if (!mesh)
		return;

	// Capture mesh UUID for later (when Apply is clicked)
	_currentEditingMeshUuid = meshUuid;

	// Get mesh's current material
	Material meshMaterial = mesh->getMaterial();
	QString meshName = mesh->getName();

	// Create unsaved material from mesh's material
	predefinedMaterialsPanel->createUnsavedMaterialFromMesh(meshName, meshMaterial);

	// Set the editing mesh UUID in the panel
	predefinedMaterialsPanel->setEditingMeshUuid(meshUuid);

	// Show material properties panel
	showPredefinedMaterialsPage();

	// Status feedback
	if (selectedIds.size() > 1) {
		MainWindow::showStatusMessage(
			QString(tr("Editing material of %1 (Apply will affect all %2 selected meshes)"))
			.arg(meshName).arg(selectedIds.size()));
	} else {
		MainWindow::showStatusMessage(tr("Editing material of %1").arg(meshName));
	}
}

void ModelViewer::showImportUnitsDialog(SceneNode* fileNode)
{
	if (!fileNode)
		return;

	ImportUnitsDialog dialog(this, fileNode, this);
	dialog.exec();
}

void ModelViewer::executeToolCommand(const QString& command)
{
    if (executeMeshToolCommand(command)) return;
    // Both the menu and this document's toolbar use the same entry point.
    if (command == QLatin1String("measure")) openMeasurementDialog();
    else if (command == QLatin1String("annotate")) openAnnotationDialog();
    else if (command == QLatin1String("analysis")) openSurfaceAnalysisDialog();
    else if (command == QLatin1String("curvature") || command == QLatin1String("thickness") || command == QLatin1String("deviation")) openSurfaceAnalysisDialog(command);
    else if (command == QLatin1String("shrink")) openShrinkWrapDialog();
    else if (command == QLatin1String("subdivide")) openSubdivisionDialog();
    else if (command == QLatin1String("reconstruct")) openReconstructSurfaceDialog();
    else if (command == QLatin1String("repair")) openRepairMeshDialog();
    else if (command == QLatin1String("fill")) openFillHolesDialog();
    else if (command == QLatin1String("simulation_open")) openSimulationResult();
    else if (command == QLatin1String("uv")) openUVGenerationDialog();
    else if (command == QLatin1String("mass")) openMassPropertiesDialog();
    else if (command == QLatin1String("report")) { ReportExportDialog dialog(this, this); dialog.exec(); }
    else if (command == QLatin1String("batch")) { BatchRenderViewsDialog dialog(this, this); dialog.exec(); }
    else if (command == QLatin1String("texture_debug")) showTextureDebugPanel();
}
