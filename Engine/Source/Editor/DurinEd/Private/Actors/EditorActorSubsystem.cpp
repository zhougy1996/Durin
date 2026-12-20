#include "Actors/EditorActorSubsystem.h"
#include "Transactions/Transactor.h"
#include "Actors/ActorEditingScope.h"
#include "Actors/ActorEditingValidation.h"
#include "Components/SceneComponent.h"
#include "Editor/EditorEngine.h"
#include "Engine/Actor.h"
#include "Engine/Level.h"
#include "Engine/World.h"
#include "DObject/ObjectLifecycle.h"
#include "DObject/WeakObjectPtr.h"
#include "EditorSupportDelegates.h"
#include "Misc/StringHelper.h"
#include "Tools/EditorScriptCall.h"

namespace Durin
{
	DEditorActorSubsystem::DEditorActorSubsystem(const FObjectInitializer& Initializer) : Super(Initializer) {}

	auto DEditorActorSubsystem::CanEditActor(AActor& Actor, const FActorEditContext& Context) const -> std::expected<void, std::string>
	{
		std::string Error;
		if (const char* Reason = ActorEditBlockReason(bEditing)) return std::unexpected(Reason);
		if (!ValidateEditTarget(Context, nullptr, &Actor, &Error)) return std::unexpected(std::move(Error));
		return {};
	}

	static auto RejectEdit(std::string* OutError, const char* Message) -> bool
	{
		if (OutError) *OutError = Message;
		return false;
	}

	auto DEditorActorSubsystem::ValidateEditTarget(const FActorEditContext& Context, DLevel* Level, AActor* Owner, std::string* OutError) const -> bool
	{
		if (!IsValid(this)) return RejectEdit(OutError, "The actor subsystem is unavailable.");
		if (Owner)
		{
			if (!IsValid(Owner)) return RejectEdit(OutError, "The actor is unavailable.");
			auto* OwnerLevel = Cast<DLevel>(Owner->GetOuter());
			if (Level && Level != OwnerLevel) return RejectEdit(OutError, "The actor belongs to another level.");
			Level = OwnerLevel;
		}
		if (Context.bReadOnly) return RejectEdit(OutError, "The level is read-only.");
		auto* Host = GetEditor();
		if (!IsValid(Host) || Host != GEditor || Host->IsShutdownRequested()
			|| Host->GetEditorSubsystem<DEditorActorSubsystem>() != this)
			return RejectEdit(OutError, "The editor host is unavailable or shutting down.");
		if (Host->IsPlaying()) return RejectEdit(OutError, "Actor editing is unavailable during play.");
		auto* World = Host->GetEditorWorld();
		if (!IsValid(Level) || !IsValid(World) || Level->GetWorld() != World || World->GetCurrentLevel() != Level)
			return RejectEdit(OutError, "The target is not the current editor level.");
		if (Level->IsTemplateObject()
			|| (Owner && (Owner->IsTemplateObject() || Owner->IsBeingDestroyed() || Owner->HasBegunPlay()
				|| Owner->GetOuter() != Level || !Level->ContainsActor(Owner))))
			return RejectEdit(OutError, "The level or actor is unavailable for editing.");
		if (World->IsShutdownRequested())
			return RejectEdit(OutError, "The world is shutting down.");
		if (World->GetPlayState() != EWorldPlayState::Stopped)
			return RejectEdit(OutError, "The world is playing.");
		if (auto* Script = FScopedEditorScriptCall::Current())
		{
			if (!Script->IsAdmitted() || Script->GetContext().Host != Host)
				return RejectEdit(OutError, "The script is not admitted by this editor.");
			const auto Access = Script->ResolveEditAccess(*Level);
			if (Access != EEditorScriptTargetAccess::Writable)
				return RejectEdit(OutError, "The script cannot write to this level.");
		}
		return true;
	}

	namespace
	{
		auto ValidateActors(DLevel& Level, std::span<AActor* const> Actors, bool bRequireRoot = true) -> bool
		{
			std::unordered_set<AActor*> Unique;
			if (Actors.empty()) return false;
			for (auto* Actor : Actors)
				if (!IsValid(Actor) || Actor->IsTemplateObject() || Actor->IsBeingDestroyed() || Actor->HasBegunPlay()
					|| Actor->GetOuter() != &Level || !Level.ContainsActor(Actor) || (bRequireRoot && !Actor->GetRootComponent())
					|| !Unique.insert(Actor).second) return false;
			return true;
		}
		auto WouldCreateCycle(AActor& Child, AActor& Parent) -> bool
		{
			for (auto* Ancestor = &Parent; Ancestor; Ancestor = Ancestor->GetAttachParentActor())
				if (Ancestor == &Child) return true;
			return Parent.GetRootComponent()->IsAttachedTo(Child.GetRootComponent());
		}

