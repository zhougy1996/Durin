#include "Engine/Actor.h"
#include <exception>
#include "EditorSupportDelegates.h"
#include "Threading/RunnableThread.h"
#include "CoreGlobals.h"
#include "Logging/LogMacros.h"
#include "Misc/Time.h"

#include "Components/ActorComponent.h"
#include "Components/CameraComponent.h"
#include "Collision/CollisionTypes.h"
#include "Components/SceneComponent.h"
#include "Components/PrimitiveComponent.h"
#include "DObject/Archive.h"
#include "DObject/CookLifecycle.h"
#include "DObject/Class.h"
#include "Serialization/Archive.h"
#include "DObject/DObjectArray.h"
#include "DObject/ObjectLifecycle.h"
#include "DObject/Property.h"
#include "DObject/TransactionObjectReference.h"
#include "Engine/Level.h"
#include "Engine/World.h"
#include "Engine/TransactionAnnotations.h"
#include "ScopedSuspendRerunConstructionScripts.h"

namespace Durin
{
	AActor::AActor(const FObjectInitializer& ObjectInitializer)
		: Super(ObjectInitializer)
#if DURIN_WITH_EDITORONLY_DATA
		, ActorGuid(ObjectInitializer.Purpose == EObjectConstructionPurpose::RuntimeObject ? FGuid::NewGuid() : FGuid{})
#endif
	{
		PrimaryActorTick.SetTarget(this);
		InitializeDefaults();
	}

	auto AActor::GetLevel() const -> DLevel*
	{
		return Cast<DLevel>(GetOuter());
	}

	auto AActor::IsOverlappingActor(const AActor* OtherActor) const -> bool
	{
		if (!OtherActor) return false;
		for (const auto& Owned : OwnedComponents)
		{
			const auto* Primitive = Cast<DPrimitiveComponent>(Owned.Get());
			if (!Primitive) continue;
			for (const auto& Peer : Primitive->GetOverlappingComponents())
			{
				const auto* Other = Peer.ResolveObjectPtr();
				if (Other && Other->GetOwner() == OtherActor) return true;
			}
		}
		return false;
	}

	auto AActor::Modify(bool bAlwaysMarkDirty) -> bool
	{
		const bool bRecordedActor = Super::Modify(bAlwaysMarkDirty);
		if (RootComponent && RootComponent->GetCreationMethod() != EComponentCreationMethod::Generated)
			return RootComponent->Modify(bAlwaysMarkDirty) || bRecordedActor;
		return bRecordedActor;
	}
	auto AActor::FindGeneratedComponent(const FActorGeneratedComponentKey& Key) const -> DActorComponent*
	{
		const auto Entry = std::ranges::find(GeneratedComponents, Key, &FGeneratedComponentRecord::Key);
		return Entry == GeneratedComponents.end() ? nullptr : Entry->Component.Get();
	}
	auto AActor::GetGeneratedComponentKey(const DActorComponent* Component, FActorGeneratedComponentKey& Key) const -> bool
	{
		const auto Entry = std::ranges::find_if(GeneratedComponents, [Component](const auto& Value) { return Value.Component.Get() == Component; });
		if (Entry == GeneratedComponents.end()) return false;
		Key = Entry->Key; return true;
	}
	auto AActor::FindOrCreateTransactionAnnotation() const -> std::shared_ptr<ITransactionObjectAnnotation>
	{
		if (IsTemplateObject()) return nullptr;
		return FActorTransactionAnnotation::CreateIfRequired(*this);
	}
	auto AActor::PreEditUndo() -> void
	{
		Super::PreEditUndo();
		if (IsTemplateObject()) return;
		if (auto* Level = GetLevel()) Level->InvalidateActorLabels();
		if (!EditConstructionSuspension) EditConstructionSuspension = std::make_unique<FScopedSuspendRerunConstructionScripts>(*this, false);
	}
	auto AActor::PostEditUndo() -> void { CompleteTransactionRestore(nullptr); }
	auto AActor::PostEditUndo(std::shared_ptr<ITransactionObjectAnnotation> Annotation) -> void
	{
		auto State = std::dynamic_pointer_cast<FActorTransactionAnnotation>(Annotation);
		if (Annotation && !State)
		{
			EditConstructionSuspension.reset();
			throw std::runtime_error("Actor transaction annotation is incompatible.");
		}
		CompleteTransactionRestore(State.get());
	}
	auto AActor::CompleteTransactionRestore(const FActorTransactionAnnotation* Annotation) -> void
	{
		if (IsTemplateObject()) { Super::PostEditUndo(); return; }
		if (GIsGameThreadIdInitialized) CheckGameThread();
		struct FCompletionScope
		{
			AActor& Actor;
			~FCompletionScope() { Actor.EditConstructionSuspension.reset(); }
		} Scope{*this};
		FScopedSuspendRerunConstructionScripts CompletionSuspension(*this, false);
		auto* Level = Cast<DLevel>(GetOuter());
		for (const auto& Component : InstanceComponents)
			if (!IsValid(Component.Get()) || Component->GetOwner() != this || Component->GetCreationMethod() != EComponentCreationMethod::Instance)
				throw std::runtime_error("Actor authored component membership cannot be restored.");
		for (const auto& Component : GetComponentsSnapshot())
		{
			if (!Component || Component->GetCreationMethod() != EComponentCreationMethod::Instance
				|| std::ranges::contains(InstanceComponents, Component)) continue;
			Component->DeactivateForRemoval();
			Component->SetOwnedByActor(false);
		}
		ResetOwnedComponents();
		if (Level && (Level->GetWorld() || Level->PreUndoActors) && !Level->ContainsActor(this))
		{
			// Do not resurrect this actor. Keep the vacant slot so the level
			// can distinguish a membership removal from a folder-only restore.
			if (Level->PreUndoActors) std::ranges::replace(*Level->PreUndoActors, FObjectKey(this), FObjectKey{});
			UnregisterAllComponents();
			// Structural absence owns activation. Retain identity and authored data
			// without reconstructing or registering an Actor outside the Level.
			Super::PostEditUndo();
			return;
		}
		if (!RerunConstructionScriptsImpl(Annotation)) throw std::runtime_error(NativeConstructionError.empty()
			? "Actor transaction reconstruction failed." : NativeConstructionError);
		if (Level) IncrementalRegisterComponents(0);
		if (RootComponent) RootComponent->UpdateComponentToWorld();
		NotifyComponentsVisibilityChanged();
		// Keep reconstruction suppressed while the default completion publishes its
		// full-object notification. Derived components have already settled.
		Super::PostEditUndo();
	}

