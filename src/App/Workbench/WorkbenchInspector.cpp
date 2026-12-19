#include "Workbench/WorkbenchInspector.h"

#include "Workbench/WorkbenchSettings.h"

#include <QApplication>
#include <QDockWidget>
#include <QEvent>
#include <QIcon>
#include <QKeySequence>
#include <QMainWindow>
#include <QScrollArea>
#include <QSettings>
#include <QShortcut>
#include <QSignalBlocker>
#include <QSplitter>
#include <QTabBar>
#include <QTabWidget>
#include <QTimer>
#include <QToolBar>
#include <QToolButton>
#include <QDebug>

#include <algorithm>

namespace
{
constexpr int kMinimumWidth = 450;  // the Inspector cannot be narrowed below this (the pages need it)
constexpr int kDefaultWidth = 450;  // first-time width; the user's width is remembered afterwards
constexpr int kCardMargin = 8;


// Application-wide watcher for presses, installed only while an auto-hide card is open.
class PressWatcher : public QObject
{
public:
	using QObject::QObject;
	std::function<void(QObject*)> onPress;

protected:
	bool eventFilter(QObject* watched, QEvent* event) override
	{
		if (event->type() == QEvent::MouseButtonPress && onPress) onPress(watched);
		return false;
	}
};
}

WorkbenchInspector::WorkbenchInspector(const Hosts& hosts, QObject* parent)
	: QObject(parent), _hosts(hosts)
{
	buildToggle();
	buildHeader();
}

// ---------------------------------------------------------------------------------------------------------------------
// Construction
// ---------------------------------------------------------------------------------------------------------------------

void WorkbenchInspector::buildToggle()
{
	_toggle = new QToolButton(_hosts.mainHeader);
	_toggle->setCheckable(true);
	_toggle->setIcon(QIcon(QStringLiteral(":/icons/res/properties.png")));
	_toggle->setText(tr("Inspector"));
	_toggle->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
	// Highlighted while the Inspector is open, like the rail's "on" tools.
	_toggle->setStyleSheet(QStringLiteral(
		"QToolButton:checked { background: palette(highlight); color: palette(highlighted-text); border-radius: 5px; }"));
	_hosts.mainHeader->addWidget(_toggle);
	if (_hosts.splitter)
		connect(_hosts.splitter, &QSplitter::splitterMoved, _toggle, [this]() { syncToggle(); });
	connect(_toggle, &QToolButton::clicked, this, &WorkbenchInspector::onToggleClicked);
}