		auto HasSelectedAttachmentAncestor(const DLevel& Level, const AActor& Actor,
			const std::unordered_set<AActor*>& Selected) -> bool
		{
			size_t Remaining = Level.GetActors().size();
			for (auto* Parent = Actor.GetAttachParentActor(); Parent && Parent->GetOuter() == &Level && Remaining > 0;
				Parent = Parent->GetAttachParentActor(), --Remaining)
			{
				if (Selected.contains(Parent)) return true;
			}
			return false;
		}

		auto HasFolder(const DLevel& Level, FGuid Id) -> bool
		{
			return !Id.IsValid() || std::ranges::contains(Level.GetActorFolders(), Id, &FActorFolder::Id);
		}

		auto HasSiblingFolder(const DLevel& Level, FGuid ParentId, std::string_view Name, FGuid IgnoredId = {}) -> bool
		{
			const std::string Folded = StringUtils::FoldAscii(Name);
			return std::ranges::any_of(Level.GetActorFolders(), [&](const FActorFolder& Folder) {
				return Folder.ParentId == ParentId && Folder.Id != IgnoredId && StringUtils::FoldAscii(Folder.Name) == Folded;
			});
		}

		auto UniqueFolderName(const DLevel& Level, FGuid ParentId, std::string_view Base, FGuid IgnoredId = {}) -> std::string
		{
			std::string Name(Base);
			for (size_t Suffix = 1; HasSiblingFolder(Level, ParentId, Name, IgnoredId); ++Suffix)
				Name = std::format("{} {}", Base, Suffix);
			return Name;
		}

		auto RecordFolderEdit(DObject& Object) -> void
		{
			Object.SetFlags(EObjectFlags::Transactional);
			(void)Object.Modify(false);
		}

		auto NotifyFolderEdit(DLevel& Level) -> void
		{
			Level.MarkPackageDirty();
			FEditorSupportDelegates::ActorHierarchyChanged.Broadcast(Level);
		}

		template<class Edit>
		auto SubmitAttachment(DLevel& Level, std::span<AActor* const> Actors,
			Edit Apply) -> bool
		{
			// Notifications may retire a later actor before its turn.
			std::vector<TWeakObjectPtr<AActor>> Targets(Actors.begin(), Actors.end());
			bool Changed = false;
			for (const auto& Target : Targets)
			{
				auto* Actor = Target.Get();
				if (!IsValid(Actor) || !Level.ContainsActor(Actor) || Actor->IsBeingDestroyed()) continue;
				auto* Root = Actor->GetRootComponent();
				if (!IsValid(Root) || !Apply(*Root)) continue;
				Changed = true;
				if (auto* Survivor = Target.Get()) Survivor->MarkPackageDirty();
			}
			return Changed;
		}

	}
	auto DEditorActorSubsystem::AttachActors(DLevel& Level, std::span<AActor* const> Actors, AActor* Parent,
		EAttachmentTransformRule Rule, const FActorEditContext& Context) -> bool
	{
		return RunActorEdit(Context, &Level, nullptr, [&] { return AttachActorsInternal(Level, Actors, Parent, Rule); });
	}

	auto DEditorActorSubsystem::AttachActorSelection(DLevel& Level, std::span<AActor* const> Actors, AActor* Parent,
		EAttachmentTransformRule Rule, const FActorEditContext& Context) -> bool
	{
		return RunActorEdit(Context, &Level, nullptr, [&]() -> bool {
			if (!ValidateActors(Level, Actors, false) || !ValidateActors(Level, {&Parent, 1}, false)) return false;

			// A drop on an actor skips the destination and its ancestors. Independent roots can still move.
			std::unordered_set<AActor*> Blocked;
			for (auto* Ancestor = Parent; Ancestor && Ancestor->GetOuter() == &Level; Ancestor = Ancestor->GetAttachParentActor())
				if (!Blocked.insert(Ancestor).second) return false;

			const std::unordered_set<AActor*> Selected(Actors.begin(), Actors.end());
			std::vector<AActor*> Roots;
			Roots.reserve(Actors.size());
			for (auto* Actor : Actors)
				if (!Blocked.contains(Actor) && !HasSelectedAttachmentAncestor(Level, *Actor, Selected))
					Roots.push_back(Actor);

			return Roots.empty() || AttachActorsInternal(Level, Roots, Parent, Rule);
		});
	}

