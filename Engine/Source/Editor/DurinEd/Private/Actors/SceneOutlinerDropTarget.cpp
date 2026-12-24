#include "Actors/SceneOutlinerDropTarget.h"
#include "Actors/ActorHierarchyQuery.h"

#include "Engine/Actor.h"
#include "Engine/Level.h"

namespace Durin
{
	namespace
	{
		auto ParseDragDrop(const FSceneOutlinerDragDropOp& Operation) -> std::optional<FSceneOutlinerDragDropPayload>
		{
			if (!Operation.IsCurrent()) return {};
			auto* Level = Operation.Level.ResolveObjectPtr();
			if (!Level) return {};
			if (auto* Folder = dynamic_cast<const FActorFolderDragDropOp*>(&Operation))
			{
				if (!Folder->Folder.IsValid() || !ActorHierarchy::HasFolder(*Level, Folder->Folder)) return {};
				return FSceneOutlinerDragDropPayload{*Level, Folder->Folder};
			}
			auto* Drag = dynamic_cast<const FActorDragDropOp*>(&Operation);
			if (!Drag || Drag->Actors.empty()) return {};
			std::vector<AActor*> Actors;
			Actors.reserve(Drag->Actors.size());
			for (const auto& Key : Drag->Actors)
			{
				auto* Actor = Key.ResolveObjectPtr();
				if (!Level->ContainsActor(Actor)) return {};
				Actors.push_back(Actor);
			}
			return FSceneOutlinerDragDropPayload{*Level, std::move(Actors)};
		}
	}

	auto ISceneOutlinerDropTarget::Route(const FMonaDragDropOperation& Operation, bool Commit) const -> FValidation
	{
		auto* Drag = dynamic_cast<const FSceneOutlinerDragDropOp*>(&Operation);
		if (!Drag) return {};
		auto Payload = ParseDragDrop(*Drag);
		if (!Payload) return {FValidation::EResult::StaleSource};
		auto Result = ValidateDrop(*Payload);
		if (Commit && Result.IsValid())
		{
			auto Applied = OnDrop(*Payload, Result);
			if (!Applied) return {.Result = FValidation::EResult::CommandFailed, .RejectionReason = std::move(Applied.error())};
		}
		return Result;
	}

	auto FSceneOutlinerDragValidationInfo::GetText() const -> std::string
	{
		if (!RejectionReason.empty()) return RejectionReason;
		switch (Result)
		{
		case EResult::StaleSource: return "The dragged items are no longer available";
		case EResult::WrongLevel: return "The destination belongs to another level";
		case EResult::ReadOnly: return "The level is read-only";
		case EResult::InvalidTarget: return "The destination is no longer available";
		case EResult::SelectionChanged: return "The actor selection has changed";
		case EResult::Incompatible: return "Cannot move these items here";
		case EResult::CommandFailed: return "Could not apply the hierarchy change";
		case EResult::Attach: return "Attach to " + TargetName;
		case EResult::MoveActors: return IsLevelRoot ? "Move to level" : "Move to folder";
		case EResult::MoveFolder: return IsLevelRoot ? "Move folder to level" : "Move folder here";
		default: return {};
		}
	}

	auto FSceneOutlinerDragValidationInfo::UpdateDecorator(FMonaDragDropOperation& Operation) const -> void
	{
		if (auto* Decorator = dynamic_cast<FSceneOutlinerDragDropOp*>(&Operation))
		{
			if (IsValid()) Decorator->SetToolTip(GetText());
			else if (Result != EResult::Unsupported) Decorator->SetRejection(GetText());
		}
	}
}
