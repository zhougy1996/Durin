#include "WorldPartition/WorldPartition.h"

#include "Actors/PlayerController.h"
#include "Engine/World.h"
#include "WorldPartition/WorldPartitionSubsystem.h"

namespace Durin
{
	namespace
	{
		using EState = DLevelStreaming::ECurrentState;
		using ETarget = ELevelPlacementTarget;
		using FEntries = std::vector<TObjectPtr<DLevelStreaming>>;

		// Cap both index expansion for long actor groups and empty bucket probes
		// for large sources. The caller uses an exact bounds test on overflow.
		template<typename F>
		bool VisitBuckets(FVector2 Min, FVector2 Max, FVector2 Origin, double Size, F Visit)
		{
			if (!std::isfinite(Size) || Size <= 0.) return false;
			const auto First = glm::floor((Min - Origin) / Size);
			const auto Last = glm::floor((Max - Origin) / Size);
			for (int Axis = 0; Axis < 2; ++Axis)
				if (!(First[Axis] >= INT32_MIN && First[Axis] <= Last[Axis] && Last[Axis] <= INT32_MAX)) return false;
			if ((Last.x - First.x + 1.) * (Last.y - First.y + 1.) > 256.) return false;
			for (int64 X = static_cast<int64>(First.x); X <= Last.x; ++X)
				for (int64 Y = static_cast<int64>(First.y); Y <= Last.y; ++Y)
					Visit((static_cast<uint64>(X) << 32) | static_cast<uint32>(Y));
			return true;
		}
	}

	struct DWorldPartition::FStreamingState
	{
		// Runtime placements are append-only. Indices survive vector growth and
		// do not own cells or their loaded Worlds.
		size_t Count = 0;
		FVector2 Origin;
		double Size;
		std::unordered_map<uint64, std::vector<size_t>> Buckets;
		std::vector<size_t> Cells, Oversized, Direct, Tracked;
#if DURIN_WITH_EDITOR && DO_CHECK
		size_t BoundsChecks = 0;
#endif

		FStreamingState(const FEntries& Entries, FVector2 InOrigin, double InSize)
			: Count(Entries.size()), Origin(InOrigin), Size(InSize)
		{
			for (size_t Index = 0; Index < Count; ++Index)
			{
				auto* Cell = Cast<DWorldPartitionCell>(Entries[Index].Get());
				if (!Cell)
				{
					if (Entries[Index]) Direct.push_back(Index);
					continue;
				}
				if (Cell->GetCurrentState() != EState::Unloaded || Cell->ShouldBeLoaded() || Cell->ShouldBeVisible())
					Tracked.push_back(Index);
				Cells.push_back(Index);
				if (!VisitBuckets(Cell->BoundsMin, Cell->BoundsMax, Origin, Size,
					[&](uint64 Key) { Buckets[Key].push_back(Index); }))
					Oversized.push_back(Index);
			}
		}

		auto Query(const FEntries& Entries, std::span<const FWorldPartitionStreamingSource> Sources)
		{
#if DURIN_WITH_EDITOR && DO_CHECK
			BoundsChecks = 0;
#endif
			struct FDemand
			{
				ETarget Target = ETarget::Unloaded;
				double Distance = std::numeric_limits<double>::infinity();
			};
			std::unordered_map<size_t, FDemand> Targets;
			std::vector<size_t> Candidates;
			for (const auto& Source : Sources)
			{
				const FVector2 Position(Source.Location);
				if (!std::isfinite(Position.x) || !std::isfinite(Position.y)
					|| !std::isfinite(Source.Radius) || Source.Radius < 0.) continue;
				Candidates = Oversized;
				if (VisitBuckets(Position - Source.Radius, Position + Source.Radius, Origin, Size, [&](uint64 Key) {
					if (auto It = Buckets.find(Key); It != Buckets.end())
						Candidates.insert(Candidates.end(), It->second.begin(), It->second.end());
				}))
				{
					std::ranges::sort(Candidates);
					Candidates.erase(std::unique(Candidates.begin(), Candidates.end()), Candidates.end());
				}
				else Candidates = Cells;

				for (const size_t Index : Candidates)
				{
					const auto* Cell = static_cast<DWorldPartitionCell*>(Entries[Index].Get());
#if DURIN_WITH_EDITOR && DO_CHECK
					++BoundsChecks;
#endif
					const auto Delta = Position - glm::clamp(Position, Cell->BoundsMin, Cell->BoundsMax);
					const auto Distance = std::hypot(Delta.x, Delta.y);
					if (!(Distance <= Source.Radius)) continue;
					const auto Target = Source.TargetState == EStreamingSourceTargetState::Activated
						? ETarget::Visible : ETarget::LoadedHidden;
					auto& Demand = Targets[Index];
					if (Target > Demand.Target || (Target == Demand.Target && Distance < Demand.Distance))
						Demand = {Target, Distance};
				}
			}
			return Targets;
		}
	};