	auto AActor::GetActorLabel() const -> std::string
	{
		return ActorLabel.empty() ? GetName() : ActorLabel;
	}

	auto AActor::SetActorLabel(const std::string& Label) -> bool
	{
		if (IsTemplateObject() || Label.find('\0') != std::string::npos) return false;
		const auto* Class = GetClass();
		const std::string Resolved = Label.empty()
			? (Class->GetDefaultObjectName().empty() ? Class->GetName() : Class->GetDefaultObjectName()) : Label;
		if (ActorLabel == Resolved) return true;
		(void)Modify();
		ActorLabel = Resolved;
		PostEditChangeProperty({.MemberProperty = GetClass()->FindPropertyByName("ActorLabel"),
			.LeafProperty = GetClass()->FindPropertyByName("ActorLabel")});
		return true;
	}

	auto AActor::SetInitialActorLabel(const std::string& Label) -> bool
	{
		if (IsTemplateObject() || Label.find('\0') != std::string::npos) return false;
		if (auto* Level = Cast<DLevel>(GetOuter()); Level && Level->ContainsActor(this)) return false;
		const auto* Class = GetClass();
		ActorLabel = Label.empty()
			? (Class->GetDefaultObjectName().empty() ? Class->GetName() : Class->GetDefaultObjectName()) : Label;
		return true;
	}

	AActor::~AActor()
	{
		UnregisterTickFunction();
		GeneratedComponents.clear();
		InstanceComponents.clear();
		RootComponent = nullptr;
		OwnedComponents.clear();
	}

	auto AActor::AddOwnedComponent(DActorComponent* Component) -> void
	{
		if (!Component || Component->GetOwner() != this || OwnsComponent(Component)) return;
		OwnedComponents.emplace_back(Component);
		++ComponentRevision;
		Component->SetOwnedByActor(true);
	}

	auto AActor::RemoveOwnedComponent(DActorComponent* Component) -> void
	{
		auto It = std::find_if(
			OwnedComponents.begin(),
			OwnedComponents.end(),
			[Component](const TObjectPtr<DActorComponent>& Entry) {
				return Entry.Get() == Component;
			}
		);
		if (It != OwnedComponents.end())
		{
			OwnedComponents.erase(It);
			++ComponentRevision;
		}
		RemoveInstanceComponent(Component);
		auto GeneratedIt = std::find_if(GeneratedComponents.begin(), GeneratedComponents.end(),
			[Component](const FGeneratedComponentRecord& Entry) { return Entry.Component.Get() == Component; });
		if (GeneratedIt != GeneratedComponents.end())
		{
			GeneratedComponents.erase(GeneratedIt);
		}
		if (Component) Component->SetOwnedByActor(false);
		ValidateComponentOwnership();
	}

