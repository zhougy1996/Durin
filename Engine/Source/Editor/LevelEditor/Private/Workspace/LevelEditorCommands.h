#pragma once

#include "Framework/Commands/UICommandList.h"
#include "DObject/ObjectKey.h"
#include "Engine/Actor.h"
#include "Editor/PlayWorldCommands.h"
#include "Misc/Guid.h"
#include "Workspace/LevelEditorContext.h"

namespace Durin { struct FAssetImportReport; class FComponentCreation; }
namespace Durin::AssetForge::Builtins { struct FSceneMeshInstance; }

namespace Durin::LevelEditor
{
	class FWorldOutlinerHierarchy;
	class FWorldOutlinerRowSelection;

	// An empty folder GUID denotes the level root. A retired Actor key stays an Actor.
	using FOutlinerRowKey = std::variant<TObjectKey<AActor>, FGuid>;

	struct FLevelRenameTarget
	{
		TObjectKey<DLevel> Level;
		FOutlinerRowKey Item;
		TObjectKey<DActorComponent> Component;

		static auto Selected(const FLevelEditorContext& Context, const FWorldOutlinerRowSelection& Rows) -> FOutlinerRowKey;
		auto CurrentName(const FLevelEditorContext& Context) const -> std::optional<std::string>;
		auto Title() const -> const char*;
	};

	struct FOutlinerActorTargets
	{
		TObjectKey<DLevel> Level;
		std::vector<TObjectKey<AActor>> Actors;

		static auto Capture(const FLevelEditorContext& Context) -> FOutlinerActorTargets;
		auto Matches(const FLevelEditorContext& Context) const -> bool;
	};

	// One typed command set per workspace. Both window backends read the same live handles.
	struct FLevelEditorCommands
	{
		FInputBindingManager Bindings;
		FPlayWorldBindings Play{Bindings};
		std::weak_ptr<const FUICommandList> WorkspaceCommands;
		auto CaptureTarget() const -> FUICommandList::FGuard
		{
			if (auto Workspace = WorkspaceCommands.lock()) return Workspace->CaptureTarget();
			return {};
		}
		FUICommandList Viewport;
		FUICommandList Outliner;
		std::shared_ptr<const FUICommandInfo> Translate, Rotate, Scale, Cancel, InsertElement;
		std::shared_ptr<const FUICommandInfo> FocusSelection, Search, ExpandAll, CollapseAll, ClearFilter, SelectAll;
		std::shared_ptr<const FUICommandInfo> Rename, ToggleVisibility, ShowAll, Copy, Paste, Duplicate, DeleteSelection;
		std::shared_ptr<const FUICommandInfo> ComponentSelectAll, ComponentRename, ComponentBackspace, ComponentDetach, ComponentMakeRoot, ComponentAdd;

		auto ResolveActorEdit(const std::shared_ptr<const FUICommandInfo>& Command) const -> std::optional<EActorSelectionEdit>
		{
			if (!Command) return {};
			if (Command == Copy) return EActorSelectionEdit::Copy;
			if (Command == Paste) return EActorSelectionEdit::Paste;
			if (Command == Duplicate) return EActorSelectionEdit::Duplicate;
			if (Command == DeleteSelection) return EActorSelectionEdit::Delete;
			return {};
		}

		struct FActorType
		{
			TObjectKey<DClass> Class;
			std::string Label;
		};
		static auto CanEditLevel(const FLevelEditorContext& Context, const DLevel* Level) -> bool;
		static auto PlaceSceneInstances(const FLevelEditorContext& Context, TObjectKey<DLevel> TargetLevel,
			std::span<const AssetForge::Builtins::FSceneMeshInstance> Instances, const FAssetImportReport& Report) -> void;
		static auto ActorTypes(std::string_view Filter) -> std::vector<FActorType>;
		auto CreateActor(FLevelEditorContext& Context, TObjectKey<DLevel> Level, TObjectKey<DClass> Class) const -> void;
		auto ConfirmDelete(FLevelEditorContext& Context, const FOutlinerActorTargets& Targets) const -> void;
		auto ToggleActorVisibility(FLevelEditorContext& Context, AActor& Actor) const -> void;
		static auto IsSelectionHidden(const FLevelEditorContext& Context) -> bool;
		auto CreateFolder(FLevelEditorContext& Context, FWorldOutlinerHierarchy& Hierarchy, FWorldOutlinerRowSelection& Rows,
			FOutlinerRowKey Source) const -> FGuid;
		auto DeleteFolder(FLevelEditorContext& Context, TObjectKey<DLevel> Level, FWorldOutlinerRowSelection& Rows, FGuid Folder) const -> void;
		auto CommitRename(FLevelEditorContext& Context, FLevelRenameTarget Target, std::string_view Name,
			const FComponentCreation* Creation = nullptr) const -> std::string;

