#pragma once

#include "EditUserLightCommand.h"
#include "GltfLightData.h"
#include <QTreeWidgetItem>
#include <QWidget>
#include <QVector3D>
#include <QVector4D>
#include <memory>

class QFrame;
class QLabel;

namespace Ui {
	class VisualizationEnvironmentPanel;
}

class ViewportWidget;
class ModelViewer;
class MaterialPreviewWidget;
class SceneGraph;
class SceneLightPropertiesPanel;

class VisualizationEnvironmentPanel : public QWidget
{
	Q_OBJECT

public:
	explicit VisualizationEnvironmentPanel(QWidget* parent = nullptr);
	// Workbench layout: collapsible sections, compact fields and a lower minimum width (Classic keeps the .ui design).
	void setCompactLayout(bool compact);
	~VisualizationEnvironmentPanel();

	// Initialization - MUST be called after panel is created
	void initialize(ModelViewer* modelViewer, ViewportWidget* viewportWidget);

	// Public accessors for ModelViewer to manage skybox state
	int getSkyBoxLDRIIndex() const { return _skyBoxLDRIIndex; }
	int getSkyBoxHDRIIndex() const { return _skyBoxHDRIIndex; }
	void setSkyBoxLDRIIndex(int index) { _skyBoxLDRIIndex = index; }
	void setSkyBoxHDRIIndex(int index) { _skyBoxHDRIIndex = index; }

	// Public method for ModelViewer to set PBR mode
	void setPBRLightingMode(bool enable);

	// Called by ModelViewer::onRenderingModeSelected()'s "RayTraced" branch,
	// BEFORE armRayTracedRenderingMode() (so the first interactive snapshot
	// already reflects these values) - the analogous mode-defining default
	// for Ray-Traced mode to what onDisplayModeChanged() already does for
	// Realistic/PBR mode (Floor + default lights on there), except this one
	// sets GroundMode::InfinitePlane (the path-tracer-only shadow-catcher
	// floor - see GroundMode::InfinitePlane's own doc comment) and turns
	// default lights off, since a shadow-catcher floor lit only by the flat
	// default headlight looks wrong compared to real environment/skybox
	// lighting. Unconditional, every time Ray-Traced mode is (re-)selected
	// via the toolbar/shortcut - not a one-time default. The user is still
	// free to change either afterward, for as long as they stay in
	// Ray-Traced mode; only the mode switch itself is authoritative (see
	// onDisplayModeChanged()'s identical doc comment for why an earlier
	// "only the first time" version of this was a bug, not a feature).
	void applyRayTracedGroundDefaultsOnce();

	// Called by ModelViewer::onRenderingModeSelected()'s "ADS" branch. ADS
	// never calls switchToRealisticRendering()/setRealismEnabled(), so
	// onDisplayModeChanged() (which re-asserts default lights on for every
	// ADS/PBR/Ray-Traced switch) never runs for it - without this, default
	// lights stayed off forever in ADS mode too, once a prior Ray-Traced
	// session had turned them off. Deliberately restores ONLY default
	// lights, not the rest of onDisplayModeChanged()'s realism-driven
	// defaults (floor/shadows/reflections/env-map) - ADS should not also
	// enable Realistic rendering itself.
	void restoreDefaultLightsForAds();

	// Set preview widget for updating on environment changes
	void setPreviewWidget(MaterialPreviewWidget* preview) { _previewWidget = preview; }

	// Called when geometry changes to update light position slider ranges
	void updateLightPositionRanges(float range, float offset);

	// Restore slider positions from a saved offset (e.g. on MVF load).
	// Clamps to the current slider range so stale values are handled gracefully.
	void restoreDefaultLightOffset(const QVector3D& offset);

	// Re-syncs checkBoxShadowMapping/checkBoxSelfShadows to match the
	// viewport's actual current state without re-emitting toggled() (which
	// would just call back into onShadowMappingStateChanged()/
	// onSelfShadowsChanged() and redundantly re-apply the same value) -
	// lets RtRenderDialog's own Shadows/Self Shadows checkboxes (a
	// convenience mirror of this same viewport-wide state) push a change
	// back to this panel when the user toggles them there instead of here.
	void syncShadowCheckboxes(bool shadowsEnabled, bool selfShadowsEnabled);

	// Restores the skybox rotation combo (preset axis) + fine slider (+/-45
	// degree offset around it) from a single saved angle (e.g. on viewerState
	// load) and applies it to the viewport. degrees can be any value - the
	// nearest of the 4 preset axes (0/90/180/270, spaced exactly 90 degrees
	// apart) is picked and the residual becomes the slider's offset, which by
	// construction always falls within the slider's +/-45 range.
	void restoreSkyBoxRotationDegrees(float degrees);
	// Shows the bound viewport's state in every control (signals blocked, nothing is applied back); see the definition.
	void syncFromViewport();

public slots:
	// ===== Light Color Buttons =====
	void onLightColorClicked();
	void onDefaultLightsClicked();

