#include "WorldPartition/WorldPartitionStreamingPolicy.h"

#include "Engine/World.h"
#include "WorldPartition/WorldPartition.h"
#include "WorldPartition/WorldPartitionRuntimeHash.h"

namespace Durin
{
	auto DWorldPartitionStreamingPolicy::BuildPending(FEntries Entries, FTargets Targets) -> std::vector<FWork>
	{
		// A withdrawn cell stays in the work set until incremental removal finishes.
		for (size_t Index : Tracked) Targets.try_emplace(Index);
		Tracked.clear();
		std::vector<FWork> Pending;
		Pending.reserve(Targets.size());
		for (const auto& [Index, Demand] : Targets)
		{
			auto* Cell = Entries[Index].Get();
			const bool Loaded = Demand.Target != ETarget::Unloaded;
			const bool Visible = Demand.Target == ETarget::Visible;
			if (Loaded != Cell->ShouldBeLoaded()) Cell->SetShouldBeLoaded(Loaded);
			if (Visible != Cell->ShouldBeVisible()) Cell->SetShouldBeVisible(Visible);
			const auto State = Cell->GetCurrentState();
			if (!Loaded && State == EState::Unloaded) continue;
			Tracked.push_back(Index);
			if (State == EState::FailedToLoad || (Visible && State == EState::LoadedVisible)
				|| (!Visible && Loaded && State == EState::LoadedNotVisible)) continue;
			auto Priority = Visible ? EPriority::Activate : EPriority::Preload;
			if (State == EState::MakingVisible) Priority = EPriority::ContinueActivation;
			else if (!Loaded || State == EState::MakingInvisible || (!Visible && State == EState::LoadedVisible))
				Priority = EPriority::Remove;
			Pending.push_back({Index, Priority, Demand.Distance});
		}
		return Pending;
	}

	void DWorldPartitionStreamingPolicy::SortPending(std::vector<FWork>& Pending)
	{
		std::ranges::sort(Pending, [](const FWork& A, const FWork& B) {
			if (A.Priority != B.Priority) return A.Priority < B.Priority;
			if (A.Distance != B.Distance) return A.Distance < B.Distance;
			return A.Index < B.Index;
		});
	}

	void DWorldPartitionStreamingPolicy::UpdateStreamingState(DWorld& Host, DWorldPartition& Partition,
		DWorldPartitionRuntimeHash& RuntimeHash, std::span<const FWorldPartitionStreamingSource> Sources)
	{
		const auto& Entries = Host.GetStreamingLevels();
		// Placements are append-only during play, so only new entries need classification.
		for (; EntryCount < Entries.size(); ++EntryCount)
		{
			auto* Entry = Entries[EntryCount].Get();
			if (!Entry) continue;
			if (!Cast<DWorldPartitionCell>(Entry)) Direct.push_back(EntryCount);
			else if (Entry->GetCurrentState() != EState::Unloaded || Entry->ShouldBeLoaded() || Entry->ShouldBeVisible())
				Tracked.push_back(EntryCount);
		}

		auto Targets = MakeTargets();
		[[maybe_unused]] const size_t Checks = RuntimeHash.ForEachStreamingCellsSources(Entries, Sources,
			[&](size_t Index, EStreamingSourceTargetState State, double Distance) {
				Targets[Index].Merge(State, Distance);
			});
		auto Pending = BuildPending(Entries, std::move(Targets));
		SortPending(Pending);
#if DURIN_WITH_EDITOR && DO_CHECK
		Partition.LastBoundsChecks = Checks;
		Partition.LastCellAdvances = 0;
#endif
		for (size_t Index : Direct)
		{
			if (!Host.IsLive()) return;
			Entries[Index]->UpdateStreamingState(Host);
		}
		// Reserve slots for in-flight loads before admitting any higher-priority requests.
		// Withdrawals run first and cancel their handles, so they need no slot.
		const size_t Limit = Partition.MaxLoadingStreamingCells;
		size_t Loading = 0;
		if (Limit)
		{
			for (const auto& Work : Pending)
				if (Work.Priority != EPriority::Remove && Entries[Work.Index]->GetCurrentState() == EState::Loading)
					++Loading;
		}
		for (const auto& Work : Pending)
		{
			if (!Host.IsLive()) return;
			auto* Cell = Entries[Work.Index].Get();
			if (Limit && Cell->GetCurrentState() == EState::Unloaded)
			{
				if (Loading >= Limit) continue;
				++Loading;
			}
			if (Cell->GetCurrentState() == EState::LoadedNotVisible && Cell->DetermineTargetState() == ETarget::Visible)
			{
				if (Host.AddToWorldTime >= Host.LevelStreamingActorsUpdateTimeLimit
					|| Partition.CellActivationsThisFrame >= Partition.MaxCellActivationsPerFrame) continue;
				++Partition.CellActivationsThisFrame;
			}
#if DURIN_WITH_EDITOR && DO_CHECK
			++Partition.LastCellAdvances;
#endif
			Cell->UpdateStreamingState(Host);
		}
	}
}
