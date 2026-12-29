#include "Asset/RegistryOperations.h"
#include "DObject/Archive.h"
#include "Engine/LevelPackageResolution.h"
#include "EditorSupportDelegates.h"
#include "Misc/UnifiedError.h"
#include "Asset/LoadErrors.h"
#include "Logging/LogMacros.h"
#include "Engine/Level.h"
#include <exception>
#include "Misc/ITransaction.h"

#include "AssetRegistry/Catalog.h"
#include "Components/ActorComponent.h"
#include "Components/PrimitiveComponent.h"
#include "Components/SceneComponent.h"
#include "DObject/Class.h"
#include "Serialization/Archive.h"
#include "DObject/DObjectArray.h"
#include "DObject/ObjectLifecycle.h"
#include "Engine/Actor.h"
#include "Engine/World.h"
#include "Engine/ActorSpawnGuard.h"
#include "Rendering/SceneInterface.h"

namespace Durin
{
	namespace
	{
#if DURIN_WITH_EDITORONLY_DATA
		auto MakeActorGuidFromPath(const AActor& Actor, uint32 Salt = 0) -> FGuid
		{
			const auto Hash = FXxHash128::HashBuffer(std::format("actor-guid/1/{}:{}", Salt, Actor.GetObjectPath()));
			return {uint32(Hash.HashHigh >> 32), uint32(Hash.HashHigh), uint32(Hash.HashLow >> 32), uint32(Hash.HashLow)};
		}
#endif

		auto MakeLevelPackageResolutionError(
			const FPackagePath& PackagePath,
			EAssetPathResolveState State) -> std::expected<void, Durin::UnifiedError::FError>
		{
			using enum EAssetPathResolveState;
			switch (State)
			{
			case ProjectionPending:
				return std::unexpected(Durin::UnifiedError::FError{Durin::AssetLoadErrors::ProjectionPending, std::format("Registry projection for the default-level package '{}' is pending synchronization.",
						PackagePath.ToString())});
			case NotFound:
				return std::unexpected(Durin::UnifiedError::FError{Durin::AssetLoadErrors::NotFound, std::format("The default-level package '{}' is not registered.",
						PackagePath.ToString())});
			case MissingRedirectTarget:
				return std::unexpected(Durin::UnifiedError::FError{Durin::AssetLoadErrors::MissingDependency, std::format("The default-level package '{}' redirects to a missing package.",
						PackagePath.ToString())});
			case UnknownTargetClass:
				return std::unexpected(Durin::UnifiedError::FError{Durin::AssetLoadErrors::UnknownClass, std::format("The default-level package '{}' has an unknown registered class.",
						PackagePath.ToString())});
			case RedirectTypeMismatch:
				return std::unexpected(Durin::UnifiedError::FError{Durin::AssetLoadErrors::TypeMismatch, std::format("The default-level package '{}' has an incompatible redirect target.",
						PackagePath.ToString())});
			case RedirectCycle:
			case RedirectDepthExceeded:
			case CorruptRedirector:
				return std::unexpected(Durin::UnifiedError::FError{Durin::PackageReadErrors::CorruptFile, std::format("The default-level package '{}' has an invalid redirect chain.",
						PackagePath.ToString())});
			case Resolved:
				break;
			}
			return std::unexpected(Durin::UnifiedError::FError{Durin::PackageReadErrors::CorruptFile, "The default-level package resolution returned an invalid result."});
		}
	}

	auto ResolveLevelPackage(
		const FPackagePath& PackagePath,
		FSoftObjectPath& OutLevelPath) -> std::expected<void, Durin::UnifiedError::FError>
	{
		if (!PackagePath.IsValid())
			return std::unexpected(Durin::UnifiedError::FError{Durin::AssetLoadErrors::InvalidPath, "The default level must be a valid package path."});

		const FPackagePathResolveResult Resolution = ResolvePackagePathForOperation(PackagePath);
		if (!Resolution)
			return MakeLevelPackageResolutionError(PackagePath, Resolution.State);
		if (!Resolution.FinalPackageData)
			return std::unexpected(Durin::UnifiedError::FError{Durin::PackageReadErrors::CorruptFile, "The resolved default-level package has no registry metadata."});

		return Private::ResolveLevelWorld(*Resolution.FinalPackageData, OutLevelPath);
	}


