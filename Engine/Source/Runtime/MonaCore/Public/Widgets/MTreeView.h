#pragma once

#include "Widgets/MListView.h"

namespace Durin
{
	class MTreeViewBase
	{
	public:
		virtual ~MTreeViewBase() = default;
		using FCanExpand = std::function<bool()>;
		enum class EDropPhase { Validate, Drop };
		struct FRowInfo { int32 Depth; bool bHasChildren; int32 ParentIndex; };
		virtual auto GetRowInfoAt(int32 Index) const -> std::optional<FRowInfo> = 0;
		virtual auto IsExpandedAt(int32 Index) const -> bool = 0;
		virtual auto ExpandAt(int32 Index, bool Expand, bool Recursive = false) -> bool = 0;

	protected:
		MONACORE_API static auto GuardDrag(std::shared_ptr<FMonaDragDropOperation> Operation, std::function<bool()> Current)
			-> std::shared_ptr<FMonaDragDropOperation>;
	};

	template<typename ItemType>
	class MTreeView : public TTypedTableView<ItemType>, public MTreeViewBase
	{
	public:
		using Super = TTypedTableView<ItemType>;
		using Traits = typename Super::Traits;
		using NullableItemType = typename Super::NullableItemType;
		using FItemsSource = TMonaItemsSource<ItemType>;
		using FOnGetChildren = std::function<void(ItemType, std::vector<ItemType>&)>;
		using FOnExpansionChanged = std::function<void(ItemType, bool)>;
		struct FArguments
		{
			float ItemHeight = Super::DefaultItemHeight;
			FItemsSource TreeItemsSource;
			typename Super::FGenerateItem OnGenerateRow;
			FOnGetChildren OnGetChildren;
			std::function<bool(ItemType)> IsSelectable;
			std::function<typename Super::NullableItemType(ItemType)> OnGetParent;
			MListViewBase::FRowReleased OnRowReleased;
			EMonaSelectionMode SelectionMode = EMonaSelectionMode::None;
			typename Super::FSelectionChanged OnSelectionChanged;
			FOnExpansionChanged OnExpansionChanged;
		};
		auto Construct(FArguments Args) -> void
		{
			Roots = std::move(Args.TreeItemsSource);
			Children = std::move(Args.OnGetChildren);
			require(Children);
			Selectable = std::move(Args.IsSelectable);
			Parent = std::move(Args.OnGetParent);
			this->ConstructList(Args.ItemHeight, std::move(Args.OnGenerateRow), std::move(Args.OnRowReleased), Args.SelectionMode,
				std::move(Args.OnSelectionChanged));
			SetOnExpansionChanged(std::move(Args.OnExpansionChanged));
			this->RequestTreeRefresh();
		}
		auto SetTreeItemsSource(FItemsSource Source) -> void
		{
			if (!this->CanChange() || Roots.IsSame(Source)) return;
			Roots = std::move(Source);
			Sparse.clear();
			this->ReplaceSource = true;
			this->RebuildList();
		}
		auto GetTreeItemsSource() const -> const FItemsSource& { return Roots; }
		auto GetRootItems() const -> std::span<const ItemType>
		{
			return Roots.GetItems();
		}
		auto GetChildrenForItem(const ItemType& Item, std::vector<ItemType>& Out) const -> void
		{
			Out.clear();
			Children(Item, Out);
		}
		auto SetOnExpansionChanged(FOnExpansionChanged Callback, MTreeViewBase::FCanExpand Allow = {}) -> void
		{
			this->AllowExpansionInput = std::move(Allow);
			OnExpansionChanged = std::move(Callback);
		}
		using FOnBeginDrag = std::function<std::shared_ptr<FMonaDragDropOperation>(ItemType)>;
		using FDropHandler = std::function<bool(const FMonaDragDropEvent&, ItemType, EMonaItemDropZone, MTreeViewBase::EDropPhase)>;
		auto SetDragDrop(FOnBeginDrag Begin, FDropHandler Receive = {}, float HoverSeconds = 0.5f) -> void
		{
			if (!this->CanChange()) return;
			++DragPolicyRevision;
			OnBeginDrag = std::move(Begin);
			ReceiveDrop = std::move(Receive);
			HoverDelay = std::isfinite(HoverSeconds) ? std::max(0.f, HoverSeconds) : 0.5f;
		}

