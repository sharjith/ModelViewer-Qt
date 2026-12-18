#pragma once
#include <QToolBar>

class QMdiArea;
class QMenu;
class QToolButton;
class RibbonTabStrip;
class WorkbenchDocumentTabs;

// The Classic layout's top row: the menu button (the menus that used to be the menu bar), the ribbon's groups with their pin, and the
// document tabs. It owns all of these, so the window only creates it, shows it in Classic and tells it whether a document is open. The Workbench
// layout has its own header and does not use this.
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
signals:
    // The mirrored strip changed (the document area may need to move).
    void documentTabsChanged();
private:
    QToolButton* _menuButton;
    RibbonTabStrip* _ribbonTabs;
    WorkbenchDocumentTabs* _documentTabs;
};