	auto AActor::RemoveInstanceComponent(DActorComponent* Component) -> void
	{
		auto It = std::find_if(
			InstanceComponents.begin(),
			InstanceComponents.end(),
			[Component](const TObjectPtr<DActorComponent>& Entry) {
				return Entry.Get() == Component;
			}
		);
		if (It != InstanceComponents.end())
		{
			InstanceComponents.erase(It);
		}
	}

	auto AActor::SetRootComponent(DSceneComponent* InRootComponent) -> bool
	{
		if (InRootComponent && InRootComponent->GetOwner() != this)
		{
			return false;
		}
#if DURIN_WITH_EDITOR
		AActor* PreviousParentActor = GetAttachParentActor();
#endif
		RootComponent = InRootComponent;
#if DURIN_WITH_EDITOR
		if (PreviousParentActor != GetAttachParentActor())
		{
			if (auto* Level = Cast<DLevel>(GetOuter())) FEditorSupportDelegates::ActorHierarchyChanged.Broadcast(*Level, FActorHierarchyChange{EActorHierarchyChange::Moved, this});
		}
#endif
		return true;
	}

	auto AActor::AddInstanceComponent(DClass* ComponentClass, FName InName) -> DActorComponent*
	{
		if (!CanConstructObjectOfClass(ComponentClass, DActorComponent::StaticClass())) return nullptr;
		const FName RequestedName = InName.IsNone() ? FName(ComponentClass->GetDefaultObjectName()) : InName;
		const FName UniqueName = MakeUniqueComponentName(RequestedName);
		DActorComponent* Component = NewObject<DActorComponent>(ComponentClass, this, UniqueName);
		if (!Component) return nullptr;
		Component->SetCreationMethod(EComponentCreationMethod::Instance);
		AddOwnedComponent(Component);
		InstanceComponents.emplace_back(Component);
		Component->OnComponentCreated();
		if (auto* SceneComponent = Cast<DSceneComponent>(Component))
		{
			if (RootComponent) SceneComponent->AttachToComponent(RootComponent.Get(), EAttachmentTransformRule::KeepWorld);
			else SetRootComponent(SceneComponent);
		}
		Component->RegisterComponent();
		if (PlayState == EActorPlayState::BeginningPlay || PlayState == EActorPlayState::Playing)
		{
			Component->DispatchBeginPlay();
		}
		ValidateComponentOwnership();
		MarkPackageDirty();
		return Component;
	}

	auto AActor::RenameComponent(DActorComponent* Component, FName RequestedName) -> bool
	{
		if (!Component || RequestedName.IsNone() || Component->GetCreationMethod() == EComponentCreationMethod::Generated
			|| !OwnsComponent(Component)) return false;
		Component->Rename(MakeUniqueComponentName(RequestedName, Component));
		MarkPackageDirty();
		return true;
	}

	auto AActor::MakeUniqueComponentName(FName RequestedName, const DActorComponent* IgnoredComponent) const -> FName
	{
		const std::string BaseName = RequestedName.ToString();
		FName UniqueName = RequestedName;
		for (uint32 Suffix = 2; !GDObjectArray.IsObjectNameAvailable(this, UniqueName, IgnoredComponent); ++Suffix)
		{
			UniqueName = FName(std::format("{}_{}", BaseName, Suffix));
		}
		return UniqueName;
	}

	auto AActor::DestroyInstanceComponent(DActorComponent* Component) -> bool
	{
		if (!IsInstanceComponent(Component)) return false;
		Component->DestroyComponent();
		MarkPackageDirty();
		return true;
	}