	auto DEditorActorSubsystem::AttachActorsInternal(DLevel& Level, std::span<AActor* const> Actors, AActor* Parent,
		EAttachmentTransformRule Rule) -> bool
	{
		FScopedTransaction Scope("ActorAttachment", "Attach actors", nullptr);
		if (!Scope.IsOutstanding() || !CanEditActorLevel(&Level)) return false;
		if (!ValidateActors(Level, Actors) || !ValidateActors(Level, {&Parent, 1})) return false;
		for (auto* Actor : Actors)
			if (WouldCreateCycle(*Actor, *Parent)) return false;

		TWeakObjectPtr<AActor> Destination(Parent);
		std::vector<AActor*> Attached;
		const bool bChanged = SubmitAttachment(Level, Actors, [&](DSceneComponent& Root) {
			auto* Target = Destination.Get();
			if (!IsValid(Target) || Target->IsBeingDestroyed() || !Level.ContainsActor(Target)) return false;
			auto* ParentRoot = Target->GetRootComponent();
			if (!IsValid(ParentRoot) || WouldCreateCycle(*Root.GetOwner(), *Target)) return false;
			if (Root.GetAttachParent() == ParentRoot)
			{
				if (Rule != EAttachmentTransformRule::SnapToTarget) return false;
				const auto& Relative = Root.GetRelativeTransform();
				const FTransform Identity;
				if (Relative.Rotation == Identity.Rotation && Relative.Translation == Identity.Translation
					&& Relative.Scale3D == Identity.Scale3D) return false;
			}
			Root.SetFlags(EObjectFlags::Transactional);
			(void)Root.Modify(false);
			if (!Root.AttachToComponent(ParentRoot, Rule)) return false;
			Attached.push_back(Root.GetOwner());
			return true;
		});
		if (bChanged && !Level.GetActorFolders().empty() && Destination.IsValid() && Level.ContainsActor(Destination.Get()))
		{
			const AActor* Top = Destination.Get();
			while (const AActor* Ancestor = Top->GetAttachParentActor())
			{
				if (Ancestor->GetOuter() != &Level) break;
				Top = Ancestor;
			}
			const FGuid FolderId = Top->GetFolderId();
			if (ApplyActorFolderMove(Level, Attached, HasFolder(Level, FolderId) ? FolderId : FGuid{}, std::nullopt))
				NotifyFolderEdit(Level);
		}
		return bChanged;
	}
	auto DEditorActorSubsystem::DetachActors(DLevel& Level, std::span<AActor* const> Actors,
		EDetachmentTransformRule Rule, const FActorEditContext& Context) -> bool
	{
		return RunActorEdit(Context, &Level, nullptr, [&]() -> bool
		{
			FScopedTransaction Scope("ActorAttachment", "Detach actors", nullptr);
			if (!Scope.IsOutstanding() || !CanEditActorLevel(&Level)) return false;
			if (!ValidateActors(Level, Actors)) return false;
			return SubmitAttachment(Level, Actors, [&](DSceneComponent& Root) {
				if (!Root.GetAttachParent()) return false;
				Root.SetFlags(EObjectFlags::Transactional);
				(void)Root.Modify(false);
				return Root.DetachFromComponent(Rule);
			});
		});
	}

	auto DEditorActorSubsystem::SetActorFolderId(AActor& Actor, FGuid FolderId) -> bool
	{
		if (Actor.FolderId == FolderId) return false;
		RecordFolderEdit(Actor);
		Actor.FolderId = FolderId;
		return true;
	}

	auto DEditorActorSubsystem::ApplyActorFolderMove(DLevel& Level, std::span<AActor* const> Actors,
		FGuid FolderId, std::optional<EDetachmentTransformRule> DetachmentRule) -> bool
	{
		const std::unordered_set<AActor*> Selected(Actors.begin(), Actors.end());
		std::vector<TWeakObjectPtr<AActor>> DetachRoots;
		bool bChanged = false;
		for (const auto& Entry : Level.GetActors())
		{
			auto* Actor = Entry.Get();
			if (!Actor) continue;
			const bool bSelectedAncestor = HasSelectedAttachmentAncestor(Level, *Actor, Selected);
			const bool bSelected = Selected.contains(Actor);
			if (bSelectedAncestor || bSelected) bChanged |= SetActorFolderId(*Actor, FolderId);
			if (DetachmentRule && !bSelectedAncestor && bSelected && Actor->GetAttachParentActor())
				DetachRoots.emplace_back(Actor);
		}
		for (const auto& Entry : DetachRoots)
		{
			auto* Actor = Entry.Get();
			if (!Actor || Actor->IsBeingDestroyed() || !Level.ContainsActor(Actor)) continue;
			if (auto* Root = Actor->GetRootComponent(); Root && Root->GetAttachParent())
			{
				RecordFolderEdit(*Root);
				bChanged |= Root->DetachFromComponent(*DetachmentRule);
			}
		}
		return bChanged;
	}

