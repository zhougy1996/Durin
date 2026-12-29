#include "Engine/World.h"
#include "WorldPartition/RuntimeHashSet/RuntimePartition.h"
#include "WorldPartition/WorldPartitionRuntimeHash.h"
#include "Logging/LogMacros.h"
#include "Misc/Time.h"
#include "Engine/Engine.h"

#include "Actors/GameMode.h"
#include "Actors/PlayerController.h"
#include "Components/ActorComponent.h"
#include "Components/InstancedStaticMeshComponent.h"
#include "Components/PrimitiveComponent.h"
#include "Components/SkyLightComponent.h"
#include "IRendererModule.h"
#include "Materials/MaterialParameterCollection.h"
#include "Rendering/SceneInterface.h"
#include "DObject/ObjectLifecycle.h"
#include "DObject/ObjectDelegates.h"
#include "Materials/ComponentBindings.h"
#include "Materials/MaterialInterface.h"
#include "StaticMesh/StaticMesh.h"
#include "DObject/DObjectArray.h"
#include "DObject/Package.h"
#include "DObject/StrongObjectPtr.h"
#include "Engine/Actor.h"
#include "Engine/Level.h"
#include "Engine/LevelStreaming.h"
#include "CoreGlobals.h"
#include "Threading/RunnableThread.h"
#include "Templates/GuardValue.h"
#include <exception>

namespace Durin
{
	namespace
	{
		// Charge only work in this operation, including callbacks and early exits.
		struct FScopedLevelWork
		{
			double& ElapsedMs;
			double LimitMs;
			bool Incremental;
			double Start = FTime::Seconds();

			auto Deadline() const -> double { return Start + (LimitMs - ElapsedMs) / 1000.; }
			auto IsExhausted() const -> bool { return Incremental && FTime::Seconds() >= Deadline(); }
			~FScopedLevelWork()
			{
				if (Incremental) ElapsedMs += (FTime::Seconds() - Start) * 1000.;
			}
		};

		void MarkChangedBindings(std::span<DObject* const> Owners)
		{
			for (auto* Primitive : Private::GetPrimitivesWithChangedBindings(Owners))
				Primitive->MarkRenderStateDirty();
		}
	}

	void DWorld::DetachPendingRenderStates(std::span<DObject* const> Objects)
	{
		// A component and its assets can be swept in either order.
		bool RetiringAssets = false;
		for (auto* Object : Objects)
		{
			if (auto* Primitive = Cast<DPrimitiveComponent>(Object))
			{
				if (Primitive->HasSceneProxy()) Primitive->DestroyRenderState();
			}
			else if (Object->IsA<DMaterialInterface>() || Object->IsA<DStaticMesh>()) RetiringAssets = true;
		}
		if (!RetiringAssets) return;

		if (GDObjectArray.IsReconstructingObjects()) MarkChangedBindings(Objects);

		// Submit the removal half of deferred updates before resource release.
		// Recreate at the normal frame boundary, outside GC and reconstruction.
		for (auto* World : GDObjectArray.GetObjectsOfClass<DWorld>(EObjectQueryScope::IncludeUnpublished))
		{
			if (World->PendingRenderStateUpdates.empty()) continue;
			const auto Pending = World->PendingRenderStateUpdates;
			for (auto* Primitive : Pending)
				if (Primitive->HasSceneProxy())
				{
					Primitive->DestroyRenderState();
					Primitive->MarkRenderStateDirty();
				}
		}
	}

	DWorld::DWorld(const FObjectInitializer& ObjectInitializer)
		: Super(ObjectInitializer), Subsystems(*this), Timers(*this)
	{
		struct FRenderStateListener
		{
			FDelegateHandle Eliminated = OnObjectReferencesEliminated().AddStatic(&MarkChangedBindings);
			FDelegateHandle Retiring = OnObjectsPendingDestruction().AddStatic(&DWorld::DetachPendingRenderStates);
			~FRenderStateListener()
			{
				OnObjectReferencesEliminated().Remove(Eliminated);
				OnObjectsPendingDestruction().Remove(Retiring);
			}
		};
		static FRenderStateListener Listener;
	}

