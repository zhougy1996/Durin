#pragma once

#include "CoreMinimal.h"

#include "Renderers/ViewRenderTelemetry.h"

namespace Durin
{
	struct FSceneRenderPlan;
	struct FSortedLightSetSceneInfo;
	struct FResolvedSceneResources;

	// Owns the command-local diagnostic accumulator. Feature preparation and
	// resolved execution values remain the authoritative sources; this value is
	// only reduced/published after a successful frame transaction.
	struct FSceneRenderTelemetry
	{
		FViewRenderTelemetry View;
	};

	class RENDERER_API FSceneTelemetryPublication final
	{
	public:
		FSceneTelemetryPublication(
			FSceneRenderTelemetry& InTelemetry,
			FSceneViewStatistics* InOutStatistics)
			: Telemetry(InTelemetry), OutStatistics(InOutStatistics)
		{
		}

		auto Commit(const FSceneRenderPlan& Prepared, const FResolvedSceneResources& Resolved, const FSortedLightSetSceneInfo& FamilyLights, uint8 ViewLightingChannelMask) -> void;

	private:
		FSceneRenderTelemetry& Telemetry;
		FSceneViewStatistics* OutStatistics = nullptr;
		bool bCommitted = false;
	};

} // namespace Durin
