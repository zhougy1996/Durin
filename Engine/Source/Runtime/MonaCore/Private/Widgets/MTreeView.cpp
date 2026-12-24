#include "Widgets/MTreeView.h"

namespace Durin
{
	namespace
	{
		using FId = FMonaListItemId;

		// Explicit stack keeps validation, recursive expansion and projection safe for deep trees.
		auto WalkTree(const FMonaTreeItemsSource& Tree, std::span<const FId> Roots, auto Visit) -> void
		{
			std::vector<FId> Pending(Roots.rbegin(), Roots.rend());
			while (!Pending.empty())
			{
				const auto Id = Pending.back();
				Pending.pop_back();
				const auto& Node = *Tree.Find(Id);
				if (Visit(Id, Node))
					Pending.insert(Pending.end(), Node.Children.rbegin(), Node.Children.rend());
			}
		}
	}

	auto FMonaTreeItemsSource::Create(std::span<const FItem> Items) -> std::shared_ptr<const FMonaTreeItemsSource>
	{
		if (Items.size() > std::numeric_limits<int32>::max()) return {};
		auto Result = std::shared_ptr<FMonaTreeItemsSource>(new FMonaTreeItemsSource);
		auto& Nodes = Result->Nodes;
		Nodes.reserve(Items.size());
		for (const auto& Item : Items)
			if (!Item.Id.Value || !Nodes.emplace(Item.Id.Value, FNode{Item.Parent, Item.bSelectable}).second) return {};
		for (const auto& Item : Items)
		{
			auto* Siblings = &Result->Roots;
			if (Item.Parent.Value)
			{
				auto Parent = Nodes.find(Item.Parent.Value);
				if (Parent == Nodes.end()) return {};
				Siblings = &Parent->second.Children;
			}
			Nodes.at(Item.Id.Value).SiblingIndex = static_cast<int32>(Siblings->size());
			Siblings->push_back(Item.Id);
		}
		// With a unique parent per node, any component unreachable from roots contains a cycle.
		size_t Visited = 0;
		WalkTree(*Result, Result->Roots, [&](FId Id, const FNode& Node) {
			++Visited;
			if (Node.Parent.Value) Nodes.at(Id.Value).Depth = Nodes.at(Node.Parent.Value).Depth + 1;
			return true;
		});
		if (Visited != Items.size()) return {};
		return Result;
	}

	auto FMonaTreeItemsSource::Find(FId Id) const -> const FNode*
	{
		const auto It = Nodes.find(Id.Value);
		return It == Nodes.end() ? nullptr : &It->second;
	}

	auto FMonaTreeItemsSource::ResolveMove(FId Item, FId Target, EMonaItemDropZone Zone) const -> std::optional<FMove>
	{
		const auto* Source = Find(Item);
		const auto* Destination = Find(Target);
		if (!Source || !Destination || Item == Target) return {};
		const bool Onto = Zone == EMonaItemDropZone::OntoItem;
		if (!Onto && Zone != EMonaItemDropZone::AboveItem && Zone != EMonaItemDropZone::BelowItem) return {};
		const auto Parent = Onto ? Target : Destination->Parent;
		for (auto Ancestor = Parent; Ancestor.Value; Ancestor = Find(Ancestor)->Parent)
			if (Ancestor == Item) return {};

		int32 Index = Onto ? static_cast<int32>(Destination->Children.size())
			: Destination->SiblingIndex + (Zone == EMonaItemDropZone::BelowItem ? 1 : 0);
		if (Source->Parent == Parent)
		{
			if (Source->SiblingIndex < Index) --Index;
			if (Source->SiblingIndex == Index) return {};
		}
		return FMove{Item, Target, Zone, Parent, Index};
	}

	auto FMonaTreeItemsSource::WithMove(const FMove& Move) const -> std::shared_ptr<const FMonaTreeItemsSource>
	{
		const auto Current = ResolveMove(Move.Item, Move.Target, Move.Zone);
		if (!Current || Current->Parent != Move.Parent || Current->Index != Move.Index) return {};
		// Create only depends on order among siblings. Relocate one entry and keep every
		// descendant's parent link, even when its entry now precedes the moved parent.
		std::vector<FItem> Items;
		Items.reserve(Nodes.size());
		const FItem Moved{Move.Item, Move.Parent, Find(Move.Item)->bSelectable};
		WalkTree(*this, Roots, [&](FId Id, const FNode& Node) {
			if (Id == Move.Target && Move.Zone == EMonaItemDropZone::AboveItem) Items.push_back(Moved);
			if (Id != Move.Item) Items.push_back({Id, Node.Parent, Node.bSelectable});
			if (Id == Move.Target && Move.Zone == EMonaItemDropZone::BelowItem) Items.push_back(Moved);
			return true;
		});
		if (Move.Zone == EMonaItemDropZone::OntoItem) Items.push_back(Moved);
		return Create(Items);
	}

