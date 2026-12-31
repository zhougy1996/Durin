#pragma once

#include "CoreMinimal.h"
#include "RDGExecutionPlan.h"
#include "RHICommandList.h"
#include "RHITransition.h"

namespace Durin::RDGPrivate
{
	inline auto AddTransitionBatch(FRDGExecutionPlan& Plan, FRDGSubmissionId Begin, FRDGSubmissionId End) -> uint32
	{
		check(End.Index < Plan.Batches.size() && (Begin.Index == UINT32_MAX || Begin.Index < End.Index));
		require(Plan.Transitions.size() < UINT32_MAX);
		const auto Index = static_cast<uint32>(Plan.Transitions.size());
		auto& Source = Begin.Index == UINT32_MAX ? Plan.Preamble : Plan.Batches[Begin.Index].Schedule;
		Source.EpilogueBegins.push_back(Index);
		Plan.Batches[End.Index].Schedule.PrologueEnds.push_back(Index);
		Plan.Transitions.push_back({Begin, End});
		return Index;
	}

	struct FTransitionHandles final
	{
		std::vector<std::shared_ptr<FRHITransition>> Handles;

		void RecordPrologue(FRHICommandListImmediate& Commands, const FRDGTransitionSchedule& Schedule)
		{
			for (uint32 Index : Schedule.PrologueEnds)
				Commands.EndTransition(std::move(Handles[Index]));
		}

		void RecordEpilogue(FRHICommandListImmediate& Commands, const FRDGTransitionSchedule& Schedule)
		{
			for (uint32 Index : Schedule.EpilogueBegins)
				Commands.BeginTransition(Handles[Index]);
		}
	};
}
