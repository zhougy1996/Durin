#pragma once

#include "CoreMinimal.h"
#include "Delegates/Delegate.h"
#include "Misc/Transaction.h"
#include "PropertyEditor/MonaDetailsView.h"
#include "Panels/DetailsPanelTargeting.h"
#include "LevelDetailCustomization.h"
#include "Widgets/MTreeSelection.h"
#include "Widgets/MonaTreeSearch.h"

namespace Durin
{
	struct FEditorHistoryCommands;
	class DTransactor;
	class FComponentCreation;
	class MWindow;
	class MOverlay;
	class MModalLayer;
	class MTreeView;
	class MTreeRow;
	class MSearchBox;
	class MLabel;
	class FMonaUICommandList;
	class MHorizontalBox;
}

namespace Durin::LevelEditor
{
	class ILevelEditor;
	class MComponentMenu;
	class MLevelRenameEntry;
	struct FLevelEditorContext;
	struct FLevelEditorCommands;

	// Lives with the level toolkit. Widget callbacks only borrow the current binding.
	class FMonaDetails final : public std::enable_shared_from_this<FMonaDetails>
	{
	public:
		FMonaDetails(ILevelEditor& InEditor, FLevelEditorContext& InContext, FDetailsProjection InLayout, std::function<bool()> InPrepare, const FEditorHistoryCommands& InCommands,
			PropertyEditor::FReferenceActions InActions = {}, std::shared_ptr<FLevelEditorCommands> InWorkspace = {})
			: Editor(InEditor), Context(InContext), Layout(InLayout), Prepare(std::move(InPrepare)), Commands(InCommands), Actions(std::move(InActions)), Workspace(std::move(InWorkspace)) {}
		~FMonaDetails();
		// A zero share follows the visible rows. Only completed gestures update the workspace.
		auto SetComponentLayout(float Share, std::function<void(float)> Save) -> void
		{
			ComponentShare = Share;
			SaveComponentShare = std::move(Save);
		}
		auto IsOpen() const -> bool { return View != nullptr; }
		auto Content(DTransactor& History) -> std::shared_ptr<MWidget>;
		auto Focus() -> void;
		auto Attach(const std::shared_ptr<MWindow>& Panel, DTransactor& History) -> void;
		auto Refresh() -> void;
		auto Settle(bool bCommit) -> bool;
		auto Close() -> void;

