#pragma once
#include "RayTracingParameters.h"

class RtRayTracingSession;
class RtOptixRayTracingSession;
class RtInteractiveRenderer;

// Hands the user's ray-tracing quality settings to each kind of session, so the three engines are configured from one place and cannot drift
// apart. (Which settings each engine takes differs: the interactive renderer's bounce budget, for one, belongs to RtInteractionController.)
namespace RtSessionSettings
{
	void applyTo(RtRayTracingSession& session, const RayTracingParameters& params);          // CPU / Embree
	void applyTo(RtOptixRayTracingSession& session, const RayTracingParameters& params);     // GPU, settled session
	// GPU, interactive accumulator: everything but the bounce budget and sample counts that RtInteractionController owns.
	void applyTo(RtInteractiveRenderer& renderer, const RayTracingParameters& params);
}