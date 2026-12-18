#pragma once

#include <QString>

class MaterialPropertiesPanel;
class ObjectTransformPanel;
class VisualizationEnvironmentPanel;
class QTabWidget;

// What a document window (ModelViewer) needs from the application shell: the panels all documents share, showing an
// Inspector page, opening another file, drawing attention to the window, and the status bar / progress reports. The
// shell (MainWindow) implements it; a document is given its host when it is created and never looks the shell up
// itself, so it does not depend on the shell's class.
class IDocumentHost
{
public:
	enum class InspectorPage { Materials, Transform, Environment };

	struct SharedPanels
	{
		MaterialPropertiesPanel* materials = nullptr;
		ObjectTransformPanel* transform = nullptr;
		QTabWidget* properties = nullptr;
		VisualizationEnvironmentPanel* environment = nullptr;
	};

	virtual ~IDocumentHost() = default;

	virtual SharedPanels sharedPanels() const = 0;
	virtual void showInspectorPage(InspectorPage page) = 0;

	virtual bool openDocument(const QString& fileName) = 0;   // false when the file was not opened
	virtual void requestAttention() = 0;                     // raise the window and flash the task bar

	virtual void showMessage(const QString& message, int timeoutMs = 0) = 0;
	virtual void showBalloon(const QString& message, int timeoutMs = 12000) = 0;
	virtual void beginProgress(bool cancellable = true) = 0;
	virtual void setProgress(int percent) = 0;
	virtual void endProgress() = 0;
};