	auto AActor::SetInstanceComponentPresence(DActorComponent* Component, bool bPresent, bool bRegister, size_t InstanceIndex) -> bool
	{
		if (!IsValid(Component) || Component->GetOwner() != this || IsBeingDestroyed()
			|| Component->IsBeingDestroyed() || HasBegunPlay() || Component->HasBegunPlay()
			|| Component->HasAnyObjectFlags(EObjectFlags::ClassDefaultObject | EObjectFlags::DefaultSubobject)
			|| Component->GetCreationMethod() == EComponentCreationMethod::Generated) return false;
		if (bPresent)
		{
			if (OwnsComponent(Component) || IsInstanceComponent(Component)) return false;
			for (const auto& Existing : OwnedComponents)
				if (Existing && Existing->GetFName() == Component->GetFName()) return false;
			Component->SetCreationMethod(EComponentCreationMethod::Instance);
			DActorComponent* Next = InstanceIndex < InstanceComponents.size() ? InstanceComponents[InstanceIndex].Get() : nullptr;
			AddOwnedComponent(Component);
			InstanceComponents.emplace_back(Component);
			if (Next && Next != Component)
			{
				for (auto* Components : {&OwnedComponents, &InstanceComponents})
				{
					auto It = std::ranges::find_if(*Components, [Next](const auto& Entry) { return Entry.Get() == Next; });
					if (It != Components->end()) std::rotate(It, std::prev(Components->end()), Components->end());
				}
			}
			Component->OnComponentCreated();
			if (bRegister) Component->RegisterComponent();
		}
		else
		{
			if (!OwnsComponent(Component) || !IsInstanceComponent(Component)) return false;
			if (auto* SceneComponent = Cast<DSceneComponent>(Component))
			{
				const auto Children = SceneComponent->GetAttachChildren();
				for (const auto& Child : Children)
					if (Child && Child->GetAttachParent() == SceneComponent)
						Child->DetachFromComponent(EDetachmentTransformRule::KeepWorld);
				if (SceneComponent->GetAttachParent()) SceneComponent->DetachFromComponent(EDetachmentTransformRule::KeepRelative);
				if (RootComponent == SceneComponent) SetRootComponent(nullptr);
			}
			Component->DeactivateForRemoval();
			RemoveOwnedComponent(Component);
		}
		ValidateComponentOwnership();
		MarkPackageDirty();
		return true;
	}

	auto AActor::IsInstanceComponent(const DActorComponent* Component) const -> bool
	{
		return Component && std::ranges::any_of(InstanceComponents, [Component](const TObjectPtr<DActorComponent>& Entry) { return Entry.Get() == Component; });
	}

	auto AActor::OwnsComponent(const DActorComponent* Component) const -> bool
	{
		return Component && std::ranges::any_of(OwnedComponents, [Component](const TObjectPtr<DActorComponent>& Entry) { return Entry.Get() == Component; });
	}

	auto AActor::GetComponentsSnapshot() const -> std::vector<TObjectPtr<DActorComponent>>
	{
		return OwnedComponents;
	}

	auto AActor::GetActorEyesViewPoint(FVector3& Location, FQuat& Rotation) const -> void
	{
		const auto Transform = GetActorTransform();
		Location = Transform.Translation;
		Rotation = Transform.Rotation;
	}

	auto AActor::CalcCamera() const -> FMinimalViewInfo
	{
		for (const auto& Component : GetComponents())
			if (auto* Camera = Cast<DCameraComponent>(Component.Get()); Camera && Camera->bActive
				&& !Camera->IsBeingDestroyed() && !Camera->IsPendingKill())
				return Camera->GetCameraView();

		FMinimalViewInfo View;
		GetActorEyesViewPoint(View.Location, View.Rotation);
		return View;
	}

	auto AActor::SetIsSpatiallyLoaded(bool bSpatial) -> void
	{
		if (bIsSpatiallyLoaded == bSpatial) return;
		Modify();
		bIsSpatiallyLoaded = bSpatial;
		MarkPackageDirty();
	}

	auto AActor::GetStreamingBounds(const ITargetPlatform* Target) const -> FBox
	{
		FBox Primitives, Others;
		for (const auto& Owned : GetComponents())
		{
			const auto* Scene = Cast<DSceneComponent>(Owned.Get());
			if (!Scene || Scene->IsBeingDestroyed() || Scene->IsPendingKill()
				|| !IsObjectIncludedForCook(Scene, Target, this)) continue;
			auto& Bounds = Cast<DPrimitiveComponent>(Scene) ? Primitives : Others;
			Bounds.AddBox(Scene->GetStreamingBounds());
		}
		if (Primitives.bIsValid) return Primitives;
		if (Others.bIsValid) return Others;
		const auto Location = GetActorTransform().Translation;
		return {Location, Location};
	}

	auto AActor::GetActorTransform() const -> FTransform
	{
		return RootComponent ? RootComponent->GetWorldTransform() : FTransform();
	}

	auto AActor::SetActorTransform(const FTransform& InTransform) -> bool
	{
		if (!RootComponent)
		{
			return false;
		}
		RootComponent->SetWorldTransform(InTransform);
		return true;
	}

