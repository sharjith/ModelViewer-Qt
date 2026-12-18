#pragma once

#include <QColor>

// What the viewport reads from the stored application settings (Settings dialog): display overlays, navigation, shading,
// section-capping hatch, and the performance switches. One typed getter per value with its default, so the viewport no
// longer spells any of these keys. Callers keep their own clamping. The Settings dialog is the writer and still names
// the same keys itself (it moves to a typed layer with the dialog, a later step). Key strings are unchanged.
namespace ViewportSettings
{
	// Display
	bool showWireframe();            // feature-edge modes in the toolbar
	bool showBoundingBox();
	bool showVertexNormals();
	bool showFaceNormals();
	int anisotropyIndex();           // 0..5 -> 1x..32x
	bool showCenterTrihedron();
	bool showCornerTrihedron();
	int cornerTrihedronPosition();
	bool showViewCube();
	double overlayTextScale();
	int hoverHighlightMode();         // HoverHighlightMode value, Disabled (2) by default

	// Initial view and camera
	int defaultView();
	int defaultProjection();
	int projectionMode();            // 1 = perspective
	int cameraUpAxis();              // 0 = Z up
	int navigationMode();            // 0 Orbit, 1 Fly, 2 First person

	// Navigation
	bool invertZoom();
	bool invertYAxis();
	bool smoothNavigation();
	int mouseSensitivity();          // 1..10, 5 neutral
	int wheelSensitivity();

	// Rendering
	bool backfaceCulling();
	bool shadowsEnabled();
	int shadingMode();               // DisplayMode order
	int shaderModel();               // 0 Blinn-Phong, 1 PBR
	int shadingNormal();             // 0 smooth, 1 flat
	bool lightingEnabled();
	int ambientLight();              // 0..100
	int diffuseLight();
	int specularLight();

	// Section capping
	struct SectionCapping {
		int mode = 0;
		int hatchPattern = 0;
		int hatchTiling = 100;
		double hatchThickness = 0.05;
		int hatchSpacingMode = 0;
		double hatchSpacingPx = 0;           // default supplied by the caller (OverlayLineWeights)
		double hatchSpacingModelUnits = 2.0;
		double hatchWidthPx = 0;             // default supplied by the caller
		int textureTiling = 3;
		double textureBlend = 0.25;
		double hatchIntensity = 1.0;
		QColor hatchLineColor = QColor(0, 0, 0);
	};
	SectionCapping sectionCapping(double defaultSpacingPx, double defaultWidthPx);

	// Performance and diagnostics (read often: callers cache for a second)
	int interactionFastPathMB();
	double smallPartCullPixels();
	bool profileRendering();
	bool memoryAuditBreakdown();

	// Floating viewport toolbar (shared by all documents)
	bool toolbarPinned();
	void setToolbarPinned(bool pinned);
	int toolbarTab(int fallback);              // the tab's position
	void setToolbarTab(int index);

	// Surface format (read before the first GL window is created)
	int msaaSamples();                // 0, 2, 4, 8, 16 or 32; 4 by default
	bool vsyncEnabled();
}