	// ===== Light Position Sliders =====
	void onLightPosXChanged(int value);
	void onLightPosYChanged(int value);
	void onLightPosZChanged(int value);

	// ===== Lighting Checkboxes =====
	void onDefaultLightsChanged(bool checked);
	void onShowLightsChanged(bool checked);
	void onIBLChanged(bool checked);

	// ===== Punctual Lights Tree =====
	// Rebuild the tree from SceneGraph light data; show/hide the group box.
	void refreshPunctualLightsTree();
	// Called when any tree item's check state changes — rebuilds GPU light list.
	void onPunctualLightItemChanged(QTreeWidgetItem* item, int column);

	// ===== Scene (user-added) lights =====
	// Add a light of `type` (LightType), delete the selected one, and keep the buttons' enabled state right.
	void addUserLight(LightType type);
	void deleteSelectedUserLight();
	void updateSceneLightButtons();
	// The tree's selection changed: select that light in the viewport.
	void onLightTreeSelectionChanged();
	// The viewport's selected light changed (or vanished): follow it in the tree and the properties panel.
	void onViewportLightSelectionChanged();
	// Show the selected light in the properties panel, or hide the panel when none is selected.
	void syncLightProperties();
	// An edit from the properties panel: apply it to the selected scene light through an undo command.
	void onLightPropertyEdited(const GltfLightEntry& entry, EditUserLightCommand::Field field);
	void aimSelectedLightAtCentre();
	// Put one property of the selected scene light (colour, intensity, range or the cone angles) back to its default.
	void resetSelectedLightProperty(EditUserLightCommand::Field field);
	// Clicking the selected light again (not its check box) deselects it, and clicking empty space in the tree does too.
	void onLightTreeItemClicked(QTreeWidgetItem* item);
	// Make the Default Light row's check box follow the Default Lights check box (which is also set with signals blocked).
	void syncDefaultLightRow();

	// ===== Skybox Controls =====
	void onSkyBoxStateChanged(bool checked);
	void onSkyBoxHDRIChanged(bool checked);
	void onSkyBoxBlurChanged(int value);
	void onSkyBoxFOVChanged(double value);
	// Preset axis combo (X+/X-/Y or Z +/-) - resets the fine offset slider
	// back to 0 degrees whenever a new preset is chosen (an accumulated
	// offset from the PREVIOUS preset wouldn't mean anything relative to a
	// different axis), then applies the combined angle.
	void onSkyBoxRotationPresetChanged(int index);
	// Fine +/-45 degree offset around whichever preset is currently selected.
	void onSkyBoxRotationFineChanged(int offsetDegrees);
	void onSkyBoxMapsChanged(int index);
	void onSkyBoxTextureClicked();

	// ===== Shadow Controls =====
	void onShadowMappingStateChanged(bool checked);
	void onSelfShadowsChanged(bool checked);
	void onShadowQualityChanged(int index);

	// ===== Floor Controls =====
	void onGroundModeChanged();
	void onFloorTextureStateChanged(bool checked);
	void onReflectionsChanged(bool checked);
	void onShadowDarknessChanged(int value);
	void onShadowCatcherColorClicked();
	void onShadowCatcherMetallicChanged(int value);
	void onShadowCatcherRoughnessChanged(int value);
	void onEnvMappingChanged(bool checked);
	void onFloorOffsetChanged(double value);
	void onRepeatSChanged(double value);
	void onRepeatTChanged(double value);
	void onFloorTextureClicked();

	// ===== HDR Controls =====
	void onHDRToneMappingStateChanged(bool checked);
	void onHDRToneMappingModeChanged(int index);
	void onEnvMapExposureChanged(double value);
	void onIBLExposureChanged(double value);

	// ===== Gamma Controls =====
	void onGammaCorrectionStateChanged(bool checked);
	void onScreenGammaChanged(double value);

	// ===== Default Values Button =====
	void onDefaultEnvValuesClicked();

	// ===== Skybox Preset Management =====
	void onLoadSkyBoxPresetMaps();

	// ===== Display Mode Changed Signal from ViewportWidget =====
	void onDisplayModeChanged(int mode);