	DLevel::DLevel(const FObjectInitializer& ObjectInitializer)
		: Super(ObjectInitializer), TickRegistry(this)
	{
	}

	DLevel::~DLevel()
	{
		TickRegistry.Reset();
	}

	auto DLevel::SpawnActor(DClass* ActorClass, FName InName, ESpawnActorNameMode NameMode) -> AActor*
	{
		if (OwningWorld)
			return OwningWorld->SpawnActor(ActorClass, FActorSpawnParameters{.Name = InName, .OverrideLevel = this, .NameMode = NameMode});
		if (bStreamingInstance) return nullptr;
		return SpawnActorInternal(ActorClass, {.Name = InName, .NameMode = NameMode});
	}

	auto DLevel::SpawnActorInternal(DClass* ActorClass, const FActorSpawnParameters& Parameters) -> AActor*
	{
		auto* SpawnWorld = OwningWorld;
		const uint64 SpawnBinding = WorldBindingSerial;
		if (!CanConstructObjectOfClass(ActorClass, AActor::StaticClass())) return nullptr;
		DObjectForceRegistration(ActorClass);
		const FName InName = Parameters.Name;
		const FName RequestedName = InName.IsNone()
			? FName(ActorClass->GetDefaultObjectName().empty() ? ActorClass->GetName() : ActorClass->GetDefaultObjectName()) : InName;
		const FName Name = ResolveActorName(RequestedName, InName.IsNone() ? ESpawnActorNameMode::Requested : Parameters.NameMode);
		if (Name.IsNone()) return nullptr;
		EObjectFlags Flags = EObjectFlags::NoFlags;
#if DURIN_WITH_EDITOR
		if (!OwningWorld || OwningWorld->GetWorldType() == EWorldType::Editor) Flags |= EObjectFlags::Transactional;
#endif
		AActor* Actor = NewObject<AActor>(ActorClass, this, Name, Flags);
		if (!Actor) return nullptr;
		Actor->GameplayOwner = Parameters.Owner;
		if (InstanceTransform) RefreshInstanceTransform(*Actor);
		// This freshly constructed Actor has not been published yet.
		Actor->ActorLabel = MakeUniqueActorLabel(RequestedName.ToString());
		Actor->LevelActorIndex = Actors.size();
		Actors.emplace_back(Actor);
		if ((Parameters.Transform && !Actor->SetActorTransform(*Parameters.Transform))
			|| !Actor->RerunConstructionScripts()
			|| (SpawnWorld && (SpawnBinding != WorldBindingSerial || SpawnWorld->ResolveSpawnLevel({.OverrideLevel = this, .Owner = Parameters.Owner}) != this)))
		{
			Actor->UnregisterAllComponents();
			EraseActor(Actor);
			MarkObjectHierarchyAsGarbage(Actor);
			return nullptr;
		}
		FActorSpawnGuard Rollback{*this, Actor};
		FinishActorPublication(Actor);
		if (OwningWorld && OwningWorld->IsActorPlayActive() && ContainsActor(Actor))
			Actor->DispatchBeginPlay();
		Rollback.Release();
		return Actor;
	}

	auto DLevel::EraseActor(AActor* Actor) -> void
	{
		const auto It = std::ranges::find(Actors, Actor, &TObjectPtr<AActor>::Get);
		if (It == Actors.end()) return;
		InvalidateActorLabels();
		// Callbacks can erase an earlier actor, including the one currently being processed.
		const auto Index = static_cast<size_t>(It - Actors.begin());
		if (Index < CurrentActorIndexForIncrementalUpdate) --CurrentActorIndexForIncrementalUpdate;
		if (Index < RouteActorInitializationIndex) --RouteActorInitializationIndex;
		if (Index < CurrentActorIndexForUnregisterComponents) --CurrentActorIndexForUnregisterComponents;
		for (auto Next = Actors.erase(It); Next != Actors.end(); ++Next)
			if (*Next) (*Next)->LevelActorIndex = static_cast<size_t>(Next - Actors.begin());
	}