	private:
		auto Selected() const -> DetailsPanelTargeting::FTarget;
		auto ChooseComponent(MTreeView& Tree, FMonaListItemId Id, FMonaTreeSelection::EGesture Gesture) -> bool;
		auto IsSelectionCurrent() const -> bool { return Selection == Selected(); }
		auto IsHeaderCurrent() -> bool;
		auto BuildHeader(const std::shared_ptr<MVerticalBox>& Header) -> FDetailsViewHeader;
		ILevelEditor& Editor;
		FLevelEditorContext& Context;
		FDetailsProjection Layout;
		std::shared_ptr<IMonaDetailsView> View;
		std::weak_ptr<MVerticalBox> CurrentHeader;
		std::shared_ptr<MOverlay> Surface;
		std::shared_ptr<MModalLayer> ComponentLayer;
		std::weak_ptr<MComponentMenu> ActiveMenu;
		std::weak_ptr<MWidget> AddButton;
		std::function<bool()> Prepare;
		const FEditorHistoryCommands& Commands;
		PropertyEditor::FReferenceActions Actions;
		std::shared_ptr<FLevelEditorCommands> Workspace;
		std::optional<DetailsPanelTargeting::FTarget> Locked;
		std::weak_ptr<MWindow> Window;
		DetailsPanelTargeting::FTarget Selection;
		struct FComponentOption
		{
			TObjectKey<DActorComponent> Key;
			FName Name;
			TObjectKey<DActorComponent> Parent;
			FMonaTreeSearch::EMatch Match = FMonaTreeSearch::EMatch::None;
		};
		std::vector<FComponentOption> Components;
		std::weak_ptr<MTreeView> ComponentTree;
		std::weak_ptr<MTreeRow> EditingRow;
		std::shared_ptr<MLevelRenameEntry> RenameEntry;
		struct FRenameRequest
		{
			TObjectKey<DActorComponent> Part;
			std::shared_ptr<const FComponentCreation> Creation;
		};
		FRenameRequest PendingRename;
		auto RefreshComponentRename() -> void;
		TObjectKey<DActorComponent> SceneRoot;
		DetailsPanelTargeting::FComponentRevision ComponentRevision;
		std::string ActorLabel;
		bool FocusTree = false;
		using FPart = TObjectKey<DActorComponent>;
		struct FTreeScroll
		{
			FPart Top;
			float Offset = 0;
		};
		struct FTreeState
		{
			std::unordered_set<FPart> Collapsed;
			FTreeScroll Scroll;
			FPart Primary;
		};
		TObjectKey<AActor> TreeActor;
		std::unordered_map<TObjectKey<AActor>, FTreeState> TreeStates;
		std::unordered_map<FPart, FMonaListItemId> Ids;
		std::weak_ptr<MSearchBox> ComponentSearch;
		std::weak_ptr<MLabel> NoMatches;
		std::string ComponentFilter;
		float ComponentShare = 0;
		std::function<void(float)> SaveComponentShare;
		bool RestoringBranches = false;
		FTreeScroll FilterScroll;
		auto ComponentSource() -> MTreeView::FTreeSource;
		auto BindComponentLabel(MTreeRow& Row, FMonaListItemId Id) const -> void;
		auto UpdateComponentFilter() -> void;
		auto RestoreBranches(MTreeView& Tree, FTreeScroll Scroll) -> void;
		auto RestoreTree(MTreeView& Tree, FMonaListItemId SelectedId) -> void;
		auto CaptureScroll() const -> FTreeScroll;
		struct FPartSelection
		{
			std::vector<FPart> Parts;
			FPart Anchor;
		};
		struct FPartEdit
		{
			TObjectKey<AActor> Actor;
			FPartSelection Before, After;
			FTreeScroll Scroll;
		};
		TWeakObjectPtr<DTransactor> Transactions;
		FDelegateHandle Undo, Redo;
		std::unordered_map<FTransactionId, FPartEdit> PartEdits;
		std::optional<FTreeScroll> ReplayScroll;
		bool RevealPart = false;
		auto UndoId() const -> FTransactionId;
		auto RecordEdit(FTransactionId Previous, FPartSelection Before) -> void;
		auto ReplayEdit(FTransactionId Id, bool Forward) -> void;
		enum class EPartAction { Add, Rename, Copy, Paste, Duplicate, Delete, Reparent, MakeRoot };
		auto CanEditComponents() -> bool;
		// The primary component follows the editor selection. Additional rows belong to this inspector.
		std::vector<FPart> SelectedParts;
		FPart RangeAnchor;
		bool PartsChanged = false;
		auto SelectParts(std::vector<FPart> Parts, FPart Anchor = {}, bool Focus = true) -> void;
		auto PartTargets(FPart Part) const -> std::vector<DActorComponent*>;
		auto BindPartCommands(FPart Part, std::weak_ptr<MWidget> Restore, std::optional<FVector2f> Point = {})
			-> std::shared_ptr<FMonaUICommandList>;
		auto CanRunPart(EPartAction Action, FPart Part) -> bool;
		auto EditPart(EPartAction Action, FPart Part, FPart Parent = {}, TObjectKey<DClass> Type = {}) -> bool;
		auto OpenComponents(FPart Part, bool Add, const std::shared_ptr<MWidget>& Restore, FVector2f Point, FPart DropRoot = {}) -> void;
		auto BindComponentDrag(const std::shared_ptr<MTreeView>& Tree) -> void;
		auto AddComponentButton(MHorizontalBox& Bar) -> void;
		auto UpdateComponentMenu() -> void;
		auto BuildTree(AActor& Actor, const std::shared_ptr<MVerticalBox>& Header) -> void;
	};
}
