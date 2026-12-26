#pragma once

#include "CoreMinimal.h"
#include "MonaCoreAPI.h"
#include "Rendering/ViewportDisplaySource.h"

namespace Durin
{
	class FRHICommandListImmediate;
	struct FConsumedViewportOutputs
	{
		std::vector<std::pair<std::shared_ptr<FViewportOutputReceipt>, uint64>> Receipts;
		// Optional replay result. Read after drain. Never keeps a viewport alive.
		std::shared_ptr<uint64> PresentationSerial;
	};
	// Observe the presentation during command replay, never immediately after
	// recording. Both observations and the native Present are ordered in one stream.
	MONACORE_API auto EndDrawingViewportWithReceipts(FRHICommandListImmediate& Commands,
		const FViewportRHIRef& Viewport, bool bPresent, FConsumedViewportOutputs Outputs) -> void;
}