void WorkbenchInspector::buildHeader()
{
	_header = new QToolBar(tr("Inspector"), _hosts.window);
	_header->setObjectName(QStringLiteral("workbenchInspectorHeader"));
	_header->setMovable(false);
	_header->setFloatable(false);
	_header->setStyleSheet(QStringLiteral(
		"QToolBar#workbenchInspectorHeader { border: 0; border-bottom: 1px solid palette(mid); padding: 1px 3px; }"
		" QToolBar#workbenchInspectorHeader QToolButton:checked { background: palette(highlight); color: palette(highlighted-text); border-radius: 5px; }"));
	_hosts.window->addToolBar(Qt::TopToolBarArea, _header);

	_routes = new QTabBar(_header);
	_routes->setExpanding(false);
	_routes->setDrawBase(false);
	for (const QString& name : { tr("Document"), tr("Materials"), tr("Transform"), tr("Environment") })
		_routes->addTab(name);
	_routes->setStyleSheet(QStringLiteral(
		"QTabBar::tab { padding: 5px 8px; border-radius: 5px; }"
		"QTabBar::tab:selected { background: palette(highlight); color: palette(highlighted-text); }"));
	_header->addWidget(_routes);
	connect(_routes, &QTabBar::currentChanged, this, &WorkbenchInspector::showRoute);

	// Pushes Pin/Close to the panel's right edge at any width (inline and card).
	auto* spacer = new QWidget(_header);
	spacer->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
	_header->addWidget(spacer);

	_expand = _header->addAction(tr("Expand"));
	_expand->setObjectName(QStringLiteral("workbenchExpandAction"));
	_expand->setIcon(QIcon(QStringLiteral(":/icons/res/inspector_expand.svg")));
	_expand->setToolTip(tr("Expand Inspector"));
	_expand->setCheckable(true);
	_expand->setVisible(false); // Web Classic's Inspector heading has only Close
	connect(_expand, &QAction::toggled, this, [this](bool expanded) {
		_expand->setIcon(QIcon(expanded ? QStringLiteral(":/icons/res/inspector_restore.svg") : QStringLiteral(":/icons/res/inspector_expand.svg")));
		_expand->setToolTip(expanded ? tr("Restore Inspector") : tr("Expand Inspector"));
		setExpanded(expanded);
		if (expanded) _toggle->setChecked(true);
	});

	_escape = new QShortcut(QKeySequence(Qt::Key_Escape), _hosts.window);
	_escape->setContext(Qt::WidgetWithChildrenShortcut);
	_escape->setEnabled(false);
	connect(_escape, &QShortcut::activated, this, [this]() {
		// An auto-hide card closes; the (Classic) expanded card goes back to docked.
		if (floatsOnOpen()) _toggle->click();
		else _expand->setChecked(false);
	});

	// Pin: docked (the viewport shrinks) instead of an auto-hide card over the viewport. Only in Compact mode.
	// The same pin / unpin icons as the navigation tree, the timeline and the ribbon.
	_pin = _header->addAction(QString());
	_pin->setObjectName(QStringLiteral("workbenchPinAction"));
	_pin->setCheckable(true);
	_pin->setChecked(pinnedPreference());
	const auto syncPinIcon = [this](bool pinned) {
		_pin->setIcon(QIcon(pinned ? QStringLiteral(":/icons/res/pin.png") : QStringLiteral(":/icons/res/unpin.png")));
	};
	syncPinIcon(_pin->isChecked());
	connect(_pin, &QAction::toggled, this, syncPinIcon);
	_pin->setVisible(WorkbenchSettings::inspectorOverlay());
	_pin->setToolTip(tr("Pin the Inspector: dock it beside the model. Unpinned, it floats over the viewport and hides on a click in the viewport or Esc"));
	connect(_pin, &QAction::toggled, this, [this](bool pinned) {
		WorkbenchSettings::setInspectorPinned(pinned);
		if (!_toggle->isChecked()) return;
		_expand->setChecked(!pinned);
		if (pinned) showDocked(_width);
	});

	_close = _header->addAction(tr("Close"));
	_close->setObjectName(QStringLiteral("workbenchCloseAction"));
	_close->setIcon(QIcon(QStringLiteral(":/icons/res/inspector_close.svg")));
	_close->setToolTip(tr("Close Inspector"));
	connect(_close, &QAction::triggered, _toggle, &QToolButton::click);
}

// ---------------------------------------------------------------------------------------------------------------------
// State
// ---------------------------------------------------------------------------------------------------------------------

bool WorkbenchInspector::pinnedPreference()
{
	return WorkbenchSettings::inspectorPinned();
}

bool WorkbenchInspector::overlayMode() const
{
	return _enabled && WorkbenchSettings::inspectorOverlay();
}

bool WorkbenchInspector::floatsOnOpen() const
{
	return overlayMode() && !pinnedPreference();
}

int WorkbenchInspector::routeIndex() const
{
	return _routes ? _routes->currentIndex() : 0;
}

void WorkbenchInspector::storeCompactPreference(bool compact)
{
	WorkbenchSettings::setInspectorOverlay(compact);
}

// ---------------------------------------------------------------------------------------------------------------------
// Commands
// ---------------------------------------------------------------------------------------------------------------------

