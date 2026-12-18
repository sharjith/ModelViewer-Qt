#include "GeneralSettings.h"

#include <QSettings>

namespace GeneralSettings
{
	int undoLimit() { return QSettings().value(QStringLiteral("spinBoxUndoLimit"), 50).toInt(); }
	int navigationTreeFontSize(int fallback) { return QSettings().value(QStringLiteral("spinBoxNavigationTreeFontSize"), fallback).toInt(); }
	QString defaultSkyboxHDRI() { return QSettings().value(QStringLiteral("comboBoxDefaultSkyboxHDRI"), QString()).toString(); }
	QString defaultSkyboxLDRI() { return QSettings().value(QStringLiteral("comboBoxDefaultSkyboxLDRI"), QString()).toString(); }

	bool navigationPanelPinned() { return QSettings().value(QStringLiteral("NavigationPanelPinned"), true).toBool(); }
	void setNavigationPanelPinned(bool pinned) { QSettings().setValue(QStringLiteral("NavigationPanelPinned"), pinned); }
}