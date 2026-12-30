#pragma once

#include "Widgets/MListView.h"

namespace Durin
{
	// A zero parent denotes a root. Sources either own a snapshot or read a model revision.
	class FMonaTreeItemsSource final
	{
	public:
		struct FItem
		{
			FMonaListItemId Id;
			FMonaListItemId Parent;
			bool bSelectable = true;
		};

		struct FNode
		{
			FMonaListItemId Parent;
			bool bSelectable;
			int32 Depth = 0;
			int32 SiblingIndex = 0;
			std::vector<FMonaListItemId> Children;
		};

		struct FInfo
		{
			FMonaListItemId Parent;
			bool bSelectable;
			bool bHasChildren;
		};

		struct FChild
		{
			FMonaListItemId Id;
			bool bSelectable;
			bool bHasChildren;
		};

		// The model owns this binding for one revision. Queries are synchronous and read-only.
		struct FProvider
		{
			std::function<std::optional<FInfo>(FMonaListItemId)> OnGetItem;
			std::function<void(FMonaListItemId, std::vector<FChild>&)> OnGetChildren;
		};
		MONACORE_API static auto Bind(std::span<const FMonaListItemId> Roots, const std::shared_ptr<const FProvider>& Provider,
			size_t ItemLimit) -> std::shared_ptr<const FMonaTreeItemsSource>;
		auto IsBound() const -> bool { return Provider.has_value(); }
		auto IsCurrent() const -> bool { return !Provider || !Provider->expired(); }
		MONACORE_API auto GetInfo(FMonaListItemId Id) const -> std::optional<FInfo>;
		MONACORE_API auto GetChildren(FMonaListItemId Id, std::vector<FChild>& Out) const -> void;
		auto GetItemLimit() const -> size_t { return IsBound() ? ItemLimit : Nodes.size(); }

		struct FMove
		{
			FMonaListItemId Item, Target;
			EMonaItemDropZone Zone;
			FMonaListItemId Parent;
			int32 Index; // Destination sibling index after removal.
		};

		MONACORE_API auto ResolveMove(FMonaListItemId Item, FMonaListItemId Target, EMonaItemDropZone Zone) const
			-> std::optional<FMove>;
		MONACORE_API auto WithMove(const FMove& Move) const -> std::shared_ptr<const FMonaTreeItemsSource>;
		MONACORE_API static auto Create(std::span<const FItem> Items) -> std::shared_ptr<const FMonaTreeItemsSource>;
		auto GetRoots() const -> std::span<const FMonaListItemId> { return IsCurrent() ? std::span(Roots) : std::span<const FMonaListItemId>{}; }
		// Only owned forests expose persistent node addresses and support WithMove.
		MONACORE_API auto Find(FMonaListItemId Id) const -> const FNode*;

	private:
		FMonaTreeItemsSource() = default;
		DURIN_NONCOPYABLE(FMonaTreeItemsSource)
		std::vector<FMonaListItemId> Roots;
		std::optional<std::weak_ptr<const FProvider>> Provider;
		size_t ItemLimit = 0;
		FMonaListItemsSource::FIndex Indices;
		std::vector<FNode> Nodes;
	};

