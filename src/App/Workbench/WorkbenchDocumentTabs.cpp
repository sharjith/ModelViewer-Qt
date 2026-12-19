#include "Workbench/WorkbenchDocumentTabs.h"
#include "LanguageManager.h"

#include <QAction>
#include <QEvent>
#include <QLayout>
#include <QMdiArea>
#include <QMenu>
#include <QPainter>
#include <QPen>
#include <QPixmap>
#include <QScopedValueRollback>
#include <QTabBar>
#include <QTimer>
#include <QToolBar>
#include <QToolButton>

#include <algorithm>

WorkbenchDocumentTabs::WorkbenchDocumentTabs(QMdiArea* mdiArea, QWidget* tabParent, QObject* parent)
	: QObject(parent), _mdi(mdiArea)
{
	_bar = new QTabBar(tabParent);
	_bar->setObjectName(QStringLiteral("workbenchDocumentTabs"));
	_bar->setDocumentMode(true);
	_bar->setExpanding(false);
	_bar->setAutoHide(false);
	_bar->setTabsClosable(true);
	_bar->setMovable(true);
	_bar->setUsesScrollButtons(true);
	_bar->setIconSize(QSize(20, 20));
	_bar->setElideMode(Qt::ElideRight);
	_bar->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);

	connect(_bar, &QTabBar::currentChanged, this, [this](int index) {
		if (_syncing || index < 0) return;
		if (QTabBar* real = realBar()) real->setCurrentIndex(index);
	});
	connect(_bar, &QTabBar::tabCloseRequested, this, [this](int index) {
		if (QTabBar* real = realBar()) emit real->tabCloseRequested(index);
	});
	connect(_bar, &QTabBar::tabMoved, this, [this](int from, int to) {
		if (_syncing) return;
		if (QTabBar* real = realBar()) {
			QScopedValueRollback<bool> guard(_syncing, true);
			real->moveTab(from, to);
		}
	});
	if (QTabBar* real = realBar()) {
		connect(real, &QTabBar::currentChanged, this, [this]() { sync(); });
		connect(real, &QTabBar::tabMoved, this, [this]() { sync(); });
	}
	// New or destroyed document windows show up as child events of the MDI viewport.
	_mdi->viewport()->installEventFilter(this);
}

QTabBar* WorkbenchDocumentTabs::realBar() const
{
	return _mdi ? _mdi->findChild<QTabBar*>() : nullptr;
}

void WorkbenchDocumentTabs::sync()
{
	if (_syncQueued) return;
	_syncQueued = true;
	QTimer::singleShot(0, this, [this]() {
		_syncQueued = false;
		QTabBar* real = realBar();
		if (!real) return;
		QScopedValueRollback<bool> guard(_syncing, true);
		while (_bar->count() > real->count()) _bar->removeTab(_bar->count() - 1);
		while (_bar->count() < real->count()) _bar->addTab(QString());
		for (int i = 0; i < real->count(); ++i) {
			_bar->setTabText(i, real->tabText(i));
			_bar->setTabIcon(i, real->tabIcon(i));
		}
		_bar->setCurrentIndex(real->currentIndex());
		emit synced();
	});
}

void WorkbenchDocumentTabs::attachToHeader(QToolBar* header)
{
	_header = header;
	header->addWidget(_bar);
	header->addWidget(buildWindowList(header));
	header->installEventFilter(this);
}

// Window list at the right end of the tab strip: every open document, the current one ticked.
QToolButton* WorkbenchDocumentTabs::buildWindowList(QWidget* parent)
{
	auto* windowList = new QToolButton(parent);
	// Two overlapping windows drawn in the text colour (the menu indicator supplies the drop-down arrow).
	const qreal ratio = windowList->devicePixelRatioF();
	QPixmap glyph(QSize(18, 18) * ratio);
	glyph.setDevicePixelRatio(ratio);
	glyph.fill(Qt::transparent);
	QPainter painter(&glyph);
	painter.setRenderHint(QPainter::Antialiasing);
	QPen pen(windowList->palette().color(QPalette::ButtonText), 1.4);
	painter.setPen(pen);
	painter.drawRoundedRect(QRectF(5.5, 2.5, 10, 8), 1.5, 1.5);
	painter.setBrush(windowList->palette().color(QPalette::Button));
	painter.drawRoundedRect(QRectF(2.5, 6.5, 10, 8), 1.5, 1.5);
	painter.drawLine(QPointF(2.5, 9.0), QPointF(12.5, 9.0));
	painter.end();
	windowList->setIcon(QIcon(glyph));
	windowList->setIconSize(QSize(18, 18));
	windowList->setToolTip(tr("Open documents"));
	connect(&LanguageManager::instance(), &LanguageManager::languageChanged, windowList, [windowList]() { windowList->setToolTip(tr("Open documents")); });
	windowList->setPopupMode(QToolButton::InstantPopup);
	auto* windowMenu = new QMenu(windowList);
	windowList->setMenu(windowMenu);
	connect(windowMenu, &QMenu::aboutToShow, windowMenu, [this, windowMenu]() {
		windowMenu->clear();
		for (int i = 0; i < _bar->count(); ++i) {
			QAction* entry = windowMenu->addAction(_bar->tabIcon(i), _bar->tabText(i));
			entry->setCheckable(true);
			entry->setChecked(i == _bar->currentIndex());
			connect(entry, &QAction::triggered, this, [this, i]() { _bar->setCurrentIndex(i); });
		}
	});
	return windowList;
}

bool WorkbenchDocumentTabs::eventFilter(QObject* watched, QEvent* event)
{
	if (_mdi && watched == _mdi->viewport()
		&& (event->type() == QEvent::ChildAdded || event->type() == QEvent::ChildRemoved))
		sync();
	if (_header && watched == _header && event->type() == QEvent::Resize) {
		// Single-row header: the strip takes what the other header widgets leave and scrolls; the workspace tabs never do.
		int used = 28;
		for (QAction* action : _header->actions()) {
			QWidget* widget = _header->widgetForAction(action);
			if (!widget || widget == _bar || !action->isVisible()) continue;
			used += widget->sizeHint().width() + _header->layout()->spacing();
		}
		_bar->setMaximumWidth(std::max(120, _header->width() - used));
	}
	return QObject::eventFilter(watched, event);
}
