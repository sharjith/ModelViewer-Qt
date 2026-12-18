#include "GeneralSettings.h"

#include <QSettings>

namespace GeneralSettings
{
	int undoLimit() { return QSettings().value(QStringLiteral("spinBoxUndoLimit"), 50).toInt(); }
	int navigationTreeFontSize(int fallback) { return QSettings().value(QStringLiteral("spinBoxNavigationTreeFontSize"), fallback).toInt(); }
	QString defaultSkyboxHDRI() { return QSettings().value(QStringLiteral("comboBoxDefaultSkyboxHDRI"), QString()).toString(); }
	QString defaultSkyboxLDRI() { return QSettings().value(QStringLiteral("comboBoxDefaultSkyboxLDRI"), QString()).toString(); }

	QString tutorialDisplayMode() { return QSettings().value(QStringLiteral("tutorial/displayMode"), QStringLiteral("ask")).toString(); }
	void setTutorialDisplayMode(const QString& mode) { QSettings().setValue(QStringLiteral("tutorial/displayMode"), mode); }
	void setTutorialLauncherPrompt(bool show) { QSettings().setValue(QStringLiteral("checkTutorialLaunch"), show); }

	bool navigationPanelPinned() { return QSettings().value(QStringLiteral("NavigationPanelPinned"), true).toBool(); }
	void setNavigationPanelPinned(bool pinned) { QSettings().setValue(QStringLiteral("NavigationPanelPinned"), pinned); }

	bool documentsInTitleBar() { return QSettings().value(QStringLiteral("UI/documentsInTitleBar"), false).toBool(); }
	void setDocumentsInTitleBar(bool inTitleBar) { QSettings().setValue(QStringLiteral("UI/documentsInTitleBar"), inTitleBar); }
}