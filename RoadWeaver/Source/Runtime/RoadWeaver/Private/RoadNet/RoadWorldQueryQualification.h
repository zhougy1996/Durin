#pragma once

#include "Actors/CameraActor.h"
#include "Actors/Pawn.h"
#include "Actors/PlayerController.h"
#include "Asset/StreamableHandle.h"
#include "Asset/Load.h"
#include "Components/CameraComponent.h"
#include "DObject/ObjectLifecycle.h"
#include "Engine/ActorIterator.h"
#include "Engine/Engine.h"
#include "Engine/World.h"
#include "Logging/LogMacros.h"
#include "RoadNet/RoadNetActor.h"
#include "WorldPartition/WorldPartitionSubsystem.h"

namespace Durin::RoadNet
{
	inline auto VerifyWorldActorQueries(DWorld& World) -> bool
	{
		auto Fail = [](const char* Reason) {
			DURIN_ERROR("RoadWeaver World actor query: {}", Reason);
			return false;
		};
		auto* Controller = World.GetLocalPlayerController();
		auto* Default = World.GetDefaultPawn();
		auto* Partition = World.GetSubsystem<DWorldPartitionSubsystem>();
		if (!Controller || !Default || !Partition || Controller->GetPawn() != Default) return Fail("missing local player roles");
		auto* Root = World.GetPersistentLevel();
		if (Controller->GetLevel() != Root || Default->GetLevel() != Root) return Fail("player roles outside persistent level");
		// Control both cells independently of the pawn being possessed.
		struct FSources final : IWorldPartitionStreamingSourceProvider
		{
			bool MiddleEnabled = true;
			bool EastEnabled = true;
			EStreamingSourceTargetState MiddleTarget = EStreamingSourceTargetState::Activated;
			auto GetStreamingSources(std::vector<FWorldPartitionStreamingSource>& Out) const -> bool override
			{
				if (EastEnabled) Out.push_back({FName("East"), {90,0,0}});
				if (MiddleEnabled) Out.push_back({FName("Middle"), {60,0,0}, 5., MiddleTarget});
				return EastEnabled || MiddleEnabled;
			}
		} Sources;
		if (!Partition->RegisterStreamingSourceProvider(&Sources)) return Fail("source registration");
		struct FRestore
		{
			DWorldPartitionSubsystem& Partition;
			FSources& Sources;
			APlayerController& Player;
			bool WasEnabled;
			~FRestore() { Partition.UnregisterStreamingSourceProvider(&Sources); Player.bEnableStreamingSource = WasEnabled; }
		} Restore{*Partition, Sources, *Controller, Controller->bEnableStreamingSource};
		Controller->bEnableStreamingSource = false;
		const auto& Entries = World.GetStreamingLevels();
		auto* Middle = Entries[1].Get();
		auto* East = Entries[2].Get();
		using EState = DLevelStreaming::ECurrentState;
		auto Await = [&](EState Wanted, bool EastVisible = true) {
			const auto Deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
			do {
				ProcessAsyncLoading(8, 64);
				World.Tick({.DeltaSeconds = 1.f / 60});
				if (Entries[0]->GetCurrentState() == EState::Unloaded && Middle->GetCurrentState() == Wanted && East->GetCurrentState() == (EastVisible ? EState::LoadedVisible : EState::Unloaded)) return true;
				if (Middle->GetCurrentState() == EState::FailedToLoad || East->GetCurrentState() == EState::FailedToLoad) return false;
			} while (std::chrono::steady_clock::now() < Deadline);
			return false;
		};
		if (!Await(EState::LoadedVisible)) return Fail("initial visibility");
		auto* CellLevel = Middle->GetLoadedLevel();
		auto* Road = CellLevel->FindActorByName("RoadNetPreview");
		auto* Sibling = East->GetLoadedLevel()->FindActorByName("RoadNetPreview");
		if (!Road || !Sibling || Road == Sibling) return Fail("missing distinct road instances");
		const FActorIteratorFilter Roads{.ActorClass = ARoadNetActor::StaticClass()};
		FActorRange Captured(&World, Roads);
		auto CheckRoads = [&](std::vector<AActor*> Expected) {
			std::vector<AActor*> Current, Old, Snapshot;
			for (auto* Actor : FActorRange(&World, Roads)) Current.push_back(Actor);
			for (auto* Actor : Captured) Old.push_back(Actor);
			for (const auto& Actor : World.GetActors())
				if (Actor->IsA(ARoadNetActor::StaticClass())) Snapshot.push_back(Actor.Get());
			return Current == Expected && Old == Expected && Snapshot == Expected
				&& World.FindActorByName("RoadNetPreview") == (Expected.empty() ? nullptr : Expected.front());
		};
		if (!CheckRoads({Road, Sibling})) return Fail("visible World query order");
		// The corridor has a player start but does not require an authored camera.
		struct FCameraFixture
		{
			DWorld& World;
			ACameraActor* Spawned = nullptr;
			~FCameraFixture() { if (Spawned) World.DestroyActor(Spawned); }
		} Fixture{World};
		if (!GEngine->GetActiveCameraComponent())
			Fixture.Spawned = World.SpawnActor<ACameraActor>("PersistentQueryCamera");
		auto* BaseCamera = GEngine->GetActiveCameraComponent();
		if (!BaseCamera || (Fixture.Spawned && (Fixture.Spawned->GetLevel() != Root
			|| Fixture.Spawned->GetCameraComponent() != BaseCamera))) return Fail("persistent camera setup");
		const FActorSpawnParameters Params{.OverrideLevel = CellLevel};
		auto* Camera = World.SpawnActor<ACameraActor>(Params);
		auto* Guest = World.SpawnActor<APawn>(Params);
		if (!Camera || !Guest) return Fail("cell actor spawn");
		Controller->SetViewTarget(Camera);
		if (GEngine->GetActiveCameraComponent() != Camera->GetCameraComponent()) return Fail("streamed camera selection");
		Sources.MiddleTarget = EStreamingSourceTargetState::Loaded;
		if (!Await(EState::LoadedNotVisible)) return Fail("cell did not hide");
		if (!CheckRoads({Sibling}) || World.ContainsActor(Road)) return Fail("hidden road was queryable");
		if (Controller->GetViewTarget() != Default || Controller->GetPawn() != Default) return Fail("view target after hide");
		if (GEngine->GetActiveCameraComponent() != BaseCamera) return Fail("resolved camera after hide");
		DURIN_INFO("RoadWeaver world queries: two visible roads; hiding middle leaves east, preserves pawn and restores camera");

		Sources.MiddleTarget = EStreamingSourceTargetState::Activated;
		if (!Await(EState::LoadedVisible) || !CheckRoads({Road, Sibling})) return Fail("reactivation");
		Controller->Possess(Guest);
		Controller->SetViewTarget(Camera);
		if (Guest->GetController() != Controller || Controller->GetPawn() != Guest
			|| GEngine->GetActiveCameraComponent() != Camera->GetCameraComponent()) return Fail("cell pawn possession or camera binding");
		TWeakObjectPtr<AActor> OldRoad(Road), OldCamera(Camera), OldGuest(Guest);
		Sources.MiddleEnabled = false;
		if (!Await(EState::Unloaded)) return Fail("eviction");
		if (IsGarbageCollectionRequested()) CollectGarbage(EObjectFlags::NoFlags);
		if (!CheckRoads({Sibling}) || !World.ContainsActor(Sibling) || OldRoad.IsValid() || OldCamera.IsValid()
			|| OldGuest.IsValid() || FindResidentPackage(Middle->GetWorldAsset().ToSoftObjectPath().GetPackagePath())
			|| World.GetLocalPlayerController() != Controller || World.GetDefaultPawn() != Default
			|| Controller->GetPawn() != Default || Default->GetController() != Controller
			|| Controller->GetViewTarget() != Default || GEngine->GetActiveCameraComponent() != BaseCamera) return Fail("post-GC membership or player fallback");
		DURIN_INFO("RoadWeaver world queries: middle evicted and collected; east road queryable; persistent controller repossessed original pawn and camera restored");
		TWeakObjectPtr<AActor> OldSibling(Sibling);
		Sources.EastEnabled = false;
		if (!Await(EState::Unloaded, false)) return Fail("last cell eviction");
		if (IsGarbageCollectionRequested()) CollectGarbage(EObjectFlags::NoFlags);
		if (!CheckRoads({}) || OldSibling.IsValid() || Controller->GetPawn() != Default
			|| GEngine->GetActiveCameraComponent() != BaseCamera) return Fail("empty World road query or player lifetime");
		DURIN_INFO("RoadWeaver world queries: final cell evicted; road count zero, name lookup null, player and camera retained");
		return true;
	}
}