	auto AActor::SetActorLocation(const FVector3& InLocation, bool bSweep, FHitResult* OutHit) -> bool
	{
		if (RootComponent)
			return RootComponent->MoveComponent(InLocation - RootComponent->GetWorldLocation(),
				RootComponent->GetWorldRotation(), bSweep, OutHit);
		if (OutHit) OutHit->Reset();
		return false;
	}

	auto AActor::AddActorWorldOffset(const FVector3& Delta, bool bSweep, FHitResult* OutHit) -> void
	{
		if (RootComponent) RootComponent->AddWorldOffset(Delta, bSweep, OutHit);
		else if (OutHit) OutHit->Reset();
	}

	auto AActor::SetHidden(bool bInHidden) -> void
	{
		bHidden = bInHidden;
	}

	auto AActor::SetActorHiddenInGame(bool bNewHidden) -> void
	{
		if (bHidden == bNewHidden) return;
		SetHidden(bNewHidden);
		NotifyComponentsVisibilityChanged();
		MarkPackageDirty();
	}

	auto AActor::NotifyComponentsVisibilityChanged() -> void
	{
#if DURIN_WITH_EDITOR
		if (auto* Level = GetLevel()) FEditorSupportDelegates::InvalidateHitProxies.Broadcast(*Level);
#endif
		const std::vector<TObjectPtr<DActorComponent>> Components = GetComponentsSnapshot();
		for (const TObjectPtr<DActorComponent>& Component : Components)
		{
			if (Component
				&& !Component->IsPendingKill()
				&& Component->GetOwner() == this
				&& Component->IsOwnedByActor())
			{
				Component->OnOwnerVisibilityChanged();
			}
		}
	}

	auto AActor::AttachToActor(AActor* ParentActor, EAttachmentTransformRule Rule) -> bool
	{
		if (!ParentActor || ParentActor == this || !RootComponent || !ParentActor->GetRootComponent())
		{
			return false;
		}
		return RootComponent->AttachToComponent(ParentActor->GetRootComponent(), Rule);
	}

	auto AActor::DetachFromActor(EDetachmentTransformRule Rule) -> bool
	{
		return RootComponent && RootComponent->DetachFromComponent(Rule);
	}

	auto AActor::GetAttachParentActor() const -> AActor*
	{
		if (!RootComponent)
		{
			return nullptr;
		}
		DSceneComponent* ParentComponent = RootComponent->GetAttachParent();
		AActor* ParentActor = ParentComponent ? ParentComponent->GetOwner() : nullptr;
		return ParentActor != this ? ParentActor : nullptr;
	}

	auto AActor::DispatchBeginPlay() -> void
	{
		if (PlayState != EActorPlayState::NotBegun
			|| DestructionState != EActorDestructionState::Alive
			|| IsPendingKill())
		{
			return;
		}

		PlayState = EActorPlayState::BeginningPlay;
		try { BeginPlay(); }
		catch (...)
		{
			// The callback stack has unwound. Rollback may now route EndPlay.
			PlayState = EActorPlayState::Playing;
			throw;
		}
		if (PlayState == EActorPlayState::BeginningPlay)
		{
			PlayState = EActorPlayState::Playing;
			PrimaryActorTick.NotifyEligibilityChanged();
		}

		if (PendingEndPlayReason) RouteEndPlay(*PendingEndPlayReason);

		if (DestructionState == EActorDestructionState::Requested)
		{
			if (DLevel* Level = Cast<DLevel>(GetOuter())) Level->DestroyActor(this);
		}
		if (bNativeConstructionRequested && !bNativeConstructionRunning && !bExecutingConstruction && !IsBeingDestroyed())
			RerunConstructionScripts();
	}

	namespace
	{
		void EndPlayComponents(AActor& Actor, EEndPlayReason Reason, std::exception_ptr& FirstError)
		{
			for (const auto& Component : Actor.GetComponentsSnapshot())
			{
				if (!Component || Component->GetOwner() != &Actor || !Component->IsOwnedByActor()
					|| Component->IsBeingDestroyed() || !Component->HasBegunPlay()) continue;
				try { Component->RouteEndPlay(Reason); }
				catch (...) { if (!FirstError) FirstError = std::current_exception(); }
			}
		}
	}

