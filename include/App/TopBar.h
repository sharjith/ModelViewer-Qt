#pragma once
#include <QIcon>
#include <QToolBar>

class QAction;
class QHBoxLayout;
class QMdiArea;
class QMenu;
class QToolButton;
class RibbonTabStrip;
class WorkbenchDocumentTabs;

// The Classic layout's top row: the menu button (the menus that used to be the menu bar), the ribbon's groups with their pin, and the
// document tabs. It owns all of these, so the window only creates it, shows it in Classic and tells it whether a document is open. The Workbench
// layout has its own header and does not use this.
//
// Optionally (Windows) the document tabs move up into a title row of their own, Chrome style, together with the window's minimise, maximise and
// close buttons; the window then lets that row act as its title bar (WindowChrome).
class TopBar : public QToolBar
{
    Q_OBJECT
public:
    // `menus` are shown as sub-menus of the menu button; `mdiArea` is the document area whose tab strip the row mirrors.
    TopBar(QMdiArea* mdiArea, const QList<QMenu*>& menus, QWidget* parent = nullptr);
    WorkbenchDocumentTabs* documentTabs() const { return _documentTabs; }
    // Refreshes the mirrored document tabs.
    void syncDocuments();
    // The ribbon acts on a document: without one (the Start Page) its groups are disabled and an open band closes.
    void setDocumentPresent(bool present);
    // Document tabs and window buttons in the title row (true), or the tabs in the row of the menu button and groups (false).
    void setDocumentsInTitleBar(bool inTitleBar);
    // Re-reads the strings of its own controls after a language change.
    void retranslate();
    // True for an empty part of the title row (a point in this toolbar's coordinates): the window can be dragged from there.
    bool isDragArea(const QPoint& position) const;
signals:
    // The mirrored strip changed (the document area may need to move).
    void documentTabsChanged();
protected:
    bool eventFilter(QObject* watched, QEvent* event) override;
private:
    void updateMaximizeButton();
    // The window buttons' symbols are drawn (not a symbol font, which a system may lack).
    enum class Glyph { Minimize, Maximize, Restore, Close };
    QIcon windowGlyph(Glyph glyph, bool isClose) const;
    QToolButton* makeWindowButton(Glyph glyph, const QString& toolTip, bool isClose);
    QToolButton* _menuButton;
    RibbonTabStrip* _ribbonTabs;
    WorkbenchDocumentTabs* _documentTabs;
    QWidget* _titleRow;
    QHBoxLayout* _titleLayout;
    QWidget* _mainRow;
    QHBoxLayout* _mainLayout;
    QWidget* _mainFiller;
    QToolButton* _minimizeButton;
    QToolButton* _maximizeButton;
    QToolButton* _closeButton;
    bool _inTitleBar = false;
};