	DWorldPartition::DWorldPartition(const FObjectInitializer& Initializer) : Super(Initializer) {}
	DWorldPartition::~DWorldPartition() = default;

	auto DWorldPartition::UpdateStreamingState(DWorld& Host, uint32& Remaining) -> void
	{
		const auto& Entries = Host.GetStreamingLevels();
		if (!Streaming || Streaming->Count != Entries.size() || Streaming->Origin != GridOrigin || Streaming->Size != CellSize)
			Streaming = std::make_unique<FStreamingState>(Entries, GridOrigin, CellSize);

		std::vector<FWorldPartitionStreamingSource> Sources;
		if (const auto* Subsystem = Host.GetSubsystem<DWorldPartitionSubsystem>()) Subsystem->GetStreamingSources(Sources);
		else if (const auto* Controller = Host.GetLocalPlayerController()) Controller->GetStreamingSources(Sources);
		auto Targets = Streaming->Query(Entries, Sources);
#if DURIN_WITH_EDITOR && DO_CHECK
		LastBoundsChecks = Streaming->BoundsChecks;
		LastCellAdvances = 0;
#endif
		// A withdrawn cell stays in the work set until incremental removal finishes.
		for (size_t Index : Streaming->Tracked) Targets.try_emplace(Index);
		Streaming->Tracked.clear();
		enum class EPriority { Remove, ContinueActivation, Activate, Preload };
		struct FWork
		{
			size_t Index;
			EPriority Priority;
			double Distance;
		};
		std::vector<FWork> Pending;
		for (const auto& [Index, Demand] : Targets)
		{
			auto* Cell = Entries[Index].Get();
			const bool Loaded = Demand.Target != ETarget::Unloaded;
			const bool Visible = Demand.Target == ETarget::Visible;
			if (Loaded != Cell->ShouldBeLoaded()) Cell->SetShouldBeLoaded(Loaded);
			if (Visible != Cell->ShouldBeVisible()) Cell->SetShouldBeVisible(Visible);
			const auto State = Cell->GetCurrentState();
			if (!Loaded && State == EState::Unloaded) continue;
			Streaming->Tracked.push_back(Index);
			if (State == EState::FailedToLoad || (Visible && State == EState::LoadedVisible)
				|| (!Visible && Loaded && State == EState::LoadedNotVisible)) continue;
			const bool Removing = !Loaded || State == EState::MakingInvisible
				|| (!Visible && (State == EState::MakingVisible || State == EState::LoadedVisible));
			auto Priority = Visible ? EPriority::Activate : EPriority::Preload;
			if (Removing) Priority = EPriority::Remove;
			else if (State == EState::MakingVisible) Priority = EPriority::ContinueActivation;
			Pending.push_back({Index, Priority, Demand.Distance});
		}
		std::ranges::sort(Pending, [](const FWork& A, const FWork& B) {
			return std::tie(A.Priority, A.Distance, A.Index) < std::tie(B.Priority, B.Distance, B.Index);
		});

		for (size_t Index : Streaming->Direct)
		{
			if (!Host.CanDispatchSubsystems()) return;
			Entries[Index]->UpdateStreamingState(Host, Remaining);
		}
		for (const auto& Work : Pending)
		{
			if (!Host.CanDispatchSubsystems()) return;
			auto* Cell = Entries[Work.Index].Get();
			if (Cell->GetCurrentState() == EState::LoadedNotVisible && Cell->DetermineTargetState() == ETarget::Visible)
			{
				if (!Remaining || CellActivationsThisFrame >= MaxCellActivationsPerFrame) continue;
				++CellActivationsThisFrame;
			}
#if DURIN_WITH_EDITOR && DO_CHECK
			++LastCellAdvances;
#endif
			Cell->UpdateStreamingState(Host, Remaining);
		}
	}
}
