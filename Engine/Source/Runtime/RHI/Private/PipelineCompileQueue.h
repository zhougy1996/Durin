#pragma once

#include "CoreMinimal.h"

#include "Backend/RHIPipelineCompilation.h"

namespace Durin
{
	// Owns a device queue and one counted Core drain task. Native callbacks
	// must never schedule replay or wait for a consuming command batch.
	class FPipelineCompileQueue
	{
	public:
		using FBackend = FRHIPipelineCompileBackend;

		explicit FPipelineCompileQueue(FBackend Backend);
		~FPipelineCompileQueue();
		auto Shutdown() -> void;
		auto IsClosed() const -> bool;
		auto GetStatistics() const -> FRHIPipelineCreationStatistics;
	private:
		// Cache keys were validated against the cache's capability snapshot.
		auto Request(const FGraphicsPipelineStateInitializer& Initializer,
			std::string_view DebugName, const FGraphicsPipelineStateKey& Key, EPSOPrecachePriority Priority) -> FPipelineCompilation;
		auto Request(const FComputePipelineStateInitializer& Initializer,
			std::string_view DebugName, const FComputePipelineStateKey& Key, EPSOPrecachePriority Priority) -> FPipelineCompilation;
		auto PruneExpired() -> size_t;
		auto ReserveCacheMetadata(uint64 Bytes) -> std::shared_ptr<void>;
		friend class FRHIPipelineStateCache;
		struct FState;
		std::unique_ptr<FState> State;
	};
}
