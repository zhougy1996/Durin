#pragma once

#include "CoreMinimal.h"

#include "Components/SceneComponent.h"
#include "Delegates/Delegate.h"
#include "DObject/ObjectPtr.h"
#include "Panels/LevelEditorPanel.h"
#include "Panels/WorldOutlinerHierarchy.h"
#include "Panels/WorldOutlinerRangeSelection.h"
#include "Panels/WorldOutlinerRowSelection.h"
#include "Widgets/EditorRenameDialog.h"

namespace Durin
{
	class AActor;
	class DLevel;
}

namespace Durin::LevelEditor
{
	struct FLevelEditorCommands;

	// Builds and draws the searchable actor hierarchy for the active level.
	class FWorldOutlinerPanel final : public ILevelEditorPanel
	{
	public:
		FWorldOutlinerPanel(FLevelEditorContext& Context, std::function<std::string(std::string_view)> InRenameLevel,
			std::shared_ptr<const FLevelEditorCommands> InCommands, std::function<void(const AActor*)> InFocusActor);
		auto GetWindowName() const -> const char* override { return "World Outliner"; }
		auto TickWhenHidden() -> void override { RangeSelection.PruneAnchor(); }
		auto Draw(FLevelEditorContext& Context) -> void override;

	private:
		friend struct FOutlinerComparison;
		auto IsNodeVisible(uint32 NodeIndex) const -> bool;
		auto SetActorVisibility(FLevelEditorContext& Context, const std::vector<TObjectPtr<AActor>>& TargetActors, bool bHidden) -> void;
		auto ShowAllActors(FLevelEditorContext& Context) -> void;
		auto AreAllActorsHidden(const std::vector<TObjectPtr<AActor>>& Actors) const -> bool;
		auto BeginActorRename(AActor* Actor) -> void;
		auto BeginLevelRename(std::string_view LevelName) -> void;
		auto RecordExpansionToggle(const FWorldOutlinerHierarchyModel::FKey& Key, bool bExpanded) -> void;
		auto DrawHierarchyNode(FLevelEditorContext& Context, uint32 NodeIndex, bool& bRequestDelete) -> void;
		auto DrawFolderNode(FLevelEditorContext& Context, const FWorldOutlinerHierarchyModel::FNode& Node,
			FGuid FolderId, bool& bRequestDelete) -> void;
		auto CreateFolder(FLevelEditorContext& Context, FGuid ParentId, bool bMoveSelection) -> void;
		auto DeleteFolder(FLevelEditorContext& Context, FGuid FolderId) -> void;
		auto BeginFolderRename(FGuid FolderId, std::string_view Name) -> void;
		auto DrawActorContextMenu(FLevelEditorContext& Context, AActor* Actor, bool& bRequestDelete) -> void;
		auto DrawActorDragDrop(FLevelEditorContext& Context, AActor* Actor) -> void;
		auto DrawLevelNode(FLevelEditorContext& Context, std::string_view LevelName, bool& bRequestDelete) -> void;
		auto DrawFolderDropTarget(FLevelEditorContext& Context, FGuid FolderId) -> void;
		auto DrawShortcuts(FLevelEditorContext& Context, std::string_view LevelName, bool& bRequestDelete) -> void;
		auto DrawRenameDialog(FLevelEditorContext& Context, std::string_view LevelName) -> void;
		auto DrawDeletePopup(FLevelEditorContext& Context) -> void;
		auto DrawAttachmentRuleMenu() -> void;

		std::array<char, 128> SearchText{};
		std::array<char, 128> ActorTypeSearchText{};
		FEditorRenameDialog RenameDialog;
		TObjectPtr<AActor> RenamingActor;
		std::vector<TObjectPtr<AActor>> PendingDeleteActors;
		std::vector<AActor*> VisibleActors;
		FGuid RenamingFolder;
		FWorldOutlinerHierarchy Hierarchy;
		FWorldOutlinerRangeSelection RangeSelection;
		FWorldOutlinerRowSelection RowSelection;
		std::function<std::string(std::string_view)> RenameLevel;
		std::shared_ptr<const FLevelEditorCommands> Commands;
		// The context menu targets the clicked row even when another actor is primary.
		std::function<void(const AActor*)> FocusActor;
		EAttachmentTransformRule AttachmentRule = EAttachmentTransformRule::KeepWorld;
		EDetachmentTransformRule DetachmentRule = EDetachmentTransformRule::KeepWorld;
	};
} // namespace Durin::LevelEditor
