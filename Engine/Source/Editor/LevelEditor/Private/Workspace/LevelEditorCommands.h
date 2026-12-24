#pragma once

#include "Application/MonaUICommandList.h"
#include "Engine/Actor.h"
#include "Editor/PlayWorldCommands.h"
#include "Workspace/LevelEditorContext.h"

namespace Durin::LevelEditor
{
	// One typed command set per workspace. Both window backends read the same live handles.
	struct FLevelEditorCommands
	{
		FMonaInputBindingManager Bindings;
		FPlayWorldBindings Play{Bindings};
		FMonaUICommandList Viewport;
		FMonaUICommand Translate, Rotate, Scale, Cancel, InsertElement;
		FMonaUICommand FocusSelection, Search, ExpandAll, CollapseAll, ClearFilter, SelectAll;
		FMonaUICommand Rename, ToggleVisibility, ShowAll, Copy, Paste, Duplicate, DeleteSelection;

		auto ResolveActorEdit(const FMonaUICommand& Command) const -> std::optional<EActorSelectionEdit>
		{
			if (!Command) return {};
			if (Command == Copy) return EActorSelectionEdit::Copy;
			if (Command == Paste) return EActorSelectionEdit::Paste;
			if (Command == Duplicate) return EActorSelectionEdit::Duplicate;
			if (Command == DeleteSelection) return EActorSelectionEdit::Delete;
			return {};
		}

		FLevelEditorCommands(FLevelEditorContext& Context, std::function<void(const AActor*)> Focus)
		{
			Bindings.RegisterContext({"LevelEditor", "PlayWorld"});
			Bindings.RegisterContext({"Viewport", "LevelEditor"});
			Bindings.RegisterContext({"ComponentVisualizer", "Viewport"});
			Translate = Bindings.RegisterCommand("Viewport", "Translate", {EKey::W});
			Rotate = Bindings.RegisterCommand("Viewport", "Rotate", {EKey::E});
			Scale = Bindings.RegisterCommand("Viewport", "Scale", {EKey::R});
			Cancel = Bindings.RegisterCommand("Viewport", "Cancel", {EKey::Escape});
			InsertElement = Bindings.RegisterCommand("ComponentVisualizer", "Insert", {EKey::Insert});
			Bindings.RegisterContext({"Outliner", "LevelEditor"});
			FocusSelection = Bindings.RegisterCommand("LevelEditor", "FocusSelection", {EKey::F});
			constexpr auto Ctrl = EKeyModFlags::Control;
			Copy = Bindings.RegisterCommand("LevelEditor", "Copy", {EKey::C, Ctrl});
			Paste = Bindings.RegisterCommand("LevelEditor", "Paste", {EKey::V, Ctrl});
			Duplicate = Bindings.RegisterCommand("LevelEditor", "Duplicate", {EKey::D, Ctrl});
			DeleteSelection = Bindings.RegisterCommand("LevelEditor", "Delete", {EKey::Delete});
			auto Register = [this](const char* Name, FMonaInputChord Chord = {}) {
				return Bindings.RegisterCommand("Outliner", Name, Chord);
			};
			Search = Register("Search", {EKey::F, Ctrl});
			ExpandAll = Register("ExpandAll");
			CollapseAll = Register("CollapseAll");
			ClearFilter = Register("ClearFilter");
			SelectAll = Register("SelectAll", MonaSelectAllChord);
			Rename = Register("Rename", {EKey::F2});
			ToggleVisibility = Register("ToggleVisibility", {EKey::H});
			ShowAll = Register("ShowAll", {EKey::H, Ctrl});
			if (Focus)
				Viewport.MapAction(FocusSelection, {
					[&Context, Focus = std::move(Focus)] { Focus(Context.GetPrimarySelectedActor()); },
					[&Context] {
						const auto* Actor = Context.GetPrimarySelectedActor();
						return Actor && Context.IsCurrentLevel(Context.GetLevel()) && Actor->GetLevel() == Context.GetLevel();
					}});
		}
	};
}
