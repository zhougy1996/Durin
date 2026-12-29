#pragma once

#include "RHIResources.h"

namespace Durin
{
	struct FRHIGPUInterval
	{
		FRHIQueueId Queue;
		uint64 BeginNanoseconds;
		uint64 EndNanoseconds;

		auto Duration() const -> uint64 { return EndNanoseconds - BeginNanoseconds; }
		auto Overlap(const FRHIGPUInterval& Other) const -> uint64
		{
			const auto Begin = std::max(BeginNanoseconds, Other.BeginNanoseconds);
			const auto End = std::min(EndNanoseconds, Other.EndNanoseconds);
			return End > Begin ? End - Begin : 0;
		}
		auto Gap(const FRHIGPUInterval& Other) const -> uint64
		{
			const auto Begin = std::max(BeginNanoseconds, Other.BeginNanoseconds);
			const auto End = std::min(EndNanoseconds, Other.EndNanoseconds);
			return Begin > End ? Begin - End : 0;
		}
		auto UnionDuration(const FRHIGPUInterval& Other) const -> uint64
		{
			return Duration() - Overlap(Other) + Other.Duration();
		}
	};

	class FRHIGPUProfiler
	{
	public:
		// Read one capture before reusing its queries. Only Ready yields intervals.
		// All endpoints must follow the first begin by less than half the
		// narrowest counter period. No submission or GPU wait is performed.
		static RHI_API auto ResolveTimeline(std::span<const FGPUTimingQueryRHIRef> Queries,
			std::span<FRHIGPUInterval> Intervals) -> ERHIGPUTimingResultState;
	};
}
