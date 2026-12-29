#include "WorldPartition/WorldPartitionStreamingPolicy.h"

#include "Actors/PlayerController.h"
#include "Engine/World.h"
#include "WorldPartition/WorldPartition.h"
#include "WorldPartition/WorldPartitionSubsystem.h"

namespace Durin
{
	namespace
	{
		using ETarget = ELevelPlacementTarget;

		struct FDemand
		{
			ETarget Target = ETarget::Unloaded;
			double Distance = std::numeric_limits<double>::infinity();

			void Merge(EStreamingSourceTargetState State, double InDistance)
			{
				const auto Requested = State == EStreamingSourceTargetState::Activated ? ETarget::Visible : ETarget::LoadedHidden;
				if (Requested > Target || (Requested == Target && InDistance < Distance))
					*this = {Requested, InDistance};
			}
		};
	}

	auto FWorldPartitionStreamingPolicy::GetPriority(EAction Action, bool Visible) -> EPriority
	{
		if (Action == EAction::Hide || Action == EAction::Unload) return EPriority::Remove;
		if (Action == EAction::ContinueActivation) return EPriority::ContinueActivation;
		return Visible ? EPriority::Activate : EPriority::Preload;
	}

	auto FWorldPartitionStreamingPolicy::Prepare(DWorld& Host,
		std::vector<TObjectPtr<DWorldPartitionLevelStreaming>>& Participants) -> std::vector<FWork>
	{
		auto* Partition = Host.GetWorldPartition();
		if (!Partition || Partition->GetRuntimeHash()->GetRuntimeCells().empty()) return {};

		ActivationLimit = Partition->MaxCellActivationsPerFrame;
		AvailableLoads = Partition->MaxLoadingStreamingCells ? Partition->MaxLoadingStreamingCells : std::numeric_limits<size_t>::max();
		std::vector<FWorldPartitionStreamingSource> Sources;
		if (const auto* Subsystem = Host.GetSubsystem<DWorldPartitionSubsystem>()) Subsystem->GetStreamingSources(Sources);
		else if (const auto* Controller = Host.GetLocalPlayerController()) Controller->GetStreamingSources(Sources);

		// Unmatched participants withdraw, including requests that have not yet been admitted.
		std::unordered_map<DWorldPartitionLevelStreaming*, FDemand> Targets;
		Targets.reserve(Participants.size());
		for (const auto& Entry : Participants) Targets.try_emplace(Entry.Get());
		Partition->GetRuntimeHash()->ForEachStreamingCellsSources(Sources, [&](DWorldPartitionRuntimeCell& Cell, auto State, double Distance) {
			auto* Streamer = Cell.GetLevelStreaming();
			auto [It, NewParticipant] = Targets.try_emplace(Streamer);
			if (NewParticipant) Participants.emplace_back(Streamer);
			It->second.Merge(State, Distance);
		});

		std::vector<FWork> Pending;
		Pending.reserve(Targets.size());
		for (const auto& [Entry, Demand] : Targets)
		{
			Entry->Target = Demand.Target;
			if (!Entry->ShouldBeLoaded()) Entry->ClearLoadFailure();
			// Even a cancellation or synchronous completion holds its slot through this pass.
			if (AvailableLoads && Entry->GetCurrentState() == DLevelStreaming::ECurrentState::Loading) --AvailableLoads;
			const auto Action = Entry->GetNextAction();
			if (Action != EAction::None)
				Pending.push_back({Entry, GetPriority(Action, Entry->ShouldBeVisible()), Demand.Distance});
		}
		std::ranges::sort(Pending, [](const FWork& A, const FWork& B) {
			if (A.Priority != B.Priority) return A.Priority < B.Priority;
			return A.Distance < B.Distance;
		});
		return Pending;
	}

	auto FWorldPartitionStreamingPolicy::Admit(const FWork& Work, EAction Action, uint32& ActivationsThisFrame) -> bool
	{
		if (Action == EAction::Load)
		{
			if (!AvailableLoads) return false;
			--AvailableLoads;
			return true;
		}
		// A completed removal must compete again at activation priority.
		if (Work.Priority != EPriority::Activate || ActivationsThisFrame >= ActivationLimit) return false;
		++ActivationsThisFrame;
		return true;
	}
}