	MTreeView::MTreeView(float RowHeight, FTreeSource Items, FGenerateItem Generate)
		: MListView(RowHeight, nullptr, std::move(Generate)), Tree(Items ? std::move(Items) : FMonaTreeItemsSource::Create({}))
	{
		PublishVisibleItems();
	}

	auto MTreeView::RefreshTree(FTreeSource Items) -> bool
	{
		return ReplaceTree(std::move(Items), {});
	}

	auto MTreeView::ReplaceTree(FTreeSource Items, FId Expand) -> bool
	{
		if (!CanChange() || !Items) return false;
		if (Tree == Items) return true;
		Tree = std::move(Items);
		std::erase_if(Expanded, [this](uint64 Value) {
			const auto* Node = Tree->Find({Value});
			return !Node || Node->Children.empty();
		});
		// Expand before projection so the moved subtree never transiently loses selection.
		if (!Expand.Value || !SetItemExpansion(Expand, true)) PublishVisibleItems();
		return true;
	}

	auto MTreeView::PublishVisibleItems() -> void
	{
		std::vector<FId> Visible, Excluded;
		WalkTree(*Tree, Tree->GetRoots(), [&](FId Id, const auto& Node) {
			Visible.push_back(Id);
			if (!Node.bSelectable) Excluded.push_back(Id);
			return IsItemExpanded(Id);
		});
		MListView::RefreshItems(FMonaListItemsSource::Create(Visible, Excluded));
	}

	auto MTreeView::SetOnExpansionChanged(FOnExpansionChanged Callback) -> void
	{
		if (CanChange()) OnExpansionChanged = std::move(Callback);
	}

	auto MTreeView::ChangeExpansion(std::span<const FId> Items, bool Expand) -> bool
	{
		std::vector<FId> Changed;
		for (auto Id : Items)
		{
			const bool Modified = Expand ? Expanded.insert(Id.Value).second : Expanded.erase(Id.Value) != 0;
			if (Modified) Changed.push_back(Id);
		}
		if (Changed.empty()) return false;
		const auto Before = Tree;
		PublishVisibleItems();
		for (auto Id : Changed)
		{
			if (Before != Tree || !OnExpansionChanged) break;
			if (IsItemExpanded(Id) != Expand) continue;
			auto Callback = OnExpansionChanged;
			Callback(Id, Expand);
		}
		return true;
	}

	auto MTreeView::SetItemExpansion(FId Item, bool Expand, bool Recursive) -> bool
	{
		const auto* Branch = Tree->Find(Item);
		if (!CanChange() || !Branch || Branch->Children.empty()) return false;
		if (!Recursive) return ChangeExpansion(std::span(&Item, 1), Expand);
		std::vector<FId> Branches;
		WalkTree(*Tree, std::span(&Item, 1), [&](FId Id, const auto& Node) {
			if (!Node.Children.empty()) Branches.push_back(Id);
			return true;
		});
		return ChangeExpansion(Branches, Expand);
	}

	auto MTreeView::ClearExpandedItems() -> bool
	{
		if (!CanChange() || Expanded.empty()) return false;
		std::vector<FId> Items;
		for (auto Value : Expanded) Items.push_back({Value});
		return ChangeExpansion(Items, false);
	}

	auto MTreeView::RequestRevealItem(FId Item) -> bool
	{
		const auto* Node = Tree->Find(Item);
		if (!Node || !CanChange()) return false;
		std::vector<FId> Path;
		while (Node->Parent.Value)
		{
			Path.push_back(Node->Parent);
			Node = Tree->Find(Node->Parent);
		}
		std::ranges::reverse(Path);
		ChangeExpansion(Path, true);
		return RequestScrollIntoView(Item);
	}

	// The operation outlives recycled rows. A new model snapshot invalidates the gesture.
	struct MTreeView::FTreeDrag final : FMonaDragDropOperation
	{
		std::weak_ptr<MWidget> Owner;
		FTreeSource Source;
		FId Item, Hover;
		std::optional<FMove> Proposal;
		float Elapsed = 0;

		auto OnDragged(const FMonaInput&, bool Handled) -> void override
		{
			// Each route must nominate the same accepted OntoItem, even across layout changes.
			const auto Next = Handled && Proposal && Proposal->Zone == EMonaItemDropZone::OntoItem
				? Proposal->Target : FId{};
			if (Next != Hover) Elapsed = 0;
			Hover = Next;
			Proposal.reset();
		}
	};

