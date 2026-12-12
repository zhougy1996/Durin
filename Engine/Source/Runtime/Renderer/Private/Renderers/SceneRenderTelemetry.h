#pragma once

#include "CoreMinimal.h"

#include "Renderers/ViewRenderTelemetry.h"

namespace Durin
{
	struct FSceneRenderPlan;
	struct FResolvedSceneResources;

	// Owns the command-local diagnostic accumulator. Feature preparation and
	// resolved execution values remain the authoritative sources; this value is
	// only reduced/published after a successful frame transaction.
	struct FSceneRenderTelemetry
	{
		FViewRenderTelemetry View;

		RENDERER_API auto Publish(const FSceneRenderPlan& Prepared, const FResolvedSceneResources& Resolved,
			FSceneViewStatistics* OutStatistics) -> void;
	};

} // namespace Durin
