#pragma once

#include "Actors/EditorActorSubsystem.h"
#include "Actors/SceneOutlinerDropTarget.h"
#include "Panels/WorldOutlinerHierarchy.h"
#include "Workspace/LevelEditorContext.h"

namespace Durin::LevelEditor
{
	// An invalid folder GUID denotes the level root. Actor keys never fall back to the root.
	class FActorHierarchyDropTarget final : public ISceneOutlinerDropTarget
	{
	public:
		using FDestination = std::variant<TObjectKey<AActor>, FGuid>;
		FActorHierarchyDropTarget(FLevelEditorContext& InContext, FDestination InDestination)
			: Context(InContext), Level(InContext.GetLevel()), Destination(InDestination) {}

		EAttachmentTransformRule AttachmentRule = EAttachmentTransformRule::KeepWorld;
		EDetachmentTransformRule DetachmentRule = EDetachmentTransformRule::KeepWorld;

		// Settle Details only on delivery. Drop resolves the snapshot again after that callback.
		auto Deliver(const FMonaDragDropOperation& Operation, FWorldOutlinerHierarchy& Hierarchy,
			const std::function<bool()>& BeforeEdit) const -> bool
		{
			if (BeforeEdit && !BeforeEdit()) return false;
			if (Hierarchy.GetLevelKey() != Level) return false;
			const auto Result = Drop(Operation);
			if (!Result.IsValid())
			{
				Context.SetError(Result.GetText());
				return false;
			}
			if (const auto* Folder = std::get_if<FGuid>(&Destination))
			{
				if (Folder->IsValid()) Hierarchy.SetExpanded(*Folder, true);
				else Hierarchy.SetExpanded(FWorldOutlinerHierarchyModel::LevelRootKey, true);
			}
			else if (auto Id = Hierarchy.FindId(std::get<TObjectKey<AActor>>(Destination).ResolveObjectPtr()))
				Hierarchy.SetExpanded(Id, true);
			return true;
		}

	private:
		using EResult = ESceneOutlinerDropCompatibility;

		auto MakeCommand(const FPayload& Payload) const -> FActorHierarchyCommand
		{
			if (auto* Moving = std::get_if<FGuid>(&Payload.Items))
				return FMoveActorFolder{*Moving, std::get<FGuid>(Destination)};
			const auto& Actors = std::get<std::vector<AActor*>>(Payload.Items);
			if (auto* Folder = std::get_if<FGuid>(&Destination))
				return FMoveActorsToFolder{Actors, *Folder, Folder->IsValid() ? EDetachmentTransformRule::KeepWorld : DetachmentRule};
			return FAttachActors{Actors, std::get<TObjectKey<AActor>>(Destination).ResolveObjectPtr(), AttachmentRule};
		}

		auto ValidateDrop(const FPayload& Payload) const -> FValidation override
		{
			if (Level.ResolveObjectPtr() != &Payload.Level || !Context.IsCurrentLevel(&Payload.Level)) return {EResult::WrongLevel};
			const auto* Editor = Context.GetActorEditor();
			if (!Editor) return {EResult::InvalidTarget};
			const auto* Folder = std::get_if<FGuid>(&Destination);
			if (auto* Actors = std::get_if<std::vector<AActor*>>(&Payload.Items))
			{
				const auto& Selected = Context.GetSelectedActors();
				if (Actors->size() != Selected.size()) return {EResult::SelectionChanged};
				for (size_t I = 0; I < Actors->size(); ++I)
					if ((*Actors)[I] != Selected[I].Get()) return {EResult::SelectionChanged};
			}
			else if (!Folder) return {EResult::Incompatible};

			const auto Command = MakeCommand(Payload);
			const auto Check = Editor->ValidateHierarchyCommand(Payload.Level, Command, {Context.IsReadOnly()});
			if (!Check.CanApply())
			{
				const auto Result = Check.Issue == EActorHierarchyIssue::ReadOnly ? EResult::ReadOnly : EResult::Incompatible;
				return {.Result = Result, .RejectionReason = Check.GetText()};
			}
			if (auto* Attach = std::get_if<FAttachActors>(&Command)) return {EResult::Attach, Attach->Parent->GetActorLabel()};
			return {std::holds_alternative<FMoveActorFolder>(Command) ? EResult::MoveFolder : EResult::MoveActors, {}, !Folder->IsValid()};
		}

		auto OnDrop(const FPayload& Payload, const FValidation&) const -> std::expected<void, std::string> override
		{
			const auto Result = Context.GetActorEditor()->ExecuteHierarchyCommand(Payload.Level, MakeCommand(Payload), {Context.IsReadOnly()});
			if (!Result.CanApply()) return std::unexpected(Result.GetText());
			return {};
		}

		FLevelEditorContext& Context;
		TObjectKey<DLevel> Level;
		FDestination Destination;
	};
}
