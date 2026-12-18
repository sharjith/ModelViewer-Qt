#pragma once
#include <QWidget>
class ViewToolbar;
class ToolsToolbar;
class FileToolbar;
class QTabBar;
class QStackedWidget;
class QPropertyAnimation;
class QTimer;
class QToolButton;
class QAction;
class ModelViewer;

class TabbedViewportToolbar : public QWidget
{
    Q_OBJECT
public:
    explicit TabbedViewportToolbar(QWidget* viewport);
    ViewToolbar* viewToolbar() const { return _standard; }
    ToolsToolbar* toolsToolbar() const { return _tools; }
    void reposition();
    void refreshVisualizationButtons();
    void trackPointer(const QPoint& viewportPosition);
    static void setPinnedPreference(bool pinned);
signals:
    void pinnedChanged(bool pinned);
    void commandRequested(const QString& command);
protected:
    bool eventFilter(QObject* watched, QEvent* event) override;
private:
    void populateVisualization();
    ModelViewer* visualizationDocument() const;
    void reveal();
    void tryHide();
    bool isInteracting() const;
    void applyPinned(bool pinned);
    void updatePinButton();
    // The tabs in order: File, Standard, Tools, Visualization.
    void retranslateTabs();
    static constexpr int kFileTab = 0, kStandardTab = 1, kToolsTab = 2, kVisualizationTab = 3;
    QWidget* _viewport;
    FileToolbar* _file;
    ViewToolbar* _standard;
    ToolsToolbar* _tools;
    QWidget* _visualization;
    QToolButton* _rayButton = nullptr;
    QToolButton* _plotButton = nullptr;
    QAction* _rayAction = nullptr;
    QAction* _plotAction = nullptr;
    QTabBar* _tabs;
    QStackedWidget* _pages;
    QPropertyAnimation* _animation;
    QTimer* _hideTimer;
    QToolButton* _pinButton;
    bool _pinned = false;
    bool _revealed = true;
};
