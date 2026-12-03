#include "Viewport/SelectEdMode.h"

#include "Transactions/Transactor.h"
#include "Viewport/LevelEditorViewportClient.h"
#include "Viewport/CombinedTransformGizmo.h"
#include "LevelEditorTransformTargets.h"
#include "ILevelEditor.h"
#include "ComponentElementSelection.h"
#include "Actors/EditorActorSubsystem.h"
#include "Engine/Actor.h"
#include "LevelEditorSelectionSet.h"
#include "LevelEditorCustomizations.h"

namespace Durin::LevelEditor
{
	namespace
	{
		auto FindElementVisualizer(DActorComponent* Component) -> std::shared_ptr<IComponentEditorVisualizer>
		{
			if (!Component) return {};
			auto Visualizer = FLevelEditorCustomizationRegistry::Get().FindComponentVisualizer(Component->GetClass());
			return Visualizer && Visualizer->GetInteraction() ? Visualizer : nullptr;
		}

		auto SelectedElementVisualizer(const ILevelEditor& Host) -> std::shared_ptr<IComponentEditorVisualizer>
		{
			const auto* Elements = Host.GetElementSelection();
			if (!Elements || Elements->GetElements().empty()) return {};
			return FindElementVisualizer(Elements->GetSelectedComponent());
		}

		auto SelectVisualizerElement(ILevelEditor& Host, const FViewportPickResult& Pick, const FSceneView& View, const FLevelEditorViewportInput& Input) -> bool
		{
			if (Host.IsReadOnly() || Pick.Status != EViewportPickStatus::Completed || !Pick.Hit || !Pick.Hit->Element.IsValid()) return false;
			auto* Component = Pick.Hit->Component.Get();
			if (const auto Visualizer = FindElementVisualizer(Component))
			{
				Visualizer->GetInteraction()->HandleElementClick(Host, *Component, Pick.Hit->Element, View, Input);
				return true;
			}
			return false;
		}
	}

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
		const auto Visualizer = SelectedElementVisualizer(Host);
		auto& Gizmo = Client.GetTransformGizmo();
		if (!Input.PressedKeys.empty() && !Host.IsReadOnly() && !Gizmo.IsDragging())
		{
			if (const auto Selected = FindElementVisualizer(Selection->GetSelectedComponent()))
			{
				const auto Handled = std::ranges::find_if(Input.PressedKeys, [&](EKey Key) {
					return Selected->GetInteraction()->HandleInputKey(Host, Key, Input.GetKeyModifiers());
				});
				if (Handled != Input.PressedKeys.end())
				{
					Input.PressedKeys.erase(Handled);
					return true;
				}
			}
		}
		if (Visualizer && Input.bCancel && !Gizmo.IsDragging() && !Host.IsReadOnly())
		{
			FScopedTransaction Transaction("Clear Element Selection");
			Host.GetMutableElementSelection()->Clear();
			return true;
		}
		const bool bDuplicate = Input.bCtrl && std::ranges::contains(Input.PressedKeys, EKey::D);
		if (!Host.IsReadOnly() && !Gizmo.IsDragging() && Host.GetLevel() && !Selection->GetSelectedActors().empty()
			&& (bDuplicate || std::ranges::contains(Input.PressedKeys, EKey::Delete)))
		{
			std::vector<AActor*> Actors;
			for (const auto& Actor : Selection->GetSelectedActors()) Actors.push_back(Actor.Get());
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
			std::erase(Input.PressedKeys, bDuplicate ? EKey::D : EKey::Delete);
			return true;
		}
		// An actor pivot can overlap its first control point. Give that initial pick
		// (and Ctrl multi-selection) priority over starting a gizmo drag.
		std::optional<FViewportPickResult> Pick;
		if (Input.bRequestSelection && !Host.IsReadOnly() && !Gizmo.IsDragging() && (!Visualizer || Input.bCtrl || Input.bLeftMouseDoubleClicked))
		{
			Pick = Client.PickViewport(Host.GetLevel(), View, Input.MousePosition);
			if (SelectVisualizerElement(Host, *Pick, View, Input)) return true;
		}
		const auto Targets = Visualizer && !Host.IsReadOnly()
			? Visualizer->GetInteraction()->GetGizmoTargets(Host) : MakeActorTransformGizmoTargets(*Selection);
		const bool bWasDragging = Gizmo.IsDragging();
		std::shared_ptr<const IComponentVisualizerInteraction> Interaction;
		if (Visualizer && !Host.IsReadOnly())
			Interaction = {Visualizer, Visualizer->GetInteraction()};
		if (!Gizmo.Update(Targets, View, Input, Transactions, std::move(Interaction), &Host, &Client))
			Host.ReportEditError("Unable to apply or restore the transform gesture.");
		if (Gizmo.IsHovered() || Gizmo.IsDragging() || (bWasDragging && Input.bCancel))
		{
			return true;
		}
		if (Visualizer && Input.bFocusSelection && !Input.bWantTextInput && !Host.IsReadOnly())
		{
			FVector3 Center(0.0);
			uint32 Count = 0;
			for (const auto& Target : Targets.Targets)
				if (Target && Target->IsValid()) { Center += Target->GetTransform().Translation; ++Count; }
			if (Count) Client.FocusLocation(Center / static_cast<double>(Count));
			return true;
		}
		if (!Input.bRequestSelection) return false;
		if (!Pick)
		{
			Pick = Client.PickViewport(Host.GetLevel(), View, Input.MousePosition);
			if (SelectVisualizerElement(Host, *Pick, View, Input)) return true;
		}
		ApplyResult(Host, *Pick, Input.bCtrl);
		return true;
	}

	auto DSelectEdMode::GetGizmoTargets(const ILevelEditor& Host) const -> FTransformGizmoTargetSet
	{
		if (!Host.IsReadOnly())
			if (const auto Visualizer = SelectedElementVisualizer(Host)) return Visualizer->GetInteraction()->GetGizmoTargets(Host);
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
