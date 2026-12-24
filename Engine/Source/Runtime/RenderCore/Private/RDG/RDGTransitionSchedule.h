#pragma once

#include "CoreMinimal.h"
#include "RDG/RDGExecution.h"
#include "RHICommandList.h"
#include "RHITransition.h"

namespace Durin::RDGPrivate
{
	// A fork must end locally before the remote reader can join back. A join
	// may end at the local tail only after both releases have been recorded.
	inline auto AddResourceBatch(FRDGExecutionPlan& Plan, FRDGTransitionEndpoints Begins,
		FRDGTransitionEndpoints Ends) -> uint32
	{
		const auto Src = Begins.Pipelines();
		const auto Dst = Ends.Pipelines();
		require(Src != ERHIPipeline::None && Dst != ERHIPipeline::None);
		require(Src != ERHIPipeline::All || Dst != ERHIPipeline::All);
		require(Plan.ResourceTransitions.size() < UINT32_MAX);
		const auto Index = static_cast<uint32>(Plan.ResourceTransitions.size());
		for (size_t Queue = 0; Queue < Begins.Locations.size(); ++Queue)
		{
			const auto Begin = Begins.Locations[Queue];
			const auto End = Ends.Locations[Queue];
			auto Schedule = [&](FRDGSubmissionId Id) -> FRDGTransitionSchedule& {
				if (Id.Index == UINT32_MAX)
				{
					require(Queue == 0);
					return Plan.Preamble;
				}
				require(Id.Index < Plan.Batches.size() && size_t(Plan.Batches[Id.Index].Queue) == Queue);
				return Plan.Batches[Id.Index].Schedule;
			};
			if (Begin)
			{
				Schedule(*Begin).EpilogueBegins.push_back(Index);
				if (Dst == ERHIPipeline::All) require(End == Begin);
			}
			if (!End) continue;
			for (const auto Source : Begins.Locations)
				if (Source && Source != End)
					require(Source->Index == UINT32_MAX || (End->Index != UINT32_MAX && Source->Index < End->Index));
			auto& Target = Schedule(*End);
			(End == Begin ? Target.EpilogueEnds : Target.PrologueEnds).push_back(Index);
		}
		Plan.ResourceTransitions.push_back({Begins, Ends});
		return Index;
	}

	// One execution-local reference per batch, shared by all participating queues.
	struct FResourceTransitions final
	{
		std::vector<std::shared_ptr<FRHITransition>> Handles;

		void Prepare(const FRDGExecutionPlan& Plan, const FRDGTransitionSchedule& Schedule, auto&& Create)
		{
			for (uint32 Index : Schedule.EpilogueBegins)
				if (!Handles[Index]) Handles[Index] = Create(Plan.ResourceTransitions[Index]);
		}

		void RecordPrologue(FRHICommandListImmediate& Commands, const FRDGTransitionSchedule& Schedule)
		{
			for (uint32 Index : Schedule.PrologueEnds)
				if (Handles[Index]) Commands.EndTransition(std::move(Handles[Index]));
		}

		void RecordEpilogue(FRHICommandListImmediate& Commands, const FRDGTransitionSchedule& Schedule)
		{
			for (uint32 Index : Schedule.EpilogueBegins)
				if (Handles[Index]) Commands.BeginTransition(Handles[Index]);
			for (uint32 Index : Schedule.EpilogueEnds)
			{
				auto& Handle = Handles[Index];
				if (!Handle) continue;
				// Only the local fork End has another destination still to record.
				if (Handle->GetDstPipelines() == ERHIPipeline::All) Commands.EndTransition(Handle);
				else Commands.EndTransition(std::move(Handle));
			}
		}
	};
}
