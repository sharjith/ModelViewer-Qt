#include "RayTracingParameters.h"
#include "RayTracingSettings.h"

void RayTracingParameters::loadStored()
{
	// Stored values (with the old "pathtracing/*" migration) come from RayTracingSettings; anything not stored keeps the current value.
	RayTracingSettings::Values cur;
	cur.maxSamples = _maxSamples;
	cur.maxBounces = _maxBounces;
	cur.denoiserEnabled = _denoiserEnabled;
	cur.fireflyClamp = _fireflyClamp;
	cur.maxTransmissionBounces = _maxTransmissionBounces;
	cur.russianRouletteDepth = _russianRouletteStartDepth;
	cur.maxVolumeScatterBounces = _maxVolumeScatterBounces;
	cur.maxShadowRayHits = _maxShadowRayHits;
	cur.envImportanceSampling = _envImportanceSampling;
	cur.denoiserDevicePreference = static_cast<int>(_denoiserDevice);
	cur.enginePreference = static_cast<int>(_enginePreference);

	const RayTracingSettings::Values v = RayTracingSettings::load(cur);
	_maxSamples = v.maxSamples;
	_maxBounces = v.maxBounces;
	_denoiserEnabled = v.denoiserEnabled;
	_fireflyClamp = v.fireflyClamp;
	_maxTransmissionBounces = v.maxTransmissionBounces;
	_russianRouletteStartDepth = v.russianRouletteDepth;
	_maxVolumeScatterBounces = v.maxVolumeScatterBounces;
	_maxShadowRayHits = v.maxShadowRayHits;
	_envImportanceSampling = v.envImportanceSampling;
	_denoiserDevice = static_cast<DenoiserDevicePreference>(v.denoiserDevicePreference);
	_enginePreference = static_cast<RtRayTracingEnginePreference>(v.enginePreference);
}