	auto DLevel::DestroyActor(AActor* Actor) -> bool
	{
		if (!ContainsActor(Actor))
		{
			return Actor
				&& Actor->GetOuter() == this
				&& Actor->DestructionState != EActorDestructionState::Alive;
		}
		if (Actor->DestructionState == EActorDestructionState::Destroying) return true;
		if (Actor->PlayState == EActorPlayState::BeginningPlay
			|| Actor->PlayState == EActorPlayState::EndingPlay)
		{
			Actor->DestructionState = EActorDestructionState::Requested;
			return true;
		}
		Actor->DestructionState = EActorDestructionState::Destroying;
		Actor->UnregisterTickFunction();
		// Possession callbacks may throw even while rolling back a failed spawn.
		std::exception_ptr Failure;
		try { Actor->OnActorDestroyed(); }
		catch (...) { Failure = std::current_exception(); }
		if (OwningWorld) OwningWorld->OnActorDestroyed(Actor);
		try { Actor->RouteEndPlay(EEndPlayReason::Destroyed); }
		catch (...) { if (!Failure) Failure = std::current_exception(); }
		const std::vector<TObjectPtr<DActorComponent>> Components = Actor->GetComponentsSnapshot();
		for (const TObjectPtr<DActorComponent>& Component : Components)
		{
			if (!Component) continue;
			Component->DestroyComponent();
		}
		EraseActor(Actor);
#if DURIN_WITH_EDITOR
		FEditorSupportDelegates::ActorHierarchyChanged.Broadcast(*this, FActorHierarchyChange{EActorHierarchyChange::Removed, Actor});
#endif
		MarkObjectHierarchyAsGarbage(Actor);
		MarkPackageDirty();
		if (Failure) std::rethrow_exception(Failure);
		return true;
	}

	auto DLevel::PreEditUndo() -> void
	{
		Super::PreEditUndo();
		InvalidateActorLabels();
		PreUndoActors.emplace();
		PreUndoActors->reserve(Actors.size());
		for (const auto& Actor : Actors) PreUndoActors->emplace_back(Actor.Get());
	}

	auto DLevel::PostEditUndo() -> void
	{
		if (PreUndoActors)
		{
			// UE ULevel restores still-live Actors omitted by a historical array.
			// Durin keeps absent objects valid, so only preserve previously published
			// Actors whose own snapshots did not remove them.
			for (const auto& Entry : *PreUndoActors)
			{
				auto* Actor = Cast<AActor>(Entry.ResolveObjectPtr());
				if (Actor && Actor->GetOuter() == this && !ContainsActor(Actor) && !Actor->EditConstructionSuspension)
					Actors.emplace_back(Actor);
			}
#if DURIN_WITH_EDITOR
			const bool SameMembership = std::ranges::equal(*PreUndoActors, Actors, {}, std::identity{},
				[](const auto& Actor) { return FObjectKey(Actor.Get()); });
#endif
			PreUndoActors.reset();
#if DURIN_WITH_EDITOR
			if (SameMembership)
				FEditorSupportDelegates::ActorFolderChanged.Broadcast(*this, EActorFolderChange::Restored, FGuid{});
			else
				FEditorSupportDelegates::ActorHierarchyChanged.Broadcast(*this, FActorHierarchyChange{});
#endif
		}
		Super::PostEditUndo();
	}

	auto DLevel::CanEditActorMembership(const AActor* Actor) const -> bool
	{
		return IsValid(Actor) && !Actor->IsTemplateObject() && Actor->GetOuter() == this
			&& !Actor->IsBeingDestroyed() && !Actor->HasBegunPlay()
			&& (!OwningWorld || (!OwningWorld->IsShutdownRequested() && OwningWorld->GetPlayState() == EWorldPlayState::Stopped));
	}

