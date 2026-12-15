#pragma once

#include "Actors/Pawn.h"
#include "Engine/StreamableManager.h"
#include "Asset/Load.h"
#include "Engine/World.h"
#include "RoadNet/RoadNetActor.h"
#include "WorldPartition/WorldPartitionSubsystem.h"
#include "DObject/ObjectLifecycle.h"
#include "Logging/LogMacros.h"

namespace Durin::RoadNet
{
	inline auto VerifyCellCancellation(DWorld& World, APawn& Pawn) -> bool
	{
		using EState = DLevelStreaming::ECurrentState;
		auto& Cell = *World.GetStreamingLevels()[1].Get();
		const auto Asset = Cell.GetWorldAsset().ToSoftObjectPath();
		const auto Path = Asset.GetPackagePath();
		auto Start = [&]() -> std::shared_ptr<FStreamableHandle> {
			if (Cell.GetCurrentState() != EState::Unloaded || FindResidentPackage(Path)) return {};
			if (!Pawn.SetActorLocation({60, 0, 0})) return {};
			World.Tick({.DeltaSeconds = 1.f / 60});
			if (Cell.GetCurrentState() != EState::Loading) return {};
			for (const auto& Handle : GetStreamableManager().GetActiveHandles())
				if (Handle->GetRequestedAssets().size() == 1 && Handle->GetRequestedAssets().front() == Asset) return Handle;
			return {};
		};
		auto Withdraw = [&] {
			if (!Pawn.SetActorLocation({-30, 0, 0})) return false;
			World.Tick({.DeltaSeconds = 1.f / 60});
			if (IsGarbageCollectionRequested()) CollectGarbage(EObjectFlags::NoFlags);
			return Cell.GetCurrentState() == EState::Unloaded && !Cell.GetLoadedLevel() && !FindResidentPackage(Path);
		};
		auto Old = Start();
		if (!Old) return false;
		// Dispatch the cold package read. The loader applies worker results on a
		// later pump, so withdrawal here cannot race game-thread publication.
		ProcessAsyncLoading(8, 64);
		if (!Old->HasLoadStarted() || Old->IsComplete() || FindResidentPackage(Path)) return false;
		if (!Withdraw() || !Old->WasCanceled() || Old->IsActive()) return false;
		DURIN_INFO("RoadWeaver Cell_1_0: in-flight request cancelled; no Level or resident package");

		auto Retry = Start();
		if (!Retry || Retry == Old) return false;
		const auto Deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
		while (!Cell.IsLevelVisible() && std::chrono::steady_clock::now() < Deadline)
		{
			ProcessAsyncLoading(8, 64);
			World.Tick({.DeltaSeconds = 1.f / 60});
			if (Cell.GetCurrentState() == EState::FailedToLoad) return false;
		}
		if (!Cell.IsLevelVisible() || !Retry->HasLoadCompleted() || !Old->WasCanceled()) return false;
		auto* Road = Cast<ARoadNetActor>(Cell.GetLoadedLevel()->FindActorByName("RoadNetPreview"));
		if (!Road || Road->GetAlignments().size() != 1 || !FindResidentPackage(Path)) return false;
		DURIN_INFO("RoadWeaver Cell_1_0: replacement request visible with live road geometry");
		if (!Withdraw()) return false;

		// Also withdraw in the gap between package publication and World polling.
		auto Published = Start();
		if (!Published) return false;
		const auto PublishDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
		while (!Published->IsComplete() && std::chrono::steady_clock::now() < PublishDeadline) ProcessAsyncLoading(8, 64);
		if (!Published->HasLoadCompleted() || !FindResidentPackage(Path) || Cell.GetCurrentState() != EState::Loading) return false;
		if (!Withdraw() || !Published->WasCanceled()) return false;
		DURIN_INFO("RoadWeaver Cell_1_0: withdrawal before instancing released the published package");
		return true;
	}

