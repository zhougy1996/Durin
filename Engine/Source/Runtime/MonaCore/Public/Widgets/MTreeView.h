#pragma once

#include "Widgets/MWidget.h"

namespace Durin
{
	// Immutable forest. A zero parent denotes a root. Input order defines sibling order.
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
		auto GetRoots() const -> std::span<const FMonaListItemId> { return Roots; }
		MONACORE_API auto Find(FMonaListItemId Id) const -> const FNode*;

	private:
		FMonaTreeItemsSource() = default;
		DURIN_NONCOPYABLE(FMonaTreeItemsSource)
		std::vector<FMonaListItemId> Roots;
		std::unordered_map<uint64, FNode> Nodes;
	};

	class MTreeView final : public MListView
	{
	public:
		using FTreeSource = std::shared_ptr<const FMonaTreeItemsSource>;
		using FOnExpansionChanged = std::function<void(FMonaListItemId, bool)>;
		using FMove = FMonaTreeItemsSource::FMove;
		using FCanReparent = std::function<bool(const FMove&)>;
		using FOnReparent = std::function<bool(const FMove&, FTreeSource)>;
		// Opt in by accepting the proposed immutable snapshot. Clearing the callback disables dragging.
		MONACORE_API auto SetOnReparent(FOnReparent Accept, FCanReparent CanDrop = {}, float HoverSeconds = 0.5f) -> void;
		MONACORE_API MTreeView(float RowHeight, FTreeSource Items, FGenerateItem Generate);
		auto GetTreeItemsSource() const -> FTreeSource { return Tree; }
		MONACORE_API auto RefreshTree(FTreeSource Items) -> bool;
		auto IsItemExpanded(FMonaListItemId Item) const -> bool { return Expanded.contains(Item.Value); }
		MONACORE_API auto SetItemExpansion(FMonaListItemId Item, bool Expand, bool Recursive = false) -> bool;
		MONACORE_API auto ClearExpandedItems() -> bool;
		MONACORE_API auto SetOnExpansionChanged(FOnExpansionChanged Callback) -> void;
		// Expand the path and schedule scrolling without changing selection.
		MONACORE_API auto RequestRevealItem(FMonaListItemId Item) -> bool;

	private:
		struct FTreeDrag;
		MONACORE_API auto BeginRowDrag(FMonaListItemId Item) -> std::shared_ptr<FMonaDragDropOperation> override;
		MONACORE_API auto CanDropOnRow(const FMonaDragDropEvent&, EMonaItemDropZone, FMonaListItemId) const -> bool override;
		MONACORE_API auto DropOnRow(const FMonaDragDropEvent&, EMonaItemDropZone, FMonaListItemId) -> bool override;
		MONACORE_API auto UpdateRowHover(const FMonaDragDropEvent&, EMonaItemDropZone, FMonaListItemId, float) -> void override;
		auto ResolveDrop(const FTreeDrag&, EMonaItemDropZone, FMonaListItemId) const -> std::optional<FMove>;
		auto ReplaceTree(FTreeSource Items, FMonaListItemId Expand) -> bool;
		FOnReparent OnReparent;
		FCanReparent CanReparent;
		float HoverDelay = 0.5f;
		// Only the tree projection can publish the inherited list's display order.
		auto RefreshItems(FSource) -> bool override { return false; }
		MONACORE_API auto OnInput(const FMonaInput& Event) -> FMonaReply override;
		auto PublishVisibleItems() -> void;
		auto ChangeExpansion(std::span<const FMonaListItemId> Items, bool Expand) -> bool;
		FTreeSource Tree;
		std::unordered_set<uint64> Expanded;
		FOnExpansionChanged OnExpansionChanged;
	};
}