	auto DLevel::AddActor(AActor* Actor) -> bool
	{
		if (!CanEditActorMembership(Actor) || ContainsActor(Actor) || !IsActorNameAvailable(Actor->GetFName(), Actor)) return false;
		Actors.emplace_back(Actor);
		if (GUndo)
		{
			// Capture the absent side only for an admitted Actor, before publication callbacks.
			const bool bTransient = Actor->HasAnyObjectFlags(EObjectFlags::Transient);
			Actor->SetTransient(true);
			Actor->SetFlags(EObjectFlags::Transactional);
			Actor->DObject::Modify(false);
			if (IsValid(Actor)) Actor->SetTransient(bTransient);
		}
		FinishActorPublication(Actor);
		return true;
	}

	auto DLevel::RemoveActor(AActor* Actor) -> bool
	{
		if (!CanEditActorMembership(Actor) || !ContainsActor(Actor)) return false;
		Actor->UnregisterAllComponents();
		EraseActor(Actor);
#if DURIN_WITH_EDITOR
		FEditorSupportDelegates::ActorHierarchyChanged.Broadcast(*this, FActorHierarchyChange{EActorHierarchyChange::Removed, Actor});
#endif
		MarkPackageDirty();
		return true;
	}

	auto DLevel::DestroyAllActors() -> void
	{
		// Destruction callbacks can remove other actors before their turn.
		// Include marked actors while they still occupy a level slot.
		std::vector<FObjectKey> Snapshot;
		Snapshot.reserve(Actors.size());
		for (const auto& Actor : Actors) Snapshot.emplace_back(Actor.Get());
		for (auto It = Snapshot.rbegin(); It != Snapshot.rend(); ++It)
		{
			if (auto* Actor = Cast<AActor>(GDObjectArray.Resolve(*It))) DestroyActor(Actor);
		}
	}

	auto DLevel::ContainsActor(const AActor* Actor) const -> bool
	{
		if (!Actor || !GDObjectArray.Contains(Actor)) return false;
		const auto Index = Actor->LevelActorIndex;
		if (Index < Actors.size() && Actors[Index].Get() == Actor) return true;
		// Undo, cook and detached object graphs can replace the ordered array.
		for (const auto& Entry : Actors)
			if (Entry.Get() == Actor) return true;
		return false;
	}

	auto DLevel::FindActorByName(FName Name) const -> AActor*
	{
		const auto It = std::find_if(Actors.begin(), Actors.end(), [Name](const TObjectPtr<AActor>& Entry) { return Entry && Entry->GetFName() == Name; });
		return It == Actors.end() ? nullptr : It->Get();
	}

	auto DLevel::RenameActor(AActor* Actor, FName RequestedName, ESpawnActorNameMode NameMode, ERenameFlags Flags) -> bool
	{
		if (!ContainsActor(Actor) || RequestedName.IsNone()) return false;
		const FName Name = ResolveActorName(RequestedName, NameMode, Actor);
		if (Name.IsNone()) return false;
		if (Actor->GetFName() == Name) return true;
		// Freeze the fallback label of a legacy object before changing its internal name.
		const bool bFreezeLabel = Actor->ActorLabel.empty();
		if (bFreezeLabel) Actor->ActorLabel = Actor->GetActorLabel();
		if (!Actor->Rename(Name, nullptr, Flags))
		{
			if (bFreezeLabel) Actor->ActorLabel.clear();
			return false;
		}
#if DURIN_WITH_EDITOR
		FEditorSupportDelegates::ActorHierarchyChanged.Broadcast(*this, FActorHierarchyChange{EActorHierarchyChange::Updated, Actor});
#endif
		return true;
	}

	auto DLevel::MakeUniqueActorName(FName RequestedName, const AActor* IgnoredActor) const -> FName
	{
		if (RequestedName.IsNone()) return {};
		if (IsActorNameAvailable(RequestedName, IgnoredActor)) return RequestedName;
		const std::string BaseName = RequestedName.ToString();
		for (uint32 Suffix = 2;; ++Suffix)
		{
			FName Candidate(std::format("{}_{}", BaseName, Suffix));
			if (IsActorNameAvailable(Candidate, IgnoredActor)) return Candidate;
		}
	}

	auto DLevel::IsActorNameAvailable(FName Name, const AActor* IgnoredActor) const -> bool
	{
		if (Name.IsNone()) return false;
		return GDObjectArray.IsObjectNameAvailable(this, Name, IgnoredActor);
	}

