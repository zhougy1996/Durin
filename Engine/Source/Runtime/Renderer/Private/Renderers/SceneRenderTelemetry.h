#pragma once

#include "CoreMinimal.h"

#include "Renderers/ViewRenderTelemetry.h"

namespace Durin
{
	struct FSceneRenderPlan;
	struct FViewInfo;
	struct FSortedLightSetSceneInfo;

	// Owns the command-local diagnostic accumulator. Feature preparation and
	// resolved execution values remain the authoritative sources; this value is
	// only reduced/published after a successful frame transaction.
	struct FSceneRenderTelemetry
	{
		FViewRenderTelemetry View;

		RENDERER_API auto Publish(const FSceneRenderPlan& Prepared, const FViewInfo& RenderView,
			const FSortedLightSetSceneInfo& SortedLightSet, FSceneViewStatistics* OutStatistics) -> void;
	};

} // namespace Durin
