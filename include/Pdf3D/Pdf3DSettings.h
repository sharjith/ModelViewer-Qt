#pragma once

#include <QByteArray>
#include <QString>
#include <QStringList>

// What the 3D PDF export remembers between uses ("pdf3d/*" keys): the export dialog's last choices, the view
// selection, the custom sheet fields per template, and the two dialogs' window geometry. The export dialog, the sheet
// field editors and the template editor no longer spell these keys. Key strings are unchanged.
namespace Pdf3DSettings
{
	// Export dialog
	QByteArray dialogGeometry();
	void setDialogGeometry(const QByteArray& geometry);
	QString author();
	QString company();
	QString scale();
	bool partsList();                 // on by default
	bool viewButtons();               // on by default
	QString templateId();
	QStringList viewsUnchecked();     // view keys left unticked, across documents
	QStringList viewsWithoutMeasurements();
	int animationPlayback();          // 0..2
	bool animationAutoStart();        // on by default

	// Saved when the dialog is accepted; also drops two keys older versions remembered.
	struct Choices
	{
		QString author, company, scale, templateId;
		bool partsList = true, viewButtons = true, animationAutoStart = true;
		QStringList viewsUnchecked, viewsWithoutMeasurements;
		int animationPlayback = 0;
	};
	void saveChoices(const Choices& choices);

	// Custom sheet fields, remembered per template
	QString templateField(const QString& templateId, const QString& fieldId, const QString& fallback);
	bool hasTemplateField(const QString& templateId, const QString& fieldId);   // false the first time, when the default is used
	void setTemplateField(const QString& templateId, const QString& fieldId, const QString& value);

	// Template editor
	QByteArray templateEditorGeometry();
	void setTemplateEditorGeometry(const QByteArray& geometry);
}