	// ===== Camera Up-Axis =====
	void updateSkyBoxRotationLabels(bool zUp);

public:
	// Helper methods
	void connectSignalsAndSlots();
	void updateControlDependencies();
	void updateButtonStyles();
	void reloadSkyBoxPresets();
	void syncSkyBoxSelectionSilently();

private:
	// Member variables
	ModelViewer*    _modelViewer;
	ViewportWidget*       _viewportWidget;
	SceneGraph*     _sceneGraph  = nullptr;
	MaterialPreviewWidget* _previewWidget = nullptr;
	std::unique_ptr<Ui::VisualizationEnvironmentPanel> ui;
	bool _isInitialized;
	// Tracks the current SceneGraph::lightDataChanged connection so rebinding
	// to a different document's SceneGraph in initialize() can disconnect the
	// old one first instead of accumulating a new connection on every switch.
	QMetaObject::Connection _sceneGraphLightDataConnection;
	// Same idea, for the two ViewportWidget connections connectSignalsAndSlots()
	// used to make directly (back when it ran once per document instead of
	// once ever) - now rebound in initialize() on every call instead.
	QMetaObject::Connection _viewportCameraUpAxisConnection;
	QMetaObject::Connection _viewportRenderingModeConnection;

	// Build one file-level parent item + its light children.
	QTreeWidgetItem* makeLightFileItem(const QString& sourceFile) const;
	QTreeWidgetItem* makeLightLeafItem(const GltfLightEntry& entry, int lightIndex) const;

	// Combines comboBoxSkyBoxRotation's current preset (one of the 4 fixed
	// axis angles) with sliderSkyBoxRotationFine's current +/-45 degree
	// offset and applies the result to the viewport - the single place both
	// onSkyBoxRotationPresetChanged()/onSkyBoxRotationFineChanged() funnel
	// through, so the two controls can never disagree about how they combine.
	void applySkyBoxRotation();

	// State management - moved from ModelViewer
	int _skyBoxLDRIIndex;
	int _skyBoxHDRIIndex;

	// True when the active skybox came from onSkyBoxTextureClicked()'s
	// "Select Custom Map" folder browse rather than the preset combo box -
	// reloadSkyBoxPresets() must not stomp on it with a preset reload when
	// this is set (see reloadSkyBoxPresets()).
	bool _customSkyBoxActive = false;

	// Resize handle for treePunctualLights
	QFrame* _lightTreeResizeHandle = nullptr;
	qreal   _lightTreeDragStartY   = 0.0;
	int     _lightTreeDragStartH   = 0;

	// sliderLightPosX/Y/Z used to treat one integer slider tick as one whole
	// world-space unit of light offset (the slider's own int min/max WAS the
	// offset value, no conversion at all) - fine for typically-scaled models,
	// but a tiny glTF/GLB (bounding sphere radius a fraction like 0.05-0.1)
	// made updateLightPositionRanges()'s static_cast<int>(range) truncate
	// to 0, collapsing the slider's min/max to the same value and making it
	// completely dead - and even short of that collapse, one-unit-per-tick
	// is far too coarse a step for a model that small. Each axis's slider
	// now always spans a FIXED integer tick count (kLightSliderSteps below,
	// in VisualizationEnvironmentPanel.cpp) regardless of model scale, with
	// the actual real-world min value and per-tick step size recorded here -
	// see sliderTickToOffset()/offsetToSliderTick(). This also fixes the
	// opposite, previously-unnoticed problem for very LARGE models, which
	// got the same overly-coarse one-unit-per-tick granularity at the other
	// extreme.
	struct LightAxisSliderMapping
	{
		float floatMin = -1.0f;
		float unitsPerTick = 1.0f;
	};
	LightAxisSliderMapping _lightPosXMapping;
	LightAxisSliderMapping _lightPosYMapping;
	LightAxisSliderMapping _lightPosZMapping;
	// Whether the light is still at its default position (the slider midpoints, as Reset Lights sets them) is kept per document in
	// ViewportWidget::isLightOffsetDefault(): a range refresh for a new model re-centres the sliders and moves a default light with them,
	// and never moves a light the user placed or a saved offset restored.

	QTreeWidgetItem* _pressedLightItem = nullptr;       // the tree row under the last mouse press (compared only, never dereferenced)
	bool _pressedLightWasSelected = false;
	Qt::CheckState _pressedLightCheck = Qt::Unchecked;
	QLabel* _lightsAdsHint = nullptr;                   // "lights are ignored in ADS" note under the lights tree
	SceneLightPropertiesPanel* _lightProps = nullptr;   // numeric editor for the selected light, under the lights tree
	QMetaObject::Connection _viewportLightSelectionConnection;

	float sliderTickToOffset(const LightAxisSliderMapping& mapping, int tick) const;
	int offsetToSliderTick(const LightAxisSliderMapping& mapping, float offsetValue) const;

	// Refreshes labelLightPosXValue/YValue/ZValue from the sliders' current
	// tick + mapping state - called after any slider move (user drag or
	// programmatic setValue()) so the numeric readout never goes stale.
	void updateLightPositionValueLabels();

protected:
	bool eventFilter(QObject* watched, QEvent* event) override;
};