	auto DLevel::ResolveActorName(FName RequestedName, ESpawnActorNameMode NameMode, const AActor* IgnoredActor) const -> FName
	{
		switch (NameMode)
		{
		case ESpawnActorNameMode::Requested: return MakeUniqueActorName(RequestedName, IgnoredActor);
		case ESpawnActorNameMode::RequiredErrorAndReturnNull:
			if (IsActorNameAvailable(RequestedName, IgnoredActor)) return RequestedName;
			DURIN_ERROR("Actor object name '{}' is unavailable in '{}'.", RequestedName, GetObjectPath());
			return {};
		case ESpawnActorNameMode::RequiredReturnNull:
			return IsActorNameAvailable(RequestedName, IgnoredActor) ? RequestedName : FName{};
		}
		return {};
	}

	auto DLevel::MakeUniqueActorLabel(const std::string& RequestedLabel, const AActor* IgnoredActor,
		std::span<const std::string> ReservedLabels) const -> std::string
	{
		for (; IndexedActorCount < Actors.size(); ++IndexedActorCount)
			if (auto* Actor = Actors[IndexedActorCount].Get())
				++ActorLabelCounts[Actor->GetActorLabel()];

		const auto Occupied = [&](const std::string& Label) {
			if (std::ranges::contains(ReservedLabels, Label)) return true;
			const auto It = ActorLabelCounts.find(Label);
			if (It == ActorLabelCounts.end()) return false;
			return It->second > 1 || !IgnoredActor || !ContainsActor(IgnoredActor) || IgnoredActor->GetActorLabel() != Label;
		};
		std::string Label = RequestedLabel;
		for (uint32 Suffix = 2; Occupied(Label); ++Suffix) Label = std::format("{}_{}", RequestedLabel, Suffix);
		return Label;
	}

	auto DLevel::FinishActorPublication(AActor* Actor) -> void
	{
		if (!IsValid(Actor) || !ContainsActor(Actor)) return;
#if DURIN_WITH_EDITOR
		FEditorSupportDelegates::ActorHierarchyChanged.Broadcast(*this, FActorHierarchyChange{EActorHierarchyChange::Added, Actor});
#endif
		Actor->IncrementalRegisterComponents(0);
		MarkPackageDirty();
	}

	auto DLevel::SetInstanceTransform(std::optional<FTransform> Transform) -> void
	{
		InstanceTransform = Transform;
		const auto Members = Actors;
		for (const auto& Actor : Members)
			if (IsValid(Actor.Get()) && !Actor->IsBeingDestroyed()) RefreshInstanceTransform(*Actor);
	}

	auto DLevel::RefreshInstanceTransform(AActor& Actor) -> void
	{
		for (const auto& Component : Actor.GetComponentsSnapshot())
			if (auto* Scene = Cast<DSceneComponent>(Component.Get()); Scene && !Scene->GetAttachParent())
				Scene->UpdateComponentToWorld();
	}

	auto DLevel::SetVisible(bool bVisible) -> void
	{
		if (bIsVisible == bVisible) return;
		bIsVisible = bVisible;
		if (!bRequireFullVisibilityToRender) return;
		auto* Scene = OwningWorld->GetRenderScene();
		if (!Scene) return;

		// Late or recreated proxies read the current level visibility when published.
		std::vector<FPrimitiveComponentId> Ids;
		for (const auto& Actor : Actors)
		{
			if (!Actor) continue;
			for (const auto& Component : Actor->GetComponents())
			{
				const auto* Primitive = Cast<DPrimitiveComponent>(Component.Get());
				if (Primitive && Primitive->HasSceneProxy() && Primitive->GetRenderScene() == Scene)
					Ids.push_back(Primitive->GetPrimitiveComponentId());
			}
		}
		if (Ids.empty()) return;
		Scene->UpdatePrimitiveLevelVisibility(std::move(Ids), bVisible);
#if DURIN_WITH_EDITOR
		FEditorSupportDelegates::InvalidateHitProxies.Broadcast(*this);
#endif
	}

