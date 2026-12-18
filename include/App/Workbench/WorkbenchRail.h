#pragma once

#include <QList>
#include <QObject>
#include <QPair>
#include <QString>
#include <QStringList>

class QBoxLayout;
class QVBoxLayout;
class QWidget;

// The Workbench's left tool rail: the scrolling column of tool buttons, its Comfortable/Compact look, and the state
// marks on its buttons (panel open, section icon, enabled with a selection or a document).
//
// What each button does is not decided here: MainWindow fills the rail through toolLayout() because every command lives
// in the main window's actions. The rail only owns the widget and everything about how the buttons look and
// whether they are enabled.
class WorkbenchRail : public QObject
{
	Q_OBJECT

public:
	WorkbenchRail(QWidget* shell, QBoxLayout* shellLayout, QObject* parent);

	QWidget* widget() const { return _widget; }          // parent for the tool buttons
	QVBoxLayout* toolLayout() const { return _layout; }  // where MainWindow adds them
	void clearTools();                                   // delete every button and spacer before a workspace is filled again

	// Comfortable (70 px, names under the icons) or Compact (46 px, icons only). Returns the rail width.
	int applyDensity(bool compact);
	static bool compactPreference();

	bool isShown() const;
	int shownWidth() const;                              // 0 while hidden
	void setShown(bool shown);
	void setUsable(bool usable);                         // the whole rail (no document and not in Recent: off)

	// "on" mark on tools that have a window or panel open (label, open).
	void setPanelStates(const QList<QPair<QString, bool>>& states);
	// Tools that need something selected (matched by their label).
	void setToolsEnabled(const QStringList& labels, bool enabled);
	// Tools in the Recent workspace that need a document.
	void setRecentToolsEnabled(bool enabled);
	// The Section tool shows the icon of the active section preset.
	void setSectionIcon(const QString& name);

private:
	QWidget* _widget = nullptr;
	QVBoxLayout* _layout = nullptr;
};
