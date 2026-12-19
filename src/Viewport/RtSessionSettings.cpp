#include "RtSessionSettings.h"
#include "CpuPathTracer.h"
#include "RtInteractiveRenderer.h"
#include "RtOptixRayTracingSession.h"
#include "RtRayTracingSession.h"
#include <algorithm>

namespace RtSessionSettings
{
	void applyTo(RtRayTracingSession& session, const RayTracingParameters& params)
	{
		session.setMaxSamples(params.maxSamples());
		session.setDenoiserEnabled(params.denoiserEnabled());
		// Forwarded as-is, including OptiX: RtDenoiser owns its own standalone OptixDeviceContext, so the native OptiX denoiser works
		// regardless of which render engine produced the frame being denoised.
		session.setDenoiserDevicePreference(params.denoiserDevice());
		CpuPathTracer::Settings settings = session.tracerSettings();
		settings.maxBounces                         = params.maxBounces();
		settings.fireflyClampThreshold               = params.fireflyClamp();
		settings.maxTransmissionBounces              = params.maxTransmissionBounces();
		settings.russianRouletteStartDepth           = params.russianRouletteStartDepth();
		settings.enableEnvironmentImportanceSampling = params.envImportanceSampling();
		settings.maxShadowRayHits                    = params.maxShadowRayHits();
		settings.maxVolumeScatterBounces             = params.maxVolumeScatterBounces();
		session.setTracerSettings(settings);
	}

	void applyTo(RtOptixRayTracingSession& session, const RayTracingParameters& params)
	{
		session.setMaxSamples(params.maxSamples());
		session.setMaxBounces(static_cast<uint32_t>(std::max(params.maxBounces(), 1)));
		session.setEnvironmentImportanceSamplingEnabled(params.envImportanceSampling());
		session.setMaxTransmissionBounces(static_cast<uint32_t>(std::max(params.maxTransmissionBounces(), 1)));
		session.setFireflyClampThreshold(params.fireflyClamp());
		session.setRussianRouletteStartDepth(static_cast<uint32_t>(std::max(params.russianRouletteStartDepth(), 1)));
		session.setMaxVolumeScatterBounces(static_cast<uint32_t>(std::max(params.maxVolumeScatterBounces(), 1)));
		session.setDenoiserEnabled(params.denoiserEnabled());
		session.setDenoiserDevicePreference(params.denoiserDevice());
	}

	void applyTo(RtInteractiveRenderer& renderer, const RayTracingParameters& params)
	{
		renderer.setMaxTransmissionBounces(static_cast<uint32_t>(std::max(params.maxTransmissionBounces(), 1)));
		renderer.setFireflyClampThreshold(params.fireflyClamp());
		renderer.setRussianRouletteStartDepth(static_cast<uint32_t>(std::max(params.russianRouletteStartDepth(), 1)));
		renderer.setMaxVolumeScatterBounces(static_cast<uint32_t>(std::max(params.maxVolumeScatterBounces(), 1)));
		renderer.setDenoiserEnabled(params.denoiserEnabled());
		renderer.setDenoiserDevicePreference(params.denoiserDevice());
	}
}