		auto RequestListRefresh() -> void override
		{
			if (!this->CanChange()) return;
			++DragPolicyRevision;
			QueueProjection();
		}

		auto RequestTreeRefresh() -> void { RequestListRefresh(); }
		auto IsTreeRefreshPending() const -> bool { return PendingTree; }
		auto GetRowInfoAt(int32 Index) const -> std::optional<FRowInfo> override
		{
			if (size_t(Index) >= VisibleRows.size()) return {};
			return VisibleRows[Index];
		}
		auto IsExpandedAt(int32 Index) const -> bool override { return IsItemExpanded(this->Source.ItemAt(Index)); }
		auto ExpandAt(int32 Index, bool Expand, bool Recursive) -> bool override
		{
			return ExpandFromInput(this->Source.ItemAt(Index), Expand, Recursive);
		}
		auto IsItemExpanded(const ItemType& Item) const -> bool
		{
			const auto It = Sparse.find(Item);
			return It != Sparse.end() && It->second.Expanded;
		}
		auto GetRowInfo(const ItemType& Item) const -> std::optional<FRowInfo>
		{
			if (auto Index = this->IndexOfItem(Item)) return VisibleRows[*Index];
			return {};
		}
		auto SetExpandedItems(std::span<const ItemType> Expanded) -> void
		{
			if (!this->CanChange()) return;
			Sparse.clear();
			for (const auto& Item : Expanded)
			{
				if (!Traits::IsValid(Item)) continue;
				Sparse[Item].Expanded = true;
				// Restored descendants can start behind a collapsed ancestor.
				if (Parent) MarkAncestors(Item);
			}
			this->RequestTreeRefresh();
		}

		auto ExpandFromInput(ItemType Item, bool Expand, bool Recursive = false) -> bool
		{
			if (PendingTree || (AllowExpansionInput && !AllowExpansionInput())) return false;
			return SetItemExpansion(Item, Expand, Recursive);
		}

		auto SetItemExpansion(ItemType Item, bool Expand, bool Recursive = false) -> bool
		{
			if (!this->CanChange() || !Traits::IsValid(Item)) return false;
			if (!Recursive) return ChangeExpansion(std::span(&Item, 1), Expand);
			std::vector<ItemType> Branches, Pending{Item};
			TMonaItemSet<ItemType> Visited;
			std::vector<ItemType> Values;
			while (!Pending.empty())
			{
				auto Next = std::move(Pending.back());
				Pending.pop_back();
				if (!Traits::IsValid(Next) || !Visited.insert(Next).second) continue;
				GetChildrenForItem(Next, Values);
				if (Values.empty()) continue;
				Branches.push_back(Next);
				Pending.insert(Pending.end(), Values.rbegin(), Values.rend());
			}
			return ChangeExpansion(Branches, Expand);
		}

		auto ClearExpandedItems() -> bool
		{
			if (!this->CanChange()) return false;
			std::vector<ItemType> Open;
			for (const auto& [Item, Info] : Sparse)
				if (Info.Expanded) Open.push_back(Item);
			return ChangeExpansion(Open, false);
		}

		auto RequestRevealItem(ItemType Item) -> bool
		{
			if (!Traits::IsValid(Item) || !this->CanChange()) return false;
			std::vector<ItemType> Path;
			TMonaItemSet<ItemType> Visited;
			for (NullableItemType Node = Item; Node;)
			{
				if (!Visited.insert(this->Unwrap(Node)).second) return false;
				Node = ParentOf(this->Unwrap(Node));
				if (Node) Path.push_back(this->Unwrap(Node));
			}
			std::ranges::reverse(Path);
			ChangeExpansion(Path, true);
			if (!PendingTree) return this->RequestScrollIntoView(Item);
			this->QueueScrollIntoView(Item);
			return true;
		}