	auto DEditorActorSubsystem::CreateActorFolder(DLevel& Level, FGuid ParentId, std::span<AActor* const> Actors,
		const FActorEditContext& Context) -> FGuid
	{
		return RunActorEdit(Context, &Level, nullptr, [&]() -> FGuid {
			if (!HasFolder(Level, ParentId) || (!Actors.empty() && !ValidateActors(Level, Actors, false))) return {};
			FScopedTransaction Scope("ActorFolders", "Create actor folder", &Level);
			if (!Scope.IsOutstanding()) return {};
			const FGuid Id = FGuid::NewGuid();
			RecordFolderEdit(Level);
			Level.ActorFolders.push_back({Id, ParentId, UniqueFolderName(Level, ParentId, "New Folder")});
			if (!Actors.empty()) ApplyActorFolderMove(Level, Actors, Id, std::nullopt);
			NotifyFolderEdit(Level);
			return Id;
		});
	}

	auto DEditorActorSubsystem::RenameActorFolder(DLevel& Level, FGuid FolderId, std::string_view Name,
		const FActorEditContext& Context) -> bool
	{
		return RunActorEdit(Context, &Level, nullptr, [&]() -> bool {
			const auto Folder = std::ranges::find(Level.ActorFolders, FolderId, &FActorFolder::Id);
			if (Folder == Level.ActorFolders.end() || Name.find_first_not_of(" \t") == std::string_view::npos
				|| Name.find_first_of("/\\\r\n") != std::string_view::npos || Name.find('\0') != std::string_view::npos
				|| HasSiblingFolder(Level, Folder->ParentId, Name, FolderId)) return false;
			if (Folder->Name == Name) return true;
			FScopedTransaction Scope("ActorFolders", "Rename actor folder", &Level);
			if (!Scope.IsOutstanding()) return false;
			RecordFolderEdit(Level);
			Folder->Name = Name;
			NotifyFolderEdit(Level);
			return true;
		});
	}

	auto DEditorActorSubsystem::MoveActorFolder(DLevel& Level, FGuid FolderId, FGuid ParentId,
		const FActorEditContext& Context) -> bool
	{
		return RunActorEdit(Context, &Level, nullptr, [&]() -> bool {
			const auto Folder = std::ranges::find(Level.ActorFolders, FolderId, &FActorFolder::Id);
			if (Folder == Level.ActorFolders.end()) return false;
			size_t Depth = 0;
			for (FGuid Ancestor = ParentId; Ancestor.IsValid();)
			{
				if (Ancestor == FolderId || Depth++ == Level.ActorFolders.size()) return false;
				const auto Entry = std::ranges::find(Level.ActorFolders, Ancestor, &FActorFolder::Id);
				if (Entry == Level.ActorFolders.end()) return false;
				Ancestor = Entry->ParentId;
			}
			if (Folder->ParentId == ParentId) return true;
			if (HasSiblingFolder(Level, ParentId, Folder->Name, FolderId)) return false;
			FScopedTransaction Scope("ActorFolders", "Move actor folder", &Level);
			if (!Scope.IsOutstanding()) return false;
			RecordFolderEdit(Level);
			Folder->ParentId = ParentId;
			NotifyFolderEdit(Level);
			return true;
		});
	}

	auto DEditorActorSubsystem::DeleteActorFolder(DLevel& Level, FGuid FolderId, const FActorEditContext& Context) -> bool
	{
		return RunActorEdit(Context, &Level, nullptr, [&]() -> bool {
			const auto Folder = std::ranges::find(Level.ActorFolders, FolderId, &FActorFolder::Id);
			if (Folder == Level.ActorFolders.end()) return false;
			const FGuid ParentId = Folder->ParentId;
			FScopedTransaction Scope("ActorFolders", "Delete actor folder", &Level);
			if (!Scope.IsOutstanding()) return false;
			RecordFolderEdit(Level);
			Level.ActorFolders.erase(Folder);
			for (FActorFolder& Child : Level.ActorFolders)
			{
				if (Child.ParentId != FolderId) continue;
				Child.Name = UniqueFolderName(Level, ParentId, Child.Name, Child.Id);
				Child.ParentId = ParentId;
			}
			for (const auto& Actor : Level.GetActors())
				if (Actor && Actor->GetFolderId() == FolderId) SetActorFolderId(*Actor, ParentId);
			NotifyFolderEdit(Level);
			return true;
		});
	}

	auto DEditorActorSubsystem::MoveActorsToFolder(DLevel& Level, std::span<AActor* const> Actors, FGuid FolderId,
		EDetachmentTransformRule Rule, const FActorEditContext& Context) -> bool
	{
		return RunActorEdit(Context, &Level, nullptr, [&]() -> bool {
			if (!HasFolder(Level, FolderId) || !ValidateActors(Level, Actors, false)) return false;
			FScopedTransaction Scope("ActorFolders", "Move actors to folder", &Level);
			if (!Scope.IsOutstanding()) return false;
			if (ApplyActorFolderMove(Level, Actors, FolderId, Rule)) NotifyFolderEdit(Level);
			return true;
		});
	}
}
