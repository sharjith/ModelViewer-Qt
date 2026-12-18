#pragma once
#include <QWidget>
class ViewToolbar;
class ToolsToolbar;
class FileToolbar;
class QStackedWidget;
class QToolButton;
class QAction;
class ModelViewer;

// The band of the viewport ribbon: the buttons of the chosen group (Project, View, Model or Visualize) in captioned clusters, laid over the top
// of the document's viewport while that group is open. The group is chosen in the window's top row (RibbonTabStrip); the choice, and whether the
// band is open, are shared by all documents through RibbonState.
class TabbedViewportToolbar : public QWidget
{
    Q_OBJECT
public:
    explicit TabbedViewportToolbar(QWidget* viewport);
    ViewToolbar* viewToolbar() const { return _standard; }
    ToolsToolbar* toolsToolbar() const { return _tools; }
    void reposition();
    void refreshVisualizationButtons();
    // The Workbench layout has no ribbon: while suppressed the band stays hidden.
    void setSuppressed(bool suppressed);
signals:
    void commandRequested(const QString& command);
protected:
    bool eventFilter(QObject* watched, QEvent* event) override;
    void paintEvent(QPaintEvent* event) override;
private:
    void populateVisualization();
    ModelViewer* visualizationDocument() const;
    void applyTab(int tab);
    void applyOpen(bool open);
    QWidget* _viewport;
    FileToolbar* _file;
    ViewToolbar* _standard;
    ToolsToolbar* _tools;
    QWidget* _visualization;
    QToolButton* _rayButton = nullptr;
    QToolButton* _plotButton = nullptr;
    QAction* _rayAction = nullptr;
    QAction* _plotAction = nullptr;
    QStackedWidget* _pages;
    bool _suppressed = false;
};