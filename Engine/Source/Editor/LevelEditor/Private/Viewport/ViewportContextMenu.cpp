#include "Viewport/ViewportContextMenu.h"

#include "DObject/Class.h"
#include "Engine/Actor.h"
#include "Engine/Level.h"
#include "Framework/Application/IMenu.h"
#include "Framework/MultiBox/MultiBoxBuilder.h"
#include "LevelEditorViewportPicking.h"
#include "Panels/ActorMenu.h"
#include "Widgets/MModalLayer.h"
#include "Widgets/MonaDeclarativeSyntax.h"
#include "Widgets/MWidget.h"
#include "Workspace/LevelEditorCommands.h"
#include "Workspace/LevelEditorContext.h"

namespace Durin::LevelEditor
{
	FViewportContextMenu::FViewportContextMenu()
		: Layer(MNew<MModalLayer>({}))
	{
	}

	auto FViewportContextMenu::GetLayer() const -> std::shared_ptr<MWidget>
	{
		return Layer;
	}

	auto FViewportContextMenu::Refresh(const FLevelEditorContext& Context, bool Visible) -> void
	{
		if (Layer->IsCollapsed() && Menu.expired()) Targets = {};
		else if (!Visible || !Targets->Matches(Context))
		{
			if (auto Active = Menu.lock()) Active->Dismiss();
			Layer->Close();
		}
	}

	auto FViewportContextMenu::Open(FLevelEditorContext& Context, const std::shared_ptr<const FLevelEditorCommands>& Commands,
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
		FMenuBuilder Builder(true, {});
		auto Action = [&](const char* Label, const std::shared_ptr<const FUICommandInfo>& Command) {
			auto& List = Command == Commands->FocusSelection ? Commands->Viewport : Commands->Outliner;
			auto Block = FMenuEntryBlock::FromCommand(std::shared_ptr<const FUICommandList>(Commands, &List), Command,
				[Current] { return bool(Current()); });
			Block.Label = std::string(Label);
			Builder.AddMenuEntry(std::move(Block));
		};
		if (Pick.Hit)
		{
			Action("Frame Selection", Commands->FocusSelection);
			Action("Copy", Commands->Copy);
			Action("Duplicate", Commands->Duplicate);
			Action(Commands->IsSelectionHidden(Context) ? "Show Selection" : "Hide Selection", Commands->ToggleVisibility);
			Builder.AddMenuEntry("Delete...", {}, {}, {[Current, Weak = std::weak_ptr(Layer),
				View = std::weak_ptr(Scene), Actors = Targets, &Context] {
				auto Host = Weak.lock();
				auto Image = View.lock();
				if (!Host || !Image || !Current()) return;
				AskDeleteActors(Host, Image, Image, *Actors, [Current, Actors, &Context] {
					if (auto Set = Current()) Set->ConfirmDelete(Context, *Actors);
				});
			}});
		}
		else
		{
			AddActorPicker(Builder, [Current, &Context](TObjectKey<DClass> Class) {
				if (auto Set = Current()) Set->CreateActor(Context, TObjectKey<DLevel>(Context.GetLevel()), Class);
			});
		}
		Action("Paste", Commands->Paste);
		Action("Show All", Commands->ShowAll);
		Scene->RequestFocus();
		Menu = Scene->PushMenu(Builder.MakeWidget(), Point);
	}
}