	auto AActor::RouteEndPlay(EEndPlayReason Reason) -> void
	{
		if (PlayState == EActorPlayState::NotBegun || PlayState == EActorPlayState::EndingPlay) return;
		if (PlayState == EActorPlayState::BeginningPlay)
		{
			if (!PendingEndPlayReason) PendingEndPlayReason = Reason;
			return;
		}

		Reason = PendingEndPlayReason.value_or(Reason);
		PendingEndPlayReason.reset();
		PrimaryActorTick.CancelPendingTick();
		PlayState = EActorPlayState::EndingPlay;
		std::exception_ptr Failure;
		try { EndPlay(Reason); }
		catch (...)
		{
			// A derived callback may fail before Super. Completed components are skipped.
			Failure = std::current_exception();
			EndPlayComponents(*this, Reason, Failure);
		}
		PlayState = EActorPlayState::NotBegun;

		if (DestructionState == EActorDestructionState::Requested)
		{
			if (DLevel* Level = Cast<DLevel>(GetOuter())) Level->DestroyActor(this);
		}
		if (Failure) std::rethrow_exception(Failure);
		if (bNativeConstructionRequested && !bNativeConstructionRunning && !bExecutingConstruction && !IsBeingDestroyed())
			RerunConstructionScripts();
	}

	auto AActor::BeginPlay() -> void
	{
		const std::vector<TObjectPtr<DActorComponent>> Components = GetComponentsSnapshot();
		for (const TObjectPtr<DActorComponent>& Component : Components)
		{
			if (Component
				&& !Component->IsPendingKill()
				&& Component->GetOwner() == this
				&& Component->IsOwnedByActor()
				&& Component->IsRegistered()
				&& !Component->IsBeingDestroyed()
				&& !Component->HasBegunPlay())
			{
				Component->DispatchBeginPlay();
			}
		}
	}

	auto AActor::Tick(float DeltaSeconds) -> void
	{
		(void)DeltaSeconds;
	}

	auto AActor::EndPlay(EEndPlayReason Reason) -> void
	{
		std::exception_ptr Failure;
		EndPlayComponents(*this, Reason, Failure);
		if (Failure) std::rethrow_exception(Failure);
	}

	auto AActor::OnActorDestroyed() -> void
	{
	}

	auto AActor::RerunConstructionScripts() -> bool
	{
		if (ConstructionSuspensionDepth > 0) { bNativeConstructionRequested = true; return true; }
		return RerunConstructionScriptsImpl(nullptr);
	}

	auto AActor::RerunConstructionScriptsImpl(const FActorTransactionAnnotation* Annotation) -> bool
	{
		if (IsBeingDestroyed() || IsPendingKill()) return false;
		if (GIsGameThreadIdInitialized) CheckGameThread();
		if (bNativeConstructionRunning || bExecutingConstruction
			|| PlayState == EActorPlayState::BeginningPlay || PlayState == EActorPlayState::EndingPlay)
		{
			bNativeConstructionRequested = true;
			return true;
		}
		bNativeConstructionRunning = true;
		struct FConstructionScope
		{
			AActor& Actor;
			~FConstructionScope() { Actor.bNativeConstructionRunning = false; Actor.bNativeConstructionRequested = false; }
		} ConstructionScope{*this};
		bool bSucceeded = true;
		bool bStartedReconstruction = false;
		try
		{
			for (uint32 Pass = 0; Pass < 2; ++Pass)
			{
				bNativeConstructionRequested = false;
				FComponentInstanceDataCache CapturedData;
				FActorRootComponentReconstructionData CapturedRoot;
				if (!Annotation)
				{
					CapturedData = FComponentInstanceDataCache(*this);
					CapturedRoot = FActorRootComponentReconstructionData(*this);
				}
				const auto& ApplyData = Annotation ? Annotation->GetComponentInstanceDataCache() : CapturedData;
				const auto& ApplyRoot = Annotation ? Annotation->GetRootReconstructionData() : CapturedRoot;
				if (auto Valid = ApplyData.Validate(this); !Valid) { NativeConstructionError = Valid.error(); bSucceeded = false; break; }
				if (auto Valid = ApplyRoot.Validate(this); !Valid) { NativeConstructionError = Valid.error(); bSucceeded = false; break; }
				const FTransform Transform = GetActorTransform();
				bStartedReconstruction = true;
				DestroyConstructedComponents();
				++NativeConstructionGeneration;
				if (!ExecuteConstruction(Transform, ApplyData))
				{ bSucceeded = false; break; }
				if (auto Applied = ApplyRoot.ApplyToActor(*this, Annotation != nullptr); !Applied)
				{ NativeConstructionError = Applied.error(); bSucceeded = false; break; }
				NativeConstructionError.clear();
				if (!bNativeConstructionRequested) break;
			}
		}
		catch (const std::exception& Failure) { NativeConstructionError = Failure.what(); bSucceeded = false; }
		catch (...) { NativeConstructionError = "Native component instance capture or construction threw."; bSucceeded = false; }
		if (!bSucceeded && bStartedReconstruction)
		{
			try { DestroyConstructedComponents(); }
			catch (...) { NativeConstructionError += " Component cleanup also failed; recovery is required."; }
		}
		bNativeConstructionRequested = false;
		bNativeConstructionRunning = false;
		return bSucceeded;
	}

