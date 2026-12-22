#pragma once

#include "CoreMinimal.h"

#include "EngineAPI.h"

namespace Durin
{
	struct FEngineFrameTiming final
	{
		float FrameIntervalMilliseconds = 0.0f;
		// Main-thread elapsed times for explicit call ranges, including waits within them.
		float EngineTickMilliseconds = 0.0f;
		float UIFrameBuildMilliseconds = 0.0f;
		float SceneSubmissionMilliseconds = 0.0f;
		float UISubmissionMilliseconds = 0.0f;
		float RenderSyncWaitMilliseconds = 0.0f;
	};

	extern ENGINE_API float GAverageFPS;
	extern ENGINE_API float GAverageMS;
	ENGINE_API auto RecordEngineFrameTickTiming(float EngineTickMilliseconds) -> void;
	ENGINE_API auto RecordEngineFrameRenderTimings(float UIFrameBuildMilliseconds,
		float SceneSubmissionMilliseconds, float UISubmissionMilliseconds, float SyncWaitMilliseconds) -> void;
	// Returns the unsmoothed frame. GetEngineFrameTiming retains the display average.
	ENGINE_API auto CalculateFPSTimings() -> FEngineFrameTiming;
	ENGINE_API auto GetEngineFrameTiming() -> const FEngineFrameTiming&;
} // namespace Durin