	class MTreeView final : public MListViewBase
	{
	public:
		using FTreeSource = std::shared_ptr<const FMonaTreeItemsSource>;
		using FOnExpansionChanged = std::function<void(FMonaListItemId, bool)>;
		using FMove = FMonaTreeItemsSource::FMove;
		using FCanReparent = std::function<bool(const FMove&)>;
		using FOnReparent = std::function<bool(const FMove&, FTreeSource)>;
		// Source and destination register independently. Only the destination commits.
		enum class EDropPhase { Validate, Drop };
		using FOnBeginDrag = std::function<std::shared_ptr<FMonaDragDropOperation>(FTreeSource, FMonaListItemId)>;
		using FDropHandler = std::function<bool(const FMonaDragDropEvent&, FTreeSource, FMonaListItemId, EMonaItemDropZone, EDropPhase)>;
		MONACORE_API auto SetDragDrop(FOnBeginDrag Begin, FDropHandler Receive = {}, float HoverSeconds = 0.5f) -> void;
		// Opt in by accepting the proposed immutable snapshot. Clearing the callback disables dragging.
		MONACORE_API auto SetOnReparent(FOnReparent Accept, FCanReparent CanDrop = {}, float HoverSeconds = 0.5f) -> void;
		struct FArguments
		{
			float ItemHeight = DefaultItemHeight;
			FTreeSource TreeItemsSource;
			FGenerateItem OnGenerateRow;
			FRowReleased OnRowReleased;
			EMonaSelectionMode SelectionMode = EMonaSelectionMode::None;
			FSelectionChanged OnSelectionChanged;
		};
		MONACORE_API MTreeView();
		MONACORE_API auto Construct(FArguments Args) -> void;
		auto GetTreeItemsSource() const -> FTreeSource { return Tree; }
		auto GetRootItems() const -> std::span<const FMonaListItemId> { return Tree->GetRoots(); }
		auto GetChildrenForItem(FMonaListItemId Id, std::vector<FMonaTreeItemsSource::FChild>& Out) const -> void
		{
			Tree->GetChildren(Id, Out);
		}
		MONACORE_API auto SetTreeItemsSource(FTreeSource Items) -> bool;
		MONACORE_API auto SetExpandedItems(std::vector<FMonaListItemId> Items) -> void;
		MONACORE_API auto RequestListRefresh() -> void override;
		auto RequestTreeRefresh() -> void { RequestListRefresh(); }
		auto IsTreeRefreshPending() const -> bool { return PendingTree != nullptr; }
		struct FRowInfo { int32 Depth; bool bHasChildren; };
		MONACORE_API auto GetRowInfo(FMonaListItemId Id) const -> std::optional<FRowInfo>;
		auto IsItemExpanded(FMonaListItemId Item) const -> bool { return Expanded.contains(Item.Value); }
		MONACORE_API auto SetItemExpansion(FMonaListItemId Item, bool Expand, bool Recursive = false) -> bool;
		MONACORE_API auto ClearExpandedItems() -> bool;
		// Called once after publishing the visible order, before row realization.
		auto SetOnItemsProjected(std::function<void()> Callback) -> void
		{
			if (CanChange()) OnItemsProjected = std::move(Callback);
		}
		using FCanExpand = std::function<bool()>;
		MONACORE_API auto SetOnExpansionChanged(FOnExpansionChanged Callback, FCanExpand AllowInput = {}) -> void;
		MONACORE_API auto ExpandFromInput(FMonaListItemId Item, bool Expand, bool Recursive = false) -> bool;
		// Expand the path and schedule scrolling without changing selection.
		MONACORE_API auto RequestRevealItem(FMonaListItemId Item) -> bool;

	private:
		MONACORE_API auto BeginRowDrag(FMonaListItemId Item) -> std::shared_ptr<FMonaDragDropOperation> override;
		MONACORE_API auto CanDropOnRow(const FMonaDragDropEvent&, EMonaItemDropZone, FMonaListItemId) const -> bool override;
		MONACORE_API auto DropOnRow(const FMonaDragDropEvent&, EMonaItemDropZone, FMonaListItemId) -> bool override;
		MONACORE_API auto UpdateRowHover(const FMonaDragDropEvent&, EMonaItemDropZone, FMonaListItemId, float) -> void override;
		auto PruneExpansion() -> void;
		MONACORE_API auto UpdateChildrenAfterLayout() -> void override;
		FTreeSource PendingTree;
		std::optional<std::vector<FMonaListItemId>> PendingExpansion;
		FOnBeginDrag OnBeginDrag;
		FDropHandler ReceiveDrop;
		uint64 DragPolicyRevision = 0;
		float HoverDelay = 0.5f;
		FGenerateItem Generate;
		auto GenerateRow(int32 Index, const std::shared_ptr<MTableViewBase>& Owner) -> std::shared_ptr<MWidget> final
		{
			return Generate(GetItemOrder()->ItemAt(Index), Owner);
		}
		MONACORE_API auto OnKeyDown(const FMonaGeometry& Geometry, const FMonaKeyEvent& Event) -> FMonaReply override;
		auto PublishVisibleItems() -> void;
		auto NotifyExpansion(std::span<const FMonaListItemId> Changed, bool Expand) -> void;
		auto ChangeExpansion(std::span<const FMonaListItemId> Items, bool Expand) -> bool;
		FTreeSource Tree;
		std::vector<FRowInfo> VisibleRows;
		std::unordered_set<uint64> Expanded;
		FOnExpansionChanged OnExpansionChanged;
		FCanExpand AllowExpansionInput;
		std::function<void()> OnItemsProjected;
	};
}