	private:
		FItemsSource Roots;
		FOnGetChildren Children;
		std::function<bool(ItemType)> Selectable;
		std::function<typename Super::NullableItemType(ItemType)> Parent;
		bool PendingTree = false;
		FOnBeginDrag OnBeginDrag;
		FDropHandler ReceiveDrop;
		uint64 DragPolicyRevision = 0;
		float HoverDelay = 0.5f;
		struct FSparseItemInfo
		{
			bool Expanded = false;
			bool HasExpandedChildren = false;
		};
		using FSparseMap = std::unordered_map<ItemType, FSparseItemInfo, typename Traits::Hash, typename Traits::Equal>;
		FSparseMap Sparse;
		FOnExpansionChanged OnExpansionChanged;
		FCanExpand AllowExpansionInput;
		std::vector<FRowInfo> VisibleRows;
		auto ParentOf(const ItemType& Item) const -> NullableItemType
		{
			if (Parent) return Parent(Item);
			if (auto Row = GetRowInfo(Item); Row && Row->ParentIndex >= 0)
				return this->Source.ItemAt(Row->ParentIndex);
			return {};
		}

		auto MarkAncestors(const ItemType& Item) -> void
		{
			for (auto Node = ParentOf(Item); Node; Node = ParentOf(this->Unwrap(Node)))
			{
				auto& Info = Sparse[this->Unwrap(Node)];
				if (std::exchange(Info.HasExpandedChildren, true)) break;
			}
		}

		auto QueueProjection() -> void
		{
			if (std::exchange(PendingTree, true)) return;
			MTableViewBase::RequestListRefresh();
		}

		auto PublishVisibleItems() -> void
		{
			typename Super::FOrder Order;
			const auto RootItems = GetRootItems();
			Order.Reserve(RootItems.size());
			std::vector<FRowInfo> Rows;
			FSparseMap Next;
			// Finish each branch after its last child. Only open branches and their
			// ancestors survive, even when an ancestor hides them from the preorder.
			struct FBranch { size_t End; typename FSparseMap::value_type* State; };
			struct FEntry { ItemType Item; int32 ParentIndex; bool Visible; };
			std::vector<FBranch> Branches;
			std::vector<FEntry> Pending;
			Pending.reserve(RootItems.size());
			for (const auto& Root : RootItems | std::views::reverse) Pending.push_back({Root, -1, true});
			std::vector<ItemType> Values;
			while (!Pending.empty() || !Branches.empty())
			{
				if (!Branches.empty() && Branches.back().End == Pending.size())
				{
					const auto Branch = Branches.back();
					Branches.pop_back();
					if (Branch.State->second.Expanded || Branch.State->second.HasExpandedChildren)
					{
						if (!Branches.empty()) Branches.back().State->second.HasExpandedChildren = true;
					}
					else Next.erase(Branch.State->first);
					continue;
				}

				auto [Item, ParentIndex, Visible] = std::move(Pending.back());
				Pending.pop_back();
				if (Visible && !Order.Add(Item)) continue;
				GetChildrenForItem(Item, Values);
				if (Visible)
				{
					if (Selectable && !Selectable(Item)) Order.Exclude(Item);
					Rows.push_back({static_cast<int32>(Branches.size()), !Values.empty(), ParentIndex});
				}
				if (Values.empty()) continue;
				const auto State = Sparse.find(Item);
				if (State == Sparse.end()) continue;
				const auto Info = State->second;
				if (!Info.Expanded && !Info.HasExpandedChildren) continue;
				auto [It, Added] = Next.try_emplace(Item, FSparseItemInfo{Info.Expanded});
				if (!Added) continue;
				Branches.push_back({Pending.size(), &*It});
				const bool Show = Visible && Info.Expanded;
				if (Show && Values.size() > size_t(Order.Num()))
				{
					const size_t Count = Order.Num() + Values.size();
					Order.Reserve(Count);
					Rows.reserve(Count);
					Pending.reserve(Count);
				}
				for (const auto& Child : Values | std::views::reverse)
					if (Show || Sparse.contains(Child)) Pending.push_back({Child, Order.Num() - 1, Show});
			}
			Sparse = std::move(Next);
			VisibleRows = std::move(Rows);
			this->Source = std::move(Order);
		}

		auto ChangeExpansion(std::span<const ItemType> Items, bool Expand) -> bool
		{
			bool Changed = false;
			for (const auto& Item : Items)
			{
				if (IsItemExpanded(Item) == Expand) continue;
				Sparse[Item].Expanded = Expand;
				if (Expand) MarkAncestors(Item);
				Changed = true;
				if (auto Callback = OnExpansionChanged) Callback(Item, Expand);
			}
			if (Changed) QueueProjection();
			return Changed;
		}

