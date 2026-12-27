#include "Components/ActorComponent.h"
#include <exception>
#include "Threading/RunnableThread.h"
#include "CoreGlobals.h"
#include "EditorSupportDelegates.h"

#include "DObject/ObjectLifecycle.h"
#include "ComponentReregisterContext.h"
#include "Engine/Actor.h"
#include "Engine/Level.h"
#include "Engine/ComponentInstanceDataCache.h"
#include "Components/SceneComponent.h"

namespace Durin
{
	DActorComponent::DActorComponent(const FObjectInitializer& ObjectInitializer)
		: DObject(ObjectInitializer)
	{
		OwnerActorPrivate = Cast<AActor>(ObjectInitializer.Outer);
		PrimaryComponentTick.SetTarget(this);
	}
	auto DActorComponent::PostInitProperties() -> void
	{
		Super::PostInitProperties();
		// A transient duplicate is staged until its caller accepts the complete graph.
		// Publishing here would leave failed copies in the live Actor's component list.
		if (GetConstructionPurpose() == EObjectConstructionPurpose::Duplication && HasAnyObjectFlags(EObjectFlags::Transient)) return;
		if (OwnerActorPrivate && CreationMethod != EComponentCreationMethod::Instance)
			OwnerActorPrivate->AddOwnedComponent(this);
	}
	auto DActorComponent::GetComponentInstanceData() const -> std::shared_ptr<FActorComponentInstanceData> { return {}; }

	auto DActorComponent::DeactivateForRemoval() -> void
	{
		if (GIsGameThreadIdInitialized) CheckGameThread();
		if (!IsValid(this) || IsBeingDestroyed() || IsBeginningPlay() || IsEndingPlay())
			throw std::runtime_error("Cannot remove a component during a lifecycle transition.");
		auto CheckLive = [this] {
			if (!IsValid(this) || IsBeingDestroyed())
				throw std::runtime_error("Component was retired by a removal callback.");
		};
		if (HasBegunPlay()) { RouteEndPlay(EEndPlayReason::RemovedFromWorld); CheckLive(); }
		if (bHasBeenInitialized) { UninitializeComponent(); CheckLive(); }
		UnregisterComponent();
		CheckLive();
		if (bHasBeenCreated) { OnComponentDestroyed(); CheckLive(); }
	}

	auto DActorComponent::ReregisterComponent() -> void
	{
		FComponentReregisterContext Context(this);
		if (auto Result = Context.ReRegister(); !Result) throw std::runtime_error(Result.error());
	}

	auto DActorComponent::RegisterComponent() -> void { RegisterComponentInternal(true); }

	auto DActorComponent::RegisterComponentInternal(bool bInitialize) -> void
	{
		if (GIsGameThreadIdInitialized) CheckGameThread();
		if (IsPendingKill())
		{
			DURIN_WARN(
				"Component registration rejected after object teardown began. (component: {})",
				GetObjectPath());
			return;
		}
		if (!bHasBeenCreated) OnComponentCreated();
		if (!IsValid(this) || IsBeingDestroyed()) return;
		ExecuteRegisterEvents();
		if (!IsValid(this) || IsBeingDestroyed()) return;
		if (bInitialize && !bHasBeenInitialized) InitializeComponent();
		if (bRegistered && !IsBeingDestroyed())
		{
			if (DLevel* Level = OwnerActorPrivate ? Cast<DLevel>(OwnerActorPrivate->GetOuter()) : nullptr;
				Level && Level->GetWorld())
			{
				PrimaryComponentTick.RegisterTickFunction(Level);
			}
		}
	}

	auto DActorComponent::UnregisterComponent() -> void
	{
		if (GIsGameThreadIdInitialized) CheckGameThread();
		PrimaryComponentTick.UnregisterTickFunction();
		ExecuteUnregisterEvents();
	}

	auto DActorComponent::SetCreationMethod(EComponentCreationMethod Method) -> void
	{
		if (std::exchange(CreationMethod, Method) != Method && bOwnedByActor)
			++GetOwner()->ComponentRevision;
	}

	auto DActorComponent::DestroyComponent() -> void
	{
		if (DestructionState == EComponentDestructionState::Destroying) return;
		PrimaryComponentTick.CancelPendingTick();
		// Deferred destruction changes visibility before removal from the owned list.
		if (bOwnedByActor) ++GetOwner()->ComponentRevision;
		if (PlayState == EComponentPlayState::BeginningPlay
			|| PlayState == EComponentPlayState::EndingPlay)
		{
			DestructionState = EComponentDestructionState::Requested;
			return;
		}

		DestructionState = EComponentDestructionState::Destroying;
		PrimaryComponentTick.UnregisterTickFunction();
		OnComponentPendingKill();

		if (AActor* Owner = GetOwner())
		{
			Owner->RemoveOwnedComponent(this);

			if (Owner->GetRootComponent() == this)
			{
				Owner->SetRootComponent(nullptr);
			}
		}

		MarkAsGarbage();
	}