	auto DWorld::PostInitProperties() -> void
	{
		Super::PostInitProperties();
		const auto* Package = Cast<DPackage>(GetOuter());
		if (GetConstructionPurpose() == EObjectConstructionPurpose::RuntimeObject && Package && Package->IsAssetPackage())
			InitializePersistentLevel();
	}

	auto DWorld::InitializePersistentLevel() -> DLevel*
	{
		if (!PersistentLevel) PersistentLevel = NewObject<DLevel>(this, "PersistentLevel");
		return PersistentLevel.Get();
	}

	namespace
	{
		auto IsValidPlacement(const DWorld& Host, const DLevelPlacement* Entry) -> bool
		{
			if (!IsValid(Entry) || Entry->GetOuter() != &Host || !Entry->GetInstanceId().IsValid()) return false;
			const auto& Path = Entry->GetWorldAsset().ToSoftObjectPath();
			if (!Path.IsTopLevelAsset() || Path.ToString() == Host.GetObjectPath()) return false;
			return Entry->GetInitialTarget() <= ELevelPlacementTarget::VisibleAtStartup;
		}
	}

	auto DWorld::AddLevelPlacement(DLevelPlacement* Placement) -> bool
	{
		if (!IsValidPlacement(*this, Placement) || std::ranges::any_of(LevelPlacements,
			[&](const auto& Existing) { return Existing && Existing->GetInstanceId() == Placement->GetInstanceId(); })) return false;
		Modify();
		LevelPlacements.emplace_back(Placement);
		MarkPackageDirty();
		return true;
	}

	auto DWorld::ValidateLoadedObjectGraph(const FObjectGraphLoadContext& Context) const -> std::expected<void, FObjectValidationError>
	{
		if (auto Result = Super::ValidateLoadedObjectGraph(Context); !Result) return Result;
		if (WorldPartition)
		{
			const auto* Hash = WorldPartition->GetRuntimeHash();
			const auto* Layer = Hash ? Hash->GetMainPartition() : nullptr;
			if (WorldPartition->GetOuter() != this || !Hash || Hash->GetOuter() != WorldPartition.Get()
				|| !Layer || Layer->GetOuter() != Hash)
				return RejectLoadedObjectGraph(WorldPartition->GetObjectPath(),
					"World Partition requires an owned runtime hash and main partition.");
			std::unordered_set<FGuid> CellIds;
			std::unordered_set<const DWorldPartitionLevelStreaming*> Streamers;
			for (const auto& Cell : Hash->GetRuntimeCells())
			{
				auto* Streamer = IsValid(Cell.Get()) ? Cell->GetLevelStreaming() : nullptr;
				if (!IsValid(Streamer) || Streamer->GetOuter() != this || Cell->GetOuter() != Hash
					|| !Cell->GetCellId().IsValid() || !CellIds.insert(Cell->GetCellId()).second
					|| !Streamers.insert(Streamer).second || !Streamer->GetWorldAsset().ToSoftObjectPath().IsTopLevelAsset()
					|| Streamer->GetWorldAsset().ToSoftObjectPath().ToString() == GetObjectPath())
					return RejectLoadedObjectGraph(Hash->GetObjectPath(), "Invalid runtime cell identity, source or streaming ownership.");
			}
		}
		const auto* Package = Cast<DPackage>(GetOuter());
		std::unordered_set<FGuid> InstanceIds;
		InstanceIds.reserve(LevelPlacements.size());
		for (const auto& Placement : LevelPlacements)
		{
			if (!IsValidPlacement(*this, Placement.Get()) || !InstanceIds.insert(Placement->GetInstanceId()).second)
				return RejectLoadedObjectGraph(Placement ? Placement->GetObjectPath() : GetObjectPath(),
					"Streaming level requires a unique instance ID, host Outer and external map path. Placements require a valid initial target.");
		}
		if (!PersistentLevel && (!Package || !Package->IsAssetPackage())) return {};
		if (!PersistentLevel || PersistentLevel->GetOuter() != this || PersistentLevel->GetFName() != FName("PersistentLevel"))
			return RejectLoadedObjectGraph(GetObjectPath(), "Map World requires an owned PersistentLevel.");
		return {};
	}

