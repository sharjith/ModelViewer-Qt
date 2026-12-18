#include "RayTracingSettings.h"

#include <QSettings>
#include <QString>

namespace RayTracingSettings
{
	namespace
	{
		const char* const kMigratedKeys[] = {
			"maxSamples", "maxBounces", "denoiserEnabled", "fireflyClamp",
			"maxTransmissionBounces", "russianRouletteDepth", "maxShadowRayHits",
			"maxVolumeScatterBounces", "envImportanceSampling",
			"denoiserDevicePreference", "enginePreference"
		};

		// Copies a value from the old "pathtracing/<key>" to "raytracing/<key>" when only the old one exists.
		void migrate(QSettings& settings, const QString& key)
		{
			const QString newKey = QStringLiteral("raytracing/") + key;
			const QString oldKey = QStringLiteral("pathtracing/") + key;
			if (!settings.contains(newKey) && settings.contains(oldKey))
				settings.setValue(newKey, settings.value(oldKey));
		}
	}

	Values load(const Values& current)
	{
		QSettings settings;
		for (const char* key : kMigratedKeys)
			migrate(settings, QString::fromLatin1(key));

		Values v = current;
		v.maxSamples = settings.value("raytracing/maxSamples", current.maxSamples).toUInt();
		v.maxBounces = settings.value("raytracing/maxBounces", current.maxBounces).toInt();
		v.denoiserEnabled = settings.value("raytracing/denoiserEnabled", current.denoiserEnabled).toBool();
		v.fireflyClamp = settings.value("raytracing/fireflyClamp", current.fireflyClamp).toFloat();
		v.maxTransmissionBounces = settings.value("raytracing/maxTransmissionBounces", current.maxTransmissionBounces).toInt();
		v.russianRouletteDepth = settings.value("raytracing/russianRouletteDepth", current.russianRouletteDepth).toInt();
		v.maxVolumeScatterBounces = settings.value("raytracing/maxVolumeScatterBounces", current.maxVolumeScatterBounces).toInt();
		v.maxShadowRayHits = settings.value("raytracing/maxShadowRayHits", current.maxShadowRayHits).toInt();
		v.envImportanceSampling = settings.value("raytracing/envImportanceSampling", current.envImportanceSampling).toBool();
		v.denoiserDevicePreference = settings.value("raytracing/denoiserDevicePreference", current.denoiserDevicePreference).toInt();
		v.enginePreference = settings.value("raytracing/enginePreference", current.enginePreference).toInt();
		return v;
	}

	void save(const Values& v)
	{
		QSettings settings;
		settings.setValue("raytracing/maxSamples", v.maxSamples);
		settings.setValue("raytracing/maxBounces", v.maxBounces);
		settings.setValue("raytracing/denoiserEnabled", v.denoiserEnabled);
		settings.setValue("raytracing/fireflyClamp", v.fireflyClamp);
		settings.setValue("raytracing/maxTransmissionBounces", v.maxTransmissionBounces);
		settings.setValue("raytracing/russianRouletteDepth", v.russianRouletteDepth);
		settings.setValue("raytracing/maxShadowRayHits", v.maxShadowRayHits);
		settings.setValue("raytracing/maxVolumeScatterBounces", v.maxVolumeScatterBounces);
		settings.setValue("raytracing/envImportanceSampling", v.envImportanceSampling);
		settings.setValue("raytracing/denoiserDevicePreference", v.denoiserDevicePreference);
		settings.setValue("raytracing/enginePreference", v.enginePreference);
	}

	QByteArray dialogGeometry()
	{
		QSettings settings;
		migrate(settings, QStringLiteral("geometry"));
		return settings.value("raytracing/geometry", QByteArray()).toByteArray();
	}

	void setDialogGeometry(const QByteArray& geometry)
	{
		QSettings settings;
		settings.setValue("raytracing/geometry", geometry);
	}
}