#include "TopBar.h"
#include "RibbonState.h"
#include "RibbonTabStrip.h"
#include "Workbench/WorkbenchDocumentTabs.h"
#include <QMenu>
#include <QTabBar>
#include <QToolButton>

TopBar::TopBar(QMdiArea* mdiArea, const QList<QMenu*>& menus, QWidget* parent) : QToolBar(tr("Documents"), parent)
{
    setObjectName(QStringLiteral("classicTopBar"));
    setMovable(false);
    setFloatable(false);
    setStyleSheet(QStringLiteral(
        "QToolBar#classicTopBar { border: 0; border-bottom: 1px solid palette(mid); spacing: 6px; padding: 2px 7px 0 7px; }"
        "QToolBar#classicTopBar QToolButton { padding: 1px 4px; border-radius: 5px; }"
        "QToolBar#classicTopBar QToolButton:hover { background: palette(midlight); }"));

    _menuButton = new QToolButton(this);
    _menuButton->setText(QString(QChar(0x2630)));
    _menuButton->setFont(QFont(_menuButton->font().family(), 14));
    _menuButton->setAccessibleName(tr("Application menu"));
    _menuButton->setToolTip(tr("Application menu"));
    _menuButton->setPopupMode(QToolButton::InstantPopup);
    auto* applicationMenu = new QMenu(_menuButton);
    for (QMenu* menu : menus)
        applicationMenu->addMenu(menu);
    _menuButton->setMenu(applicationMenu);
    addWidget(_menuButton);

    // The ribbon's groups right after the menu button, then the document tabs.
    _ribbonTabs = new RibbonTabStrip(this);
    addWidget(_ribbonTabs);
    _documentTabs = new WorkbenchDocumentTabs(mdiArea, this, this);
    addWidget(_documentTabs->bar());
    connect(_documentTabs, &WorkbenchDocumentTabs::synced, this, &TopBar::documentTabsChanged);
}

void TopBar::syncDocuments()
{
    _documentTabs->sync();
}

void TopBar::setDocumentPresent(bool present)
{
    _ribbonTabs->setEnabled(present);
    if (!present)
        RibbonState::instance().setOpen(false);
}