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
				if (Visit(Id, Node) && !Node.Children.empty())
					Pending.insert(Pending.end(), Node.Children.rbegin(), Node.Children.rend());
			}
		}

		// The model supplies row metadata with each child, avoiding a second lookup per visible row.
		auto WalkModel(const FMonaTreeItemsSource& Tree, std::span<const FId> Roots, auto Visit) -> bool
		{
			using FChild = FMonaTreeItemsSource::FChild;
			struct FEntry { FChild Item; int32 Depth; };
			std::vector<FEntry> Pending;
			for (auto Id : Roots | std::views::reverse)
			{
				const auto Info = Tree.GetInfo(Id);
				if (!Info) return false;
				Pending.push_back({{Id, Info->bSelectable, Info->bHasChildren}, 0});
			}
			std::vector<FChild> Children;
			size_t Remaining = Tree.GetItemLimit();
			while (!Pending.empty())
			{
				const auto [Item, Depth] = Pending.back();
				Pending.pop_back();
				if (!Remaining || !Item.Id.Value) return false;
				--Remaining;
				if (!Visit(Item, Depth) || !Item.bHasChildren) continue;
				Tree.GetChildren(Item.Id, Children);
				if (Pending.size() + Children.size() > Remaining) return false;
				for (auto Child : Children | std::views::reverse) Pending.push_back({Child, Depth + 1});
			}
			return Tree.IsCurrent();
		}
	}

	auto FMonaTreeItemsSource::Bind(std::span<const FId> Roots, const std::shared_ptr<const FProvider>& Provider,
		size_t ItemLimit) -> std::shared_ptr<const FMonaTreeItemsSource>
	{
		if (!Provider || !Provider->OnGetItem || !Provider->OnGetChildren
			|| ItemLimit > std::numeric_limits<int32>::max() || Roots.size() > ItemLimit) return {};
		auto Result = std::shared_ptr<FMonaTreeItemsSource>(new FMonaTreeItemsSource);
		Result->Provider = Provider;
		Result->ItemLimit = ItemLimit;
		Result->Roots.assign(Roots.begin(), Roots.end());
		return Result;
	}

	auto FMonaTreeItemsSource::GetInfo(FId Id) const -> std::optional<FInfo>
	{
		if (!Id.Value) return {};
		if (Provider)
		{
			if (auto Model = Provider->lock()) return Model->OnGetItem(Id);
			return {};
		}
		if (const auto* Node = Find(Id)) return FInfo{Node->Parent, Node->bSelectable, !Node->Children.empty()};
		return {};
	}

	auto FMonaTreeItemsSource::GetChildren(FId Id, std::vector<FChild>& Out) const -> void
	{
		Out.clear();
		if (Provider)
		{
			if (auto Model = Provider->lock()) Model->OnGetChildren(Id, Out);
		}
		else if (const auto* Node = Find(Id))
		{
			for (auto Child : Node->Children)
			{
				const auto* Entry = Find(Child);
				Out.push_back({Child, Entry->bSelectable, !Entry->Children.empty()});
			}
		}
	}

	auto FMonaTreeItemsSource::Create(std::span<const FItem> Items) -> std::shared_ptr<const FMonaTreeItemsSource>
	{
		if (Items.size() > std::numeric_limits<int32>::max()) return {};
		auto Result = std::shared_ptr<FMonaTreeItemsSource>(new FMonaTreeItemsSource);
		std::vector<FId> Ids;
		Ids.reserve(Items.size());
		for (const auto& Item : Items) Ids.push_back(Item.Id);
		if (!Result->Indices.Build(Ids)) return {};
		auto& Nodes = Result->Nodes;
		Nodes.resize(Items.size());
		for (size_t I = 0; I < Items.size(); ++I)
		{
			const auto& Item = Items[I];
			auto* Siblings = &Result->Roots;
			if (Item.Parent.Value)
			{
				const auto Parent = Result->Indices.Find(Item.Parent);
				if (Parent < 0) return {};
				Siblings = &Nodes[Parent].Children;
			}
			auto& Node = Nodes[I];
			Node.Parent = Item.Parent;
			Node.bSelectable = Item.bSelectable;
			Node.SiblingIndex = static_cast<int32>(Siblings->size());
			Siblings->push_back(Item.Id);
		}
		// With a unique parent per node, any component unreachable from roots contains a cycle.
		size_t Visited = 0;
		WalkTree(*Result, Result->Roots, [&](FId, const FNode& Node) {
			++Visited;
			for (auto Child : Node.Children) Nodes[Result->Indices.Find(Child)].Depth = Node.Depth + 1;
			return true;
		});
		if (Visited != Items.size()) return {};
		return Result;
	}

	auto FMonaTreeItemsSource::Find(FId Id) const -> const FNode*
	{
		const auto Index = Indices.Find(Id);
		return Index < 0 ? nullptr : &Nodes[Index];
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

	auto MTreeView::CaptureScrollAnchor() const -> FScrollAnchor
	{
		const auto& Items = GetItemsSource()->GetItems();
		const size_t Index = size_t(GetOffset() / GetLineHeight());
		return {Index < Items.size() ? Items[Index] : FId{}, GetOffset()};
	}

	auto MTreeView::RestoreScrollAnchor(FScrollAnchor Anchor) -> void
	{
		const float Height = GetLineHeight();
		if (auto Index = GetItemsSource()->FindIndex(Anchor.Item))
			Anchor.Offset = float(*Index) * Height + std::fmod(Anchor.Offset, Height);
		SetScrollOffset(Anchor.Offset);
	}

	auto MTreeView::RefreshTree(FTreeSource Items) -> bool
	{
		if (!CanChange() || !Items || !Items->IsCurrent()) return false;
		PendingTree.reset();
		PendingExpansion.reset();
		return ReplaceTree(std::move(Items), {});
	}

	auto MTreeView::RequestTreeRefresh(FTreeSource Items, FExpansion Restore) -> bool
	{
		if (!CanChange() || !Items || !Items->IsCurrent()) return false;
		if (!Restore && !PendingTree && Tree == Items) return true;
		CancelRowPress();
		PendingTree = std::move(Items);
		PendingExpansion = std::move(Restore);
		Invalidate(EMonaInvalidateWidgetReason::Arrange);
		return true;
	}

	auto MTreeView::UpdateChildrenAfterLayout() -> void
	{
		// Consume first. A selection callback can schedule another refresh during publication.
		auto Restore = std::exchange(PendingExpansion, {});
		if (auto Next = std::exchange(PendingTree, {}); Next && Next->IsCurrent())
		{
			if (Restore)
			{
				Tree = std::move(Next);
				Expanded.clear();
				for (auto Id : *Restore)
					if (const auto Info = Tree->GetInfo(Id); Info && Info->bHasChildren) Expanded.insert(Id.Value);
				PublishVisibleItems();
			}
			else ReplaceTree(std::move(Next), {});
		}
		if (!Tree->IsCurrent()) ReplaceTree(FMonaTreeItemsSource::Create({}), {});
		MTableViewBase::UpdateChildrenAfterLayout();
	}

	auto MTreeView::ReplaceTree(FTreeSource Items, FId Expand) -> bool
	{
		if (!CanChange() || !Items || !Items->IsCurrent()) return false;
		if (Tree == Items) return true;
		CancelRowPress();
		Tree = std::move(Items);
		std::erase_if(Expanded, [this](uint64 Value) {
			const auto Info = Tree->GetInfo({Value});
			return !Info || !Info->bHasChildren;
		});
		// Expand before projection so the moved subtree never transiently loses selection.
		if (!Expand.Value || !SetItemExpansion(Expand, true)) PublishVisibleItems();
		return true;
	}

	auto MTreeView::GetRowInfo(FId Id) const -> std::optional<FRowInfo>
	{
		if (!Tree->IsCurrent()) return {};
		if (const auto* Node = Tree->Find(Id)) return FRowInfo{Node->Depth, !Node->Children.empty()};
		const auto Index = GetItemsSource()->FindIndex(Id);
		if (!Index || static_cast<size_t>(*Index) >= VisibleRows.size()) return {};
		return VisibleRows[*Index];
	}

	auto MTreeView::PublishVisibleItems(FId OpenSubtree) -> bool
	{
		std::vector<FId> Visible, Excluded, Opened;
		VisibleRows.clear();
		if (Tree->IsBound())
		{
			// A recursive expand of a visible branch can discover and project its descendants in one walk.
			int32 OpenDepth = -1;
			const bool Complete = WalkModel(*Tree, Tree->GetRoots(), [&](const auto& Info, int32 Depth) {
				const auto Id = Info.Id;
				Visible.push_back(Id);
				VisibleRows.push_back({Depth, Info.bHasChildren});
				if (!Info.bSelectable) Excluded.push_back(Id);
				if (OpenDepth >= Depth) OpenDepth = -1;
				if (Id == OpenSubtree) OpenDepth = Depth;
				if (!Info.bHasChildren) return false;
				if (IsItemExpanded(Id)) return true;
				if (OpenDepth < 0) return false;
				Opened.push_back(Id);
				return true;
			});
			if (!Complete)
			{
				Opened.clear();
				Visible.clear();
				Excluded.clear();
				VisibleRows.clear();
			}
		}
		else WalkTree(*Tree, Tree->GetRoots(), [&](FId Id, const auto& Node) {
			Visible.push_back(Id);
			if (!Node.bSelectable) Excluded.push_back(Id);
			return !Node.Children.empty() && IsItemExpanded(Id);
		});
		// Hidden edits and depth-only moves need fresh expander geometry, but no new list index.
		if (const auto Current = GetItemsSource(); Current && std::ranges::equal(Current->GetItems(), Visible)
			&& Current->Excluded.size() == Excluded.size()
			&& std::ranges::all_of(Excluded, [&](FId Id) { return Current->Excluded.contains(Id.Value); }))
		{
			Invalidate(EMonaInvalidateWidgetReason::Arrange);
			if (auto Callback = OnItemsProjected) Callback();
			return false;
		}
		auto Order = FMonaListItemsSource::Create(Visible, Excluded);
		if (!Order)
		{
			Opened.clear();
			VisibleRows.clear();
			Order = FMonaListItemsSource::Create({});
		}
		const auto Before = Tree;
		for (auto Id : Opened) Expanded.insert(Id.Value);
		MListView::RefreshItems(std::move(Order));
		if (Tree == Before)
			if (auto Callback = OnItemsProjected) Callback();
		if (Tree == Before) NotifyExpansion(Opened, true);
		return !Opened.empty();
	}

	auto MTreeView::SetOnExpansionChanged(FOnExpansionChanged Callback, FCanExpand AllowInput) -> void
	{
		if (!CanChange()) return;
		OnExpansionChanged = std::move(Callback);
		AllowExpansionInput = std::move(AllowInput);
	}

	auto MTreeView::ExpandFromInput(FId Item, bool Expand, bool Recursive) -> bool
	{
		if (PendingTree || !Tree->IsCurrent() || (AllowExpansionInput && !AllowExpansionInput())) return false;
		return SetItemExpansion(Item, Expand, Recursive);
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
		if (Tree == Before) NotifyExpansion(Changed, Expand);
		return true;
	}

	auto MTreeView::NotifyExpansion(std::span<const FId> Changed, bool Expand) -> void
	{
		const auto Before = Tree;
		for (auto Id : Changed)
		{
			if (Before != Tree || !Before->IsCurrent() || !OnExpansionChanged) break;
			if (IsItemExpanded(Id) != Expand) continue;
			auto Callback = OnExpansionChanged;
			Callback(Id, Expand);
		}
	}

	auto MTreeView::SetItemExpansion(FId Item, bool Expand, bool Recursive) -> bool
	{
		const auto Branch = Tree->GetInfo(Item);
		if (!CanChange() || !Branch || !Branch->bHasChildren) return false;
		if (!Recursive) return ChangeExpansion(std::span(&Item, 1), Expand);
		std::vector<FId> Branches;
		if (Tree->IsBound())
		{
			if (Expand && GetItemsSource()->FindIndex(Item)) return PublishVisibleItems(Item);
			if (!WalkModel(*Tree, std::span(&Item, 1), [&](const auto& Info, int32) {
				if (Info.bHasChildren) Branches.push_back(Info.Id);
				return true;
			})) return false;
		}
		else WalkTree(*Tree, std::span(&Item, 1), [&](FId Id, const auto& Node) {
			if (!Node.Children.empty()) Branches.push_back(Id);
			return true;
		});
		return ChangeExpansion(Branches, Expand);
	}

	auto MTreeView::ClearExpandedItems() -> bool
	{
		if (!CanChange() || !Tree->IsCurrent() || Expanded.empty()) return false;
		std::vector<FId> Items;
		for (auto Value : Expanded) Items.push_back({Value});
		return ChangeExpansion(Items, false);
	}

	auto MTreeView::RequestRevealItem(FId Item) -> bool
	{
		auto Node = Tree->GetInfo(Item);
		if (!Node || !CanChange()) return false;
		std::vector<FId> Path;
		while (Node->Parent.Value)
		{
			Path.push_back(Node->Parent);
			if (Path.size() >= Tree->GetItemLimit()) return false;
			Node = Tree->GetInfo(Node->Parent);
			if (!Node) return false;
		}
		std::ranges::reverse(Path);
		ChangeExpansion(Path, true);
		return RequestScrollIntoView(Item);
	}

	auto MTreeView::SetDragDrop(FOnBeginDrag Begin, FDropHandler Receive, float HoverSeconds) -> void
	{
		if (!CanChange()) return;
		++DragPolicyRevision;
		OnBeginDrag = std::move(Begin);
		ReceiveDrop = std::move(Receive);
		HoverDelay = std::isfinite(HoverSeconds) ? std::max(0.f, HoverSeconds) : 0.5f;
	}

	auto MTreeView::SetOnReparent(FOnReparent Accept, FCanReparent CanDrop, float HoverSeconds) -> void
	{
		if (!Accept) return SetDragDrop({});
		struct FReparent final : FMonaDragDropOperation
		{
			std::weak_ptr<MWidget> Owner;
			FId Item;
			std::optional<FMove> Approved;
		};
		SetDragDrop([this](FTreeSource Source, FId Item) -> std::shared_ptr<FMonaDragDropOperation> {
			if (Source->IsBound()) return {};
			auto Drag = std::make_shared<FReparent>();
			Drag->Owner = weak_from_this();
			Drag->Item = Item;
			return Drag;
		}, [this, Accept = std::move(Accept), CanDrop = std::move(CanDrop)]
			(const FMonaDragDropEvent& Event, FTreeSource Source, FId Target, EMonaItemDropZone Zone, EDropPhase Phase) {
			auto Drag = Event.GetOperationAs<FReparent>();
			if (!Drag || Drag->Owner.lock().get() != this) return false;
			if (Phase == EDropPhase::Validate)
			{
				auto Move = Source->ResolveMove(Drag->Item, Target, Zone);
				if (!Move || (CanDrop && !CanDrop(*Move))) return false;
				if (Event.Pointer.Type == EMonaInput::Up) Drag->Approved = Move;
				return true;
			}
			// A custom row may override zone resolution. Only use the move validated on release.
			auto Move = std::exchange(Drag->Approved, std::nullopt);
			if (!Move || Move->Target != Target || Move->Zone != Zone) return false;
			auto Next = Source->WithMove(*Move);
			if (!Next || !Accept(*Move, Next)) return false;
			if (PendingTree) return PendingTree == Next;
			if (Tree != Source) return Tree == Next;
			return ReplaceTree(std::move(Next), Zone == EMonaItemDropZone::OntoItem ? Target : FId{});
		}, HoverSeconds);
	}

	auto MTreeView::BeginRowDrag(FId Item) -> std::shared_ptr<FMonaDragDropOperation>
	{
		if (!OnBeginDrag || PendingTree || !Tree->IsCurrent()) return {};
		auto Current = [Weak = weak_from_this(), Source = Tree, Revision = DragPolicyRevision] {
			auto View = std::static_pointer_cast<MTreeView>(Weak.lock());
			return View && !View->PendingTree && View->Tree == Source && Source->IsCurrent()
				&& View->DragPolicyRevision == Revision;
		};
		auto Begin = OnBeginDrag;
		auto Operation = Begin(Tree, Item);
		if (!Operation || !Current()) return {};
		Operation->SourceGuard = std::move(Current);
		return Operation;
	}

	auto MTreeView::CanDropOnRow(const FMonaDragDropEvent& Event, EMonaItemDropZone Zone, FId Target) const -> bool
	{
		if (!ReceiveDrop || PendingTree || !Tree->IsCurrent() || !Event.Operation || !Event.Operation->IsSourceCurrent()) return false;
		const auto Snapshot = Tree;
		const auto Visible = GetItemsSource();
		const auto Revision = DragPolicyRevision;
		auto Validate = ReceiveDrop;
		return Validate(Event, Tree, Target, Zone, EDropPhase::Validate) && Revision == DragPolicyRevision
			&& !PendingTree && Tree == Snapshot && Tree->IsCurrent() && Visible == GetItemsSource() && Event.Operation->IsSourceCurrent();
	}

	auto MTreeView::UpdateRowHover(const FMonaDragDropEvent& Event, EMonaItemDropZone Zone, FId Target, float Seconds) -> void
	{
		if (Zone != EMonaItemDropZone::OntoItem || Seconds < HoverDelay || IsItemExpanded(Target)) return;
		const auto Row = GetRowInfo(Target);
		if (Row && Row->bHasChildren && CanDropOnRow(Event, Zone, Target)) ExpandFromInput(Target, true);
	}

	auto MTreeView::DropOnRow(const FMonaDragDropEvent& Event, EMonaItemDropZone Zone, FId Target) -> bool
	{
		// MTableRowBase revalidates the live zone immediately before this callback.
		auto Commit = ReceiveDrop;
		return Commit && !PendingTree && Tree->IsCurrent() && Event.Operation->IsSourceCurrent()
			&& Commit(Event, Tree, Target, Zone, EDropPhase::Drop);
	}

	auto MTreeView::OnInput(const FMonaInput& Event) -> FMonaReply
	{
		if (!Tree->IsCurrent()) return {};
		const auto Selector = GetSelection().GetSelectorItem();
		if (!HasFocus() || !Selector || Event.Type != EMonaInput::KeyDown
			|| Event.Has(EKeyModFlags::Alt | EKeyModFlags::Super) || (Event.Key != EKey::Left && Event.Key != EKey::Right))
			return MListView::OnInput(Event);

		auto Node = Tree->GetInfo(*Selector);
		if (!Node) return {};
		const bool Right = Event.Key == EKey::Right;
		const bool Recursive = Event.Has(EKeyModFlags::Shift);
		if (Node->bHasChildren && (Recursive || Right != IsItemExpanded(*Selector)))
			ExpandFromInput(*Selector, Right, Recursive);
		else if (Right)
		{
			std::vector<FMonaTreeItemsSource::FChild> Children;
			Tree->GetChildren(*Selector, Children);
			for (auto Child : Children)
			{
				if (!Child.bSelectable) continue;
				NavigationSelect(Child.Id, Event);
				break;
			}
		}
		else
		{
			size_t Remaining = Tree->GetItemLimit();
			while (Node->Parent.Value && Remaining--)
			{
				const auto Parent = Node->Parent;
				Node = Tree->GetInfo(Parent);
				if (!Node) break;
				if (!Node->bSelectable) continue;
				NavigationSelect(Parent, Event);
				break;
			}
		}
		return {true};
	}
}
