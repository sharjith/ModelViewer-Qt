#pragma once

#include <QObject>

#include <functional>

class QAction;
class QDockWidget;
class QMainWindow;
class QSettings;
class QShortcut;
class QSplitter;
class QTabBar;
class QTabWidget;
class QToolBar;
class QToolButton;
class QWidget;

// The Workbench Inspector: the Document / Materials / Transform / Environment panel group on the right of the viewport.
//
// It owns everything about how that group is opened and shown - the header button, the route tabs, the docked or
// floating-card presentation, the pin, auto-hide, the remembered width and the dock chrome - so the main window only
// constructs it and forwards a few commands. The three docks, the splitter and the window that holds them are created
// by the main window and handed in through Hosts; this class never reaches back into the main window.
class WorkbenchInspector : public QObject
{
	Q_OBJECT

public:
	struct Hosts {
		QMainWindow* window = nullptr;        // nested window holding the three docks
		QSplitter* splitter = nullptr;        // viewport | window
		QWidget* shell = nullptr;             // parent of the floating card
		QWidget* viewportArea = nullptr;      // a press inside it hides an auto-hide card
		QToolBar* mainHeader = nullptr;       // receives the "Inspector" toggle button
		QDockWidget* documentDock = nullptr;
		QDockWidget* propertiesDock = nullptr;
		QDockWidget* environmentDock = nullptr;
		QTabWidget* propertiesTabs = nullptr; // Materials / Transformations pages of the properties dock
		std::function<int()> railWidth;       // visible width of the tool rail (0 when hidden)
	};

	WorkbenchInspector(const Hosts& hosts, QObject* parent);

	// ---- State ----
	bool isFloating() const { return _floating; }
	// Compact mode and not pinned: opening shows an auto-hide card over the viewport instead of docking.
	bool floatsOnOpen() const;
	int routeIndex() const;
	bool widthFitted() const { return _widthFitted; }

	// ---- Commands ----
	void setWorkbenchEnabled(bool enabled);    // Workbench layout on/off (Classic keeps its own docks)
	void applyDensity(bool compact);           // Comfortable / Compact; the preference is stored by storeCompactPreference()
	static void storeCompactPreference(bool compact);
	void selectRoute(int index);               // pick the tab; showing the dock follows from the tab change
	void showRoute(int route);                 // open the Inspector and raise that route's dock
	void ensureOpen(int dockedWidth);          // open it (card or docked) if it is closed, for panels shown by a command
	void restoreDocked();                      // fold a card back into the splitter (before the window state is saved)
	void syncToggle();                         // make the header button match the real state
	void setPanelsEnabled(bool enabled);       // no document: the header is disabled
	// With no document (only the Start Page) the Inspector has nothing to show: it is closed and its button disabled.
	// A document appearing does not open it; the user does.
	void setDocumentPresent(bool present);
	void retranslate();
	void fitWidth();                           // restore the remembered width (first time: 450 px)
	void saveWidth(QSettings& settings);

protected:
	bool eventFilter(QObject* watched, QEvent* event) override;

private:
	void buildToggle();
	void buildHeader();
	void onToggleClicked(bool checked);
	void setExpanded(bool expanded);
	void showDocked(int width);
	void placeCard();
	void updateDockTabs();
	void applyDockChrome(bool enabled);
	QString cardStyle() const;
	bool overlayMode() const;
	static bool pinnedPreference();

	Hosts _hosts;
	bool _enabled = false;
	bool _floating = false;
	int _width = 450;
	bool _widthFitted = false;
	bool _documentPresent = false;
	bool _reopenWithDocument = false; // it was open when the last document went away (the Start Page): open it again with the next one

	QToolButton* _toggle = nullptr;
	QToolBar* _header = nullptr;
	QTabBar* _routes = nullptr;
	QAction* _expand = nullptr;
	QAction* _close = nullptr;
	QAction* _pin = nullptr;
	QShortcut* _escape = nullptr;
	QObject* _pressWatcher = nullptr;
};
