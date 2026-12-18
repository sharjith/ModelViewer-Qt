#include "Pdf3DSettings.h"

#include <QSettings>

namespace Pdf3DSettings
{
	QByteArray dialogGeometry() { return QSettings().value(QStringLiteral("pdf3d/dialogGeometry2")).toByteArray(); }
	void setDialogGeometry(const QByteArray& geometry) { QSettings().setValue(QStringLiteral("pdf3d/dialogGeometry2"), geometry); }
	QString author() { return QSettings().value(QStringLiteral("pdf3d/author")).toString(); }
	QString company() { return QSettings().value(QStringLiteral("pdf3d/company")).toString(); }
	QString scale() { return QSettings().value(QStringLiteral("pdf3d/scale")).toString(); }
	bool partsList() { return QSettings().value(QStringLiteral("pdf3d/partsList"), true).toBool(); }
	bool viewButtons() { return QSettings().value(QStringLiteral("pdf3d/viewButtons"), true).toBool(); }
	QString templateId() { return QSettings().value(QStringLiteral("pdf3d/template")).toString(); }
	QStringList viewsUnchecked() { return QSettings().value(QStringLiteral("pdf3d/viewsUnchecked")).toStringList(); }
	QStringList viewsWithoutMeasurements() { return QSettings().value(QStringLiteral("pdf3d/viewsWithoutMeasurements")).toStringList(); }
	int animationPlayback() { return QSettings().value(QStringLiteral("pdf3d/animationPlayback"), 0).toInt(); }
	bool animationAutoStart() { return QSettings().value(QStringLiteral("pdf3d/animationAutoStart"), true).toBool(); }

	void saveChoices(const Choices& c)
	{
		QSettings settings;
		settings.remove(QStringLiteral("pdf3d/drawingNumber"));   // older versions remembered these two
		settings.remove(QStringLiteral("pdf3d/revision"));
		settings.setValue(QStringLiteral("pdf3d/author"), c.author);
		settings.setValue(QStringLiteral("pdf3d/company"), c.company);
		settings.setValue(QStringLiteral("pdf3d/scale"), c.scale);
		settings.setValue(QStringLiteral("pdf3d/partsList"), c.partsList);
		settings.setValue(QStringLiteral("pdf3d/viewButtons"), c.viewButtons);
		settings.setValue(QStringLiteral("pdf3d/template"), c.templateId);
		settings.setValue(QStringLiteral("pdf3d/viewsUnchecked"), c.viewsUnchecked);
		settings.setValue(QStringLiteral("pdf3d/viewsWithoutMeasurements"), c.viewsWithoutMeasurements);
		settings.setValue(QStringLiteral("pdf3d/animationPlayback"), c.animationPlayback);
		settings.setValue(QStringLiteral("pdf3d/animationAutoStart"), c.animationAutoStart);
	}

	QString templateField(const QString& templateId, const QString& fieldId, const QString& fallback)
	{
		return QSettings().value(QStringLiteral("pdf3d/templates/%1/%2").arg(templateId, fieldId), fallback).toString();
	}
	bool hasTemplateField(const QString& templateId, const QString& fieldId)
	{
		return QSettings().contains(QStringLiteral("pdf3d/templates/%1/%2").arg(templateId, fieldId));
	}
	void setTemplateField(const QString& templateId, const QString& fieldId, const QString& value)
	{
		QSettings().setValue(QStringLiteral("pdf3d/templates/%1/%2").arg(templateId, fieldId), value);
	}

	QByteArray templateEditorGeometry() { return QSettings().value(QStringLiteral("pdf3d/templateEditorGeometry2")).toByteArray(); }
	void setTemplateEditorGeometry(const QByteArray& geometry) { QSettings().setValue(QStringLiteral("pdf3d/templateEditorGeometry2"), geometry); }
}