void WorkbenchInspector::setWorkbenchEnabled(bool enabled)
{
	if (!enabled && _floating) _expand->setChecked(false);
	_enabled = enabled;
	// Classic has no Inspector button: a panel closed in the Workbench would stay closed with no way back, so it is reopened.
	if (!enabled) {
		const QList<int> sizes = _hosts.splitter->sizes();
		if (_hosts.splitter->width() > 0 && sizes.size() > 1 && sizes[1] == 0) { // not before the first layout
			if (_documentPresent) showDocked(_width);
			else _reopenWithDocument = true; // the Start Page has nothing to inspect: open it with the next document instead
		}
	}
	applyDockChrome(enabled);
	_header->setVisible(enabled);
	updateDockTabs();
	// Inspector text uses the default Qt/application font; only the card carries a style sheet.
	_hosts.window->setStyleSheet(cardStyle());
	// Dragging the Inspector narrower than this collapses it (as the header button does); wider is fine.
	// Classic keeps its own limits.
	_hosts.window->setMinimumWidth(enabled ? kMinimumWidth : 0);
	if (enabled && !_widthFitted && _hosts.shell->window()->isVisible())
		QTimer::singleShot(0, this, [this]() { fitWidth(); });
}

void WorkbenchInspector::applyDensity(bool compact)
{
	_pin->setVisible(compact);
	// Re-open the Inspector in the new mode if it is open now.
	if (!_toggle->isChecked()) return;
	_expand->setChecked(floatsOnOpen());
	if (!floatsOnOpen()) showDocked(_width);
}

void WorkbenchInspector::selectRoute(int index)
{
	if (_enabled) _routes->setCurrentIndex(index);
}

void WorkbenchInspector::ensureOpen(int dockedWidth)
{
	if (!_documentPresent) return;
	if (floatsOnOpen() && !_floating)
		_expand->setChecked(true);
	else if (_hosts.splitter->sizes().value(1) == 0 && !_floating)
		showDocked(dockedWidth);
}

void WorkbenchInspector::showRoute(int route)
{
	if (!_enabled || !_hosts.documentDock || !_hosts.propertiesDock || !_hosts.environmentDock) return;
	if (_documentPresent) {
		ensureOpen(_width);
		_toggle->setChecked(true);
	}
	if (route == 0) {
		_hosts.documentDock->show();
		_hosts.documentDock->raise();
	}
	else if (route == 1 || route == 2) {
		_hosts.propertiesDock->show();
		_hosts.propertiesDock->raise();
		_hosts.propertiesTabs->setCurrentIndex(route - 1);
	}
	else {
		_hosts.environmentDock->show();
		_hosts.environmentDock->raise();
	}
	updateDockTabs();
}

void WorkbenchInspector::restoreDocked()
{
	// An expanded card is parented outside the splitter; put it back before the window state is saved.
	if (_floating) _expand->setChecked(false);
}

void WorkbenchInspector::syncToggle()
{
	_toggle->setChecked(_floating || _hosts.splitter->sizes().value(1) > 0);
}

void WorkbenchInspector::setPanelsEnabled(bool enabled)
{
	_header->setEnabled(enabled);
}

void WorkbenchInspector::setDocumentPresent(bool present)
{
	const bool wasPresent = _documentPresent;
	_documentPresent = present;
	_toggle->setEnabled(present);
	if (present) {
		// The first document after the Start Page: bring the Inspector back if it was open before. Classic has no Inspector button,
		// so it always opens there (a closed one would stay lost); the Workbench opens it only if it was open.
		if (!wasPresent && (_reopenWithDocument || !_enabled) && _hosts.splitter->sizes().value(1) == 0) showDocked(_width);
		_reopenWithDocument = false;
		return;
	}
	const QList<int> before = _hosts.splitter->sizes();
	_reopenWithDocument = _floating || (before.size() > 1 && before[1] > 0);
	if (_floating) _expand->setChecked(false); // back into the splitter, then closed below
	const QList<int> sizes = _hosts.splitter->sizes();
	if (sizes.size() > 1 && sizes[1] > 0) _width = sizes[1]; // keep the width for the next time it is opened
	_hosts.splitter->setSizes({ 1, 0 });
	_toggle->setChecked(false);
}

void WorkbenchInspector::retranslate()
{
	const QStringList names { tr("Document"), tr("Materials"), tr("Transform"), tr("Environment") };
	for (int i = 0; i < names.size(); ++i) _routes->setTabText(i, names[i]);
	_toggle->setText(tr("Inspector"));
	_expand->setText(tr("Expand"));
	_expand->setToolTip(tr("Expand Inspector"));
	_close->setText(tr("Close"));
	_close->setToolTip(tr("Close Inspector"));
}

