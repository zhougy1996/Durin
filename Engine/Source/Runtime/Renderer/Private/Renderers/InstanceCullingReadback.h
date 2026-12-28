#pragma once

#include "CoreMinimal.h"
#include "InstanceCullingCapture.h"
#include "RHIGPUReadback.h"
#include "RHIResources.h"

namespace Durin
{
	class FInstanceCullingContext;
	class FRHICommandListImmediate;
	struct FRDGBufferAccess;
	struct FRDGBufferInterval;

	// The capture may be polled after the graph and its culling context have retired.
	class FInstanceCullingReadback final
	{
	public:
		void Enqueue(FRHICommandListImmediate& Commands, const FRDGBufferAccess& Source,
			const FInstanceCullingContext& Context, const FRDGBufferInterval& Range);
		void Cancel() { Readback.Cancel(); }
		auto Poll(FGPUCullingVisibilityCounts& OutCounts) -> ERHIGPUReadbackState;

	private:
		auto ResolveLocked() -> void;
		uint32 CandidateCount = 0;
		std::vector<FRHIDrawIndexedIndirectArguments> Expected;
		FRHIGPUBufferReadback Readback;
		std::mutex Mutex;
		ERHIGPUReadbackState State = ERHIGPUReadbackState::Pending;
		std::optional<FGPUCullingVisibilityCounts> Counts;
	};
} // namespace Durin
