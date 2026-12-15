#pragma once

#include "Engine/Engine.h"
#include "Engine/World.h"
#include "Engine/Level.h"
#include "Actors/Pawn.h"
#include "Actors/PlayerStart.h"
#include "WorldPartition/WorldPartitionStreamingSourceComponent.h"
#include "RoadNet/RoadNetActor.h"
#include "RoadNet/RoadCellSchedulingQualification.h"
#include "RoadNet/RoadWorldQueryQualification.h"
#include "DObject/Package.h"
#include "Asset/Load.h"
#include "DObject/ObjectLifecycle.h"
#include "Asset/StreamableHandle.h"
#include "Logging/LogMacros.h"

namespace Durin::RoadNet
{
	// Exercise the player provider and an independently movable component against
	// the same cooked cell. Keep weak identities across all intermediate states.
	inline auto VerifyOverlappingSources(DWorld& World, APawn& Pawn) -> bool
	{
		auto* Probe = World.SpawnActor<APlayerStart>();
		if (!Probe) return false;
		struct FRemoveProbe
		{
			DWorld& World;
			AActor* Actor;
			~FRemoveProbe() { World.DestroyActor(Actor); }
		} Cleanup{World, Probe};
		auto* Source = Cast<DWorldPartitionStreamingSourceComponent>(
			Probe->AddInstanceComponent(DWorldPartitionStreamingSourceComponent::StaticClass(), "RoadProbe"));
		if (!Source) return false;
		auto* Cell = World.GetStreamingLevels()[1].Get();
		const auto Path = Cell->GetWorldAsset().ToSoftObjectPath().GetPackagePath();
		using EState = DLevelStreaming::ECurrentState;
		bool HaveInstance = false;
		TWeakObjectPtr<DLevel> OriginalLevel;
		TWeakObjectPtr<ARoadNetActor> OriginalRoad;
		auto Check = [&](const char* Label, double PlayerX, double ProbeX, EStreamingSourceTargetState Target, EState Expected) {
			Source->TargetState = Target;
			if (!Pawn.SetActorLocation({PlayerX, 0, 0}) || !Probe->SetActorLocation({ProbeX, 0, 0})) return false;
			const auto Deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
			do {
				ProcessAsyncLoading(8, 64);
				World.Tick({.DeltaSeconds = 1.f / 60});
				if (Cell->GetCurrentState() == Expected) break;
				if (Cell->GetCurrentState() == EState::FailedToLoad) break;
			} while (std::chrono::steady_clock::now() < Deadline);
			if (IsGarbageCollectionRequested()) CollectGarbage(EObjectFlags::NoFlags);
			const bool Resident = FindResidentPackage(Path) != nullptr;
			if (Cell->GetCurrentState() != Expected || Resident != (Expected != EState::Unloaded)) return false;
			if (Expected == EState::Unloaded)
			{
				if (OriginalLevel.IsValid() || OriginalRoad.IsValid()) return false;
			}
			else
			{
				auto* Level = Cell->GetLoadedLevel();
				auto* Road = Level ? Cast<ARoadNetActor>(Level->FindActorByName("RoadNetPreview")) : nullptr;
				if (!Road) return false;
				if (HaveInstance && (OriginalLevel.Get() != Level || OriginalRoad.Get() != Road)) return false;
				if (!HaveInstance)
				{
					HaveInstance = true;
					OriginalLevel = Level;
					OriginalRoad = Road;
				}
			}
			DURIN_INFO("RoadWeaver overlapping sources {}: player={} probe={} visible={} resident={}",
				Label, PlayerX, ProbeX, Cell->IsLevelVisible(), Resident);
			return true;
		};
		constexpr auto Active = EStreamingSourceTargetState::Activated;
		constexpr auto Loaded = EStreamingSourceTargetState::Loaded;
		return Check("both", 60, 65, Active, EState::LoadedVisible)
			&& Check("player only", 60, -30, Active, EState::LoadedVisible)
			&& Check("probe only", -30, 65, Active, EState::LoadedVisible)
			&& Check("both with preload", 60, 65, Loaded, EState::LoadedVisible)
			&& Check("probe only preload", -30, 65, Loaded, EState::LoadedNotVisible)
			&& Check("probe only active", -30, 65, Active, EState::LoadedVisible)
			&& Check("neither", -30, -30, Active, EState::Unloaded);
	}