	auto DWorld::InitWorld(const FWorldInitializationValues& Values) -> bool
	{
		require(!GIsGameThreadIdInitialized || IsInGameThread());
		requiref(Teardown != ETeardown::Cleaned && !HasEverBeenInitialized(), "World initialization is one-shot.");
		if (!IsLive()) return false;

		TStrongObjectPtr<DWorld> InitializationGuard(this);
		auto* Host = Values.Host ? Values.Host : HostEngine.Get();
		if (!Host) Host = Cast<DEngine>(GetOuter());
		if (Host)
		{
			if (!Host->BindWorld(*this, Values.Type)) return false;
		}
		else WorldType = Values.Type;

		// Scene creation and subsystem callbacks can reenter before registration completes.
		bHasEverBeenInitialized = true;
		try
		{
			if (Values.Renderer)
			{
				auto Scene = Values.FeatureLevel ? Values.Renderer->CreateScene(*Values.FeatureLevel)
					: Values.Renderer->CreateScene();
				if (!Scene || Scene->OwningWorld)
				{
					// A broken factory may return an endpoint already owned by another World.
					Scene.release();
					BeginTearingDown();
				}
				else
				{
					Scene->OwningWorld = this;
					RenderScene = std::move(Scene);
				}
			}
			// BindWorld registers even unpublished Worlds for host teardown.
			if (IsLive()) Subsystems.Initialize();
			if (IsLive() && AttachPersistentLevel()) return true;
		}
		catch (...) { CleanupWorld(); throw; }
		CleanupWorld();
		return false;
	}

	auto DWorld::SendAllEndOfFrameUpdates() -> void
	{
		CheckGameThread();
		// A fresh ISM proxy consumes all authored rows and cancels pending patches.
		while (!PendingRenderStateUpdates.empty())
		{
			auto* Component = *PendingRenderStateUpdates.begin();
			PendingRenderStateUpdates.erase(Component);
			Component->RecreateRenderState();
		}
		for (auto* Component : PendingInstanceUpdates) Component->SendRenderInstanceData();
		PendingInstanceUpdates.clear();
		if (RenderScene)
			if (auto* Collections = GetSubsystem<DMaterialParameterCollectionSubsystem>())
				Collections->FlushDeferredUpdates(*RenderScene);
	}

	auto DWorld::AddReferencedObjects(FReferenceCollector& Collector) -> void
	{
		Super::AddReferencedObjects(Collector);
		Subsystems.AddReferencedObjects(Collector);
	}

	auto DWorld::BeginTearingDown() -> void
	{
		require(!GIsGameThreadIdInitialized || IsInGameThread());
		if (Teardown == ETeardown::Live) Teardown = ETeardown::Closing;
	}

	auto DWorld::FlushLevelStreamingForShutdown() -> void
	{
		require(!GIsGameThreadIdInitialized || IsInGameThread());
		require(IsIdle() && IsShutdownRequested());
		RetireStreamingLevels();
	}

	auto DWorld::CleanupWorld() -> void
	{
		if (Teardown == ETeardown::Cleaned) return;
		requiref(IsIdle(), "Request shutdown through the host during World callbacks.");
		requiref(PlayState == EWorldPlayState::Stopped, "Call EndPlay before CleanupWorld.");
		BeginTearingDown();
		Timers.Reset();
		// Preview and partially initialized Worlds may never reach the host's streaming flush.
		RetireStreamingLevels();
		if (!Levels.empty())
		{
			TGuardValue Guard(bUpdatingLevels, true);
			auto* Level = GetPersistentLevel();
			RemoveLevelMembership(Level);
			FinishLevelRemoval(Level);
		}
		LevelResidency.reset();
		PackageWorldResidency.Reset();
		Subsystems.Deinitialize();
		check(PendingRenderStateUpdates.empty() && PendingInstanceUpdates.empty());
		if (RenderScene)
		{
			RenderScene->OwningWorld = nullptr;
			RenderScene->Release();
			RenderScene.reset();
		}
		if (auto* Engine = HostEngine.Get()) Engine->DestroyWorldContext(this);
		Teardown = ETeardown::Cleaned;
	}

	auto DWorld::BeginDestroy() -> void
	{
		// GC also collects unhosted Worlds. Finish play while the marked graph still exists.
		if (PlayState != EWorldPlayState::Stopped)
		{
			BeginTearingDown();
			FlushLevelStreamingForShutdown();
			EndPlay();
		}
		CleanupWorld();
		Super::BeginDestroy();
	}

