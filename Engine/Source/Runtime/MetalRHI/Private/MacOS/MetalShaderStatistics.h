#pragma once

#include "CoreMinimal.h"
#include "MetalRHIAPI.h"

namespace Durin
{
	struct FMetalShaderCreationStatistics
	{
		uint64 SourceCompileAttempts = 0;
		uint64 BinaryLoadAttempts = 0;
		uint64 FunctionsCreated = 0;
		uint64 GraphicsPipelinesCreated = 0;
		uint64 ComputePipelinesCreated = 0;
		bool operator==(const FMetalShaderCreationStatistics&) const = default;
	};

	// One isolated workload, including creation on its worker threads.
	// Drain the workload before sampling or ending the observation.
	class METALRHI_API FMetalShaderCreationScope final
	{
	public:
		FMetalShaderCreationScope();
		~FMetalShaderCreationScope();
		FMetalShaderCreationScope(const FMetalShaderCreationScope&) = delete;
		auto operator=(const FMetalShaderCreationScope&) -> FMetalShaderCreationScope& = delete;
		auto Take() -> FMetalShaderCreationStatistics;
	private:
		FMetalShaderCreationStatistics Counts;
	};
}