	// Runs in the staged development Game after its initial map is ready.
	inline auto VerifyRoadCorridor(std::span<const std::string>) -> int
	{
		auto* World = GEngine->GetWorld();
		auto* Pawn = World ? World->GetDefaultPawn() : nullptr;
		if (!Pawn || World->GetStreamingLevels().size() < 3)
		{
			DURIN_ERROR("RoadWeaver qualification requires the three-cell entrance corridor and a possessed pawn.");
			return 1;
		}
		const auto* Host = Cast<ARoadNetActor>(World->GetCurrentLevel()->FindActorByName("RoadNetPreview"));
		if (Host) return 1;
		const FTransform Placement;
		std::array<TWeakObjectPtr<ARoadNetActor>, 3> PreviousRoads;
		std::optional<FGuid> RoadId;
		std::array<std::optional<FGuid>, 4> BoundaryIds;
		std::array<std::optional<FGuid>, 2> LaneIds;
		struct FStop { double X; unsigned Mask; };
		for (const auto [X, Mask] : std::initializer_list<FStop>{{10,1},{40,3},{65,2},{80,6},{90,4},{80,6},{65,2},{40,3},{10,1},{-20,0}})
		{
			FTransform Local;
			Local.Translation = {X, 0, 0};
			if (!Pawn->SetActorLocation(FTransform::Combine(Placement, Local).Translation)) return 1;
			const auto Deadline = std::chrono::steady_clock::now() + std::chrono::seconds(20);
			for (;;)
			{
				ProcessAsyncLoading(8, 64);
				World->Tick({.DeltaSeconds = 1.f / 60});
				unsigned Visible = 0;
				bool Settled = true;
				for (size_t i = 0; i < 3; ++i)
				{
					const auto* Entry = World->GetStreamingLevels()[i].Get();
					if (Entry->GetCurrentState() == DLevelStreaming::ECurrentState::FailedToLoad)
					{
						DURIN_ERROR("Cell load failed: {}", Entry->GetLastError());
						return 1;
					}
					if (Entry->IsLevelVisible()) Visible |= 1u << i;
					else if (Entry->GetCurrentState() != DLevelStreaming::ECurrentState::Unloaded) Settled = false;
				}
				if (Settled && Visible == Mask) break;
				if (std::chrono::steady_clock::now() >= Deadline)
				{
					DURIN_ERROR("RoadWeaver x={} expected mask {}, got {}", X, Mask, Visible);
					return 1;
				}
			}
			// The command pumps World ticks outside the Launch frame loop. Service the
			// same pending collection the Game host handles at its frame boundary.
			if (IsGarbageCollectionRequested()) CollectGarbage(EObjectFlags::NoFlags);
			for (size_t i = 0; i < 3; ++i)
			{
				auto* Entry = World->GetStreamingLevels()[i].Get();
				const auto& Path = Entry->GetWorldAsset().ToSoftObjectPath().GetPackagePath();
				if ((Mask & (1u << i)) == 0)
				{
					PreviousRoads[i] = nullptr;
					continue;
				}
				auto* Road = Cast<ARoadNetActor>(Entry->GetLoadedLevel()->FindActorByName("RoadNetPreview"));
				if (!Road || !Road->GetRoadNet() || Road->GetAlignments().size() != 1)
				{
					DURIN_ERROR("Missing live road geometry in {}", Path.ToString());
					return 1;
				}
				if (PreviousRoads[i].IsValid() && PreviousRoads[i].Get() != Road) return 1;
				PreviousRoads[i] = Road;
				const auto& Roads = Road->GetRoadNet()->GetRoads();
				if (Roads.size() != 1) return 1;
				const auto& Fragment = Roads.front();
				if (RoadId && *RoadId != Fragment.Id) return 1;
				RoadId = Fragment.Id;
				if ((BoundaryIds[i] && *BoundaryIds[i] != Fragment.StartNodeId)
					|| (BoundaryIds[i + 1] && *BoundaryIds[i + 1] != Fragment.EndNodeId)) return 1;
				BoundaryIds[i] = Fragment.StartNodeId;
				BoundaryIds[i + 1] = Fragment.EndNodeId;
				const auto& Alignment = Road->GetAlignments().front();
				for (double Distance : {0., Alignment->GetLengthMeters()})
				{
					FRoadSample Sample;
					std::string Error;
					if (!Alignment->Sample(Distance, Sample, Error) || Sample.Position.z != 0.
						|| Sample.Frame.Up.z < 0.99999 || Sample.Lanes.size() != 2
						|| std::abs(Sample.Position.x - (40. * i + Distance)) > 1.e-5) return 1;
					for (size_t Lane = 0; Lane < LaneIds.size(); ++Lane)
					{
						if (LaneIds[Lane] && *LaneIds[Lane] != Sample.Lanes[Lane].LaneId) return 1;
						LaneIds[Lane] = Sample.Lanes[Lane].LaneId;
					}
				}
			}
			for (size_t i = 0; i < 3; ++i)
			{
				const auto& Path = World->GetStreamingLevels()[i]->GetWorldAsset().ToSoftObjectPath().GetPackagePath();
				if ((FindResidentPackage(Path) != nullptr) != ((Mask & (1u << i)) != 0))
				{
					DURIN_ERROR("Unexpected residency for {} at x={}", Path.ToString(), X);
					return 1;
				}
			}
			DURIN_INFO("RoadWeaver corridor x={} visible/resident mask={}", X, Mask);
		}
		if (!VerifyOverlappingSources(*World, *Pawn))
		{
			DURIN_ERROR("RoadWeaver overlapping streaming source verification failed.");
			return 1;
		}
		if (!VerifyCellCancellation(*World, *Pawn))
		{
			DURIN_ERROR("RoadWeaver cell cancellation verification failed.");
			return 1;
		}
		if (!VerifyCellActivationBudget(*World))
		{
			DURIN_ERROR("RoadWeaver cell activation budget verification failed.");
			return 1;
		}
		if (!VerifyWorldActorQueries(*World))
		{
			DURIN_ERROR("RoadWeaver World actor query and player fallback verification failed.");
			return 1;
		}
		return 0;
	}
}
