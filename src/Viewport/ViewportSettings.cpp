#include "ViewportSettings.h"

#include <QCoreApplication>
#include <QSettings>

#include <algorithm>

namespace {
// The Settings dialog's own location: organisation and application name, spelled out as the dialog does.
QSettings store() { return QSettings(QCoreApplication::organizationName(), QCoreApplication::applicationName()); }
bool boolean(const char* key, bool fallback) { return store().value(QLatin1String(key), fallback).toBool(); }
int integer(const char* key, int fallback) { return store().value(QLatin1String(key), fallback).toInt(); }
double real(const char* key, double fallback) { return store().value(QLatin1String(key), fallback).toDouble(); }
}

namespace ViewportSettings
{
	bool showWireframe() { return boolean("showWireframeCheckBox", true); }
	bool showBoundingBox() { return boolean("showBoundingBoxCheckBox", true); }
	bool showVertexNormals() { return boolean("showVertexNormalsCheckBox", true); }
	bool showFaceNormals() { return boolean("showFaceNormalsCheckBox", true); }
	int anisotropyIndex() { return integer("anisotropyComboBox", 2); }
	bool showCenterTrihedron() { return boolean("showCenterTrihedronCheckBox", true); }
	bool showCornerTrihedron() { return boolean("showCornerTrihedronCheckBox", true); }
	int cornerTrihedronPosition() { return integer("comboBoxCornerTrihedronPosition", 1); }
	bool showViewCube() { return boolean("showViewCubeCheckBox", true); }
	double overlayTextScale() { return real("doubleSpinBoxOverlayTextScale", 1.0); }
	int hoverHighlightMode() { return integer("comboBoxHoverHighlightMode", 2) /* HoverHighlightMode::Disabled */; }

	int defaultView() { return integer("comboDefaultView", 0); }
	int defaultProjection() { return integer("comboDefaultProjection", 0); }
	int projectionMode() { return integer("comboProjectionMode", 0); }
	int cameraUpAxis() { return integer("comboCameraUpAxis", 0); }
	int navigationMode() { return integer("navigationModeComboBox", 0); }

	bool invertZoom() { return boolean("checkInvertZoom", false); }
	bool invertYAxis() { return boolean("invertYAxisCheckBox", false); }
	bool smoothNavigation() { return boolean("smoothNavigationCheckBox", true); }
	int mouseSensitivity() { return integer("mouseSensitivitySlider", 5); }
	int wheelSensitivity() { return integer("wheelSensitivitySlider", 5); }

	bool backfaceCulling() { return boolean("checkBackfaceCulling", false); }
	bool shadowsEnabled() { return boolean("enableShadowsCheckBox", false); }
	int shadingMode() { return integer("comboShadingMode", 0); }
	int shaderModel() { return integer("shaderModelComboBox", 0); }
	int shadingNormal() { return integer("shadingNormalComboBox", 0); }
	bool lightingEnabled() { return boolean("enableLightingCheckBox", true); }
	int ambientLight() { return integer("ambientLightSlider", 20); }
	int diffuseLight() { return integer("diffuseLightSlider", 80); }
	int specularLight() { return integer("specularLightSlider", 50); }

	SectionCapping sectionCapping(double defaultSpacingPx, double defaultWidthPx)
	{
		const QSettings settings = store();
		SectionCapping s;
		s.mode = settings.value(QStringLiteral("sectionCappingMode"), 0).toInt();
		s.hatchPattern = settings.value(QStringLiteral("sectionCappingHatchPattern"), 0).toInt();
		s.hatchTiling = settings.value(QStringLiteral("sectionCappingHatchTiling"), 100).toInt();
		s.hatchThickness = settings.value(QStringLiteral("sectionCappingHatchThickness"), 0.05).toDouble();
		s.hatchSpacingMode = settings.value(QStringLiteral("sectionCappingHatchSpacingMode"), 0).toInt();
		s.hatchSpacingPx = settings.value(QStringLiteral("sectionCappingHatchSpacingPx"), defaultSpacingPx).toDouble();
		s.hatchSpacingModelUnits = settings.value(QStringLiteral("sectionCappingHatchSpacingModelUnits"), 2.0).toDouble();
		s.hatchWidthPx = settings.value(QStringLiteral("sectionCappingHatchWidthPx"), defaultWidthPx).toDouble();
		s.textureTiling = settings.value(QStringLiteral("sectionCappingTextureTiling"), 3).toInt();
		s.textureBlend = settings.value(QStringLiteral("sectionCappingTextureBlend"), 0.25).toDouble();
		s.hatchIntensity = settings.value(QStringLiteral("sectionCappingHatchIntensity"), 1.0).toDouble();
		s.hatchLineColor = settings.value(QStringLiteral("sectionCappingHatchLineColor"), QColor(0, 0, 0)).value<QColor>();
		return s;
	}

	int interactionFastPathMB() { return integer("interactionFastPathMB", 50); }
	double smallPartCullPixels() { return real("smallPartCullPixels", 4.0); }
	bool profileRendering() { return boolean("profileRenderingCheckBox", false); }
	bool memoryAuditBreakdown() { return boolean("memoryAuditBreakdown", false); }

	bool toolbarPinned() { return boolean("ViewportToolbar/pinned", false); }
	void setToolbarPinned(bool pinned) { QSettings().setValue(QStringLiteral("ViewportToolbar/pinned"), pinned); }
	int toolbarTab(int fallback) { return integer("ViewportToolbar/tab", fallback); }
	void setToolbarTab(int index) { QSettings().setValue(QStringLiteral("ViewportToolbar/tab"), index); }

	int msaaSamples()
	{
		static const int values[] = { 0, 2, 4, 8, 16, 32 };
		return values[std::clamp(integer("msaaComboBox", 2), 0, 5)];
	}
	bool vsyncEnabled() { return boolean("vsyncCheckBox", true); }
}