	inline auto VerifyCellActivationBudget(DWorld& World) -> bool
	{
		auto* Partition = World.GetWorldPartition();
		auto* Subsystem = World.GetSubsystem<DWorldPartitionSubsystem>();
		if (!Partition || !Subsystem) return false;
		struct FCorridorSource final : IWorldPartitionStreamingSourceProvider
		{
			EStreamingSourceTargetState Target = EStreamingSourceTargetState::Loaded;
			auto GetStreamingSource(FWorldPartitionStreamingSource& Out) const -> bool override
			{
				Out = {FName("EntireCorridor"), {50, 0, 0}, 43., Target};
				return true;
			}
		} Source;
		if (!Subsystem->RegisterStreamingSourceProvider(&Source)) return false;
		struct FRestore
		{
			DWorldPartitionSubsystem& Subsystem;
			FCorridorSource& Source;
			DWorldPartition& Partition;
			uint32 PreviousLimit;
			DWorld& World;
			uint32 PreviousWork;
			~FRestore()
			{
				Partition.MaxCellActivationsPerFrame = PreviousLimit;
				World.MaxLevelStreamingWorkPerUpdate = PreviousWork;
				Subsystem.UnregisterStreamingSourceProvider(&Source);
			}
		} Restore{*Subsystem, Source, *Partition, Partition->MaxCellActivationsPerFrame, World, World.MaxLevelStreamingWorkPerUpdate};
		// Isolate per-frame admission from the independent registration work limit.
		World.MaxLevelStreamingWorkPerUpdate = UINT32_MAX;
		auto Inspect = [&](unsigned& VisibleMask) {
			VisibleMask = 0;
			const auto& Entries = World.GetStreamingLevels();
			for (size_t I = 0; I < Entries.size(); ++I)
			{
				const auto* Entry = Entries[I].Get();
				if (I >= 3)
				{
					if (Entry->GetCurrentState() != DLevelStreaming::ECurrentState::Unloaded) return false;
					continue;
				}
				if (!Entry->GetLoadedLevel() || !FindResidentPackage(Entry->GetWorldAsset().ToSoftObjectPath().GetPackagePath())) return false;
				if (Entry->IsLevelVisible()) VisibleMask |= 1u << I;
			}
			return true;
		};
		unsigned Mask = 0;
		const auto Deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
		do {
			ProcessAsyncLoading(8, 64);
			World.Tick({.DeltaSeconds = 1.f / 60});
			if (Inspect(Mask)) break;
		} while (std::chrono::steady_clock::now() < Deadline);
		if (!Inspect(Mask) || Mask != 0) return false;
		DURIN_INFO("RoadWeaver budget: all three cells resident and ready before activation");

		auto CheckFrame = [&](unsigned Frame, unsigned Expected) {
			World.Tick({.DeltaSeconds = 1.f / 60});
			if (!Inspect(Mask) || Mask != Expected) return false;
			World.UpdateLevelStreaming();
			if (!Inspect(Mask) || Mask != Expected) return false;
			DURIN_INFO("RoadWeaver budget={} frame={} visible mask={}", Partition->MaxCellActivationsPerFrame, Frame, Mask);
			return true;
		};
		Source.Target = EStreamingSourceTargetState::Activated;
		Partition->MaxCellActivationsPerFrame = 0;
		if (!CheckFrame(0, 0)) return false;
		Partition->MaxCellActivationsPerFrame = 1;
		if (!CheckFrame(1, 1) || !CheckFrame(2, 3) || !CheckFrame(3, 7)) return false;
		Source.Target = EStreamingSourceTargetState::Loaded;
		Partition->MaxCellActivationsPerFrame = 0;
		if (!CheckFrame(0, 0)) return false;
		Source.Target = EStreamingSourceTargetState::Activated;
		Partition->MaxCellActivationsPerFrame = 2;
		return CheckFrame(1, 3) && CheckFrame(2, 7);
	}
}
