#include "WorldPartition/WorldPartition.h"

#include "Actors/PlayerController.h"
#include "Engine/World.h"
#include "Hash/XxHash.h"
#include "Math/Operations.h"
#if DURIN_WITH_EDITOR
#include "Rendering/PrimitiveDrawInterface.h"
#include "SceneView.h"
#endif
#include "WorldPartition/WorldPartitionSubsystem.h"

namespace Durin
{
	namespace
	{
		using EState = DLevelStreaming::ECurrentState;
		using ETarget = ELevelPlacementTarget;
		using FEntries = std::vector<TObjectPtr<DLevelStreaming>>;

		using FBucket = std::array<int32, 3>;
		struct FBucketHash
		{
			auto operator()(const FBucket& Key) const noexcept -> size_t
			{
				return FXxHash64::HashBuffer(Key.data(), Key.size() * sizeof(int32)).HashValue;
			}
		};

		auto DistanceToCell(const FVector3& Position, const DWorldPartitionCell& Cell, bool bIs2D) -> double
		{
			const auto Delta = Position - glm::clamp(Position, Cell.BoundsMin, Cell.BoundsMax);
			return bIs2D ? std::hypot(Delta.x, Delta.y) : std::hypot(Delta.x, Delta.y, Delta.z);
		}

		struct FSpatialIndex
		{
			FVector3 Origin;
			double Size;
			bool bIs2D;
			std::unordered_map<FBucket, std::vector<size_t>, FBucketHash> Buckets;
			std::vector<size_t> Oversized;

			// Limit both bucket expansion and empty probes. Overflow uses an exact scan.
			template<typename F>
			bool VisitBuckets(FVector3 Min, FVector3 Max, F Visit) const
			{
				if (!std::isfinite(Size) || Size <= 0.) return false;
				auto First = glm::floor((Min - Origin) / Size);
				auto Last = glm::floor((Max - Origin) / Size);
				if (bIs2D) First.z = Last.z = 0.;
				double Count = 1.;
				for (int Axis = 0; Axis < 3; ++Axis)
				{
					if (!(First[Axis] >= INT32_MIN && First[Axis] <= Last[Axis] && Last[Axis] <= INT32_MAX)) return false;
					Count *= Last[Axis] - First[Axis] + 1.;
				}
				if (Count > 256.) return false;
				for (int64 X = static_cast<int64>(First.x); X <= Last.x; ++X)
					for (int64 Y = static_cast<int64>(First.y); Y <= Last.y; ++Y)
						for (int64 Z = static_cast<int64>(First.z); Z <= Last.z; ++Z)
							Visit(FBucket{int32(X), int32(Y), int32(Z)});
				return true;
			}

			void Add(const DWorldPartitionCell& Cell, size_t Index)
			{
				if (!VisitBuckets(Cell.BoundsMin, Cell.BoundsMax, [&](const FBucket& Key) { Buckets[Key].push_back(Index); }))
					Oversized.push_back(Index);
			}
		};
	}

#if DURIN_WITH_EDITOR
	void DWorldPartition::DrawPlayCellBounds(const DWorld& World, FSceneViewInitOptions& View)
	{
		const auto* Partition = World.GetWorldPartition();
		if (World.GetWorldType() != EWorldType::PIE || !Partition || !Partition->bShowPlayCellBounds)
			return;
		FViewPrimitiveDrawInterface Draw(View);
		for (const auto& Entry : World.GetStreamingLevels())
		{
			const auto* Cell = Cast<DWorldPartitionCell>(Entry.Get());
			if (!Cell) continue;
			auto Min = Cell->BoundsMin;
			auto Max = Cell->BoundsMax;
			if (DistanceToCell(View.ViewLocation, *Cell, Partition->bIs2D) > View.ViewRenderDistance) continue;

			FVector4f Color{1.f};
			FSimpleElementLineStyle Style{.WidthPixels = 2.f};
			switch (Cell->GetCurrentState())
			{
			case EState::Unloaded: Color = {.55f, .55f, .55f, 1.f}; Style.Pattern = ESimpleElementLinePattern::Dashed; break;
			case EState::Loading: Color = {1.f, .55f, .04f, 1.f}; break;
			case EState::LoadedNotVisible: Color = {.05f, .65f, 1.f, 1.f}; break;
			case EState::MakingVisible: Color = {1.f, .95f, .05f, 1.f}; break;
			case EState::LoadedVisible: Color = {.1f, 1.f, .2f, 1.f}; break;
			case EState::MakingInvisible: Color = {.75f, .25f, 1.f, 1.f}; break;
			case EState::FailedToLoad: Color = {1.f, .05f, .05f, 1.f}; break;
			}
			if (Partition->bIs2D) Min.z = Max.z = .5 * Min.z + .5 * Max.z;
			if (Min == Max)
			{
				Draw.DrawPoint(Min, Color, 6.f, ESceneDepthPriorityGroup::Foreground);
				continue;
			}
			// Draw each non-degenerate edge once, including flat and linear bounds.
			for (int Axis = 0; Axis < 3; ++Axis)
			{
				if (Min[Axis] == Max[Axis]) continue;
				const int U = (Axis + 1) % 3, V = (Axis + 2) % 3;
				const int Rows = Min[U] == Max[U] ? 1 : 2;
				const int Columns = Min[V] == Max[V] ? 1 : 2;
				for (int I = 0; I < Rows; ++I)
					for (int J = 0; J < Columns; ++J)
					{
						auto Start = Min;
						if (I) Start[U] = Max[U];
						if (J) Start[V] = Max[V];
						auto End = Start;
						End[Axis] = Max[Axis];
						Draw.DrawLine(Start, End, Color, ESceneDepthPriorityGroup::Foreground, Style);
					}
			}
		}
	}
#endif