	auto AActor::CanEditChange(const FProperty* Property) const -> bool
	{
		static const FName PrimaryTickName("PrimaryActorTick");
		return Super::CanEditChange(Property) && (Property->NamePrivate != PrimaryTickName || IsTemplateObject());
	}

	auto AActor::PostEditChangeProperty(const FPropertyChangedEvent& Event) -> void
	{
		const bool bLabel = Event.MemberProperty && Event.MemberProperty->NamePrivate == FName("ActorLabel");
		if (!Event.MemberProperty || bLabel)
			if (auto* Level = GetLevel()) Level->InvalidateActorLabels();
		Super::PostEditChangeProperty(Event);
		if (IsTemplateObject()) return;
#if DURIN_WITH_EDITOR
		if (!Event.MemberProperty || bLabel)
			if (auto* Level = Cast<DLevel>(GetOuter()); Level && Level->ContainsActor(this)) FEditorSupportDelegates::ActorHierarchyChanged.Broadcast(*Level, FActorHierarchyChange{EActorHierarchyChange::Updated, this});
#endif
		if (bLabel) return;
		RerunConstructionScripts();
		// PostEditUndo dispatches a full-object edit after all transaction fields settle.
		// Direct property edits also bypass SetActorHiddenInGame and need synchronization.
		if (!Event.MemberProperty || (Event.MemberProperty->NamePrivate == FName("bHidden")
			&& Event.Origin == EPropertyChangeOrigin::Edit))
			NotifyComponentsVisibilityChanged();
	}

	auto AActor::Serialize(FStructuredArchive::FRecord& Record) -> void
	{
		auto& Ar = Record.GetArchive();
		if (Ar.GetPurpose() == EArchivePurpose::Duplicate && Ar.GetDuplicateMode() == EDuplicateMode::PIE)
		{
			// Visit even unreferenced components for PIE. PostLoad rebuilds live ownership.
			std::vector<DObject*> Components;
			if (Ar.IsSaving())
			{
				Components.reserve(OwnedComponents.size());
				for (const auto& Component : OwnedComponents)
					if (Component && !Component->HasAnyObjectFlags(EObjectFlags::Transient))
						Components.push_back(Component.Get());
			}
			uint64 Count = Components.size();
			using Type = FArchiveLogicalTypeDescriptor;
			SerializeArrayField(Record, {StaticClass()->GetQualifiedName(), "OwnedComponents", Type::Array(Type::Object())},
				Count, Ar.GetRemainingPayloadBytes(), [&](auto& Item, uint64 Index) {
					DObject* Component = Ar.IsSaving() ? Components[Index] : nullptr;
					Item << Component;
				});
		}
		Super::Serialize(Record);
		if (Ar.IsLoading() && Ar.GetPurpose() == EArchivePurpose::Duplicate)
		{
			PendingDuplicateMode = Ar.GetDuplicateMode();
#if DURIN_WITH_EDITORONLY_DATA
			if (Ar.GetDuplicateMode() == EDuplicateMode::Normal && !IsTemplateObject()) ActorGuid = FGuid::NewGuid();
#endif
		}
	}

	auto AActor::PostLoad() -> void
	{
		std::string Error;
		Super::PostLoad();
		if (ActorLabel.empty()) ActorLabel = GetName();
		ResetOwnedComponents();
		if (std::exchange(PendingDuplicateMode, std::nullopt) == EDuplicateMode::PIE && !RequiresConstructionOnPIEDuplicate()
			&& std::ranges::none_of(OwnedComponents, [](const auto& Component) {
				return Component->GetCreationMethod() == EComponentCreationMethod::Generated;
			})) return;
		if (RerunConstructionScripts()) return;
		Error = NativeConstructionError.empty()
			? "Actor native reconstruction failed after load or duplication."
			: NativeConstructionError;
		DURIN_ERROR("PostLoad '{}': {}", GetObjectPath(), Error);
	}

	auto AActor::BeginDestroy() -> void
	{
		UnregisterTickFunction();
		RouteEndPlay(EEndPlayReason::Destroyed);
		Super::BeginDestroy();
	}

