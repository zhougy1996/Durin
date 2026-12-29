#pragma once

#include "CoreMinimal.h"
#include "MonaRHIRendererAPI.h"
#include "RHIResources.h"
#include "Rendering/ViewportDisplaySource.h"

namespace Durin
{
	class FRHICommandListImmediate;
	struct FConsumedViewportOutputs
	{
		std::vector<std::pair<std::shared_ptr<FViewportOutputReceipt>, uint64>> Receipts;
	};
	// Observe the presentation during command replay, never immediately after
	// recording. Both observations and the native Present are ordered in one stream.
	MONARHIRENDERER_API auto EndDrawingViewportWithReceipts(FRHICommandListImmediate& Commands,
		const FViewportRHIRef& Viewport, bool bPresent, FConsumedViewportOutputs Outputs) -> void;
}
