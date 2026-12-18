#pragma once

#include <QByteArray>
#include <cstdint>

// The stored Ray Tracing settings ("raytracing/*" keys): the render options the viewport keeps and the Ray Tracing
// dialog's window geometry. The viewport and the dialog no longer spell any of these keys. Key strings are unchanged.
// The preference values are stored as ints (the enum types belong to the viewport); callers cast.
namespace RayTracingSettings
{
	struct Values
	{
		uint32_t maxSamples = 16;
		int maxBounces = 8;
		bool denoiserEnabled = true;
		float fireflyClamp = 10.0f;
		int maxTransmissionBounces = 8;
		int russianRouletteDepth = 3;
		int maxVolumeScatterBounces = 8;
		int maxShadowRayHits = 8;
		bool envImportanceSampling = true;
		int denoiserDevicePreference = 0;
		int enginePreference = 0;
	};

	// Reads the stored values; anything not stored keeps the value in `current`. Copies forward the older
	// "pathtracing/*" keys once (the Path Tracing -> Ray Tracing rename) so earlier choices are not lost.
	Values load(const Values& current);
	void save(const Values& values);

	QByteArray dialogGeometry();     // also migrates "pathtracing/geometry" once
	void setDialogGeometry(const QByteArray& geometry);
}