// The Inspector opens at the width the user left it at; the first time (or after a reset) at the Web 450 px.
void WorkbenchInspector::fitWidth()
{
	if (!_enabled || _floating || !_hosts.shell->window()->isVisible()) return;
	int width = WorkbenchSettings::inspectorWidth();
	if (width <= 0) width = kDefaultWidth;
	// Diagnostic for choosing the Inspector's minimum width: what each scroll page really needs (see the log).
	QStringList pageWidths;
	for (QDockWidget* dock : { _hosts.documentDock, _hosts.propertiesDock, _hosts.environmentDock })
		if (dock)
			for (QScrollArea* area : dock->findChildren<QScrollArea*>())
				if (area->widget())
					pageWidths << QStringLiteral("%1/%2 min=%3 hint=%4").arg(dock->objectName(), area->widget()->metaObject()->className())
						.arg(area->widget()->minimumSizeHint().width()).arg(area->widget()->sizeHint().width());
	qInfo().noquote() << "Workbench Inspector page widths (px, plus about 28 for frame and scroll bar):" << pageWidths.join(QStringLiteral("; "));
	_width = width;
	_widthFitted = true;
	if (_hosts.splitter->sizes().value(1) > 0) showDocked(width);
}

void WorkbenchInspector::saveWidth(QSettings& settings)
{
	// The Workbench Inspector's own width (the splitter state is only trusted by Classic).
	if (!_widthFitted) return;
	const int docked = _floating ? 0 : _hosts.splitter->sizes().value(1);
	if (docked > 0) _width = docked;
	WorkbenchSettings::setInspectorWidth(settings, _width);
}

// ---------------------------------------------------------------------------------------------------------------------
// Presentation: docked in the splitter or a card over the viewport
// ---------------------------------------------------------------------------------------------------------------------

void WorkbenchInspector::showDocked(int width)
{
	_hosts.splitter->setSizes({ std::max(1, _hosts.splitter->width() - width), width });
}

void WorkbenchInspector::onToggleClicked(bool checked)
{
	if (checked && floatsOnOpen()) {
		_expand->setChecked(true); // opens the card over the viewport
		return;
	}
	if (_floating) _expand->setChecked(false);
	const QList<int> sizes = _hosts.splitter->sizes();
	if (checked) showDocked(_width);
	else {
		if (sizes.size() > 1 && sizes[1] > 0) _width = sizes[1];
		_hosts.splitter->setSizes({ 1, 0 });
	}
}

QString WorkbenchInspector::cardStyle() const
{
	if (!_enabled) return QString();
	QString sheet;
	if (_floating)
		sheet += QStringLiteral("QMainWindow#rightPanelWindow { background: palette(window); border: 1px solid palette(mid); }");
	return sheet;
}

void WorkbenchInspector::placeCard()
{
	if (!_floating) return;
	if (overlayMode()) {
		// Overlay mode: a card on the right edge, as wide as the docked Inspector would be, over the viewport.
		const int width = std::min(_width, _hosts.shell->width() - 40);
		_hosts.window->setGeometry(_hosts.shell->width() - width - kCardMargin, kCardMargin, width, _hosts.shell->height() - 2 * kCardMargin);
		_hosts.window->raise();
		return;
	}
	// Cover the canvas area (everything right of the rail) with a margin, like the Web card.
	const int rail = _hosts.railWidth ? _hosts.railWidth() : 0;
	const QRect area(rail, 0, _hosts.shell->width() - rail, _hosts.shell->height());
	_hosts.window->setGeometry(area.adjusted(24, 14, -24, -14));
	_hosts.window->raise();
}

