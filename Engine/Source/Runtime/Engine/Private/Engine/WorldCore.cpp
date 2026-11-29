#include "Engine/World.h"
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
#include "DObject/Package.h"
#include "DObject/StrongObjectPtr.h"
#include "Engine/Actor.h"
#include "Engine/Level.h"
#include "CoreGlobals.h"
#include "Threading/RunnableThread.h"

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

	auto DWorld::ValidateLoadedObjectGraph(const FObjectGraphLoadContext& Context) const -> std::expected<void, FObjectValidationError>
	{
		if (auto Result = Super::ValidateLoadedObjectGraph(Context); !Result) return Result;
		const auto* Package = Cast<DPackage>(GetOuter());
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
			&& !bEndPlayRequested && !PendingLevelTransition;
	}

	auto DWorld::FlushLifecycleRequests() -> void
	{
		if (Operation != EOperation::Idle) return;
		if (bShutdownRequested) CleanupWorld();
		else if (std::exchange(bEndPlayRequested, false)) EndPlay();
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
		EndPlayInternal();
		Timers.Reset();
		PendingLevelTransition.reset();
		SetCurrentLevelInternal(nullptr, true);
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
		return CurrentLevel ? CurrentLevel->SpawnActor(ActorClass, InName, NameMode) : nullptr;
	}

	auto DWorld::DestroyActor(AActor* Actor) -> bool
	{
		return CurrentLevel && CurrentLevel->DestroyActor(Actor);
	}

	auto DWorld::DestroyAllActors() -> void
	{
		if (CurrentLevel) CurrentLevel->DestroyAllActors();
	}

	auto DWorld::ContainsActor(const AActor* Actor) const -> bool
	{
		return CurrentLevel && CurrentLevel->ContainsActor(Actor);
	}

	auto DWorld::FindActorByName(FName Name) const -> AActor*
	{
		return CurrentLevel ? CurrentLevel->FindActorByName(Name) : nullptr;
	}

	auto DWorld::GetActors() const -> const std::vector<TObjectPtr<AActor>>&
	{
		static const std::vector<TObjectPtr<AActor>> Empty;
		return CurrentLevel ? CurrentLevel->GetActors() : Empty;
	}

	auto DWorld::SetCurrentLevel(DLevel* Level, bool bDestroyPreviousOwnedLevel) -> bool
	{
		if (Operation != EOperation::Idle) return false;
		FOperationScope OperationScope(*this, EOperation::ChangingLevel);
		return SetCurrentLevelInternal(Level, bDestroyPreviousOwnedLevel);
	}

	auto DWorld::SetCurrentLevelInternal(DLevel* Level, bool bDestroyPreviousOwnedLevel) -> bool
	{
		require(!GIsGameThreadIdInitialized || IsInGameThread());
		if (Level && !Subsystems.IsInitialized()) return false;
		if (Level && bShutdownRequested) return false;
		if (Level == CurrentLevel.Get()) return true;
		if (PlayState != EWorldPlayState::Stopped) return false;
		if (Level && Level->IsPendingKill()) return false;
		if (Level && Level->GetWorld() && Level->GetWorld() != this) return false;
		if (Level && Cast<DWorld>(Level->GetOuter()) && Level->GetOuter() != this) return false;
		Timers.Reset();
		TStrongObjectPtr<DLevel> AttachmentGuard(Level);
		DLevel* Previous = CurrentLevel.Get();
		TStrongObjectPtr<DLevel> PreviousGuard(Previous);
		if (Previous)
		{
			for (const TObjectPtr<AActor>& Actor : Previous->GetActors())
			{
				if (auto* Controller = Cast<AController>(Actor.Get())) Controller->UnPossess();
			}
			std::vector<TObjectPtr<DActorComponent>> Components;
			for (const TObjectPtr<AActor>& Actor : Previous->GetActors())
			{
				if (!Actor) continue;
				for (const TObjectPtr<DActorComponent>& Component : Actor->GetComponents())
				{
					if (Component && Component->IsRegistered()) Components.push_back(Component);
				}
			}
			for (const TObjectPtr<DActorComponent>& Component : Components)
			{
				if (Component && Component->IsRegistered()) Component->UnregisterComponent();
			}
			Subsystems.LevelChanged(*Previous, false);
			Previous->TickRegistry.Reset();
			Previous->SetOwningWorld(nullptr);
		}
		CurrentLevel = Level;
		LevelResidency.reset();
		if (Level)
		{
			Level->SetOwningWorld(this);
			Subsystems.LevelChanged(*Level, true);
			const std::vector<TObjectPtr<AActor>> Actors = Level->GetActors();
			for (const TObjectPtr<AActor>& Actor : Actors)
			{
				if (CurrentLevel.Get() != Level || !CanDispatchSubsystems()) break;
				if (Actor && !Actor->IsPendingKill() && Actor->GetOuter() == Level
					&& !Actor->IsBeingDestroyed()) Level->ActivateActor(Actor.Get());
			}
			// Registration can enqueue an early capture before every provider exists.
			// Coalesce a final request after all actors and construction scripts settle.
			if (CurrentLevel.Get() == Level && CanDispatchSubsystems())
			{
				for (const auto& Actor : Level->GetActors())
				{
					if (!Actor || Actor->IsPendingKill() || Actor->IsBeingDestroyed()) continue;
					for (const auto& Component : Actor->GetComponentsSnapshot())
						if (auto* SkyLight = Cast<DSkyLightComponent>(Component.Get()); SkyLight && SkyLight->IsRegistered())
							SkyLight->Recapture();
				}
			}
		}
		if (bDestroyPreviousOwnedLevel && Previous && Previous != PersistentLevel.Get() && Previous->GetOuter() == this)
			MarkObjectHierarchyAsGarbage(Previous);
		return !bShutdownRequested;
	}

	auto DWorld::RequestLevelTransition(DLevel* Level, bool bDestroyPreviousOwnedLevel) -> bool
	{
		require(!GIsGameThreadIdInitialized || IsInGameThread());
		if (bShutdownRequested || !Subsystems.IsInitialized()) return false;
		if (Operation == EOperation::ChangingLevel && Level == CurrentLevel.Get()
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
		if (CurrentLevel)
		{
			for (const TObjectPtr<AActor>& Actor : CurrentLevel->GetActors())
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
		if (CurrentLevel)
		{
			const std::vector<TObjectPtr<AActor>> Actors = CurrentLevel->GetActors();
			for (const TObjectPtr<AActor>& Candidate : Actors)
				if (auto* PlayerController = Cast<APlayerController>(Candidate.Get()))
					PlayerController->HandleViewTargetDestroyed(Actor);
		}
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
