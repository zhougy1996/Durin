#include "Actors/EditorActorSubsystem.h"
#include "Actors/ActorHierarchyQuery.h"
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

	auto FActorHierarchyResult::GetText() const -> std::string
	{
		if (!Detail.empty()) return Detail;
		using E = EActorHierarchyIssue;
		switch (Issue)
		{
		case E::None: return {};
		case E::AccessDenied: return "Actor editing is unavailable";
		case E::ReadOnly: return "The level is read-only";
		case E::EmptySelection: return "Select at least one actor";
		case E::InvalidActor: return "An actor is no longer available for editing";
		case E::WrongLevel: return "All actors must belong to the same level";
		case E::DuplicateActor: return "The selection contains a duplicate actor";
		case E::MissingRoot: return "Attachment requires root components on both actors";
		case E::TargetBranch: return "Cannot attach the selection to itself or its descendants";
		case E::AttachmentCycle: return "This attachment would create a cycle";
		case E::AlreadyAttached: return "The actors are already attached to this parent";
		case E::MissingFolder: return "The folder is no longer available";
		case E::FolderCycle: return "Cannot move a folder into itself or its descendants";
		case E::FolderNameConflict: return "A folder with this name already exists at the destination";
		case E::SameParent: return "The folder already has this parent";
		case E::AlreadyInFolder: return "The actors are already at this destination";
		case E::CommandFailed: return "Could not apply the hierarchy change";
		}
		return {};
	}

	struct FActorFolderDelta
	{
		std::vector<AActor*> Changed;
		std::vector<TWeakObjectPtr<AActor>> DetachRoots;
	};

	namespace
	{
		using EIssue = EActorHierarchyIssue;

		auto CheckActors(DLevel& Level, std::span<AActor* const> Actors, bool RequireRoot) -> EIssue
		{
			if (Actors.empty()) return EIssue::EmptySelection;
			std::unordered_set<AActor*> Unique;
			for (auto* Actor : Actors)
			{
				if (!IsValid(Actor) || Actor->IsTemplateObject() || Actor->IsBeingDestroyed() || Actor->HasBegunPlay())
					return EIssue::InvalidActor;
				if (Actor->GetOuter() != &Level || !Level.ContainsActor(Actor)) return EIssue::WrongLevel;
				if (RequireRoot && !IsValid(Actor->GetRootComponent())) return EIssue::MissingRoot;
				if (!Unique.insert(Actor).second) return EIssue::DuplicateActor;
			}
			return EIssue::None;
		}

		auto WouldCreateCycle(AActor& Child, AActor& Parent) -> bool
		{
			std::unordered_set<AActor*> Seen;
			for (auto* Ancestor = &Parent; Ancestor; Ancestor = ActorHierarchy::GetParent(*Ancestor))
				if (Ancestor == &Child || !Seen.insert(Ancestor).second) return true;
			return Parent.GetRootComponent()->IsAttachedTo(Child.GetRootComponent());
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

		auto ChangesAttachment(const DSceneComponent& Root, const DSceneComponent& Parent, EAttachmentTransformRule Rule) -> bool
		{
			if (Root.GetAttachParent() != &Parent) return true;
			if (Rule != EAttachmentTransformRule::SnapToTarget) return false;
			const auto& Relative = Root.GetRelativeTransform();
			const FTransform Identity;
			return Relative.Rotation != Identity.Rotation || Relative.Translation != Identity.Translation
				|| Relative.Scale3D != Identity.Scale3D;
		}

		auto PrepareAttachment(DLevel& Level, const FAttachActors& Command, std::vector<AActor*>& Roots) -> EIssue
		{
			const auto Actors = Command.Actors;
			auto* Parent = Command.Parent;
			if (auto Issue = CheckActors(Level, Actors, false); Issue != EIssue::None) return Issue;
			if (auto Issue = CheckActors(Level, {&Parent, 1}, false); Issue != EIssue::None) return Issue;

			// Inspect both chains once per preview. A component link need not
			// represent an actor attachment. Recheck live links at each mutation.
			std::unordered_set<AActor*> Blocked;
			for (auto* Ancestor = Parent; Ancestor; Ancestor = ActorHierarchy::GetParent(*Ancestor))
				if (!Blocked.insert(Ancestor).second) return EIssue::AttachmentCycle;

			if (Command.Mode == FAttachActors::EMode::ExplicitBatch)
				Roots.assign(Actors.begin(), Actors.end());
			else
			{
				Roots = ActorHierarchy::SelectionRoots(Actors);
				std::erase_if(Roots, [&](AActor* Actor) { return Blocked.contains(Actor); });
			}
			if (Roots.empty()) return EIssue::TargetBranch;
			auto* ParentRoot = Parent->GetRootComponent();
			if (!IsValid(ParentRoot)) return EIssue::MissingRoot;
			std::unordered_set<DSceneComponent*> Components;
			for (auto* Component = ParentRoot; Component; Component = Component->GetAttachParent())
				if (!Components.insert(Component).second) return EIssue::AttachmentCycle;

			bool Changed = false;
			for (auto* Actor : Roots)
			{
				auto* Root = Actor->GetRootComponent();
				if (!IsValid(Root)) return EIssue::MissingRoot;
				if (Blocked.contains(Actor) || Components.contains(Root)) return EIssue::AttachmentCycle;
				Changed |= ChangesAttachment(*Root, *ParentRoot, Command.Rule);
			}
			return Changed ? EIssue::None : EIssue::AlreadyAttached;
		}

		auto CheckFolderMove(const DLevel& Level, const FMoveActorFolder& Command) -> EIssue
		{
			const auto& Folders = Level.GetActorFolders();
			std::unordered_map<FGuid, const FActorFolder*> ById;
			ById.reserve(Folders.size());
			for (const auto& Entry : Folders) ById.emplace(Entry.Id, &Entry);
			const auto Source = ById.find(Command.Folder);
			if (Source == ById.end()) return EIssue::MissingFolder;
			const auto* Folder = Source->second;
			size_t Depth = 0;
			for (FGuid Ancestor = Command.Parent; Ancestor.IsValid();)
			{
				if (Ancestor == Folder->Id || Depth++ == Folders.size()) return EIssue::FolderCycle;
				const auto Entry = ById.find(Ancestor);
				if (Entry == ById.end()) return EIssue::MissingFolder;
				Ancestor = Entry->second->ParentId;
			}
			if (Folder->ParentId == Command.Parent) return EIssue::SameParent;
			if (HasSiblingFolder(Level, Command.Parent, Folder->Name, Folder->Id)) return EIssue::FolderNameConflict;
			return EIssue::None;
		}

		// Preview stops at the first difference. Execution collects the complete delta
		// before opening a transaction or dispatching any attachment notifications.
		auto FindFolderChanges(DLevel& Level, std::span<AActor* const> Actors, FGuid Folder,
			bool Detach, FActorFolderDelta* Delta) -> bool
		{
			if (!Delta)
				for (auto* Actor : Actors)
					if (Actor->GetFolderId() != Folder) return true;

			std::vector<AActor*> Roots;
			bool Changed = false;
			if (Detach)
			{
				Roots = ActorHierarchy::SelectionRoots(Actors);
				Actors = Roots;
				for (auto* Root : Roots)
				{
					if (!ActorHierarchy::GetParent(*Root)) continue;
					if (!Delta) return true;
					Delta->DetachRoots.emplace_back(Root);
					Changed = true;
				}
			}
			ActorHierarchy::VisitSubtrees(Level, Actors, [&](AActor& Actor) {
				if (Actor.GetFolderId() == Folder) return true;
				Changed = true;
				if (!Delta) return false;
				Delta->Changed.push_back(&Actor);
				return true;
			});
			return Changed;
		}

		auto PrepareHierarchyCommand(DLevel& Level, const FActorHierarchyCommand& Command,
			std::vector<AActor*>& Roots, FActorFolderDelta* Delta = nullptr) -> EIssue
		{
			if (auto* Attach = std::get_if<FAttachActors>(&Command)) return PrepareAttachment(Level, *Attach, Roots);
			if (auto* Move = std::get_if<FMoveActorFolder>(&Command)) return CheckFolderMove(Level, *Move);
			const auto& Move = std::get<FMoveActorsToFolder>(Command);
			if (!ActorHierarchy::HasFolder(Level, Move.Folder)) return EIssue::MissingFolder;
			if (auto Issue = CheckActors(Level, Move.Actors, false); Issue != EIssue::None) return Issue;
			return FindFolderChanges(Level, Move.Actors, Move.Folder, true, Delta) ? EIssue::None : EIssue::AlreadyInFolder;
		}

		auto RecordFolderEdit(DObject& Object) -> void
		{
			Object.SetFlags(EObjectFlags::Transactional);
			(void)Object.Modify(false);
		}

		// Attached descendants inherit the folder on disk, but only unattached
		// actors change their projected parent. Detachment sends its own move.
		auto NotifyFolderMembers(DLevel& Level, const std::vector<TWeakObjectPtr<AActor>>& Members) -> void
		{
			for (const auto& Entry : Members)
				if (auto* Actor = Entry.Get(); Actor && Level.ContainsActor(Actor))
					FEditorSupportDelegates::ActorHierarchyChanged.Broadcast(Level, FActorHierarchyChange{EActorHierarchyChange::Moved, Actor});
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
		return ExecuteHierarchyCommand(Level, FAttachActors{Actors, Parent, Rule, FAttachActors::EMode::ExplicitBatch}, Context).CanApply();
	}

	auto DEditorActorSubsystem::ValidateHierarchyCommand(DLevel& Level, const FActorHierarchyCommand& Command,
		const FActorEditContext& Context) const -> FActorHierarchyResult
	{
		if (const auto* Reason = ActorEditBlockReason(bEditing)) return {EIssue::AccessDenied, Reason};
		std::string Error;
		if (!ValidateEditTarget(Context, &Level, nullptr, &Error))
			return {Context.bReadOnly ? EIssue::ReadOnly : EIssue::AccessDenied, std::move(Error)};
		std::vector<AActor*> Roots;
		return {PrepareHierarchyCommand(Level, Command, Roots)};
	}

	auto DEditorActorSubsystem::ExecuteHierarchyCommand(DLevel& Level, const FActorHierarchyCommand& Command,
		const FActorEditContext& Context) -> FActorHierarchyResult
	{
		std::string Error;
		auto Result = RunActorEdit(Context, &Level, nullptr, [&]() -> std::optional<EIssue> {
			std::vector<AActor*> Roots;
			FActorFolderDelta Delta;
			const auto Issue = PrepareHierarchyCommand(Level, Command, Roots, &Delta);
			if (Issue != EIssue::None) return Issue;
			if (auto* Attach = std::get_if<FAttachActors>(&Command))
				return AttachActorsInternal(Level, Roots, Attach->Parent, Attach->Rule) ? EIssue::None : EIssue::CommandFailed;
			if (auto* Move = std::get_if<FMoveActorFolder>(&Command))
			{
				FScopedTransaction Scope("ActorFolders", "Move actor folder", &Level);
				if (!Scope.IsOutstanding()) return EIssue::CommandFailed;
				const auto Folder = std::ranges::find(Level.ActorFolders, Move->Folder, &FActorFolder::Id);
				if (Folder == Level.ActorFolders.end()) return EIssue::MissingFolder;
				RecordFolderEdit(Level);
				Folder->ParentId = Move->Parent;
				Level.MarkPackageDirty();
				FEditorSupportDelegates::ActorFolderChanged.Broadcast(Level, EActorFolderChange::Moved, Move->Folder);
				return EIssue::None;
			}
			const auto& Move = std::get<FMoveActorsToFolder>(Command);
			FScopedTransaction Scope("ActorFolders", "Move actors to folder", &Level);
			if (!Scope.IsOutstanding() || !ApplyActorFolderMove(Level, Delta, Move.Folder, Move.Rule))
				return EIssue::CommandFailed;
			Level.MarkPackageDirty();
			return EIssue::None;
		}, &Error);
		if (!Result) return {Context.bReadOnly ? EIssue::ReadOnly : EIssue::AccessDenied, std::move(Error)};
		return {*Result};
	}

	auto DEditorActorSubsystem::CanAttachActorSelection(DLevel& Level, std::span<AActor* const> Actors, AActor* Parent,
		const FActorEditContext& Context) const -> bool
	{
		return ValidateHierarchyCommand(Level, FAttachActors{Actors, Parent}, Context).CanApply();
	}

	auto DEditorActorSubsystem::CanMoveActorFolder(DLevel& Level, FGuid FolderId, FGuid ParentId,
		const FActorEditContext& Context) const -> bool
	{
		return ValidateHierarchyCommand(Level, FMoveActorFolder{FolderId, ParentId}, Context).CanApply();
	}

	auto DEditorActorSubsystem::CanMoveActorsToFolder(DLevel& Level, std::span<AActor* const> Actors, FGuid FolderId,
		const FActorEditContext& Context) const -> bool
	{
		return ValidateHierarchyCommand(Level, FMoveActorsToFolder{Actors, FolderId}, Context).CanApply();
	}

	auto DEditorActorSubsystem::AttachActorSelection(DLevel& Level, std::span<AActor* const> Actors, AActor* Parent,
		EAttachmentTransformRule Rule, const FActorEditContext& Context) -> bool
	{
		const auto Result = ExecuteHierarchyCommand(Level, FAttachActors{Actors, Parent, Rule}, Context);
		return Result.CanApply() || Result.Issue == EIssue::TargetBranch;
	}

	auto DEditorActorSubsystem::AttachActorsInternal(DLevel& Level, std::span<AActor* const> Actors, AActor* Parent,
		EAttachmentTransformRule Rule) -> bool
	{
		FScopedTransaction Scope("ActorAttachment", "Attach actors", nullptr);
		if (!Scope.IsOutstanding() || !CanEditActorLevel(&Level)) return false;
		TWeakObjectPtr<AActor> Destination(Parent);
		std::vector<TWeakObjectPtr<AActor>> Attached;
		const bool bChanged = SubmitAttachment(Level, Actors, [&](DSceneComponent& Root) {
			auto* Target = Destination.Get();
			if (!IsValid(Target) || Target->IsBeingDestroyed() || !Level.ContainsActor(Target)) return false;
			auto* ParentRoot = Target->GetRootComponent();
			if (!IsValid(ParentRoot) || WouldCreateCycle(*Root.GetOwner(), *Target)) return false;
			if (!ChangesAttachment(Root, *ParentRoot, Rule)) return false;
			Root.SetFlags(EObjectFlags::Transactional);
			(void)Root.Modify(false);
			if (!Root.AttachToComponent(ParentRoot, Rule)) return false;
			Attached.emplace_back(Root.GetOwner());
			return true;
		});
		if (bChanged && !Level.GetActorFolders().empty() && Destination.IsValid() && Level.ContainsActor(Destination.Get()))
		{
			const auto FolderId = ActorHierarchy::GetEffectiveFolder(Level, *Destination.Get());
			FActorFolderDelta Delta;
			std::vector<AActor*> Survivors;
			for (const auto& Entry : Attached)
				if (auto* Actor = Entry.Get(); Actor && Level.ContainsActor(Actor)) Survivors.push_back(Actor);
			if (FindFolderChanges(Level, Survivors, FolderId, false, &Delta)
				&& ApplyActorFolderMove(Level, Delta, FolderId, std::nullopt))
				Level.MarkPackageDirty();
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
			if (CheckActors(Level, Actors, true) != EIssue::None) return false;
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

	auto DEditorActorSubsystem::ApplyActorFolderMove(DLevel& Level, const FActorFolderDelta& Delta,
		FGuid FolderId, std::optional<EDetachmentTransformRule> DetachmentRule) -> bool
	{
		bool bChanged = false;
		std::vector<TWeakObjectPtr<AActor>> Members;
		for (auto* Actor : Delta.Changed)
		{
			if (!SetActorFolderId(*Actor, FolderId)) continue;
			bChanged = true;
			if (!ActorHierarchy::GetParent(*Actor)) Members.emplace_back(Actor);
		}
		for (const auto& Entry : Delta.DetachRoots)
		{
			auto* Actor = Entry.Get();
			if (!Actor || Actor->IsBeingDestroyed() || !Level.ContainsActor(Actor)) continue;
			if (auto* Root = Actor->GetRootComponent(); Root && Root->GetAttachParent())
			{
				RecordFolderEdit(*Root);
				bChanged |= Root->DetachFromComponent(*DetachmentRule);
			}
		}
		NotifyFolderMembers(Level, Members);
		return bChanged;
	}

	auto DEditorActorSubsystem::CreateActorFolder(DLevel& Level, FGuid ParentId, std::span<AActor* const> Actors,
		const FActorEditContext& Context) -> FGuid
	{
		return RunActorEdit(Context, &Level, nullptr, [&]() -> FGuid {
			if (!ActorHierarchy::HasFolder(Level, ParentId) || (!Actors.empty() && CheckActors(Level, Actors, false) != EIssue::None)) return {};
			FScopedTransaction Scope("ActorFolders", "Create actor folder", &Level);
			if (!Scope.IsOutstanding()) return {};
			const FGuid Id = FGuid::NewGuid();
			RecordFolderEdit(Level);
			Level.ActorFolders.push_back({Id, ParentId, UniqueFolderName(Level, ParentId, "New Folder")});
			FActorFolderDelta Delta;
			if (!Actors.empty() && FindFolderChanges(Level, Actors, Id, false, &Delta))
				ApplyActorFolderMove(Level, Delta, Id, std::nullopt);
			Level.MarkPackageDirty();
			FEditorSupportDelegates::ActorFolderChanged.Broadcast(Level, EActorFolderChange::Created, Id);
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
			Level.MarkPackageDirty();
			FEditorSupportDelegates::ActorFolderChanged.Broadcast(Level, EActorFolderChange::Renamed, FolderId);
			return true;
		});
	}

	auto DEditorActorSubsystem::MoveActorFolder(DLevel& Level, FGuid FolderId, FGuid ParentId,
		const FActorEditContext& Context) -> bool
	{
		const auto Result = ExecuteHierarchyCommand(Level, FMoveActorFolder{FolderId, ParentId}, Context);
		return Result.CanApply() || Result.Issue == EIssue::SameParent;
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
			std::vector<FGuid> Promoted;
			for (FActorFolder& Child : Level.ActorFolders)
			{
				if (Child.ParentId != FolderId) continue;
				Child.Name = UniqueFolderName(Level, ParentId, Child.Name, Child.Id);
				Child.ParentId = ParentId;
				Promoted.push_back(Child.Id);
			}
			FActorFolderDelta Delta;
			for (const auto& Actor : Level.GetActors())
				if (Actor && Actor->GetFolderId() == FolderId) Delta.Changed.push_back(Actor.Get());
			ApplyActorFolderMove(Level, Delta, ParentId, std::nullopt);
			Level.MarkPackageDirty();
			for (auto Id : Promoted)
				FEditorSupportDelegates::ActorFolderChanged.Broadcast(Level, EActorFolderChange::Moved, Id);
			FEditorSupportDelegates::ActorFolderChanged.Broadcast(Level, EActorFolderChange::Deleted, FolderId);
			return true;
		});
	}

	auto DEditorActorSubsystem::MoveActorsToFolder(DLevel& Level, std::span<AActor* const> Actors, FGuid FolderId,
		EDetachmentTransformRule Rule, const FActorEditContext& Context) -> bool
	{
		const auto Result = ExecuteHierarchyCommand(Level, FMoveActorsToFolder{Actors, FolderId, Rule}, Context);
		return Result.CanApply() || Result.Issue == EIssue::AlreadyInFolder;
	}
}