void WorkbenchInspector::setExpanded(bool expanded)
{
	if (expanded == _floating) return;
	if (expanded) {
		const QList<int> sizes = _hosts.splitter->sizes();
		if (sizes.size() > 1 && sizes[1] > 0) _width = sizes[1];
		_floating = true;
		_hosts.window->setParent(_hosts.shell);
		_hosts.window->setObjectName(QStringLiteral("rightPanelWindow"));
		_hosts.window->setAttribute(Qt::WA_StyledBackground);
		_hosts.window->setStyleSheet(cardStyle());
		_hosts.splitter->installEventFilter(this);
		placeCard();
		_hosts.window->show();
		_hosts.window->raise();
		_escape->setEnabled(true);
		if (floatsOnOpen()) {
			// Auto-hide: a press in the viewport (not in the card, the rail or a popup) closes the card.
			auto* watcher = new PressWatcher(this);
			watcher->onPress = [this](QObject* target) {
				auto* widget = qobject_cast<QWidget*>(target);
				if (!widget || !_floating || !_hosts.viewportArea) return;
				if ((widget == _hosts.viewportArea || _hosts.viewportArea->isAncestorOf(widget)) && !_hosts.window->isAncestorOf(widget))
					QTimer::singleShot(0, this, [this]() { if (_floating && _toggle->isChecked()) _toggle->click(); });
			};
			qApp->installEventFilter(watcher);
			_pressWatcher = watcher;
		}
	}
	else {
		_floating = false;
		_escape->setEnabled(false);
		if (_pressWatcher) {
			qApp->removeEventFilter(_pressWatcher);
			_pressWatcher->deleteLater();
			_pressWatcher = nullptr;
		}
		_hosts.splitter->removeEventFilter(this);
		_hosts.window->setStyleSheet(cardStyle());
		_hosts.splitter->addWidget(_hosts.window);
		_hosts.splitter->setStretchFactor(0, 1);
		_hosts.splitter->setStretchFactor(1, 0);
		_hosts.window->show();
		showDocked(_width);
	}
}

bool WorkbenchInspector::eventFilter(QObject* watched, QEvent* event)
{
	if (_floating && watched == _hosts.splitter && event->type() == QEvent::Resize)
		placeCard();
	return QObject::eventFilter(watched, event);
}

// ---------------------------------------------------------------------------------------------------------------------
// Dock chrome
// ---------------------------------------------------------------------------------------------------------------------

// The Inspector header has the one Close button, and its route tabs already name the panel, so in the Workbench the
// individual docks drop their own title row and close button.
void WorkbenchInspector::applyDockChrome(bool enabled)
{
	for (QDockWidget* dock : { _hosts.documentDock, _hosts.propertiesDock, _hosts.environmentDock }) {
		if (!dock) continue;
		dock->setFeatures(enabled ? QDockWidget::NoDockWidgetFeatures : QDockWidget::DockWidgetClosable);
		QWidget* current = dock->titleBarWidget();
		if (enabled && !current) {
			auto* none = new QWidget(dock);
			none->setObjectName(QStringLiteral("workbenchNoTitle"));
			dock->setTitleBarWidget(none);
		}
		else if (!enabled && current && current->objectName() == QLatin1String("workbenchNoTitle")) {
			dock->setTitleBarWidget(nullptr);
			delete current;
		}
	}
}

void WorkbenchInspector::updateDockTabs()
{
	if (!_hosts.documentDock || !_hosts.propertiesDock || !_hosts.environmentDock) return;
	// Qt may place the tabified-dock strip under an internal child widget, so a direct-child lookup misses it. Match the
	// three dock titles and leave the Document content's Variants/Animations/Cameras tabs intact.
	const QStringList dockTitles {
		_hosts.documentDock->windowTitle(), _hosts.propertiesDock->windowTitle(), _hosts.environmentDock->windowTitle()
	};
	for (QTabBar* tabs : _hosts.window->findChildren<QTabBar*>()) {
		if (tabs->count() != dockTitles.size()) continue;
		bool isDockStrip = true;
		for (int i = 0; i < tabs->count(); ++i)
			if (!dockTitles.contains(tabs->tabText(i))) { isDockStrip = false; break; }
		if (!isDockStrip) continue;
		tabs->setMaximumHeight(_enabled ? 0 : QWIDGETSIZE_MAX);
		tabs->setVisible(!_enabled);
	}
}
