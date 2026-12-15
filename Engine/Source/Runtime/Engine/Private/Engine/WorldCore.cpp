#include "Engine/World.h"
#include "Logging/LogMacros.h"
#include "Engine/Engine.h"
#include "WorldOperation.h"

#include "Actors/Controller.h"
#include "Actors/GameMode.h"
#include "Actors/Pawn.h"
#include "Actors/PlayerController.h"
#include "Components/ActorComponent.h"
#include "Components/SkyLightComponent.h"
#include "ComponentReregisterContext.h"
#include "ScopedSuspendRerunConstructionScripts.h"
#include "DObject/ObjectLifecycle.h"
#include "DObject/DObjectArray.h"
#include "DObject/Package.h"
#include "DObject/StrongObjectPtr.h"
#include "Engine/Actor.h"
#include "Engine/Level.h"
#include "Engine/LevelStreaming.h"
#include "CoreGlobals.h"
#include "Threading/RunnableThread.h"
#include <exception>

namespace Durin
{
	DWorld::DWorld(const FObjectInitializer& ObjectInitializer)
		: Super(ObjectInitializer), Subsystems(*this), Timers(*this)
	{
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

	DLevelStreaming::DLevelStreaming(const FObjectInitializer& Initializer)
		: Super(Initializer), InstanceId(Initializer.Purpose == EObjectConstructionPurpose::RuntimeObject ? FGuid::NewGuid() : FGuid{})
	{
	}

	namespace
	{
		auto IsValidPlacement(const DWorld& Host, const DLevelStreaming* Entry) -> bool
		{
			if (!IsValid(Entry) || Entry->GetOuter() != &Host || !Entry->InstanceId.IsValid()) return false;
			const auto& Path = Entry->WorldAsset.ToSoftObjectPath();
			return Path.IsTopLevelAsset() && Path.ToString() != Host.GetObjectPath()
				&& Entry->InitialTarget <= ELevelPlacementTarget::Visible;
		}
	}

	auto DWorld::AddStreamingLevel(DLevelStreaming* StreamingLevel) -> bool
	{
		if (!IsValidPlacement(*this, StreamingLevel) || std::ranges::any_of(StreamingLevels,
			[&](const auto& Existing) { return Existing && Existing->InstanceId == StreamingLevel->InstanceId; })) return false;
		Modify();
		StreamingLevels.emplace_back(StreamingLevel);
		MarkPackageDirty();
		return true;
	}

	auto DWorld::ValidateLoadedObjectGraph(const FObjectGraphLoadContext& Context) const -> std::expected<void, FObjectValidationError>
	{
		if (auto Result = Super::ValidateLoadedObjectGraph(Context); !Result) return Result;
		const auto* Package = Cast<DPackage>(GetOuter());
		std::unordered_set<FGuid> InstanceIds;
		for (const auto& Placement : StreamingLevels)
		{
			if (!IsValidPlacement(*this, Placement.Get()) || !InstanceIds.insert(Placement->InstanceId).second)
				return RejectLoadedObjectGraph(Placement ? Placement->GetObjectPath() : GetObjectPath(),
					"Streaming level requires a unique instance ID, host Outer, external map path and valid initial target.");
		}
		if (!PersistentLevel && (!Package || !Package->IsAssetPackage())) return {};
		if (!PersistentLevel || PersistentLevel->GetOuter() != this || PersistentLevel->GetFName() != FName("PersistentLevel"))
			return RejectLoadedObjectGraph(GetObjectPath(), "Map World requires an owned PersistentLevel.");
		return {};
	}

	auto DWorld::SetWorldType(EWorldType InType) -> bool
	{
		require(!GIsGameThreadIdInitialized || IsInGameThread());
		if (bShutdownRequested || Subsystems.IsInitialized()) return false;
		WorldType = InType;
		return true;
	}

	auto DWorld::InitializeSubsystems(DEngine* Host) -> void
	{
		requiref(!bShutdownComplete, "World subsystem initialization is one-shot.");
		requiref(Operation == EOperation::Idle, "World operation is in progress.");
		requiref(!Host || !HostEngine.IsValid() || HostEngine.Get() == Host, "World already belongs to another host.");
		if (!HostEngine.IsValid()) HostEngine = Host ? Host : Cast<DEngine>(GetOuter());
		TStrongObjectPtr<DWorld> InitializationGuard(this);
		std::optional<DEngine::FWorldInitializationScope> HostScope;
		if (auto* Owner = HostEngine.Get()) HostScope.emplace(*Owner, *this);
		FOperationScope OperationScope(*this, EOperation::Initializing);
		if (!bShutdownRequested) Subsystems.Initialize();
		if (!bShutdownRequested)
			if (auto* Owner = HostEngine.Get()) Owner->RegisterWorldContext(*this);
	}

	auto DWorld::AddReferencedObjects(FReferenceCollector& Collector) -> void
	{
		Super::AddReferencedObjects(Collector);
		Subsystems.AddReferencedObjects(Collector);
		for (auto* Transition : {&PendingLevelTransition, &ActiveLevelTransition})
		{
			if (!*Transition) continue;
			DObject* Level = (*Transition)->Level.Get();
			Collector.AddReferencedObject(Level);
		}
	}

	auto DWorld::CanDispatchSubsystems() const -> bool
	{
		return !IsPendingKill() && Subsystems.IsInitialized() && !bShutdownRequested
			&& !PendingEndPlayReason && !PendingLevelTransition;
	}

	auto DWorld::FlushLifecycleRequests() -> void
	{
		if (Operation != EOperation::Idle) return;
		if (bShutdownRequested) CleanupWorld();
		else if (PendingEndPlayReason) EndPlay(*PendingEndPlayReason);
	}

	auto DWorld::BeginTearingDown() -> void
	{
		require(!GIsGameThreadIdInitialized || IsInGameThread());
		bShutdownRequested = true;
	}

	auto DWorld::CleanupWorld() -> void
	{
		if (bShutdownComplete) return;
		requiref(Operation == EOperation::Idle, "CleanupWorld requires an idle World; callbacks must call BeginTearingDown.");
		BeginTearingDown();
		FOperationScope OperationScope(*this, EOperation::ShuttingDown);
		EndPlayInternal(EEndPlayReason::Quit);
		Timers.Reset();
		PendingLevelTransition.reset();
		SetRootLevelInternal(nullptr, true);
		Subsystems.Deinitialize();
		RenderScene = nullptr;
		if (auto* Engine = HostEngine.Get()) Engine->DestroyWorldContext(this);
		bShutdownComplete = true;
	}

	auto DWorld::IsReadyForFinishDestroy() -> bool
	{
		return Operation == EOperation::Idle;
	}

	auto DWorld::BeginDestroy() -> void
	{
		CleanupWorld();
		Super::BeginDestroy();
	}

	auto DWorld::SpawnActor(DClass* ActorClass, FName InName, ESpawnActorNameMode NameMode) -> AActor*
	{
		return SpawnActor(ActorClass, FActorSpawnParameters{.Name = InName, .NameMode = NameMode});
	}

	auto DWorld::ResolveSpawnLevel(const FActorSpawnParameters& Parameters) const -> DLevel*
	{
		if (bShutdownRequested || IsEndingPlay()) return nullptr;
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
		return SpawnActorInternal(ActorClass, Parameters, true);
	}

	auto DWorld::SpawnActorInternal(DClass* ActorClass, const FActorSpawnParameters& Parameters, bool bDispatchBeginPlay) -> AActor*
	{
		auto* Level = ResolveSpawnLevel(Parameters);
		if (!Level)
		{
			if (Parameters.OverrideLevel || Parameters.Owner)
				DURIN_WARN("Cannot spawn Actor '{}': the requested level or owner is unavailable in this World.", Parameters.Name.ToString());
			return nullptr;
		}
		return Level->SpawnActorInternal(ActorClass, Parameters.Name, bDispatchBeginPlay, Parameters.NameMode, Parameters.Owner);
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
		if (WorldType != EWorldType::Editor || Operation != EOperation::Idle || bShutdownRequested
			|| !IsValid(Level) || Level->GetWorld() != this || Level == GetCurrentLevel()) return false;
		if (std::ranges::find(Levels, Level, &TObjectPtr<DLevel>::Get) == Levels.end()) return false;
		EditingLevel = Level == GetRootLevel() ? nullptr : Level;
		return true;
	}

	auto DWorld::SetRootLevel(DLevel* Level, bool bDestroyPreviousOwnedLevel) -> bool
	{
		if (Operation != EOperation::Idle) return false;
		FOperationScope OperationScope(*this, EOperation::ChangingLevel);
		return SetRootLevelInternal(Level, bDestroyPreviousOwnedLevel);
	}

	auto DWorld::AddLevelMembership(DLevel* Level, DLevel* Before) -> void
	{
		require(Level && !Level->GetWorld());
		auto Position = Before ? std::ranges::find(Levels, Before, &TObjectPtr<DLevel>::Get) : Levels.end();
		Levels.emplace(Position, Level);
		Level->bStreamingInstance = Level != RootLevel.Get();
		Level->SetOwningWorld(this);
	}

	auto DWorld::RemoveLevelMembership(DLevel* Level) -> void
	{
		if (EditingLevel.Get() == Level) EditingLevel = nullptr;
		for (const auto& Active : Levels)
			for (const auto& Actor : Active->GetActors())
				if (auto* Owner = Actor ? Actor->GetOwner() : nullptr;
					Owner && (Active.Get() == Level) != (Owner->GetLevel() == Level))
					Actor->GameplayOwner.Reset();
		std::erase_if(Levels, [Level](const auto& Entry) { return Entry.Get() == Level; });
	}

	auto DWorld::SetRootLevelInternal(DLevel* Level, bool bDestroyPreviousOwnedLevel) -> bool
	{
		require(!GIsGameThreadIdInitialized || IsInGameThread());
		if (Level && !Subsystems.IsInitialized()) return false;
		if (Level && bShutdownRequested) return false;
		if (Level == RootLevel.Get()) return true;
		if (PlayState != EWorldPlayState::Stopped) return false;
		if (Level && Level->IsPendingKill()) return false;
		if (Level && Level->GetWorld() && Level->GetWorld() != this) return false;
		if (Level && Cast<DWorld>(Level->GetOuter()) && Level->GetOuter() != this) return false;
		Timers.Reset();
		TStrongObjectPtr<DLevel> AttachmentGuard(Level);
		DLevel* Previous = RootLevel.Get();
		TStrongObjectPtr<DLevel> PreviousGuard(Previous);
		auto DetachRoot = [this](DLevel* Root) {
			try { RemoveFromWorld(Root); }
			catch (const std::exception& Error) { DURIN_ERROR("Root level teardown failed for {}: {}", Root->GetObjectPath(), Error.what()); }
			catch (...) { DURIN_ERROR("Root level teardown failed for {}", Root->GetObjectPath()); }
		};
		if (Previous)
		{
			RetireStreamingLevels();
			DetachRoot(Previous);
		}
		RootLevel = Level;
		LevelResidency.reset();
		PackageWorldResidency.Reset();
		auto ReleasePrevious = [&] {
			if (bDestroyPreviousOwnedLevel && Previous && Previous != PersistentLevel.Get() && Previous->GetOuter() == this)
				MarkObjectHierarchyAsGarbage(Previous);
		};
		if (Level)
		{
			try
			{
				AddToWorld(Level);
			}
			catch (...)
			{
				if (Level->GetWorld() == this) DetachRoot(Level);
				RootLevel = nullptr;
				ReleasePrevious();
				throw;
			}
		}
		ReleasePrevious();
		return !bShutdownRequested;
	}

	auto DWorld::RemoveFromWorld(DLevel* Level) -> void
	{
		std::exception_ptr FirstError;
		auto Cleanup = [&](auto&& Callback) {
			try { Callback(); }
			catch (...) { if (!FirstError) FirstError = std::current_exception(); }
		};
		RemoveLevelMembership(Level);
		if (Level != RootLevel.Get())
		{
			// Repair surviving controllers before the departing actors receive EndPlay.
			for (const auto& Candidate : GetActors())
			{
				auto* Controller = Cast<AController>(Candidate.Get());
				if (!Controller) continue;
				auto* Player = Cast<APlayerController>(Controller);
				TObjectPtr<AActor> PreviousView = Player ? Player->GetViewTarget() : nullptr;
				const auto* Pawn = Controller->GetPawn();
				if (Pawn && Pawn->GetLevel() == Level)
				{
					Cleanup([&] { Controller->UnPossess(); });
					if (!ContainsActor(Candidate.Get())) continue;
					auto* Default = GetDefaultPawn();
					if (Player && Player == GetLocalPlayerController() && !Controller->GetPawn() && ContainsActor(Default)
						&& !Default->GetController() && !Default->IsBeingDestroyed())
						Cleanup([&] { Player->Possess(Default); });
					if (!ContainsActor(Candidate.Get())) continue;
					if (Player && ContainsActor(PreviousView.Get())) Cleanup([&] { Player->SetViewTarget(PreviousView.Get()); });
				}
				if (Player && PreviousView && PreviousView->GetLevel() == Level)
					Cleanup([&] { Player->SetViewTarget(Player->GetPawn()); });
			}
		}
		const auto Actors = Level->GetActors();
		for (auto It = Actors.rbegin(); It != Actors.rend(); ++It)
		{
			auto* Actor = It->Get();
			if (!Actor || !Level->ContainsActor(Actor)) continue;
			Cleanup([&] { Actor->RouteEndPlay(EEndPlayReason::RemovedFromWorld); });
			if (auto* Controller = Cast<AController>(Actor)) Cleanup([&] { Controller->UnPossess(); });
			Actor->UnregisterTickFunction();
			Timers.ClearAllTimersForObject(Actor);
			for (const auto& Component : Actor->GetComponentsSnapshot())
				if (Component)
				{
					Timers.ClearAllTimersForObject(Component.Get());
					Cleanup([&] { Component->RouteEndPlay(EEndPlayReason::RemovedFromWorld); });
					if (Component->IsRegistered()) Cleanup([&] { Component->UnregisterComponent(); });
				}
		}
		Timers.ClearAllTimersForObject(Level);
		Subsystems.LevelChanged(*Level, false);
		Level->TickRegistry.Reset();
		Level->SetOwningWorld(nullptr);
		if (FirstError) std::rethrow_exception(FirstError);
	}

	auto DWorld::AddToWorld(DLevel* Level, DLevelStreaming* Placement, DLevel* Before) -> bool
	{
		AddLevelMembership(Level, Before);
		const auto Binding = Level->WorldBindingSerial;
		auto CanContinue = [&] {
			return CanDispatchSubsystems() && IsValid(Level) && Level->WorldBindingSerial == Binding
				&& (!Placement || WorldType == EWorldType::Editor || (Placement->ShouldBeLoaded() && Placement->ShouldBeVisible()));
		};
		Subsystems.LevelChanged(*Level, true);
		if (!CanContinue()) return false;
		const auto Actors = Level->GetActors();
		for (const auto& Actor : Actors)
		{
			if (Actor && !Actor->IsBeingDestroyed()) Level->ActivateActor(Actor.Get());
			if (!CanContinue()) return false;
		}
		if (!Placement)
		{
			// Coalesce early capture requests after all root providers have registered.
			for (const auto& Actor : Level->GetActors())
			{
				if (!Actor || Actor->IsPendingKill() || Actor->IsBeingDestroyed()) continue;
				for (const auto& Component : Actor->GetComponentsSnapshot())
					if (auto* SkyLight = Cast<DSkyLightComponent>(Component.Get()); SkyLight && SkyLight->IsRegistered())
						SkyLight->Recapture();
			}
		}
		if (HasBegunPlay())
		{
			const auto RegisteredActors = Level->GetActors();
			for (const auto& Actor : RegisteredActors)
			{
				if (IsValid(Actor.Get()) && Level->ContainsActor(Actor.Get())) Actor->DispatchBeginPlay();
				if (!CanContinue()) return false;
			}
		}
		return CanContinue();
	}

	auto DWorld::RequestLevelTransition(DLevel* Level, bool bDestroyPreviousOwnedLevel) -> bool
	{
		require(!GIsGameThreadIdInitialized || IsInGameThread());
		if (bShutdownRequested || !Subsystems.IsInitialized()) return false;
		if (Operation == EOperation::ChangingLevel && Level == RootLevel.Get()
			&& (!ActiveLevelTransition || ActiveLevelTransition->Level.Get() == Level)) return true;
		if (Level && Level->IsPendingKill()) return false;
		if (Level && Level->GetWorld() && Level->GetWorld() != this) return false;
		if (Level && Cast<DWorld>(Level->GetOuter()) && Level->GetOuter() != this) return false;
		PendingLevelTransition = FPendingLevelTransition{
			.Level = Level,
			.GameModeClass = GameplaySession && GameplaySession->GameMode
				? GameplaySession->GameMode->GetClass() : nullptr,
			.bDestroyPreviousOwnedLevel = bDestroyPreviousOwnedLevel,
			.bResumePlay = PlayState == EWorldPlayState::BeginningPlay || PlayState == EWorldPlayState::Playing};
		return true;
	}

	auto DWorld::SetRenderScene(FSceneInterface* InRenderScene) -> void
	{
		if (RenderScene == InRenderScene) return;
		if (Operation != EOperation::Idle || bShutdownRequested) return;
		// Resume native/script callbacks only after the World operation gate settles.
		std::vector<std::unique_ptr<FScopedSuspendRerunConstructionScripts>> Suspensions;
		FOperationScope OperationScope(*this, EOperation::ChangingScene);
		std::vector<TObjectPtr<DActorComponent>> RegisteredComponents;
		for (const auto& Level : Levels)
		{
			for (const TObjectPtr<AActor>& Actor : Level->GetActors())
			{
				if (!Actor) continue;
				Suspensions.push_back(std::make_unique<FScopedSuspendRerunConstructionScripts>(*Actor));
				for (const auto& Component : Actor->GetComponentsSnapshot())
					if (Component && Component->IsRegistered()) RegisteredComponents.push_back(Component);
			}
		}
		std::vector<std::unique_ptr<FComponentReregisterContext>> ReregisterContexts;
		for (const auto& Component : RegisteredComponents)
			ReregisterContexts.push_back(std::make_unique<FComponentReregisterContext>(Component.Get()));
		FSceneInterface* PreviousScene = RenderScene;
		RenderScene = InRenderScene;
		Subsystems.RenderSceneChanged(PreviousScene, RenderScene);
		for (const auto& Context : ReregisterContexts)
			if (auto Result = Context->ReRegister(); !Result) throw std::runtime_error(Result.error());
	}

	auto DWorld::OnActorDestroyed(AActor* Actor) -> void
	{
		if (!Actor) return;
		Timers.ClearAllTimersForObject(Actor);
		for (const auto& Component : Actor->GetComponentsSnapshot())
			if (Component) Timers.ClearAllTimersForObject(Component.Get());
		for (const auto& Level : Levels)
			for (const auto& Candidate : Level->GetActors())
				if (auto* PlayerController = Cast<APlayerController>(Candidate.Get()))
					PlayerController->HandleViewTargetDestroyed(Actor);
		if (!GameplaySession) return;
		if (GameplaySession->DefaultPawn.Get() == Actor) GameplaySession->DefaultPawn = nullptr;
		if (GameplaySession->LocalPlayerController.Get() == Actor) GameplaySession->LocalPlayerController = nullptr;
		if (GameplaySession->GameMode.Get() == Actor) GameplaySession->GameMode = nullptr;
		std::erase_if(GameplaySession->RuntimeActors,
			[Actor](const TObjectPtr<AActor>& RuntimeActor) { return RuntimeActor.Get() == Actor; });
	}

	auto DWorld::ClearPendingGameplayIntent() -> void
	{
		if (GameplaySession && GameplaySession->LocalPlayerController)
			GameplaySession->LocalPlayerController->CancelPlayerInput();
		if (GameplaySession && GameplaySession->DefaultPawn)
			GameplaySession->DefaultPawn->ClearPendingControlIntent();
	}
}
