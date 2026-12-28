#pragma once

#include "CoreMinimal.h"

#include "RDG/RDG.h"


namespace Durin
{
	// Test-only access to the production compiler; success seals the builder.
	class FRDGBuilderTestAccessor final
	{
	public:
		static auto GetSubmissionSyncPoints(const FRDGBuilder& Builder)
			-> const std::vector<FRHIGPUSyncPointRef>&
		{ return Builder.GetSubmissionSyncPoints(); }
		static auto SetAllocationRetirementCompletion(
			FRDGAllocationRetirement& Retirement,
			FRHIGPUSyncPointRef Completion) -> void
		{ Retirement.Completion = std::move(Completion); }
		static auto Compile(FRDGBuilder& Builder, const FRHIQueueCapabilities* Queues = nullptr,
			const FRDGResourceAllocator* Allocator = nullptr)
		{ return Builder.CompileForTesting(Queues, Allocator); }
	};
}
