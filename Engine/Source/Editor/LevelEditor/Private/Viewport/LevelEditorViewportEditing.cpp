#include "Viewport/SelectEdMode.h"
#include "Actors/ActorHierarchyQuery.h"

#include "Transactions/Transactor.h"
#include "Transactions/Transaction.h"
#include "Viewport/LevelEditorViewportClient.h"
#include "Viewport/CombinedTransformGizmo.h"
#include "LevelEditorTransformTargets.h"
#include "ILevelEditor.h"
#include "ComponentElementSelection.h"
#include "Workspace/LevelEditorContext.h"
#include "Workspace/LevelEditorCommands.h"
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

		auto RouteViewportCommand(ILevelEditor& Host, FLevelEditorViewportClient& Client, FLevelEditorSelectionSet& Selection,
			const FLevelEditorCommands& Commands, FMonaInputChord Chord) -> bool
		{
			const auto Selected = FindElementVisualizer(Selection.GetSelectedComponent());
			const auto Command = Commands.Bindings.ResolveChord(Selected ? "ComponentVisualizer" : "Viewport", Chord);
			if (!Command) return false;
			if (Selected)
			{
				const auto* Interaction = Selected->GetInteraction();
				if (Command == Commands.InsertElement) return Interaction->HandleCommand(Host, EVisualizerCommand::Insert);
				if (Command == Commands.Duplicate && Interaction->HandleCommand(Host, EVisualizerCommand::Duplicate)) return true;
				if (Command == Commands.DeleteSelection && Interaction->HandleCommand(Host, EVisualizerCommand::Delete)) return true;
			}
			if (Client.TryGizmoCommand(Command)) return true;
			const auto Edit = Commands.ResolveActorEdit(Command);
			if (!Edit || (*Edit != EActorSelectionEdit::Paste && Selection.GetSelectedActors().empty()) || !Host.GetLevel()) return false;
			if (!EditActorSelection(*Edit, Host.GetActorEditor(), *Host.GetLevel(), Selection))
				Host.ReportEditError("Actor edit failed.");
			return true;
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
		std::vector<AActor*> Selected;
		for (const auto& Actor : Selection.GetSelectedActors())
			if (Actor) Selected.push_back(Actor.Get());
		for (auto* Actor : ActorHierarchy::SelectionRoots(Selected))
			if (!Actor->IsHidden() && Actor->GetRootComponent())
				Result.AddComponent(Actor->GetRootComponent(), {.bRecordComponentState = true});
		return Result;
	}

	auto DSelectEdMode::Tick(ILevelEditor& Host, FLevelEditorViewportClient& Client, const FSceneView& View,
		FLevelEditorViewportInput& Input, DTransactor* Transactions) -> bool
	{
		auto* Selection = Host.GetMutableSelectionSet();
		if (!Selection) return false;
		const auto Visualizer = SelectedElementVisualizer(Host);
		auto& Gizmo = Client.GetTransformGizmo();
		if (!Input.bWantTextInput && !Host.IsReadOnly() && !Gizmo.IsDragging() && !GUndo)
		{
			if (Visualizer && Input.bCancel)
			{
				FScopedTransaction Transaction("Clear Element Selection");
				Host.GetMutableElementSelection()->Clear();
				return true;
			}
			if (auto Commands = Client.GetCommands(); Commands && !Input.PressedKeys.empty())
			{
				const auto Handled = std::ranges::find_if(Input.PressedKeys, [&](EKey Key) {
					return RouteViewportCommand(Host, Client, *Selection, *Commands, {Key, Input.GetKeyModifiers()});
				});
				if (Handled != Input.PressedKeys.end())
				{
					Input.PressedKeys.erase(Handled);
					return true;
				}
			}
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
		if (Visualizer && !Gizmo.IsDragging() && Input.bFocusSelection && !Input.bWantTextInput && !Host.IsReadOnly())
		{
			FVector3 Center(0.0);
			uint32 Count = 0;
			for (const auto& Target : Targets.Targets)
				if (Target && Target->IsValid()) { Center += Target->GetTransform().Translation; ++Count; }
			if (Count) Client.FocusLocation(Center / static_cast<double>(Count));
			return true;
		}
		if (Gizmo.IsHovered() || Gizmo.IsDragging() || (bWasDragging && Input.bCancel))
		{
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