	auto DLevel::IncrementalUnregisterComponents(uint32 NumComponentsToUnregister) -> bool
	{
		auto& Index = CurrentActorIndexForUnregisterComponents;
		size_t Count = 0;
		while (Index < Actors.size())
		{
			if (auto* Actor = Actors[Index++].Get())
			{
				Count += Actor->GetComponents().size();
				try { Actor->UnregisterAllComponents(); }
				catch (const std::exception& Error) { DURIN_ERROR("Unregister failed for {}: {}", Actor->GetObjectPath(), Error.what()); }
				catch (...) { DURIN_ERROR("Unregister failed for {}", Actor->GetObjectPath()); }
				if (NumComponentsToUnregister && Count > NumComponentsToUnregister) break;
			}
		}
		if (Index < Actors.size()) return false;
		Index = 0;
		return true;
	}

	auto DLevel::ClearLevelComponents() -> void
	{
		// EndPlay can register components even on actors already visited by incremental removal.
		IncrementalUnregisterComponents(0);
		CurrentActorIndexForIncrementalUpdate = RouteActorInitializationIndex = 0;
		bAreComponentsCurrentlyRegistered = false;
	}

	auto DLevel::UpdateLevelComponents() -> void
	{
		IncrementalUpdateComponents(0);
	}

	auto DLevel::IncrementalUpdateComponents(uint32 NumComponentsToUpdate, double Deadline) -> void
	{
		auto& Index = CurrentActorIndexForIncrementalUpdate;
		while (Index < Actors.size() && OwningWorld->IsLive() && !IsPendingKill())
		{
			// Advance before callbacks so EraseActor can repair the cursor even on self-destruction.
			auto* Actor = Actors[Index++].Get();
			if (Actor && !Actor->IncrementalRegisterComponents(NumComponentsToUpdate, Deadline)) --Index;
			if (NumComponentsToUpdate) break;
		}
		bAreComponentsCurrentlyRegistered = Index == Actors.size();
		if (bAreComponentsCurrentlyRegistered) Index = 0;
	}

	auto DLevel::RouteActorInitialize(uint32 NumActorsToProcess) -> bool
	{
		while (RouteActorInitializationIndex < Actors.size())
		{
			if (!OwningWorld->IsLive() || IsPendingKill()) return false;
			if (auto* Actor = Actors[RouteActorInitializationIndex++].Get()) Actor->DispatchBeginPlay();
			if (NumActorsToProcess && --NumActorsToProcess == 0) break;
		}
		if (RouteActorInitializationIndex < Actors.size()) return false;
		RouteActorInitializationIndex = 0;
		return true;
	}

	auto DLevel::ValidateLoadedObjectGraph(const FObjectGraphLoadContext& Context) const -> std::expected<void, FObjectValidationError>
	{
		if (auto Result = Super::ValidateLoadedObjectGraph(Context); !Result) return Result;
		for (const auto& Actor : Actors)
		{
			if (!Actor || Actor->GetOuter() != this)
				return RejectLoadedObjectGraph(GetObjectPath(), "Level contains an actor outside its owned graph.");
			for (const auto& Component : Actor->GetComponents())
			{
				if (!Component || Component->GetOuter() != Actor.Get())
					return RejectLoadedObjectGraph(GetObjectPath(), "Actor contains a component outside its owned graph.");
				const auto* Scene = Cast<DSceneComponent>(Component.Get());
				if (!Scene) continue;
				std::unordered_set<const DSceneComponent*> Visited;
				for (const DSceneComponent* Parent = Scene->AttachParent.Get(); Parent; Parent = Parent->AttachParent.Get())
				{
					if (Parent == Scene || !Visited.insert(Parent).second)
						return RejectLoadedObjectGraph(GetObjectPath(), "Component attachment graph contains a cycle.");
					if (!Parent->GetOwner() || Parent->GetOwner()->GetOuter() != this)
						return RejectLoadedObjectGraph(GetObjectPath(), "Component attachment crosses level ownership.");
				}
			}
		}
		return {};
	}