	auto DActorComponent::BeginDestroy() -> void
	{
		PrimaryComponentTick.UnregisterTickFunction();
		DestructionState = EComponentDestructionState::Destroying;
		OnComponentPendingKill();
		Super::BeginDestroy();
	}

	auto DActorComponent::InitializeComponent() -> void
	{
		check(bRegistered);
		check(bHasBeenCreated);
		check(!bHasBeenInitialized);
		bHasBeenInitialized = true;
	}

	auto DActorComponent::UninitializeComponent()->void
	{
		check(bHasBeenInitialized);
		bHasBeenInitialized = false;
	}

	auto DActorComponent::OnRegister() -> void
	{
		bRegistered = true;
		InvalidateHitProxies();
	}

	auto DActorComponent::OnUnregister() -> void
	{
		check(bRegistered);
		bRegistered = false;
		InvalidateHitProxies();
	}

	auto DActorComponent::InvalidateHitProxies() const -> void
	{
#if DURIN_WITH_EDITOR
		if (auto* Level = GetOwner() ? GetOwner()->GetLevel() : nullptr)
			FEditorSupportDelegates::InvalidateHitProxies.Broadcast(*Level);
#endif
	}

	auto DActorComponent::OnComponentCreated() -> void
	{
		bHasBeenCreated = true;
	}

	auto DActorComponent::OnComponentDestroyed() -> void
	{
		bHasBeenCreated = false;
	}

	auto DActorComponent::OnComponentPendingKill() -> void
	{
		RouteEndPlay(EEndPlayReason::Destroyed);
		if (bHasBeenInitialized) UninitializeComponent();
		ExecuteUnregisterEvents();
		if (bHasBeenCreated)
		{
			OnComponentDestroyed();
			check(!bHasBeenCreated && "Failed to route OnComponentDestroyed()");
		}
	}

	auto DActorComponent::OnOwnerVisibilityChanged() -> void
	{
	}

	auto DActorComponent::DispatchBeginPlay() -> void
	{
		if (PlayState != EComponentPlayState::NotBegun
			|| DestructionState != EComponentDestructionState::Alive
			|| IsPendingKill()
			|| !bRegistered)
		{
			return;
		}

		PlayState = EComponentPlayState::BeginningPlay;
		try { BeginPlay(); }
		catch (...)
		{
			// The callback stack has unwound. Rollback may now route EndPlay.
			PlayState = EComponentPlayState::Playing;
			throw;
		}
		if (PlayState == EComponentPlayState::BeginningPlay)
		{
			PlayState = EComponentPlayState::Playing;
			PrimaryComponentTick.NotifyEligibilityChanged();
		}

		if (PendingEndPlayReason) RouteEndPlay(*PendingEndPlayReason);

		if (DestructionState == EComponentDestructionState::Requested) DestroyComponent();
	}

	auto DActorComponent::RouteEndPlay(EEndPlayReason Reason) -> void
	{
		if (PlayState == EComponentPlayState::NotBegun || PlayState == EComponentPlayState::EndingPlay) return;
		if (PlayState == EComponentPlayState::BeginningPlay)
		{
			if (!PendingEndPlayReason) PendingEndPlayReason = Reason;
			return;
		}

		Reason = PendingEndPlayReason.value_or(Reason);
		PendingEndPlayReason.reset();
		PrimaryComponentTick.CancelPendingTick();
		PlayState = EComponentPlayState::EndingPlay;
		std::exception_ptr Failure;
		try { EndPlay(Reason); }
		catch (...) { Failure = std::current_exception(); }
		PlayState = EComponentPlayState::NotBegun;
		if (DestructionState == EComponentDestructionState::Requested) DestroyComponent();
		if (Failure) std::rethrow_exception(Failure);
	}

	auto DActorComponent::BeginPlay() -> void
	{
		check(bRegistered);
	}

	auto DActorComponent::TickComponent(float DeltaSeconds) -> void
	{
		(void)DeltaSeconds;
	}

	auto DActorComponent::EndPlay(EEndPlayReason Reason) -> void
	{
	}

	auto DActorComponent::ExecuteRegisterEvents() -> void
	{
		if (!bRegistered)
		{
			OnRegister();
			if (!IsValid(this) || IsBeingDestroyed()) return;
			check(bRegistered && "Failed to route OnRegister()");
		}
	}

	auto DActorComponent::ExecuteUnregisterEvents() -> void
	{
		if (bRegistered)
		{
			OnUnregister();
			check(!bRegistered && "Failed to route OnUnregister()");
		}
	}
}