	auto AActor::IncrementalRegisterComponents(uint32 NumComponentsToRegister, double Deadline) -> bool
	{
		auto* Level = GetLevel();
		if (!IsValid(this) || IsBeingDestroyed() || !Level || !Level->GetWorld() || !Level->ContainsActor(this)) return true;
		RegisterTickFunction(Level);
		if (RootComponent && !RootComponent->IsRegistered()) RootComponent->RegisterComponent();
		uint32 Registered = 0;
		for (const auto& Entry : GetComponentsSnapshot())
		{
			if (!IsValid(this) || !Level->GetWorld() || Level->GetWorld()->IsShutdownRequested() || !Level->ContainsActor(this)) return true;
			auto* Component = Entry.Get();
			if (!IsValid(Component) || Component->GetOwner() != this || !Component->IsOwnedByActor()
				|| Component->IsBeingDestroyed() || Component->IsRegistered()) continue;
			if (NumComponentsToRegister && Registered == NumComponentsToRegister)
			{
				if (FTime::Seconds() >= Deadline) return false;
				Registered = 0;
			}
			Component->RegisterComponent();
			++Registered;
		}
		return true;
	}

	auto AActor::RegisterTickFunction(DLevel* Level) -> void
	{
		PrimaryActorTick.RegisterTickFunction(Level);
	}

	auto AActor::UnregisterAllComponents() -> void
	{
		UnregisterTickFunction();
		// The final pass after streaming EndPlay normally has nothing left to snapshot.
		if (std::ranges::none_of(OwnedComponents, [](const auto& Entry) { return Entry && Entry->IsRegistered(); })) return;
		std::exception_ptr FirstError;
		for (const auto& Component : GetComponentsSnapshot())
		{
			if (!Component || !Component->IsRegistered() || Component->GetOwner() != this || !Component->IsOwnedByActor()) continue;
			try { Component->UnregisterComponent(); }
			catch (...) { if (!FirstError) FirstError = std::current_exception(); }
		}
		if (FirstError) std::rethrow_exception(FirstError);
	}

	auto AActor::UnregisterTickFunction() -> void
	{
		PrimaryActorTick.UnregisterTickFunction();
	}

	auto AActor::InitializeDefaults() -> void
	{
	}

	auto AActor::ResetOwnedComponents() -> void
	{
		// Outer is the ownership source; InstanceComponents alone records authored
		// instance membership. Preserve existing iteration order where possible.
		auto IsOwned = [&](const DActorComponent* Component) {
			return IsValid(Component) && !Component->IsBeingDestroyed() && Component->GetOwner() == this
				&& (Component->GetCreationMethod() != EComponentCreationMethod::Instance || IsInstanceComponent(Component));
		};
		const auto Previous = std::exchange(OwnedComponents, {});
		++ComponentRevision;
		for (const auto& Component : Previous)
		{
			if (Component) Component->SetOwnedByActor(false);
			if (IsOwned(Component.Get())) AddOwnedComponent(Component.Get());
		}
		for (auto* Object : GDObjectArray.GetObjectsWithOuter(this, EObjectQueryScope::LiveOnly))
			if (auto* Component = Cast<DActorComponent>(Object); IsOwned(Component)) AddOwnedComponent(Component);
		for (const auto& Component : InstanceComponents)
			if (IsOwned(Component.Get())) AddOwnedComponent(Component.Get());
		// Graph allocation order is not serialized membership order. Keep native
		// and generated slots stable while restoring the authored instance order.
		auto Instance = InstanceComponents.begin();
		for (auto& Component : OwnedComponents)
			if (Component->GetCreationMethod() == EComponentCreationMethod::Instance)
			{
				check(Instance != InstanceComponents.end());
				Component = *Instance++;
			}
		check(Instance == InstanceComponents.end());
		ValidateComponentOwnership();
	}

	auto AActor::ValidateComponentOwnership() const -> void
	{
#if DO_CHECK
		std::unordered_set<const DActorComponent*> Seen;
		for (const TObjectPtr<DActorComponent>& Component : OwnedComponents)
		{
			check(Component && Component->GetOwner() == this && Component->IsOwnedByActor());
			check(Seen.insert(Component.Get()).second);
		}
		for (const TObjectPtr<DActorComponent>& Component : InstanceComponents)
		{
			check(Component && Seen.contains(Component.Get()));
			check(Component->GetCreationMethod() == EComponentCreationMethod::Instance);
		}
		for (const FGeneratedComponentRecord& Entry : GeneratedComponents)
		{
			check(Entry.Component && Seen.contains(Entry.Component.Get()));
			check(Entry.Component->GetCreationMethod() == EComponentCreationMethod::Generated);

		}
#endif
	}
} // namespace Durin
