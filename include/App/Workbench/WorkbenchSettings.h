#pragma once

#include <QPointF>
#include <QString>
#include <QStringList>

class QSettings;

// Every stored Workbench preference (QSettings group "UI/workbench*" plus the compact-tree key), with its default and
// type. Nothing else in the program spells these keys, so a rename or a default change happens here only. The stored key
// strings are unchanged from earlier versions: an existing settings file keeps working.
namespace WorkbenchSettings
{
	// Layout
	bool workbenchLayout();                         // Workbench (true) or Classic layout
	void setWorkbenchLayout(bool enabled);
	int workspace();                                // 0..4, the active rail workspace
	void setWorkspace(int index);
	bool railCollapsed();
	void setRailCollapsed(bool collapsed);

	// Interface density bundle (see WorkbenchDensity)
	bool compactRail();
	bool singleRowHeader();
	bool compactTree();
	void setDensityBundle(bool compact);            // rail, single-row header and tree rows; the Inspector's own keys follow separately

	// Inspector
	bool inspectorOverlay();
	void setInspectorOverlay(bool overlay);
	bool inspectorPinned();
	void setInspectorPinned(bool pinned);
	int inspectorWidth();                           // 0 = never stored
	void setInspectorWidth(QSettings& settings, int width);

	// Canvas controls and selection strip
	bool canvasPinned();
	void setCanvasPinned(bool pinned);
	int canvasHideMs();                             // clamped 500..20000
	bool selectionStrip(QPointF* fraction);         // false when the user never moved it
	void setSelectionStrip(const QPointF& fraction);
	void resetSelectionStrip();

	// Rail tools
	QStringList pinnedTools();
	void setPinnedTools(const QStringList& ids);
	QStringList recentTools();
	void setRecentTools(const QStringList& ids);
}
