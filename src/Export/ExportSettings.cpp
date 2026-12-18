#include "ExportSettings.h"

#include <QSettings>

namespace ExportSettings
{
	QString lastFilter() { return QSettings().value(QStringLiteral("Export/lastFilter")).toString(); }
	void setLastFilter(const QString& filter) { QSettings().setValue(QStringLiteral("Export/lastFilter"), filter); }

	QString unitChoice() { return QSettings().value(QStringLiteral("Export/unitChoice"), QStringLiteral("scene")).toString(); }
	void setUnitChoice(const QString& key) { QSettings().setValue(QStringLiteral("Export/unitChoice"), key); }
	QString upAxisChoice() { return QSettings().value(QStringLiteral("Export/upAxisChoice"), QStringLiteral("default")).toString(); }
	void setUpAxisChoice(const QString& key) { QSettings().setValue(QStringLiteral("Export/upAxisChoice"), key); }

	bool exportSelectedOnly() { return !QSettings().value(QStringLiteral("radioButtonExportScene"), true).toBool(); }

	QByteArray fileDialogGeometry() { return QSettings().value(QStringLiteral("Export/fileDialogGeometry")).toByteArray(); }
	void setFileDialogGeometry(const QByteArray& geometry) { QSettings().setValue(QStringLiteral("Export/fileDialogGeometry"), geometry); }

	bool openSavedSheet() { return QSettings().value(QStringLiteral("Export/openSavedSheet"), false).toBool(); }
	void setOpenSavedSheet(bool open) { QSettings().setValue(QStringLiteral("Export/openSavedSheet"), open); }
}