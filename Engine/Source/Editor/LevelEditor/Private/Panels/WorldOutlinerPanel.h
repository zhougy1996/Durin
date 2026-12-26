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
#include "Workspace/LevelEditorCommands.h"

namespace Durin
{
	class AActor;
	class DLevel;
}

namespace Durin::LevelEditor
{
	// Builds and draws the searchable actor hierarchy for the active level.
	class FWorldOutlinerPanel final : public ILevelEditorPanel
	{
	public:
		FWorldOutlinerPanel(FLevelEditorContext& Context,
			std::shared_ptr<const FLevelEditorCommands> InCommands, std::function<void(const AActor*)> InFocusActor);
		auto GetWindowName() const -> const char* override { return "World Outliner"; }
		auto TickWhenHidden() -> void override { RangeSelection.PruneAnchor(); }
		auto Draw(FLevelEditorContext& Context) -> void override;

	private:
		friend struct FOutlinerComparison;
		auto IsNodeVisible(uint32 NodeIndex) const -> bool;
		auto BeginRename(FLevelEditorContext& Context, FOutlinerRowKey Item) -> void;
		auto RecordExpansionToggle(const FWorldOutlinerHierarchyModel::FKey& Key, bool bExpanded) -> void;
		auto DrawHierarchyNode(FLevelEditorContext& Context, uint32 NodeIndex) -> void;
		auto DrawFolderNode(FLevelEditorContext& Context, const FWorldOutlinerHierarchyModel::FNode& Node,
			FGuid FolderId) -> void;
		auto CreateFolder(FLevelEditorContext& Context, FOutlinerRowKey Source) -> void;
		auto DrawActorContextMenu(FLevelEditorContext& Context, AActor* Actor) -> void;
		auto DrawActorDragDrop(FLevelEditorContext& Context, AActor* Actor) -> void;
		auto DrawLevelNode(FLevelEditorContext& Context, std::string_view LevelName) -> void;
		auto DrawFolderDropTarget(FLevelEditorContext& Context, FGuid FolderId) -> void;
		auto DrawShortcuts() -> void;
		auto DrawRenameDialog(FLevelEditorContext& Context) -> void;
		auto DrawDeletePopup(FLevelEditorContext& Context) -> void;
		auto DrawAttachmentRuleMenu() -> void;

		std::array<char, 128> SearchText{};
		std::array<char, 128> ActorTypeSearchText{};
		FEditorRenameDialog RenameDialog;
		std::optional<FOutlinerRenameTarget> Renaming;
		FOutlinerActorTargets PendingDelete;
		std::vector<AActor*> VisibleActors;
		FWorldOutlinerHierarchy Hierarchy;
		FWorldOutlinerRangeSelection RangeSelection;
		FWorldOutlinerRowSelection RowSelection;
		std::shared_ptr<const FLevelEditorCommands> Commands;
		FMonaUICommandList LocalActions;
		bool bRequestDelete = false;
		// The context menu targets the clicked row even when another actor is primary.
		std::function<void(const AActor*)> FocusActor;
		EAttachmentTransformRule AttachmentRule = EAttachmentTransformRule::KeepWorld;
		EDetachmentTransformRule DetachmentRule = EDetachmentTransformRule::KeepWorld;
	};
} // namespace Durin::LevelEditor
