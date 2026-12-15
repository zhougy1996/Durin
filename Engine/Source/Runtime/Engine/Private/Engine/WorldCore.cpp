#include "Engine/World.h"
#include "Logging/LogMacros.h"
#include "Engine/Engine.h"
#include "WorldOperation.h"
#include "LevelActivation.h"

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

	namespace
	{
		auto IsValidPlacement(const DWorld& Host, const DLevelStreaming* Entry) -> bool
		{
			if (!IsValid(Entry) || Entry->GetOuter() != &Host || !Entry->GetInstanceId().IsValid()) return false;
			const auto& Path = Entry->GetWorldAsset().ToSoftObjectPath();
			return Path.IsTopLevelAsset() && Path.ToString() != Host.GetObjectPath()
				&& Entry->GetInitialTarget() <= ELevelPlacementTarget::VisibleAtStartup;
		}
	}

	auto DWorld::AddStreamingLevel(DLevelStreaming* StreamingLevel) -> bool
	{
		if (!IsValidPlacement(*this, StreamingLevel) || std::ranges::any_of(StreamingLevels,
			[&](const auto& Existing) { return Existing && Existing->GetInstanceId() == StreamingLevel->GetInstanceId(); })) return false;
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
			if (!IsValidPlacement(*this, Placement.Get()) || !InstanceIds.insert(Placement->GetInstanceId()).second)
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
		if (IsShutdownRequested() || Subsystems.IsInitialized()) return false;
		WorldType = InType;
		return true;
	}

	auto DWorld::InitializeSubsystems(DEngine* Host) -> void
	{
		requiref(Teardown != ETeardown::Cleaned, "World subsystem initialization is one-shot.");
		requiref(Operation == EOperation::Idle, "World operation is in progress.");
		requiref(!Host || !HostEngine.IsValid() || HostEngine.Get() == Host, "World already belongs to another host.");
		if (!HostEngine.IsValid()) HostEngine = Host ? Host : Cast<DEngine>(GetOuter());
		TStrongObjectPtr<DWorld> InitializationGuard(this);
		std::optional<DEngine::FWorldInitializationScope> HostScope;
		if (auto* Owner = HostEngine.Get()) HostScope.emplace(*Owner, *this);
		FOperationScope OperationScope(*this, EOperation::Initializing);
		if (!IsShutdownRequested()) Subsystems.Initialize();
		if (auto* Owner = HostEngine.Get())
		{
			// Unpublished Worlds will not be visited by the host's PreExit pass.
			if (Owner->IsShutdownRequested()) CleanupWorld();
			else if (!IsShutdownRequested()) Owner->RegisterWorldContext(*this);
		}
	}

	auto DWorld::AddReferencedObjects(FReferenceCollector& Collector) -> void
	{
		Super::AddReferencedObjects(Collector);
		Subsystems.AddReferencedObjects(Collector);
	}

	auto DWorld::CanDispatchSubsystems() const -> bool
	{
		return !IsPendingKill() && Subsystems.IsInitialized() && !IsShutdownRequested()
			&& !PendingEndPlayReason;
	}

	auto DWorld::BeginTearingDown() -> void
	{
		require(!GIsGameThreadIdInitialized || IsInGameThread());
		if (Teardown == ETeardown::Live) Teardown = ETeardown::Closing;
	}

	auto DWorld::CleanupWorld() -> void
	{
		require(!GIsGameThreadIdInitialized || IsInGameThread());
		if (Teardown == ETeardown::Cleaned || Teardown == ETeardown::CleanupPending) return;
		Teardown = ETeardown::CleanupPending;
		if (Operation == EOperation::Idle) FinishOperation();
	}

	auto DWorld::FinishOperation() -> void
	{
		// Keep admission closed through callbacks. EndPlay can itself request cleanup.
		if (PendingEndPlayReason || (Teardown == ETeardown::CleanupPending && PlayState != EWorldPlayState::Stopped))
		{
			Operation = EOperation::EndingPlay;
			EndPlayInternal(EEndPlayReason::Quit);
		}
		if (Teardown == ETeardown::CleanupPending)
		{
			Operation = EOperation::ShuttingDown;
			Timers.Reset();
			DeactivatePersistentLevelInternal();
			LevelResidency.reset();
			PackageWorldResidency.Reset();
			Subsystems.Deinitialize();
			RenderScene = nullptr;
			if (auto* Engine = HostEngine.Get()) Engine->DestroyWorldContext(this);
			Teardown = ETeardown::Cleaned;
		}
		Operation = EOperation::Idle;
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
		if (IsShutdownRequested() || IsEndingPlay()) return nullptr;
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
		if (WorldType != EWorldType::Editor || Operation != EOperation::Idle || IsShutdownRequested()
			|| !IsValid(Level) || Level->GetWorld() != this || Level == GetCurrentLevel()) return false;
		if (std::ranges::find(Levels, Level, &TObjectPtr<DLevel>::Get) == Levels.end()) return false;
		EditingLevel = Level == GetPersistentLevel() ? nullptr : Level;
		return true;
	}

	auto DWorld::ActivatePersistentLevel() -> bool
	{
		if (Operation != EOperation::Idle || PlayState != EWorldPlayState::Stopped || !CanDispatchSubsystems()) return false;
		FOperationScope Scope(*this, EOperation::ChangingLevel);
		if (IsPersistentLevelActive()) return true;
		auto* Level = InitializePersistentLevel();
		if (!IsValid(Level) || Level->GetOuter() != this || Level->GetWorld()) return false;
		try
		{
			uint32 Remaining = UINT32_MAX;
			if (AddToWorld(Level, Remaining)) return true;
		}
		catch (...)
		{
			DeactivatePersistentLevelInternal();
			throw;
		}
		DeactivatePersistentLevelInternal();
		return false;
	}

	auto DWorld::DeactivatePersistentLevel() -> bool
	{
		if (Operation != EOperation::Idle || PlayState != EWorldPlayState::Stopped || !CanDispatchSubsystems()) return false;
		FOperationScope Scope(*this, EOperation::ChangingLevel);
		DeactivatePersistentLevelInternal();
		return !IsShutdownRequested();
	}

	auto DWorld::AddLevelMembership(DLevel* Level, DLevel* Before) -> void
	{
		require(Level && !Level->GetWorld());
		auto Position = Before ? std::ranges::find(Levels, Before, &TObjectPtr<DLevel>::Get) : Levels.end();
		Levels.emplace(Position, Level);
		Level->bStreamingInstance = Level != GetPersistentLevel();
		Level->SetOwningWorld(this);
		for (size_t Index = 0; Index < Level->Actors.size(); ++Index)
			if (auto* Actor = Level->Actors[Index].Get()) Actor->LevelActorIndex = Index;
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

	auto DWorld::DeactivatePersistentLevelInternal() -> void
	{
		if (!IsPersistentLevelActive()) return;
		Timers.Reset();
		RetireStreamingLevels();
		auto* Level = GetPersistentLevel();
		uint32 Remaining = UINT32_MAX;
		try { RemoveFromWorld(Level, Remaining); }
		catch (const std::exception& Error) { DURIN_ERROR("Persistent level teardown failed for {}: {}", Level->GetObjectPath(), Error.what()); }
		catch (...) { DURIN_ERROR("Persistent level teardown failed for {}", Level->GetObjectPath()); }
	}

	auto DWorld::RemoveFromWorld(DLevel* Level, uint32& Remaining) -> bool
	{
		std::exception_ptr FirstError;
		auto Cleanup = [&](auto&& Callback) {
			try { Callback(); }
			catch (...) { if (!FirstError) FirstError = std::current_exception(); }
		};
		auto& Work = Level->Activation;
		if (!Work || Work->Step != FLevelActivation::EStep::Remove)
		{
			RemoveLevelMembership(Level);
			Timers.ClearAllTimersForObject(Level);
			if (Level != GetPersistentLevel())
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
			Work = std::make_unique<FLevelActivation>(*Level, FLevelActivation::EStep::Remove);
		}
		// GC can mark the whole graph before EndPlay visits live Actors.
		const auto Reason = Operation == EOperation::ShuttingDown ? EEndPlayReason::Quit : EEndPlayReason::RemovedFromWorld;
		while (Work->HasWork())
		{
			// On a fault finish cleanup before propagating the first exception.
			if (!Remaining && !FirstError) return false;
			if (Remaining) --Remaining;
			Work->Advance(*Level, [&](AActor& Actor) {
				Cleanup([&] { Actor.RouteEndPlay(Reason); });
				if (auto* Controller = Cast<AController>(&Actor)) Cleanup([&] { Controller->UnPossess(); });
				Actor.UnregisterTickFunction();
				Timers.ClearAllTimersForObject(&Actor);
				Work->CaptureComponents(Actor);
			}, [&](AActor&, DActorComponent& Component) {
				Timers.ClearAllTimersForObject(&Component);
				Cleanup([&] { Component.RouteEndPlay(Reason); });
				if (Component.IsRegistered()) Cleanup([&] { Component.UnregisterComponent(); });
			});
		}
		Work.reset();
		Subsystems.LevelChanged(*Level, false);
		Level->TickRegistry.Reset();
		Level->SetOwningWorld(nullptr);
		if (FirstError) std::rethrow_exception(FirstError);
		return true;
	}

	auto DWorld::AddToWorld(DLevel* Level, uint32& Remaining, DLevelStreaming* Placement, DLevel* Before) -> bool
	{
		auto& Work = Level->Activation;
		auto CanContinue = [&] {
			return CanDispatchSubsystems() && IsValid(Level) && Level->GetWorld() == this
				&& (!Placement || WorldType == EWorldType::Editor || Placement->DetermineTargetState() == ELevelPlacementTarget::Visible);
		};
		if (!Work)
		{
			AddLevelMembership(Level, Before);
			Subsystems.LevelChanged(*Level, true);
			if (!CanContinue()) return false;
			Work = std::make_unique<FLevelActivation>(*Level, FLevelActivation::EStep::Register);
		}
		while (true)
		{
			if (!Work->HasWork())
			{
				if (!HasBegunPlay() || Work->Step != FLevelActivation::EStep::Register) break;
				Work = std::make_unique<FLevelActivation>(*Level, FLevelActivation::EStep::BeginPlay);
				continue;
			}
			if (!Remaining) return false;
			--Remaining;
			Work->Advance(*Level, [&](AActor& Actor) {
				if (Actor.IsBeingDestroyed()) return;
				if (Work->Step == FLevelActivation::EStep::BeginPlay)
				{
					Actor.DispatchBeginPlay();
					return;
				}
				Actor.RegisterTickFunction(Level);
				Work->CaptureComponents(Actor);
			}, [&](AActor& Actor, DActorComponent& Component) {
				if (!Actor.IsBeingDestroyed()) DLevel::RegisterActorComponent(&Actor, &Component);
			});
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
		Work.reset();
		return CanContinue();
	}

	auto DWorld::SetRenderScene(FSceneInterface* InRenderScene) -> void
	{
		if (RenderScene == InRenderScene) return;
		if (Operation != EOperation::Idle || IsShutdownRequested()) return;
		// Resume native/script callbacks only after the World operation gate settles.
		std::vector<std::unique_ptr<FScopedSuspendRerunConstructionScripts>> Suspensions;
		FOperationScope OperationScope(*this, EOperation::ChangingScene);
		FinishPendingLevelRemovals();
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