	auto MTreeView::SetOnReparent(FOnReparent Accept, FCanReparent CanDrop, float HoverSeconds) -> void
	{
		if (!CanChange()) return;
		OnReparent = std::move(Accept);
		CanReparent = std::move(CanDrop);
		HoverDelay = std::isfinite(HoverSeconds) ? std::max(0.f, HoverSeconds) : 0.5f;
	}

	auto MTreeView::BeginRowDrag(FId Item) -> std::shared_ptr<FMonaDragDropOperation>
	{
		if (!OnReparent) return {};
		auto Drag = std::make_shared<FTreeDrag>();
		Drag->Owner = weak_from_this();
		Drag->Source = Tree;
		Drag->Item = Item;
		return Drag;
	}

	auto MTreeView::ResolveDrop(const FTreeDrag& Drag, EMonaItemDropZone Zone, FId Target) const -> std::optional<FMove>
	{
		if (!OnReparent || Drag.Owner.lock().get() != this || Drag.Source != Tree) return {};
		const auto Move = Tree->ResolveMove(Drag.Item, Target, Zone);
		if (!Move) return {};
		const auto Visible = GetItemsSource();
		auto Check = CanReparent;
		if (Check && !Check(*Move)) return {};
		if (!OnReparent || Visible != GetItemsSource()) return {};
		return Move;
	}

	auto MTreeView::CanDropOnRow(const FMonaDragDropEvent& Event, EMonaItemDropZone Zone, FId Target) const -> bool
	{
		auto Drag = Event.GetOperationAs<FTreeDrag>();
		if (!Drag) return false;
		Drag->Proposal = ResolveDrop(*Drag, Zone, Target);
		return Drag->Proposal.has_value();
	}

	auto MTreeView::UpdateRowHover(const FMonaDragDropEvent& Event, EMonaItemDropZone Zone, FId Target, float DeltaSeconds) -> void
	{
		auto Drag = Event.GetOperationAs<FTreeDrag>();
		if (!Drag || Zone != EMonaItemDropZone::OntoItem || Drag->Hover != Target || Drag->Source != Tree
			|| IsItemExpanded(Target) || Tree->Find(Target)->Children.empty()) return;
		Drag->Elapsed += DeltaSeconds;
		if (Drag->Elapsed < HoverDelay) return;
		Drag->Elapsed = 0;
		if (ResolveDrop(*Drag, Zone, Target)) SetItemExpansion(Target, true);
	}

	auto MTreeView::DropOnRow(const FMonaDragDropEvent& Event, EMonaItemDropZone Zone, FId Target) -> bool
	{
		// OnDragged consumes every preview. Only the release-time row query can leave a proposal here.
		auto Drag = Event.GetOperationAs<FTreeDrag>();
		if (!Drag || !OnReparent || Drag->Owner.lock().get() != this || Drag->Source != Tree) return false;
		const auto Move = std::exchange(Drag->Proposal, std::nullopt);
		if (!Move || Move->Target != Target || Move->Zone != Zone) return false;
		auto Next = Tree->WithMove(*Move);
		auto Accept = OnReparent;
		if (!Next || !Accept(*Move, Next)) return false;
		if (Tree != Drag->Source) return Tree == Next;
		return ReplaceTree(std::move(Next), Zone == EMonaItemDropZone::OntoItem ? Target : FId{});
	}

	auto MTreeView::OnInput(const FMonaInput& Event) -> FMonaReply
	{
		const auto Selector = GetSelection().GetSelectorItem();
		if (!HasFocus() || !Selector || Event.Type != EMonaInput::KeyDown
			|| Event.Has(EKeyModFlags::Alt | EKeyModFlags::Super) || (Event.Key != EKey::Left && Event.Key != EKey::Right))
			return MListView::OnInput(Event);

		const auto* Node = Tree->Find(*Selector);
		if (!Node) return {};
		const bool Right = Event.Key == EKey::Right;
		const bool Recursive = Event.Has(EKeyModFlags::Shift);
		if (!Node->Children.empty() && (Recursive || Right != IsItemExpanded(*Selector)))
			SetItemExpansion(*Selector, Right, Recursive);
		else if (Right)
		{
			for (auto Child : Node->Children)
			{
				if (!Tree->Find(Child)->bSelectable) continue;
				NavigationSelect(Child, Event);
				break;
			}
		}
		else
		{
			while (Node->Parent.Value)
			{
				const auto Parent = Node->Parent;
				Node = Tree->Find(Parent);
				if (!Node->bSelectable) continue;
				NavigationSelect(Parent, Event);
				break;
			}
		}
		return {true};
	}
}
