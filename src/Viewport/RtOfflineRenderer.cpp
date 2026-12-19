#include "RtOfflineRenderer.h"
#include "CpuPathTracer.h"
#include "RtDenoiser.h"
#include "RtEmbreeScene.h"
#include "RtEnvironmentSampler.h"
#include "RtFrameAccumulator.h"
#include "RtOptixSceneTracer.h"
#include <algorithm>

bool RtOfflineRenderer::renderCpu(const std::shared_ptr<const RtSceneSnapshot>& snapshot, int width, int height, const RayTracingParameters& params,
	const std::atomic<bool>& cancel, const Progress& onProgress, std::vector<glm::vec3>& outLinearRgb, bool* outCancelled)
{
	// A fresh, independent BVH/environment-sampler/accumulator - entirely
	// separate from _rtSession/_embreeScene (whatever the interactive
	// viewport is doing, if anything, keeps running completely undisturbed
	// by this call).
	RtEmbreeScene embreeScene;
	embreeScene.build(snapshot);

	RtEnvironmentSampler envSampler;
	envSampler.build(snapshot->environment);

	CpuPathTracer tracer;
	CpuPathTracer::Settings settings;
	settings.maxBounces                         = params.maxBounces();
	settings.fireflyClampThreshold               = params.fireflyClamp();
	settings.maxTransmissionBounces              = params.maxTransmissionBounces();
	settings.russianRouletteStartDepth           = params.russianRouletteStartDepth();
	settings.enableEnvironmentImportanceSampling = params.envImportanceSampling();
	settings.maxShadowRayHits                    = params.maxShadowRayHits();
	settings.maxVolumeScatterBounces              = params.maxVolumeScatterBounces();
	tracer.setSettings(settings);

	RtFrameAccumulator accumulator;
	accumulator.resize(width, height);
	accumulator.reset();

	for (uint32_t sample = 0; sample < params.maxSamples(); ++sample)
	{
		if (cancel.load(std::memory_order_acquire))
		{
			if (outCancelled) *outCancelled = true;
			return false;
		}

		std::vector<glm::vec3> passResult;
		std::vector<float> hitMask;
		std::vector<glm::vec3> albedoResult, normalResult;
		tracer.renderPass(embreeScene, *snapshot, envSampler, width, height, sample, passResult,
			&cancel, &hitMask, &albedoResult, &normalResult);
		if (cancel.load(std::memory_order_acquire))
		{
			// passResult may only be partially filled - see renderPass()'s
			// own cancelFlag doc comment - must be discarded, not accumulated.
			if (outCancelled) *outCancelled = true;
			return false;
		}
		accumulator.accumulate(passResult, &hitMask, &albedoResult, &normalResult);

		if (onProgress)
			onProgress(sample + 1, params.maxSamples());
	}

	std::vector<glm::vec3> resolved = accumulator.resolve();
	outLinearRgb = resolved;

	if (params.denoiserEnabled())
	{
		// Forwarded as-is (see startRayTracedSession()'s identical comment) -
		// the native OptiX denoiser works regardless of which engine rendered
		// this frame, since RtDenoiser owns its own standalone
		// OptixDeviceContext rather than reusing the path tracer's.
		RtDenoiser denoiser(params.denoiserDevice());
		std::vector<glm::vec3> denoised;
		const std::vector<glm::vec3> albedo = accumulator.resolveAlbedo();
		const std::vector<glm::vec3> normal = accumulator.resolveNormal();
		denoiser.denoise(resolved, width, height, denoised, params.maxSamples(), &albedo, &normal);

		// Restore the raw (undenoised) value for pixels whose primary ray
		// never hit geometry - matches RtRayTracingSession::publishLatest()'s
		// exact same reasoning (OIDN has no guide data to work from for a
		// pure environment-miss pixel, so left to its own devices it
		// over-smooths sharp background/skybox detail into a blurred
		// prefilter-map look).
		const std::vector<float>& hitCounts = accumulator.hitCounts();
		if (hitCounts.size() == denoised.size())
		{
			for (size_t i = 0; i < denoised.size(); ++i)
				if (hitCounts[i] <= 0.0f)
					denoised[i] = resolved[i];
		}

		outLinearRgb = std::move(denoised);
	}

	return true;
}