	auto DWorld::SpawnActor(DClass* ActorClass, FName InName, ESpawnActorNameMode NameMode) -> AActor*
	{
		return SpawnActor(ActorClass, FActorSpawnParameters{.Name = InName, .NameMode = NameMode});
	}

	auto DWorld::ResolveSpawnLevel(const FActorSpawnParameters& Parameters) const -> DLevel*
	{
		if (IsShutdownRequested()) return nullptr;
		auto IsActive = [this](DLevel* Level) {
			return Level && std::ranges::any_of(Levels, [Level](const auto& Entry) { return Entry.Get() == Level; })
				&& IsValid(Level) && Level->GetWorld() == this;
		};
		DLevel* Destination = GetCurrentLevel();
		if (AActor* Owner = Parameters.Owner)
		{
			if (!IsValid(Owner) || Owner->IsBeingDestroyed()) return nullptr;
			Destination = Owner->GetLevel();
			if (!IsActive(Destination) || !Destination->ContainsActor(Owner)) return nullptr;
		}
		if (Parameters.OverrideLevel) Destination = Parameters.OverrideLevel;
		return IsActive(Destination) ? Destination : nullptr;
	}

	auto DWorld::SpawnActor(DClass* ActorClass, const FActorSpawnParameters& Parameters) -> AActor*
	{
		auto* Level = ResolveSpawnLevel(Parameters);
		if (!Level)
		{
			if (Parameters.OverrideLevel || Parameters.Owner)
				DURIN_WARN("Cannot spawn Actor '{}': the requested level or owner is unavailable in this World.", Parameters.Name.ToString());
			return nullptr;
		}
		return Level->SpawnActorInternal(ActorClass, Parameters);
	}

	auto DWorld::DestroyActor(AActor* Actor) -> bool
	{
		auto* Level = Actor && GDObjectArray.Contains(Actor) ? Actor->GetLevel() : nullptr;
		return Level && Level->GetWorld() == this && Level->DestroyActor(Actor);
	}

	auto DWorld::ContainsActor(const AActor* Actor) const -> bool
	{
		auto* Level = IsValid(Actor) ? Actor->GetLevel() : nullptr;
		return Level && Level->GetWorld() == this && std::ranges::contains(Levels, Level, &TObjectPtr<DLevel>::Get)
			&& Level->ContainsActor(Actor);
	}

	auto DWorld::FindActorByName(FName Name) const -> AActor*
	{
		for (const auto& Level : Levels)
			if (auto* Actor = Level->FindActorByName(Name); Actor && !Actor->IsPendingKill() && !Actor->IsBeingDestroyed()) return Actor;
		return nullptr;
	}

	auto DWorld::GetActors() const -> std::vector<TObjectPtr<AActor>>
	{
		std::vector<TObjectPtr<AActor>> Result;
		for (const auto& Level : Levels)
			for (const auto& Actor : Level->GetActors())
				if (Actor && !Actor->IsPendingKill() && !Actor->IsBeingDestroyed()) Result.push_back(Actor);
		return Result;
	}

	auto DWorld::SetCurrentLevel(DLevel* Level) -> bool
	{
		CheckGameThread();
		if (WorldType != EWorldType::Editor || IsShutdownRequested()
			|| !IsValid(Level) || Level->GetWorld() != this || Level == GetCurrentLevel()) return false;
		if (std::ranges::find(Levels, Level, &TObjectPtr<DLevel>::Get) == Levels.end()) return false;
		EditingLevel = Level == GetPersistentLevel() ? nullptr : Level;
		return true;
	}

	auto DWorld::AddLevelMembership(DLevel* Level) -> void
	{
		require(Level && !Level->GetWorld());
		Levels.emplace_back(Level);
		Level->bStreamingInstance = Level != GetPersistentLevel();
		Level->SetOwningWorld(this);
		for (size_t Index = 0; Index < Level->Actors.size(); ++Index)
			if (auto* Actor = Level->Actors[Index].Get()) Actor->LevelActorIndex = Index;
	}

	auto DWorld::RemoveLevelMembership(DLevel* Level) -> void
	{
		Level->SetVisible(false);
		if (EditingLevel.Get() == Level) EditingLevel = nullptr;
		std::erase_if(Levels, [Level](const auto& Entry) { return Entry.Get() == Level; });
	}

