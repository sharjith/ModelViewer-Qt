#pragma once
#include "RtDenoiser.h"
#include <algorithm>
#include <cstdint>

// Which engine renders the ray-traced view (the settings dropdown). Auto resolves to a concrete CPU or GPU choice through
// ViewportWidget::effectiveRayTracingEnginePreference(); every render path reads the effective value, never this raw one.
enum class RtRayTracingEnginePreference
{
	Auto,
	CPU,
	GPU
};

// The user-adjustable quality settings of the ray-traced view, owned by one viewport. They outlive arming and disarming and apply to the next
// session that starts. The setters keep each value in its valid range, so no caller repeats the clamping. The defaults match the CPU path
// tracer's own, and the sample count is deliberately low (16): a responsive live view that refines quickly. Offline export uses the same value,
// so raise it there before a final render.
class RayTracingParameters
{
public:
	uint32_t maxSamples() const { return _maxSamples; }
	int maxBounces() const { return _maxBounces; }
	bool denoiserEnabled() const { return _denoiserEnabled; }
	bool envImportanceSampling() const { return _envImportanceSampling; }
	float fireflyClamp() const { return _fireflyClamp; }
	int maxTransmissionBounces() const { return _maxTransmissionBounces; }
	int russianRouletteStartDepth() const { return _russianRouletteStartDepth; }
	int maxVolumeScatterBounces() const { return _maxVolumeScatterBounces; }
	int maxShadowRayHits() const { return _maxShadowRayHits; } // CPU (Embree) only
	DenoiserDevicePreference denoiserDevice() const { return _denoiserDevice; }
	RtRayTracingEnginePreference enginePreference() const { return _enginePreference; }

	void setMaxSamples(uint32_t samples) { _maxSamples = samples > 0 ? samples : 1; }
	void setMaxBounces(int bounces) { _maxBounces = std::max(1, bounces); }
	void setDenoiserEnabled(bool enabled) { _denoiserEnabled = enabled; }
	void setEnvImportanceSampling(bool enabled) { _envImportanceSampling = enabled; }
	void setFireflyClamp(float threshold) { _fireflyClamp = std::max(0.01f, threshold); }
	void setMaxTransmissionBounces(int bounces) { _maxTransmissionBounces = std::max(1, bounces); }
	void setRussianRouletteStartDepth(int depth) { _russianRouletteStartDepth = std::max(1, depth); }
	void setMaxVolumeScatterBounces(int bounces) { _maxVolumeScatterBounces = std::max(1, bounces); }
	void setMaxShadowRayHits(int hits) { _maxShadowRayHits = std::max(1, hits); }
	void setDenoiserDevice(DenoiserDevicePreference device) { _denoiserDevice = device; }
	void setEnginePreference(RtRayTracingEnginePreference preference) { _enginePreference = preference; }

	// Applies the stored "raytracing/*" values on top of the current ones; a value that was never stored stays as it is.
	void loadStored();

private:
	uint32_t _maxSamples = 16;
	int _maxBounces = 6;
	bool _denoiserEnabled = true;
	bool _envImportanceSampling = true;
	float _fireflyClamp = 3.0f;
	int _maxTransmissionBounces = 32;
	int _russianRouletteStartDepth = 3;
	int _maxVolumeScatterBounces = 64;
	int _maxShadowRayHits = 8; // matches CpuPathTracer::Settings::maxShadowRayHits
	DenoiserDevicePreference _denoiserDevice = DenoiserDevicePreference::Auto;
	RtRayTracingEnginePreference _enginePreference = RtRayTracingEnginePreference::Auto;
};