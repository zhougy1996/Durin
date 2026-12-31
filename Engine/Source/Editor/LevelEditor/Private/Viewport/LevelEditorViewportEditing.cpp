#include "Viewport/SelectEdMode.h"

#include "EditorModeManager.h"
#include "Actors/ActorHierarchyQuery.h"
#include "Components/SceneComponent.h"
#include "Templates/GuardValue.h"
#include "Viewport/TransformGizmoFrameMapping.h"
#include "Transactions/Transactor.h"
#include "Transactions/Transaction.h"
#include "Viewport/LevelEditorViewportClient.h"
#include "Viewport/TransformGizmo.h"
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
			const FLevelEditorCommands& Commands, FInputChord Chord) -> bool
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

		auto GetActorWidget(const ILevelEditor& Editor, FTransform& Frame, FQuat& ParentRotation) -> std::vector<AActor*>
		{
			const auto* Selection = Editor.GetSelectionSet();
			if (!Selection) return {};
			std::vector<AActor*> Selected;
			for (const auto& Actor : Selection->GetSelectedActors())
				if (Actor) Selected.push_back(Actor.Get());
			auto Roots = ActorHierarchy::SelectionRoots(Selected);
			std::erase_if(Roots, [](const auto* Actor) { return Actor->IsHidden() || !Actor->GetRootComponent(); });
			if (Roots.empty()) return {};
			for (const auto* Actor : Roots) Frame.Translation += Actor->GetRootComponent()->GetWorldTransform().Translation;
			Frame.Translation /= static_cast<double>(Roots.size());
			auto* Primary = Selection->GetPrimarySelectedActor();
			if (!Primary || Primary->IsHidden() || !Primary->GetRootComponent()) Primary = Roots.front();
			Frame.Rotation = Primary->GetRootComponent()->GetWorldRotation();
			if (auto* Parent = Primary->GetRootComponent()->GetAttachParent()) ParentRotation = Parent->GetWorldRotation();
			return Roots;
		}
	}

	void FLevelEditorViewportClient::FinishTransform(bool bCancel)
	{
		auto& Gizmo = GetTransformGizmo();
		if (!Gizmo.IsDragging()) return;
		if (!bCancel && std::ranges::any_of(DraggedActors, [](const auto& Entry) { return !Entry.Root.IsValid(); }))
			bCancel = true;
		Gizmo.EndDrag(bCancel);
		VisualizerDrag.reset();
		DraggedActors.clear();
		if (bCancel && TransformTransaction && TransformTransaction->IsRecording())
		{
			GUndo->Apply();
			TransformTransaction->Cancel();
		}
		TransformTransaction.reset();
	}

	void FLevelEditorViewportClient::EndModeTransform(bool bCancel)
	{
		if (bUpdatingTransform) return;
		const TGuardValue Guard(bUpdatingTransform, true);
		FinishTransform(bCancel);
	}

	bool FLevelEditorViewportClient::ApplyActorTransform()
	{
		const auto& Gizmo = GetTransformGizmo();
		const FFrameMapping Mapping(Gizmo.GetDragFrame(), Gizmo.GetDragStart());
		for (const auto& Entry : DraggedActors)
		{
			auto* Root = Entry.Root.Get();
			auto* Owner = Root ? Root->GetOwner() : nullptr;
			if (!Owner || Owner->GetRootComponent() != Root) return false;
			FTransform World;
			if (!Mapping.ToWorld(Entry.Relative, World)) return false;
			if (SameTransform(World, Root->GetWorldTransform())) continue;
			if (TransformTransaction && !Root->IsTemplateObject()) Root->SetFlags(EObjectFlags::Transactional);
			if (!Root->Modify() && TransformTransaction) return false;
			if (!Entry.Root.IsValid()) return false;
			Root->SetWorldTransform(World);
		}
		return true;
	}

	bool FLevelEditorViewportClient::UpdateTransformHandles(ILevelEditor& Editor, const FSceneView& View,
		const FLevelEditorViewportInput& Input, DTransactor* Transactions, const IComponentVisualizerInteraction* Interaction)
	{
		auto& Gizmo = GetTransformGizmo();
		Gizmo.HideHandles();
		if (Editor.IsReadOnly()) return false;
		FTransform Frame;
		FQuat ParentRotation = FQuatConstants::Identity;
		std::vector<AActor*> Roots;
		if (Interaction)
		{
			if (!Interaction->CanUseWidgetMode(Editor, Gizmo.GetMode(), false)) return false;
			const auto Widget = Interaction->GetWidgetTransform(Editor);
			if (!Widget) return false;
			Frame = *Widget;
		}
		else
		{
			Roots = GetActorWidget(Editor, Frame, ParentRotation);
			if (Roots.empty()) return false;
		}

		Gizmo.SetFrame(View, Frame, ParentRotation);
		if (!Input.bHovered || Input.bCancel || Input.bWantTextInput || GUndo
			|| (Transactions && ResolveEditorTransactor(true).value_or(nullptr) != Transactions)) return false;
		const auto Hit = Gizmo.HitTest(View, Input.MousePosition);
		if (!Hit) return false;
		Gizmo.Hovered = Hit->Handle;
		if (!Input.bLeftMousePressed) return false;
		if (Input.bAlt && (!Interaction || !Transactions || !Interaction->CanUseWidgetMode(Editor, Gizmo.GetMode(), true))) return false;
		Gizmo.Active = FTransformGizmo::FDrag{*Hit, Frame, Frame};

		const auto Mode = Gizmo.GetMode();
		std::string Action = Mode == ETransformGizmoMode::Translate ? "Translate" : Mode == ETransformGizmoMode::Rotate ? "Rotate" : "Scale";
		if (!Interaction)
		{
			Action += Roots.size() == 1 ? std::format(" '{}'", Roots.front()->GetActorLabel()) : std::format(" {} Actors", Roots.size());
			for (auto* Actor : Roots)
			{
				auto* Root = Actor->GetRootComponent();
				DraggedActors.push_back({TWeakObjectPtr<DSceneComponent>(Root), FTransform::MakeRelative(Root->GetWorldTransform(), Frame)});
			}
		}
		if (Transactions)
		{
			TransformTransaction = std::make_unique<FScopedTransaction>(*Transactions, "TransformGizmo", Action);
			if (!TransformTransaction->IsRecording()) throw std::runtime_error("Unable to start a transform transaction.");
		}
		if (Interaction)
		{
			VisualizerDrag = Interaction->BeginDrag(Editor, Frame, Input.bAlt);
			if (!VisualizerDrag) throw std::runtime_error("Unable to begin the component transform.");
		}
		return true;
	}

	bool FLevelEditorViewportClient::UpdateTransform(ILevelEditor& Editor, const FSceneView& View,
		const FLevelEditorViewportInput& Input, DTransactor* Transactions, const IComponentVisualizerInteraction* Interaction)
	{
		if (bUpdatingTransform) return true;
		const TGuardValue Guard(bUpdatingTransform, true);
		auto& Gizmo = GetTransformGizmo();
		try
		{
			if (Gizmo.IsDragging())
			{
				if (Input.bCancel || Editor.IsReadOnly() || (VisualizerDrag && !VisualizerDrag->IsValid())
					|| (TransformTransaction ? !TransformTransaction->IsRecording() : GUndo != nullptr))
				{
					FinishTransform(true);
					return true;
				}
				if (Input.bLeftMouseDown)
				{
					if (!Gizmo.Drag(View, Input.MousePosition, Input.bCtrl)) return true;
					if (VisualizerDrag) VisualizerDrag->Apply(Gizmo.GetDragFrame());
					else if (!ApplyActorTransform()) throw std::runtime_error("Unable to transform the selected Actors.");
					return true;
				}
				FinishTransform(false);
				return true;
			}
			return UpdateTransformHandles(Editor, View, Input, Transactions, Interaction);
		}
		catch (const std::exception& Error)
		{
			FinishTransform(true);
			Editor.ReportEditError(Error.what());
			return true;
		}
	}

	void FLevelEditorViewportClient::ProcessInput(ILevelEditor& Host, FEditorModeTools& Modes, DTransactor* Transactions,
		FLevelEditorViewportInput& Input, uint32 Width, uint32 Height)
	{
		auto* Level = Host.GetLevel();
		if (Level != CurrentLevel) InitializeForLevel(Level);
		const bool bCaptured = TransformGizmo.IsDragging();
		if (const auto Bindings = GetCommands())
		{
			const auto Pressed = [&](const std::shared_ptr<const FUICommandInfo>& Command) {
				return Command->ActiveChord.Mods == Input.GetKeyModifiers()
					&& std::ranges::contains(Input.PressedKeys, Command->ActiveChord.Key);
			};
			if (Pressed(Bindings->Cancel))
			{
				if (!bCaptured && IsCapturingBuffers()) CancelBufferCapture();
				else Input.bCancel = true;
			}
			if (Input.bFocused && !Input.bRightMouseDown && !Input.bMiddleMouseDown && !GUndo)
				Input.bFocusSelection = Pressed(Bindings->FocusSelection);
			else Input.PressedKeys.clear();
		}
		const bool bOverview = IsBufferVisualizationModeSelected({});
		const auto Dispatch = [&] {
			FSceneView View;
			if (!BuildViewMatrices(Width, Height, View)) return false;
			if (!bCaptured && Input.bHovered) UpdateHoveredVisualizationWithView(Level, View, Input.MousePosition);
			else if (!Input.bHovered) UpdateHoveredVisualization(nullptr, {}, {});
			return Modes.Tick(Host, *this, View, Input, Transactions);
		};

		// A captured release belongs to the drag even after Tick ends it.
		const bool bPointerFirst = bCaptured || (!bOverview && Input.bLeftMousePressed);
		if (bPointerFirst && (Dispatch() || bCaptured))
		{
			ResetNavigation();
			return;
		}
		const auto* Elements = Host.GetElementSelection();
		const auto* Selection = Host.GetSelectionSet();
		auto* Actor = Selection && (!Elements || Elements->GetElements().empty()) ? Selection->GetPrimarySelectedActor() : nullptr;
		Update(Level, Actor, Input);
		if (!bOverview && !bPointerFirst) Dispatch();
	}

	auto DSelectEdMode::Tick(ILevelEditor& Host, FLevelEditorViewportClient& Client, const FSceneView& View,
		FLevelEditorViewportInput& Input, DTransactor* Transactions) -> bool
	{
		if (Client.GetTransformGizmo().IsDragging()) return Client.UpdateTransform(Host, View, Input, Transactions);
		auto* Selection = Host.GetMutableSelectionSet();
		if (!Selection) return false;
		const auto Visualizer = SelectedElementVisualizer(Host);
		if (!Input.bWantTextInput && !Host.IsReadOnly() && !GUndo)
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
		const bool bPick = Input.bHovered && Input.bLeftMousePressed && !Input.bAlt
			&& !Input.bCancel && !Input.bWantTextInput && !Host.IsReadOnly();
		if (bPick && (!Visualizer || Input.bCtrl || Input.bLeftMouseDoubleClicked))
		{
			Pick = Client.PickViewport(Host.GetLevel(), View, Input.MousePosition);
			if (SelectVisualizerElement(Host, *Pick, View, Input)) return true;
		}
		const auto* Interaction = Visualizer && !Host.IsReadOnly() ? Visualizer->GetInteraction() : nullptr;
		if (Client.UpdateTransform(Host, View, Input, Transactions, Interaction)) return true;
		if (Interaction && Input.bFocusSelection && !Input.bWantTextInput)
		{
			if (const auto Frame = Interaction->GetWidgetTransform(Host)) Client.FocusLocation(Frame->Translation);
			return true;
		}
		if (!bPick) return false;
		if (!Pick)
		{
			Pick = Client.PickViewport(Host.GetLevel(), View, Input.MousePosition);
			if (SelectVisualizerElement(Host, *Pick, View, Input)) return true;
		}
		ApplyResult(Host, *Pick, Input.bCtrl);
		return true;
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
