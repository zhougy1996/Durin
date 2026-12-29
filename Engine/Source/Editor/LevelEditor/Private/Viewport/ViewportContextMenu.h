#pragma once

#include "CoreMinimal.h"
#include "Engine/Level.h"
#include "LevelEditorViewportPicking.h"
#include "Panels/ActorMenu.h"

namespace Durin::LevelEditor
{
	struct FViewportContextMenu
	{
		std::shared_ptr<MModalLayer> Layer = std::make_shared<MModalLayer>();
		std::shared_ptr<const FOutlinerActorTargets> Targets;

		auto Refresh(const FLevelEditorContext& Context, bool Visible) -> void
		{
			if (Layer->IsCollapsed()) Targets = {};
			else if (!Visible || !Targets->Matches(Context)) Layer->Close();
		}

		auto Open(FLevelEditorContext& Context, const std::shared_ptr<const FLevelEditorCommands>& Commands,
			const std::shared_ptr<MWidget>& Scene, FVector2f Point, const FViewportPickResult& Pick) -> void
		{
			if (!Commands || Pick.Status != EViewportPickStatus::Completed) return;
			auto* Level = Context.GetLevel();
			if (!Commands->CanEditLevel(Context, Level) || (Commands->BeforeEdit && !Commands->BeforeEdit())
				|| !Commands->CanEditLevel(Context, Level)) return;
			if (Pick.Hit)
			{
				auto* Actor = Pick.Hit->Actor.Get();
				if (!Actor || !Level->ContainsActor(Actor)) return;
				if (!Context.IsActorSelected(Actor)) Context.GetMutableSelectionSet().SelectActor(Actor);
				if (!Context.IsActorSelected(Actor)) return;
			}
			Targets = std::make_shared<const FOutlinerActorTargets>(FOutlinerActorTargets::Capture(Context));
			auto Current = [Weak = std::weak_ptr(Commands), Snapshot = Targets, &Context] {
				auto Set = Weak.lock();
				return Set && Snapshot->Matches(Context) ? Set : nullptr;
			};
			auto Box = std::make_shared<MActorMenu>();
			auto Action = [&](const char* Label, std::shared_ptr<const FUICommandInfo> Command) {
				auto Actions = [Command](const FLevelEditorCommands& Set) -> const FUICommandList& {
					return Command == Set.FocusSelection ? Set.Viewport : Set.Outliner;
				};
				Box->AddChild(Box->MakeEntry(Label, [Current, Command, Actions] {
					if (auto Set = Current()) Actions(*Set).TryExecuteAction(Command);
				}, Actions(*Commands).CanExecuteAction(Command)));
			};
			if (Pick.Hit)
			{
				Action("Frame Selection", Commands->FocusSelection);
				Action("Copy", Commands->Copy);
				Action("Duplicate", Commands->Duplicate);
				Action(Commands->IsSelectionHidden(Context) ? "Show Selection" : "Hide Selection", Commands->ToggleVisibility);
				Box->AddChild(Box->MakeEntry("Delete...", [Current, Weak = std::weak_ptr(Layer),
					View = std::weak_ptr(Scene), Actors = Targets, &Context] {
					auto Host = Weak.lock();
					auto Image = View.lock();
					if (!Host || !Image || !Current()) return;
					AskDeleteActors(Host, Image, Image, *Actors, [Current, Actors, &Context] {
						if (auto Set = Current()) Set->ConfirmDelete(Context, *Actors);
					});
				}));
			}
			else
			{
				Box->AddActorPicker([Current, &Context](TObjectKey<DClass> Class) {
					if (auto Set = Current()) Set->CreateActor(Context, TObjectKey<DLevel>(Context.GetLevel()), Class);
				});
			}
			Action("Paste", Commands->Paste);
			Action("Show All", Commands->ShowAll);
			Box->Open(Layer, Scene, Scene, Point);
		}
	};
}