		FLevelEditorCommands(FLevelEditorContext& Context, std::function<void(const AActor*)> Focus,
			std::function<bool()> InBeforeEdit = {}, std::function<std::string(std::string_view)> InRenameLevel = {})
			: BeforeEdit(std::move(InBeforeEdit)), RenameLevel(std::move(InRenameLevel))
		{
			Bindings.RegisterContext({"LevelEditor", "PlayWorld"});
			Bindings.RegisterContext({"Viewport", "LevelEditor"});
			Bindings.RegisterContext({"ComponentVisualizer", "Viewport"});
			Translate = Bindings.RegisterCommand("Viewport", "Translate", {EKey::W}, "Move");
			Rotate = Bindings.RegisterCommand("Viewport", "Rotate", {EKey::E});
			Scale = Bindings.RegisterCommand("Viewport", "Scale", {EKey::R});
			Cancel = Bindings.RegisterCommand("Viewport", "Cancel", {EKey::Escape});
			InsertElement = Bindings.RegisterCommand("ComponentVisualizer", "Insert", {EKey::Insert});
			Bindings.RegisterContext({"Outliner", "LevelEditor"});
			FocusSelection = Bindings.RegisterCommand("LevelEditor", "FocusSelection", {EKey::F}, "Frame");
			constexpr auto Ctrl = EKeyModFlags::Control;
			Copy = Bindings.RegisterCommand("LevelEditor", "Copy", {EKey::C, Ctrl});
			Paste = Bindings.RegisterCommand("LevelEditor", "Paste", {EKey::V, Ctrl});
			Duplicate = Bindings.RegisterCommand("LevelEditor", "Duplicate", {EKey::D, Ctrl});
			DeleteSelection = Bindings.RegisterCommand("LevelEditor", "Delete", {EKey::Delete});
			Bindings.RegisterContext({"Components", "LevelEditor"});
			ComponentSelectAll = Bindings.RegisterCommand("Components", "SelectAll", MonaSelectAllChord);
			ComponentRename = Bindings.RegisterCommand("Components", "Rename", {EKey::F2});
			ComponentBackspace = Bindings.RegisterCommand("Components", "Backspace", {EKey::Backspace});
			ComponentDetach = Bindings.RegisterCommand("Components", "Detach", {}, "Detach (Keep World)");
			ComponentMakeRoot = Bindings.RegisterCommand("Components", "MakeRoot", {}, "Make Root");
			ComponentAdd = Bindings.RegisterCommand("Components", "Add", {}, "Add Component...");
			auto Register = [this](const char* Name, FInputChord Chord = {}) {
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
			BindVisibility(Context);
			BindActorEdits(Context);
			if (Focus)
				Viewport.MapAction(FocusSelection, {
					[&Context, Focus = std::move(Focus)] { Focus(Context.GetPrimarySelectedActor()); },
					[&Context] {
						const auto* Actor = Context.GetPrimarySelectedActor();
						return Actor && Context.IsCurrentLevel(Context.GetLevel()) && Actor->GetLevel() == Context.GetLevel();
					}});
		}

		const std::function<bool()> BeforeEdit;

	private:
		std::function<std::string(std::string_view)> RenameLevel;
		auto BindActorEdits(FLevelEditorContext& Context) -> void;
		enum class EVisibilityAction { Toggle, ShowAll };
		auto ApplyVisibility(FLevelEditorContext& Context, EVisibilityAction Action, AActor* Clicked = nullptr) const -> void;
		auto BindVisibility(FLevelEditorContext& Context) -> void;
	};
}