		auto PrepareRefresh() -> void override
		{
			if (std::exchange(PendingTree, false))
			{
				PublishVisibleItems();
				if (PendingTree) return;
			}
			Super::PrepareRefresh();
		}

		auto BeginRowDrag(int32 Index) -> std::shared_ptr<FMonaDragDropOperation> override
		{
			if (!OnBeginDrag || PendingTree) return {};
			auto Current = [Weak = this->weak_from_this(), Revision = DragPolicyRevision] {
				auto View = std::static_pointer_cast<MTreeView>(Weak.lock());
				return View && View->DragPolicyRevision == Revision;
			};
			auto Begin = OnBeginDrag;
			auto Operation = Begin(this->Source.ItemAt(Index));
			return GuardDrag(std::move(Operation), std::move(Current));
		}

		auto CanDropOnRow(const FMonaDragDropEvent& Event, EMonaItemDropZone Zone, int32 Index) const -> bool override
		{
			if (!ReceiveDrop || PendingTree || !Event.Operation || !Event.Operation->IsSourceCurrent()) return false;
			const auto Visible = this->GetRefreshVersion();
			const auto Revision = DragPolicyRevision;
			auto Validate = ReceiveDrop;
			return Validate(Event, this->Source.ItemAt(Index), Zone, EDropPhase::Validate) && Revision == DragPolicyRevision
				&& !PendingTree && Visible == this->GetRefreshVersion() && Event.Operation->IsSourceCurrent();
		}

		auto UpdateRowHover(const FMonaDragDropEvent& Event, EMonaItemDropZone Zone, int32 Index, float Seconds) -> void override
		{
			if (Zone != EMonaItemDropZone::OntoItem || Seconds < HoverDelay || IsExpandedAt(Index)) return;
			const auto Row = GetRowInfoAt(Index);
			if (Row && Row->bHasChildren && CanDropOnRow(Event, Zone, Index)) ExpandAt(Index, true, false);
		}

		auto DropOnRow(const FMonaDragDropEvent& Event, EMonaItemDropZone Zone, int32 Index) -> bool override
		{
			// MTableRowBase revalidates the live zone immediately before this callback.
			auto Commit = ReceiveDrop;
			return Commit && !PendingTree && Event.Operation->IsSourceCurrent()
				&& Commit(Event, this->Source.ItemAt(Index), Zone, EDropPhase::Drop);
		}

		auto OnKeyDown(const FMonaGeometry& Geometry, const FMonaKeyEvent& Event) -> FMonaReply override
		{
			if (PendingTree) return FMonaReply::Unhandled();
			const auto Selector = this->GetSelectorItem();
			if (!this->HasFocus() || !Selector
				|| Event.Has(EKeyModFlags::Alt | EKeyModFlags::Super) || (Event.Key != EKey::Left && Event.Key != EKey::Right))
				return Super::OnKeyDown(Geometry, Event);

			const auto& Item = this->Unwrap(Selector);
			const auto Index = this->IndexOfItem(Item);
			if (!Index) return FMonaReply::Unhandled();
			const auto Node = VisibleRows[*Index];
			const bool Right = Event.Key == EKey::Right;
			const bool Recursive = Event.Has(EKeyModFlags::Shift);
			if (Node.bHasChildren && (Recursive || Right != IsItemExpanded(Item)))
				ExpandFromInput(Item, Right, Recursive);
			else if (Right)
			{
				for (int32 I = *Index + 1; I < this->ItemCount() && VisibleRows[I].Depth > Node.Depth; ++I)
				{
					if (VisibleRows[I].ParentIndex != *Index) continue;
					auto Child = this->Source.ItemAt(I);
					if (!this->IsItemSelectable(Child)) continue;
					this->NavigationSelect(Child, Event);
					break;
				}
			}
			else
			{
				for (int32 I = Node.ParentIndex; I >= 0; I = VisibleRows[I].ParentIndex)
				{
					auto Ancestor = this->Source.ItemAt(I);
					if (!this->IsItemSelectable(Ancestor)) continue;
					this->NavigationSelect(Ancestor, Event);
					break;
				}
			}
			return FMonaReply::Handled();
		}
	};
}
