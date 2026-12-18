#include "Workbench/WorkbenchSettings.h"

#include <QSettings>
#include <QVariant>

#include <algorithm>

namespace {
const QString kLayout = QStringLiteral("UI/workbenchLayout");
const QString kWorkspace = QStringLiteral("UI/workbenchWorkspace");
const QString kRailCollapsed = QStringLiteral("UI/workbenchRailCollapsed");
const QString kCompactRail = QStringLiteral("UI/workbenchCompactRail");
const QString kSingleRow = QStringLiteral("UI/workbenchSingleRow");
const QString kCompactTree = QStringLiteral("UI/compactTree");
const QString kInspectorOverlay = QStringLiteral("UI/workbenchInspectorOverlay");
const QString kInspectorPinned = QStringLiteral("UI/workbenchInspectorPinned");
const QString kInspectorWidth = QStringLiteral("UI/workbenchInspectorWidthPx");
const QString kCanvasPinned = QStringLiteral("UI/workbenchCanvasPinned");
const QString kCanvasHideMs = QStringLiteral("UI/workbenchCanvasHideMs");
const QString kSelectionStrip = QStringLiteral("UI/workbenchSelectionStrip");
const QString kPinnedTools = QStringLiteral("UI/workbenchPinnedTools");
const QString kRecentTools = QStringLiteral("UI/workbenchRecentTools");
}

namespace WorkbenchSettings
{
	bool workbenchLayout() { return QSettings().value(kLayout, true).toBool(); }
	void setWorkbenchLayout(bool enabled) { QSettings().setValue(kLayout, enabled); }
	int workspace() { return QSettings().value(kWorkspace, 1).toInt(); }
	void setWorkspace(int index) { QSettings().setValue(kWorkspace, index); }
	bool railCollapsed() { return QSettings().value(kRailCollapsed, false).toBool(); }
	void setRailCollapsed(bool collapsed) { QSettings().setValue(kRailCollapsed, collapsed); }

	bool compactRail() { return QSettings().value(kCompactRail, false).toBool(); }
	bool singleRowHeader() { return QSettings().value(kSingleRow, false).toBool(); }
	bool compactTree() { return QSettings().value(kCompactTree, false).toBool(); }
	void setDensityBundle(bool compact)
	{
		QSettings settings;
		settings.setValue(kCompactRail, compact);
		settings.setValue(kSingleRow, compact);
		settings.setValue(kCompactTree, compact);
	}

	bool inspectorOverlay() { return QSettings().value(kInspectorOverlay, false).toBool(); }
	void setInspectorOverlay(bool overlay) { QSettings().setValue(kInspectorOverlay, overlay); }
	bool inspectorPinned() { return QSettings().value(kInspectorPinned, false).toBool(); }
	void setInspectorPinned(bool pinned) { QSettings().setValue(kInspectorPinned, pinned); }
	int inspectorWidth() { return QSettings().value(kInspectorWidth, 0).toInt(); }
	void setInspectorWidth(QSettings& settings, int width) { settings.setValue(kInspectorWidth, width); }

	bool canvasPinned() { return QSettings().value(kCanvasPinned, false).toBool(); }
	void setCanvasPinned(bool pinned) { QSettings().setValue(kCanvasPinned, pinned); }
	int canvasHideMs() { return std::clamp(QSettings().value(kCanvasHideMs, 4000).toInt(), 500, 20000); }
	bool selectionStrip(QPointF* fraction)
	{
		const QVariant stored = QSettings().value(kSelectionStrip);
		if (!stored.isValid()) return false;
		if (fraction) *fraction = stored.toPointF();
		return true;
	}
	void setSelectionStrip(const QPointF& fraction) { QSettings().setValue(kSelectionStrip, fraction); }
	void resetSelectionStrip() { QSettings().remove(kSelectionStrip); }

	QStringList pinnedTools() { return QSettings().value(kPinnedTools).toStringList(); }
	void setPinnedTools(const QStringList& ids) { QSettings().setValue(kPinnedTools, ids); }
	QStringList recentTools() { return QSettings().value(kRecentTools).toStringList(); }
	void setRecentTools(const QStringList& ids) { QSettings().setValue(kRecentTools, ids); }
}
