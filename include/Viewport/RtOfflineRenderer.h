#pragma once
#include "RayTracingParameters.h"
#include "RtSceneSnapshot.h"
#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <glm/glm.hpp>
#include <vector>

// Blocking, one-shot ray-traced renders of a finished scene snapshot (used by the render dialog's Export and the batch renderer). Each call
// builds its own BVH / GPU scene and accumulator, so it never disturbs whatever the interactive viewport sessions are doing. The snapshot is
// built by the caller; this class only traces, accumulates and denoises it.
class RtOfflineRenderer
{
public:
	using Progress = std::function<void(uint32_t currentSample, uint32_t maxSamples)>;

	// `cancel` is polled between samples (and inside a CPU pass); set it from anywhere to stop. Returns false when nothing was produced
	// (cancelled, unavailable, or empty scene); *outCancelled tells a cancel apart.
	static bool renderCpu(const std::shared_ptr<const RtSceneSnapshot>& snapshot, int width, int height, const RayTracingParameters& params,
		const std::atomic<bool>& cancel, const Progress& onProgress, std::vector<glm::vec3>& outLinearRgb, bool* outCancelled);
	static bool renderGpu(const RtSceneSnapshot& snapshot, int width, int height, const RayTracingParameters& params,
		const std::atomic<bool>& cancel, const Progress& onProgress, std::vector<glm::vec3>& outLinearRgb, bool* outCancelled);
};