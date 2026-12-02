#include "Viewport/SelectEdMode.h"

#include "Transactions/Transaction.h"
#include "Viewport/LevelEditorViewportClient.h"
#include "Viewport/CombinedTransformGizmo.h"
#include "LevelEditorTransformTargets.h"
#include "ILevelEditor.h"
#include "ComponentElementSelection.h"
#include "Actors/EditorActorSubsystem.h"
#include "Engine/Actor.h"
#include "LevelEditorSelectionSet.h"

namespace Durin::LevelEditor
{
	auto MakeActorTransformGizmoTargets(const FLevelEditorSelectionSet& Selection) -> FTransformGizmoTargetSet
	{
		FTransformGizmoTargetSet Result;
		Result.CollectionLabel = "Actors";
		for (const TObjectPtr<AActor>& ActorPtr : Selection.GetSelectedActors())
		{
			AActor* Actor = ActorPtr.Get();
			if (!Actor || Actor->IsHidden() || !Actor->GetRootComponent()) continue;
			bool bSelectedAncestor = false;
			for (AActor* Parent = Actor->GetAttachParentActor(); Parent; Parent = Parent->GetAttachParentActor())
				if (Selection.IsActorSelected(Parent)) { bSelectedAncestor = true; break; }
			if (!bSelectedAncestor) Result.AddComponent(Actor->GetRootComponent(), {.bRecordComponentState = true});
		}
		return Result;
	}

	auto DSelectEdMode::Tick(ILevelEditor& Host, FLevelEditorViewportClient& Client, const FSceneView& View,
		FLevelEditorViewportInput& Input, DTransactor* Transactions) -> bool
	{
		auto* Selection = Host.GetMutableSelectionSet();
		if (!Selection) return false;
		if (!Host.IsReadOnly() && Host.GetLevel() && !Selection->GetSelectedActors().empty() && (Input.bDuplicate || Input.bDelete))
		{
			std::vector<AActor*> Actors;
			for (const auto& Actor : Selection->GetSelectedActors()) Actors.push_back(Actor.Get());
			const bool bDuplicate = Input.bDuplicate;
			auto* Editor = Host.GetActorEditor();
			if (!Editor) Host.ReportEditError("Actor editing service is unavailable.");
			else if (bDuplicate)
			{
				const auto Copies = Editor->DuplicateActors(*Host.GetLevel(), Actors, {Host.IsReadOnly()});
				if (Copies.empty()) Host.ReportEditError("Actor duplication failed.");
				else
				{
					Actors.clear();
					for (const auto& Actor : Copies) Actors.push_back(Actor.Get());
					Selection->SetSelectedActors(Actors);
				}
			}
			else if (Editor->DestroyActors(*Host.GetLevel(), Actors, {Host.IsReadOnly()})) Selection->SetSelectedActors({});
			else Host.ReportEditError("Actor deletion failed.");
			Input.bDuplicate = Input.bDelete = false;
			return true;
		}
		const FTransformGizmoTargetSet Targets = GetGizmoTargets(Host);
		if (!Client.GetTransformGizmo().Update(Targets, View, Input, Transactions))
			Host.ReportEditError("Unable to apply or restore the transform gesture.");
		if (Client.GetTransformGizmo().IsHovered() || Client.GetTransformGizmo().IsDragging())
		{
			return true;
		}
		if (!Input.bRequestSelection) return false;
		ApplyResult(Host, Client.PickViewport(Host.GetLevel(), View, Input.MousePosition), Input.bCtrl);
		return true;
	}

	auto DSelectEdMode::GetGizmoTargets(const ILevelEditor& Host) const -> FTransformGizmoTargetSet
	{
		const auto* Selection = Host.GetSelectionSet();
		return Selection ? MakeActorTransformGizmoTargets(*Selection) : FTransformGizmoTargetSet{};
	}

	auto DSelectEdMode::ApplyResult(ILevelEditor& Host, const FViewportPickResult& Result, bool bCtrl) -> bool
	{
		auto* Selection = Host.GetMutableSelectionSet();
		if (!Selection || Result.Status != EViewportPickStatus::Completed) return false;
		if (!Result.Hit)
		{
			Selection->ClearSelection();
			return true;
		}
		AActor* Actor = Result.Hit->Actor.Get();
		DActorComponent* Component = Result.Hit->Component.Get();
		if (!Actor || !Component) return false;
		if (Result.Hit->Kind == EViewportPickHitKind::SceneGeometry)
		{
			if (bCtrl) Selection->ToggleActorSelection(Actor);
			else Selection->SelectActor(Actor);
			return true;
		}
		if (!Selection->IsActorSelected(Actor)) Selection->SelectActor(Actor);
		if (auto* Elements = Host.GetMutableElementSelection(); Elements && Result.Hit->Element.IsValid())
			Elements->Select(Component, Result.Hit->Element);
		else
			Selection->SelectComponent(Component);
		return true;
	}

	bool DSelectEdMode::CanActivate(const ILevelEditor& Editor) const
	{
		return Editor.GetSelectionSet() != nullptr;
	}
} // namespace Durin::LevelEditor