	auto DWorld::AttachPersistentLevel() -> bool
	{
		auto* Level = InitializePersistentLevel();
		if (!IsValid(Level) || Level->GetOuter() != this || Level->GetWorld()) return false;
		TGuardValue Guard(bUpdatingLevels, true);
		AddLevelMembership(Level);
		Level->SetVisible(true);
		Subsystems.LevelChanged(*Level, true);
		Level->UpdateLevelComponents();
		if (!IsLive() || !IsValid(Level)) return false;
		// Coalesce early capture requests after all root providers have registered.
		for (const auto& Actor : Level->GetActors())
		{
			if (!Actor || Actor->IsPendingKill() || Actor->IsBeingDestroyed()) continue;
			for (const auto& Component : Actor->GetComponentsSnapshot())
				if (auto* SkyLight = Cast<DSkyLightComponent>(Component.Get()); SkyLight && SkyLight->IsRegistered())
					SkyLight->Recapture();
		}
		return IsLive();
	}

	auto DWorld::FinishLevelRemoval(DLevel* Level) -> void
	{
		Level->ClearLevelComponents();
		Subsystems.LevelChanged(*Level, false);
		Level->TickRegistry.Reset();
		Level->SetOwningWorld(nullptr);
	}

	auto DWorld::RemoveFromWorld(DLevel* Level, bool bAllowIncrementalRemoval) -> void
	{
		bAllowIncrementalRemoval = bAllowIncrementalRemoval && LevelStreamingUnregisterComponentsTimeLimit > 0;
		FScopedLevelWork Work{RemoveFromWorldTime, LevelStreamingUnregisterComponentsTimeLimit, bAllowIncrementalRemoval};
		const bool bContinueRemoval = Level->bIsBeingRemoved;
		if (!bContinueRemoval)
		{
			Level->bIsBeingRemoved = true;
			RemoveLevelMembership(Level);
		}
		constexpr uint32 UnregistrationGranularity = 5;
		const uint32 Batch = bAllowIncrementalRemoval ? UnregistrationGranularity : 0;
		while ((bAllowIncrementalRemoval || bContinueRemoval) && !Level->IncrementalUnregisterComponents(Batch))
		{
			if (Work.IsExhausted()) return;
		}
		std::exception_ptr FirstError;
		const auto Actors = Level->GetActors();
		for (const auto& Actor : Actors)
		{
			if (!Actor) continue;
			try { Actor->RouteEndPlay(EEndPlayReason::RemovedFromWorld); }
			catch (...) { if (!FirstError) FirstError = std::current_exception(); }
		}
		Level->bIsBeingRemoved = false;
		FinishLevelRemoval(Level);
		if (FirstError) std::rethrow_exception(FirstError);
	}

	auto DWorld::AddToWorld(DLevel* Level, bool bConsiderTimeLimit) -> void
	{
		FScopedLevelWork Work{AddToWorldTime, LevelStreamingActorsUpdateTimeLimit, bConsiderTimeLimit};
		if (!Level->GetWorld())
		{
			AddLevelMembership(Level);
			Subsystems.LevelChanged(*Level, true);
		}
		constexpr uint32 RegistrationGranularity = 10;
		constexpr uint32 ActorInitializationGranularity = 10;
		while (IsLive())
		{
			if (!IsValid(Level)) throw std::runtime_error("Streaming level was destroyed during registration.");
			if (!Level->bAreComponentsCurrentlyRegistered)
				Level->IncrementalUpdateComponents(bConsiderTimeLimit ? RegistrationGranularity : 0, Work.Deadline());
			else if (!HasBegunPlay() || Level->RouteActorInitialize(bConsiderTimeLimit ? ActorInitializationGranularity : 0))
			{
				Level->SetVisible(IsLive() && IsValid(Level));
				break;
			}
			if (Work.IsExhausted()) break;
		}
	}

	auto DWorld::OnActorDestroyed(AActor* Actor) -> void
	{
		if (AuthorityGameMode.Get() == Actor) AuthorityGameMode = nullptr;
	}

	auto DWorld::ClearPendingGameplayIntent() -> void
	{
		if (auto* Controller = GetLocalPlayerController()) Controller->CancelPlayerInput();
	}
}
