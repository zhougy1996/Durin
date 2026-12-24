#pragma once

#include "CoreMinimal.h"
#include "Components/SceneComponent.h"
#include "DurinEdAPI.h"
#include "Misc/Guid.h"

namespace Durin
{
	class AActor;

	// Borrowed input for a single synchronous call. Never retain a command or reuse a preview as approval.
	struct FAttachActors
	{
		enum class EMode { SelectionRoots, ExplicitBatch };
		std::span<AActor* const> Actors;
		AActor* Parent;
		EAttachmentTransformRule Rule = EAttachmentTransformRule::KeepWorld;
		EMode Mode = EMode::SelectionRoots;
	};

	struct FMoveActorFolder
	{
		FGuid Folder, Parent;
	};

	struct FMoveActorsToFolder
	{
		std::span<AActor* const> Actors;
		FGuid Folder;
		EDetachmentTransformRule Rule = EDetachmentTransformRule::KeepWorld;
	};

	using FActorHierarchyCommand = std::variant<FAttachActors, FMoveActorFolder, FMoveActorsToFolder>;

	enum class EActorHierarchyIssue
	{
		None, AccessDenied, ReadOnly, EmptySelection, InvalidActor, WrongLevel, DuplicateActor,
		MissingRoot, TargetBranch, AttachmentCycle, AlreadyAttached, MissingFolder,
		FolderCycle, FolderNameConflict, SameParent, AlreadyInFolder, CommandFailed
	};

	struct FActorHierarchyResult
	{
		EActorHierarchyIssue Issue = EActorHierarchyIssue::None;
		std::string Detail;
		auto CanApply() const -> bool { return Issue == EActorHierarchyIssue::None; }
		DURINED_API auto GetText() const -> std::string;
	};
}
