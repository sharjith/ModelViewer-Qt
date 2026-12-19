#include "TopBar.h"
#include "RibbonState.h"
#include "RibbonTabStrip.h"

#include "Workbench/WorkbenchDocumentTabs.h"
#include <QAction>
#include <QEvent>
#include <QHBoxLayout>
#include <QMenu>
#include <QPainter>
#include <QPixmap>
#include <QTabBar>
#include <QToolButton>
#include <QVBoxLayout>

TopBar::TopBar(QMdiArea* mdiArea, const QList<QMenu*>& menus, QWidget* parent) : QToolBar(tr("Documents"), parent)
{
    setObjectName(QStringLiteral("classicTopBar"));
    setMovable(false);
    setFloatable(false);
    setStyleSheet(QStringLiteral(
        "QToolBar#classicTopBar { border: 0; border-bottom: 1px solid palette(mid); spacing: 0; padding: 0; }"
        "QToolBar#classicTopBar QToolButton { padding: 1px 4px; border-radius: 5px; }"
        "QToolBar#classicTopBar QToolButton:hover { background: palette(midlight); }"));

    // Two rows in one widget: the title row (document tabs and window buttons, only when the tabs are in the title bar) above the main row
    // (menu button, ribbon groups, and the document tabs unless they are in the title row).
    auto* content = new QWidget(this);
    content->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
    auto* column = new QVBoxLayout(content);
    column->setContentsMargins(0, 0, 0, 0);
    column->setSpacing(0);
    _titleRow = new QWidget(content);
    _titleLayout = new QHBoxLayout(_titleRow);
    _titleLayout->setContentsMargins(6, 0, 0, 0);
    _titleLayout->setSpacing(0);
    _mainRow = new QWidget(content);
    _mainLayout = new QHBoxLayout(_mainRow);
    _mainLayout->setContentsMargins(7, 2, 7, 0);
    _mainLayout->setSpacing(6);
    column->addWidget(_titleRow);
    column->addWidget(_mainRow);
    addWidget(content);

    _menuButton = new QToolButton(_mainRow);
    _menuButton->setText(QString(QChar(0x2630)));
    _menuButton->setFont(QFont(_menuButton->font().family(), 14));
    _menuButton->setAccessibleName(tr("Application menu"));
    _menuButton->setToolTip(tr("Application menu"));
    _menuButton->setPopupMode(QToolButton::InstantPopup);
    auto* applicationMenu = new QMenu(_menuButton);
    for (QMenu* menu : menus)
        applicationMenu->addMenu(menu);

    _menuButton->setMenu(applicationMenu);
    _mainLayout->addWidget(_menuButton);

    // The ribbon's groups right after the menu button, then the document tabs.
    _ribbonTabs = new RibbonTabStrip(_mainRow);
    _mainLayout->addWidget(_ribbonTabs);
    _documentTabs = new WorkbenchDocumentTabs(mdiArea, _mainRow, this);
    _mainLayout->addWidget(_documentTabs->bar(), 1);
    // Takes the width the tabs leave when they are in the title row.
    _mainFiller = new QWidget(_mainRow);
    _mainFiller->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
    _mainFiller->hide();
    _mainLayout->addWidget(_mainFiller, 1);
    connect(_documentTabs, &WorkbenchDocumentTabs::synced, this, &TopBar::documentTabsChanged);

    _minimizeButton = makeWindowButton(Glyph::Minimize, tr("Minimize"), false);
    _maximizeButton = makeWindowButton(Glyph::Maximize, tr("Maximize"), false);
    _closeButton = makeWindowButton(Glyph::Close, tr("Close"), true);
    connect(_minimizeButton, &QToolButton::clicked, this, [this]() { window()->showMinimized(); });
    connect(_maximizeButton, &QToolButton::clicked, this, [this]() {
        if (window()->isMaximized()) window()->showNormal();
        else window()->showMaximized();
    });
    connect(_closeButton, &QToolButton::clicked, this, [this]() { window()->close(); });
    _titleLayout->addWidget(_minimizeButton);
    _titleLayout->addWidget(_maximizeButton);
    _titleLayout->addWidget(_closeButton);
    _titleRow->hide();
}