bool RtOfflineRenderer::renderGpu(const RtSceneSnapshot& snapshot, int width, int height, const RayTracingParameters& params,
	const std::atomic<bool>& cancel, const Progress& onProgress, std::vector<glm::vec3>& outLinearRgb, bool* outCancelled)
{
	// A fresh, independent tracer/GAS-IAS build - entirely separate from
	// _ptOptixSession (whatever the interactive GPU session, if any, keeps
	// running completely undisturbed by this call) - mirrors the CPU path's
	// identical fresh-RtEmbreeScene rationale above.
	RtOptixSceneTracer tracer;
	if (!tracer.isAvailable())
		return false;
	// An empty scene is a valid, benign state, not a failure - see
	// startOptixTestRayTracedSession()'s identical check for the full
	// write-up (this call site doesn't add its own qWarning() on top, but
	// skipping the call entirely still avoids buildScene()'s own).
	if (snapshot.instances.empty())
		return false;
	if (!tracer.buildScene(snapshot))
		return false;

	const size_t pixelCount = static_cast<size_t>(width) * static_cast<size_t>(height);
	const uint32_t maxSamples = std::max<uint32_t>(params.maxSamples(), 1);

	// Running means in double precision, accumulated across chunks - same
	// numerically-steadier-than-fp32 rationale as RtOptixRayTracingSession::
	// workerLoop(), which this loop otherwise mirrors exactly (just as a
	// plain blocking loop instead of a background worker - see this
	// function's own doc comment in ViewportWidget.h).
	std::vector<glm::dvec3> runningMean(pixelCount, glm::dvec3(0.0));
	std::vector<glm::dvec3> runningMeanAlbedo(pixelCount, glm::dvec3(0.0));
	std::vector<glm::dvec3> runningMeanNormal(pixelCount, glm::dvec3(0.0));
	std::vector<double>     runningMeanAlpha(pixelCount, 0.0);
	uint32_t sampleCount = 0;

	// Chunk size of 1 keeps onProgress's documented "once per completed
	// sample" contract identical to the CPU path above, rather than only
	// updating once per (potentially large) GPU launch chunk.
	while (sampleCount < maxSamples)
	{
		if (cancel.load(std::memory_order_acquire))
		{
			if (outCancelled) *outCancelled = true;
			return false;
		}

		std::vector<glm::vec3> chunkFrame, chunkAlbedo, chunkNormal;
		std::vector<float> chunkAlpha;
		if (!tracer.renderScene(snapshot.camera, snapshot.environment, width, height, 1, sampleCount,
			static_cast<unsigned int>(std::max(params.maxBounces(), 1)),
			snapshot.shadowsEnabled, snapshot.selfShadowsEnabled, params.envImportanceSampling(),
			static_cast<unsigned int>(std::max(params.maxTransmissionBounces(), 1)), params.fireflyClamp(),
			static_cast<unsigned int>(std::max(params.russianRouletteStartDepth(), 1)),
			static_cast<unsigned int>(std::max(params.maxVolumeScatterBounces(), 1)),
			chunkFrame, chunkAlbedo, chunkNormal, chunkAlpha))
			return false;
		if (chunkFrame.size() != pixelCount)
			return false;

		const uint32_t newSampleCount = sampleCount + 1;
		const double chunkWeight = 1.0 / static_cast<double>(newSampleCount);
		for (size_t i = 0; i < pixelCount; ++i)
		{
			runningMean[i]       += (glm::dvec3(chunkFrame[i])  - runningMean[i])       * chunkWeight;
			runningMeanAlbedo[i] += (glm::dvec3(chunkAlbedo[i]) - runningMeanAlbedo[i]) * chunkWeight;
			runningMeanNormal[i] += (glm::dvec3(chunkNormal[i]) - runningMeanNormal[i]) * chunkWeight;
			runningMeanAlpha[i]  += (static_cast<double>(chunkAlpha[i]) - runningMeanAlpha[i]) * chunkWeight;
		}
		sampleCount = newSampleCount;

		if (onProgress)
			onProgress(sampleCount, maxSamples);
	}

	std::vector<glm::vec3> resolved(pixelCount);
	for (size_t i = 0; i < pixelCount; ++i)
		resolved[i] = glm::vec3(runningMean[i]);
	outLinearRgb = resolved;

	if (params.denoiserEnabled())
	{
		std::vector<glm::vec3> resolvedAlbedo(pixelCount), resolvedNormal(pixelCount);
		for (size_t i = 0; i < pixelCount; ++i)
		{
			resolvedAlbedo[i] = glm::vec3(runningMeanAlbedo[i]);
			resolvedNormal[i] = glm::vec3(runningMeanNormal[i]);
		}

		RtDenoiser denoiser(params.denoiserDevice());
		std::vector<glm::vec3> denoised;
		denoiser.denoise(resolved, width, height, denoised, maxSamples, &resolvedAlbedo, &resolvedNormal);

		// Pure-background pixels (no primary ray ever hit geometry) keep the
		// raw accumulated value - OIDN over-smooths a sharp traced background
		// it has no guide values for - matches RtOptixRayTracingSession::
		// workerLoop()'s identical restoration exactly.
		for (size_t i = 0; i < pixelCount; ++i)
			if (runningMeanAlpha[i] <= 0.0)
				denoised[i] = resolved[i];

		outLinearRgb = std::move(denoised);
	}

	return true;
}