	struct DWorldPartition::FStreamingState
	{
		// Runtime placements are append-only. Indices survive vector growth and
		// do not own cells or their loaded Worlds.
		size_t Count = 0;
		FSpatialIndex Grid;
		std::optional<FSpatialIndex> Projected;
		std::vector<size_t> Cells, Direct, Tracked;
#if DURIN_WITH_EDITOR && DO_CHECK
		size_t BoundsChecks = 0;
#endif

		FStreamingState(const FEntries& Entries, const DWorldPartition& Partition)
			: Count(Entries.size()), Grid{Partition.GridOrigin, Partition.CellSize, Partition.bIs2D}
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
				Grid.Add(*Cell, Index);
			}
		}

		const FSpatialIndex& GetIndex(const FEntries& Entries, bool bForce2D)
		{
			if (Grid.bIs2D || !bForce2D) return Grid;
			if (!Projected)
			{
				Projected.emplace(FSpatialIndex{Grid.Origin, Grid.Size, true});
				for (size_t Index : Cells)
					Projected->Add(*static_cast<DWorldPartitionCell*>(Entries[Index].Get()), Index);
			}
			return *Projected;
		}

		auto Query(const FEntries& Entries, std::span<const FWorldPartitionStreamingSource> Sources, double LoadingRange)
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
				const auto& Position = Source.Location;
				const double Radius = Source.Radius.value_or(LoadingRange);
				if (!Math::IsFinite(Position) || !std::isfinite(Radius) || Radius < 0.) continue;
				const auto& Spatial = GetIndex(Entries, Source.bForce2D);
				Candidates = Spatial.Oversized;
				if (Spatial.VisitBuckets(Position - Radius, Position + Radius, [&](const FBucket& Key) {
					if (auto It = Spatial.Buckets.find(Key); It != Spatial.Buckets.end())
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
					const auto Distance = DistanceToCell(Position, *Cell, Spatial.bIs2D);
					if (!(Distance <= Radius)) continue;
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

	auto DWorldPartition::UpdateStreamingState(DWorld& Host) -> void
	{
		const auto& Entries = Host.GetStreamingLevels();
		if (!Streaming || Streaming->Count != Entries.size() || Streaming->Grid.Origin != GridOrigin
			|| Streaming->Grid.Size != CellSize || Streaming->Grid.bIs2D != bIs2D)
			Streaming = std::make_unique<FStreamingState>(Entries, *this);

		std::vector<FWorldPartitionStreamingSource> Sources;
		if (const auto* Subsystem = Host.GetSubsystem<DWorldPartitionSubsystem>()) Subsystem->GetStreamingSources(Sources);
		else if (const auto* Controller = Host.GetLocalPlayerController()) Controller->GetStreamingSources(Sources);
		auto Targets = Streaming->Query(Entries, Sources, LoadingRange);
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
			auto Priority = Visible ? EPriority::Activate : EPriority::Preload;
			if (State == EState::MakingVisible) Priority = EPriority::ContinueActivation;
			else if (!Loaded || State == EState::MakingInvisible || (!Visible && State == EState::LoadedVisible))
				Priority = EPriority::Remove;
			Pending.push_back({Index, Priority, Demand.Distance});
		}
		std::ranges::sort(Pending, [](const FWork& A, const FWork& B) {
			return std::tie(A.Priority, A.Distance, A.Index) < std::tie(B.Priority, B.Distance, B.Index);
		});

		for (size_t Index : Streaming->Direct)
		{
			if (!Host.IsLive()) return;
			Entries[Index]->UpdateStreamingState(Host);
		}
		for (const auto& Work : Pending)
		{
			if (!Host.IsLive()) return;
			auto* Cell = Entries[Work.Index].Get();
			if (Cell->GetCurrentState() == EState::LoadedNotVisible && Cell->DetermineTargetState() == ETarget::Visible)
			{
				if (Host.AddToWorldTime >= Host.LevelStreamingActorsUpdateTimeLimit || CellActivationsThisFrame >= MaxCellActivationsPerFrame) continue;
				++CellActivationsThisFrame;
			}
#if DURIN_WITH_EDITOR && DO_CHECK
			++LastCellAdvances;
#endif
			Cell->UpdateStreamingState(Host);
		}
	}
}
