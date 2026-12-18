#pragma once

#include <QByteArray>
#include <QString>

// The stored Export choices ("Export/*" keys and the export-scope radio from the Settings dialog): last format, unit
// and up-axis choices, the export file dialog's geometry, whether saved sheets are opened afterwards, and whether only
// the selected meshes are exported. Key strings are unchanged.
namespace ExportSettings
{
	QString lastFilter();                         // the format label used last, empty when none
	void setLastFilter(const QString& filter);

	QString unitChoice();                         // "scene" by default
	void setUnitChoice(const QString& key);
	QString upAxisChoice();                       // "default" by default
	void setUpAxisChoice(const QString& key);

	bool exportSelectedOnly();                    // Settings dialog: export selected meshes instead of the scene

	QByteArray fileDialogGeometry();
	void setFileDialogGeometry(const QByteArray& geometry);

	bool openSavedSheet();                        // open the saved sheet / folder afterwards
	void setOpenSavedSheet(bool open);
}