QIcon TopBar::windowGlyph(Glyph glyph, bool isClose) const
{
    const auto draw = [&](const QColor& color) {
        constexpr int size = 10;
        const qreal ratio = devicePixelRatioF();
        QPixmap pixmap(QSize(size, size) * ratio);
        pixmap.setDevicePixelRatio(ratio);
        pixmap.fill(Qt::transparent);
        QPainter painter(&pixmap);
        painter.setRenderHint(QPainter::Antialiasing, false);
        painter.setPen(QPen(color, 1));
        switch (glyph) {
        case Glyph::Minimize:
            painter.drawLine(0, 5, 9, 5);
            break;
        case Glyph::Maximize:
            painter.drawRect(0, 0, 9, 9);
            break;
        case Glyph::Restore:
            painter.drawRect(0, 2, 7, 7);
            painter.drawPolyline(QPolygon({ QPoint(2, 2), QPoint(2, 0), QPoint(9, 0), QPoint(9, 7), QPoint(7, 7) }));
            break;
        case Glyph::Close:
            painter.setRenderHint(QPainter::Antialiasing, true);
            painter.drawLine(QPointF(0.5, 0.5), QPointF(9.5, 9.5));
            painter.drawLine(QPointF(9.5, 0.5), QPointF(0.5, 9.5));
            break;
        }
        return pixmap;
    };
    const QColor normal = palette().color(QPalette::WindowText);
    QIcon icon;
    icon.addPixmap(draw(normal), QIcon::Normal);
    icon.addPixmap(draw(isClose ? QColor(Qt::white) : normal), QIcon::Active); // the close button turns red under the pointer
    return icon;
}

QToolButton* TopBar::makeWindowButton(Glyph glyph, const QString& toolTip, bool isClose)
{
    auto* button = new QToolButton(_titleRow);
    button->setIcon(windowGlyph(glyph, isClose));
    button->setIconSize(QSize(10, 10));
    button->setToolTip(toolTip);
    button->setAccessibleName(toolTip);
    button->setAutoRaise(true);
    button->setFocusPolicy(Qt::NoFocus);
    button->setFixedSize(46, 34);

    button->setStyleSheet(isClose
        ? QStringLiteral("QToolButton { border: 0; border-radius: 0; padding: 0; } QToolButton:hover { background: #c42b1c; color: white; }")
        : QStringLiteral("QToolButton { border: 0; border-radius: 0; padding: 0; } QToolButton:hover { background: palette(midlight); }"));
    return button;
}

void TopBar::retranslate()
{
    setWindowTitle(tr("Documents"));
    _menuButton->setToolTip(tr("Application menu"));
    _menuButton->setAccessibleName(tr("Application menu"));
    _minimizeButton->setToolTip(tr("Minimize"));
    _minimizeButton->setAccessibleName(tr("Minimize"));
    _closeButton->setToolTip(tr("Close"));
    _closeButton->setAccessibleName(tr("Close"));
    updateMaximizeButton();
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

void TopBar::setDocumentsInTitleBar(bool inTitleBar)
{
    if (inTitleBar == _inTitleBar)

        return;
    _inTitleBar = inTitleBar;
    QTabBar* bar = _documentTabs->bar();
    if (inTitleBar) {
        _titleLayout->insertWidget(0, bar, 1);
        _mainFiller->show();
        window()->installEventFilter(this);
        updateMaximizeButton();
    }
    else {
        _mainLayout->insertWidget(2, bar, 1);
        _mainFiller->hide();
        window()->removeEventFilter(this);
    }
    bar->show();
    _titleRow->setVisible(inTitleBar);
}

bool TopBar::isDragArea(const QPoint& position) const
{
    if (!_inTitleBar || !_titleRow->isVisible())
        return false;
    const QPoint inRow = _titleRow->mapFrom(this, position);
    if (!_titleRow->rect().contains(inRow))
        return false;
    QWidget* child = _titleRow->childAt(inRow);
    if (!child || child == _titleRow)
        return true;
    QTabBar* bar = _documentTabs->bar();
    // The strip fills the row: only the part beside the tabs is empty (its scroll buttons are children of their own).
    return child == bar && bar->tabAt(bar->mapFrom(_titleRow, inRow)) < 0;
}

void TopBar::updateMaximizeButton()
{
    const bool maximized = window()->isMaximized();
    _maximizeButton->setIcon(windowGlyph(maximized ? Glyph::Restore : Glyph::Maximize, false));
    _maximizeButton->setToolTip(maximized ? tr("Restore Down") : tr("Maximize"));
    _maximizeButton->setAccessibleName(maximized ? tr("Restore Down") : tr("Maximize"));
}

bool TopBar::eventFilter(QObject* watched, QEvent* event)
{
    if (watched == window() && event->type() == QEvent::WindowStateChange)
        updateMaximizeButton();
    return QToolBar::eventFilter(watched, event);
}