	auto DLevel::Serialize(FStructuredArchive::FRecord& Record) -> void
	{
		auto& Ar = Record.GetArchive();
		Super::Serialize(Record);
		if (!Ar.IsLoading()) return;
		InvalidateActorLabels();
		bPendingDuplicatePostLoad = Ar.GetPurpose() == EArchivePurpose::Duplicate;
#if DURIN_WITH_EDITORONLY_DATA
		bFillMissingActorGuidsOnLoad = Ar.GetPurpose() == EArchivePurpose::AuthoredPackage;
#endif
	}

#if DURIN_WITH_EDITORONLY_DATA
	auto DLevel::FillMissingActorGuids() -> void
	{
		std::unordered_set<FGuid> Reserved;
		for (const auto& Actor : Actors)
			if (Actor->ActorGuid.IsValid()) Reserved.insert(Actor->ActorGuid);
		for (const auto& Actor : Actors)
		{
			if (Actor->ActorGuid.IsValid()) continue;
			uint32 Salt = 0;
			do
			{
				Actor->ActorGuid = MakeActorGuidFromPath(*Actor, Salt++);
			}
			while (!Actor->ActorGuid.IsValid() || !Reserved.insert(Actor->ActorGuid).second);
		}
	}
#endif

	auto DLevel::PostLoad() -> void
	{
		Super::PostLoad();
		InvalidateActorLabels();
		std::erase_if(Actors, [&](const TObjectPtr<AActor>& Actor) {
			if (Actor && Actor->GetOuter() == this) return false;
			DURIN_ERROR("PostLoad '{}': removing an actor outside its object graph.", GetObjectPath());
			return true;
		});
#if DURIN_WITH_EDITORONLY_DATA
		if (std::exchange(bFillMissingActorGuidsOnLoad, false)) FillMissingActorGuids();
#endif
		std::vector<DSceneComponent*> SceneComponents;
		for (const TObjectPtr<AActor>& ActorPtr : Actors)
		{
			AActor* Actor = ActorPtr.Get();
			for (const TObjectPtr<DActorComponent>& ComponentPtr : Actor->GetComponents())
			{
				DActorComponent* Component = ComponentPtr.Get();
				if (!Component || Component->GetOuter() != Actor)
				{
					DURIN_ERROR("PostLoad '{}': skipping a component outside its actor graph.", GetObjectPath());
					continue;
				}
				Component->SetOwnedByActor(true);
				if (auto* SceneComponent = Cast<DSceneComponent>(Component)) SceneComponents.push_back(SceneComponent);
			}
		}

		for (DSceneComponent* Component : SceneComponents)
		{
			Component->AttachChildren.clear();
			std::unordered_set<DSceneComponent*> Visited;
			for (DSceneComponent* Parent = Component->AttachParent.Get(); Parent; Parent = Parent->AttachParent.Get())
			{
				if (!Visited.insert(Parent).second || Parent == Component)
				{
					DURIN_ERROR("PostLoad '{}': breaking a component attachment cycle.", GetObjectPath());
					Component->AttachParent = nullptr;
					break;
				}
				if (!Parent->GetOwner() || Parent->GetOwner()->GetOuter() != this)
				{
					DURIN_ERROR("PostLoad '{}': clearing a cross-level component attachment.", GetObjectPath());
					Component->AttachParent = nullptr;
					break;
				}
			}
		}
		// Duplicated actors have already completed construction in their own PostLoad.
		if (!std::exchange(bPendingDuplicatePostLoad, false))
		{
			for (const TObjectPtr<AActor>& Actor : Actors)
			{
				if (Actor && !Actor->RerunConstructionScripts())
					DURIN_ERROR("PostLoad '{}': {}", Actor->GetObjectPath(), Actor->GetConstructionError());
			}
		}
		for (DSceneComponent* Component : SceneComponents)
		{
			if (DSceneComponent* Parent = Component->AttachParent.Get()) Parent->AttachChildren.emplace_back(Component);
		}
		for (DSceneComponent* Component : SceneComponents)
		{
			if (!Component->AttachParent) Component->UpdateComponentToWorld();
		}

#if DURIN_WITH_EDITOR
		FEditorSupportDelegates::ActorHierarchyChanged.Broadcast(*this, FActorHierarchyChange{});
#endif
	}

}
