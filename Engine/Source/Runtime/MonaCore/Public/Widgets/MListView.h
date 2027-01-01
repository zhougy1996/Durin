#pragma once

#include "CoreMinimal.h"
#include "Widgets/MListViewBase.h"
#include "Containers/ArrayView.h"
#include "Widgets/MListSelection.h"

namespace Durin
{
	template<typename ItemType>
	class TTypedTableView : public MListViewBase
	{
	public:
		using FItem = ItemType;
		using Traits = TMonaListTypeTraits<ItemType>;
		using NullableItemType = typename Traits::NullableType;
		using FSelectionChanged = std::function<void(NullableItemType, EMonaSelectInfo)>;
		// Return a detached row for every item. Keep the source stable during generation and release.
		using FGenerateItem = std::function<std::shared_ptr<MTableRowBase>(ItemType, const std::shared_ptr<MTableViewBase>&)>;
		using FOrder = TMonaItemOrder<ItemType>;
		struct FScrollAnchor
		{
			NullableItemType Item{};
			float Offset = 0;
			float WithinLine = 0;
		};
		auto ItemCount() const -> int32 final { return Source.Num(); }
		auto GetItems() const -> TConstArrayView<ItemType> { return Source.GetItems(); }
		auto IndexOfItem(const ItemType& Item) const { return Source.FindIndex(Item); }
		auto IsItemSelectable(const ItemType& Item) const -> bool { return Source.IsSelectable(Item); }
		auto IsItemSelected(const ItemType& Item) const -> bool { return Selection.IsSelected(Item); }
		auto GetNumItemsSelected() const -> int32 { return static_cast<int32>(Selection.Selected.size()); }
		auto GetSelectorItem() const -> NullableItemType
		{
			return Selection.Selector ? NullableItemType(*Selection.Selector) : NullableItemType{};
		}
		auto WidgetFromItem(const ItemType& Item) const -> std::shared_ptr<MTableRowBase>
		{
			if (!GetNumRealizedRows()) return {};
			const auto It = std::ranges::find_if(Mounted, [&](const ItemType& Value) { return typename Traits::Equal{}(Value, Item); });
			return It == Mounted.end() ? nullptr : GetRealizedRowAt(It - Mounted.begin());
		}
		auto ItemFromWidget(const MTableRowBase& Row) const -> NullableItemType
		{
			if (GetVisibleRow(Row.Index).get() != &Row) return {};
			return Mounted[Row.Index - First];
		}
		auto CaptureScrollAnchor() const -> FScrollAnchor
		{
			const auto Line = GetLineAtOffset(GetOffset());
			const auto Index = int64(Line) * ItemsPerLine;
			NullableItemType Item{};
			if (Bound && Index >= First && size_t(Index - First) < Mounted.size()) Item = Mounted[Index - First];
			else if (Index < ItemCount()) Item = Source.ItemAt(static_cast<int32>(Index));
			return {Item, GetOffset(), GetOffset() - GetLineOffset(Line)};
		}
		auto RestoreScrollAnchor(const FScrollAnchor& Anchor) -> void
		{
			if (ScrollTarget) return;
			auto Offset = Anchor.Offset;
			if (Anchor.Item)
				if (auto Index = IndexOfItem(Unwrap(Anchor.Item)))
					Offset = GetLineOffset(*Index / ItemsPerLine) + Anchor.WithinLine;
			SetScrollOffset(Offset);
		}
		auto ScrollToRow(int32 Index) -> void final
		{
			if (Index >= 0 && Index < ItemCount()) RequestScrollIntoView(Source.ItemAt(Index));
		}
		auto SetOnItemsProjected(std::function<void()> Callback) -> void { OnItemsProjected = std::move(Callback); }
		using FOnItemClicked = std::function<void(ItemType)>;
		auto SetOnItemClicked(FOnItemClicked Callback) -> void
		{
			if (CanChange()) OnItemClicked = std::move(Callback);
		}
		using FOnMouseButtonDoubleClick = std::function<void(ItemType)>;
		auto SetOnMouseButtonDoubleClick(FOnMouseButtonDoubleClick Callback) -> void
		{
			if (CanChange()) DoubleClickHandler = std::move(Callback);
		}
		auto RebuildList() -> void override
		{
			if (!CanChange()) return;
			Bound = false;
			Mounted.clear();
			ScrollTarget.reset();
			RequestListRefresh();
		}

		auto RequestScrollIntoView(ItemType Item) -> bool
		{
			if (!CanChange() || !Source.FindIndex(Item)) return false;
			QueueScrollIntoView(Item);
			return true;
		}

		auto GetSelectedItems() const -> std::vector<ItemType>
		{
			return {Selection.Selected.begin(), Selection.Selected.end()};
		}

		auto SetSelectionMode(EMonaSelectionMode Mode) -> bool
		{
			if (!CanChange()) return false;
			if (Selection.GetMode() == Mode) return true;
			const bool Changed = Selection.SetMode(Mode);
			if (Mode == EMonaSelectionMode::None) ReleaseFocus();
			NotifySelection(Changed, EMonaSelectInfo::Direct, true);
			return true;
		}

		auto SetOnSelectionChanged(FSelectionChanged Callback) -> void
		{
			if (CanChange()) OnSelectionChanged = std::move(Callback);
		}

		auto SetItemHighlighted(ItemType Item, bool Highlighted) -> void
		{
			if (!CanChange()) return;
			if (Highlighted ? IndexOfItem(Item) && HighlightedItems.insert(Item).second : HighlightedItems.erase(Item) != 0)
				Invalidate(EMonaInvalidateWidgetReason::Paint);
		}

		auto SetSelection(ItemType Item, EMonaSelectInfo Info = EMonaSelectInfo::Direct) -> bool
		{
			return ApplySelection(EOperation::Replace, Item, Info);
		}

		auto SetSelection(TConstArrayView<ItemType> Items) -> bool
		{
			if (!CanChange() || Selection.GetMode() == EMonaSelectionMode::None) return false;
			const auto Previous = Selection.GetSelectorItem();
			const bool Changed = Selection.Replace(Source, Items);
			NotifySelection(Changed, EMonaSelectInfo::Direct, Selection.SelectorChanged(Previous));
			return Changed;
		}

		auto SetItemSelection(ItemType Item, bool Selected, EMonaSelectInfo Info = EMonaSelectInfo::Direct) -> bool
		{
			return ApplySelection(Selected ? EOperation::Add : EOperation::Remove, Item, Info);
		}

		auto SelectAll(EMonaSelectInfo Info = EMonaSelectInfo::Direct) -> bool
		{
			if (!CanChange() || Selection.GetMode() != EMonaSelectionMode::Multi) return false;
			const auto Before = Selection.Selected.size();
			for (auto Item : GetItems())
				if (Source.AllowsSelection(Item)) Selection.Selected.insert(Item);
			const bool Changed = Before != Selection.Selected.size();
			NotifySelection(Changed, Info);
			return Changed;
		}
		auto ClearSelection(EMonaSelectInfo Info = EMonaSelectInfo::Direct) -> bool
		{
			if (!CanChange()) return false;
			const bool Changed = !Selection.Selected.empty();
			Selection.Selected.clear();
			NotifySelection(Changed, Info);
			return Changed;
		}

	protected:
		auto QueueScrollIntoView(const ItemType& Item) -> void
		{
			ScrollTarget = Item;
			Invalidate(EMonaInvalidateWidgetReason::Arrange);
		}
		static auto Unwrap(const NullableItemType& Value) -> const ItemType&
		{
			if constexpr (std::is_same_v<NullableItemType, ItemType>) return Value;
			else return *Value;
		}
		auto ConstructList(float Height, FGenerateItem Generator, FRowReleased Released, EMonaSelectionMode Mode, FSelectionChanged Changed) -> void
		{
			ConstructRows(Height, std::move(Released));
			require(Generator);
			Generate = std::move(Generator);
			Selection.Mode = Mode;
			OnSelectionChanged = std::move(Changed);
		}
		auto PrepareRefresh() -> void override
		{
			if (std::exchange(ReplaceSource, false))
			{
				HighlightedItems.clear();
				ScrollTarget.reset();
				NotifySelection(Selection.Reconcile({}), EMonaSelectInfo::Direct);
			}
			else
			{
				Source.Prune(HighlightedItems);
				NotifySelection(Selection.Reconcile(Source), EMonaSelectInfo::Direct);
			}
			if (auto Callback = OnItemsProjected) Callback();
		}
		bool ReplaceSource = false;
		FOrder Source;
		auto OnMouseButtonDown(const FMonaGeometry& Geometry, const FMonaPointerEvent& Event) -> FMonaReply override
		{
			if (Event.Button != EMouseButton::Left) return FMonaReply::Unhandled();
			const auto Mode = Selection.GetMode();
			if (Mode == EMonaSelectionMode::None || !ItemCount()) return FMonaReply::Unhandled();
			// Rows handle their own presses. Only empty space clears selection.
			for (size_t I = 0; I < GetChildren().Num(); ++I)
				if (GetChildren().GetChildAt(I)->IsHovered()) return FMonaReply::Unhandled();
			if (!Event.Has(EKeyModFlags::Control | EKeyModFlags::Shift))
				ClearSelection(EMonaSelectInfo::MouseClick);
			return FMonaReply::Handled().SetUserFocus(shared_from_this());
		}

		auto OnKeyDown(const FMonaGeometry& Geometry, const FMonaKeyEvent& Event) -> FMonaReply override
		{
			const auto Mode = Selection.GetMode();
			if (Mode == EMonaSelectionMode::None || !ItemCount()) return FMonaReply::Unhandled();
			const bool Multi = Mode == EMonaSelectionMode::Multi;
			const bool Control = Event.Has(EKeyModFlags::Control);
			const bool Toggle = Mode == EMonaSelectionMode::SingleToggle || (Multi && Control);
			if (!HasFocus()) return FMonaReply::Unhandled();
			if (Multi && IsSelectAll(Event))
			{
				if (!Event.bRepeat) SelectAll(EMonaSelectInfo::KeyPress);
				return FMonaReply::Handled();
			}
			if (Event.Has(EKeyModFlags::Alt | EKeyModFlags::Super)) return FMonaReply::Unhandled();
			const auto Selector = Selection.GetSelectorItem();
			if (Event.GetAction() == EMonaAction::Accept || (bControlSpaceSelection && Event.Key == EKey::Space && Control))
			{
				if (!Selector) return FMonaReply::Unhandled();
				if (!Event.bRepeat)
				{
					RequestScrollIntoView(*Selector);
					ApplySelection(Toggle ? EOperation::Toggle : EOperation::Add, *Selector, EMonaSelectInfo::KeyPress);
				}
				return FMonaReply::Handled();
			}
			const int32 Last = ItemCount() - 1;
			int32 Index = SelectorIndex().value_or(-1);
			switch (Event.Key)
			{
			case EKey::Home: Index = 0; break;
			case EKey::End: Index = Last; break;
			case EKey::Left:
				if (!IsTileView()) return FMonaReply::Unhandled();
				Index = std::max(0, Index - 1);
				break;
			case EKey::Right:
				if (!IsTileView()) return FMonaReply::Unhandled();
				Index = std::min(Last, Index + 1);
				break;
			case EKey::Up: Index = std::max(0, Index - ItemsPerLine); break;
			case EKey::Down: Index = Index < 0 ? 0 : Index + std::min(Last - Index, ItemsPerLine); break;
			default: return FMonaReply::Unhandled();
			}
			const int32 Step = Event.Key == EKey::End || (Selector && (Event.Key == EKey::Up || Event.Key == EKey::Left)) ? -1 : 1;
			while (!Source.AllowsSelection(Source.ItemAt(Index)))
			{
				Index += Step;
				if (Index < 0 || Index > Last) return FMonaReply::Handled();
			}
			NavigationSelect(Source.ItemAt(Index), Event);
			return FMonaReply::Handled();
		}

		auto NavigationSelect(ItemType Item, const FMonaKeyEvent& Event) -> void
		{
			if (!Source.IsSelectable(Item) || !RequestScrollIntoView(Item)) return;
			const bool Multi = Selection.GetMode() == EMonaSelectionMode::Multi;
			const bool Control = Event.Has(EKeyModFlags::Control);
			auto Operation = Multi && Control ? EOperation::Add : EOperation::Replace;
			if (Multi && Event.Has(EKeyModFlags::Shift)) Operation = Control ? EOperation::AddRange : EOperation::Range;
			ApplySelection(Operation, Item, EMonaSelectInfo::Navigation);
		}

	private:
		using EOperation = typename TMonaListSelectionModel<ItemType>::EOperation;
		TMonaListSelectionModel<ItemType> Selection;
		TMonaItemSet<ItemType> HighlightedItems;
		std::vector<ItemType> Mounted;
		std::optional<ItemType> ScrollTarget;
		FGenerateItem Generate;
		FSelectionChanged OnSelectionChanged;
		FOnItemClicked OnItemClicked;
		FOnMouseButtonDoubleClick DoubleClickHandler;
		std::function<void()> OnItemsProjected;

		auto SignalSelectionChanged(EMonaSelectInfo Info) -> void override
		{
			auto Callback = OnSelectionChanged;
			if (!Callback) return;
			if (Selection.Selector && Selection.IsSelected(*Selection.Selector)) Callback(*Selection.Selector, Info);
			else if (!Selection.Selected.empty()) Callback(*Selection.Selected.begin(), Info);
			else Callback({}, Info);
		}
		auto HandlesClick() const -> bool override { return bool(OnItemClicked); }
		auto NotifyDoubleClick(int32 Index) -> void override
		{
			if (auto Callback = DoubleClickHandler) Callback(Mounted[Index - First]);
		}
		auto RowSelected(int32 Index) const -> bool override
		{
			const auto Item = Mounted[Index - First];
			return IsItemSelected(Item) || HighlightedItems.contains(Item);
		}
		auto RowSelectable(int32 Index) const -> bool override
		{
			return Selection.GetMode() != EMonaSelectionMode::None && Source.AllowsSelection(Mounted[Index - First]);
		}
		auto RowHasSelector(int32 Index) const -> bool override
		{
			return Selection.Selector && typename Traits::Equal{}(*Selection.Selector, Mounted[Index - First]);
		}
		auto SelectorIndex() const -> std::optional<int32> override
		{
			return Selection.Selector ? IndexOfItem(*Selection.Selector) : std::nullopt;
		}
		auto SupportsKeyboardFocus() const -> bool override { return Selection.GetMode() != EMonaSelectionMode::None; }
		auto OnManualScroll() -> void override { ScrollTarget.reset(); }
		auto HasPendingReveal() const -> bool override { return ScrollTarget.has_value(); }
		auto PressRow(int32 Index, const FMonaPointerEvent& Event) -> bool override
		{
			const auto Item = Mounted[Index - First];
			const bool Multi = Selection.Mode == EMonaSelectionMode::Multi;
			const bool Range = Multi && Event.Has(EKeyModFlags::Shift);
			const bool Toggle = Multi && Event.Has(EKeyModFlags::Control);
			if (!Range && !Toggle && IsItemSelected(Item)) return false;
			auto Operation = EOperation::Replace;
			if (Range) Operation = EOperation::AddRange;
			else if (Toggle || Selection.Mode == EMonaSelectionMode::SingleToggle) Operation = EOperation::Toggle;
			ApplySelection(Operation, Item, EMonaSelectInfo::MouseClick, true);
			return true;
		}
		auto ReleasePress(int32 Index, const FMonaPointerEvent& Event, bool Changed, bool Hovered) -> void override
		{
			auto Item = Mounted[Index - First];
			if (Changed) SignalSelectionChanged(EMonaSelectInfo::MouseClick);
			else if (Hovered && IsItemSelected(Item))
			{
				if (Selection.Mode == EMonaSelectionMode::SingleToggle)
					SetItemSelection(Item, false, EMonaSelectInfo::MouseClick);
				else if (Selection.Mode == EMonaSelectionMode::Multi && !Event.Has(EKeyModFlags::Control | EKeyModFlags::Shift))
					SetSelection(Item, EMonaSelectInfo::MouseClick);
			}
			if (Hovered && GetVisibleRow(Index))
				if (auto Click = OnItemClicked) Click(Item);
		}
		auto NotifySelection(bool Changed, EMonaSelectInfo Info, bool PresentationChanged = false, bool DeferSignal = false) -> void
		{
			if (Changed || PresentationChanged)
			{
				++RowInteractionRevision;
				Invalidate(EMonaInvalidateWidgetReason::Paint);
			}
			// A gesture can change hidden domain membership even when visible membership is unchanged.
			if (!DeferSignal && (Changed || Info != EMonaSelectInfo::Direct)) SignalSelectionChanged(Info);
		}

		auto ApplySelection(EOperation Operation, ItemType Item, EMonaSelectInfo Info, bool DeferSignal = false) -> bool
		{
			if (!CanChange()) return false;
			const auto Previous = Selection.GetSelectorItem();
			const bool Changed = Selection.Apply(Source, Operation, Item, Info);
			NotifySelection(Changed, Info, Selection.SelectorChanged(Previous), DeferSignal);
			return Changed;
		}

		auto ConsumeScrollTarget() -> std::optional<int32> override
		{
			const auto Target = std::exchange(ScrollTarget, {});
			return Target ? Source.FindIndex(*Target) : std::nullopt;
		}

		auto FindPreviousItem(size_t Position) const -> std::optional<int32> override
		{
			return Mounted.empty() ? std::nullopt : Source.FindIndex(Mounted[Position]);
		}

		auto MatchesItem(size_t Position) const -> bool override
		{
			return typename Traits::Equal{}(Mounted[Position], Source.ItemAt(First + int32(Position)));
		}

		auto RegenerateItems(int32 Begin, int32 End, bool Reset) -> void override
		{
			const auto Items = GetItems();
			Begin = static_cast<int32>(std::min<int64>(Items.Num(), int64(Begin) * ItemsPerLine));
			End = static_cast<int32>(std::min<int64>(Items.Num(), int64(End) * ItemsPerLine));
			const auto Count = size_t(End - Begin);
			if (CanKeepRows(Begin, Count, Reset)) return;

			// Match only the next clipped window against previously mounted identities.
			const auto Window = Items.Slice(Begin, Count);
			std::vector<ItemType> Next(Window.begin(), Window.end());
			std::unordered_map<ItemType, size_t, typename Traits::Hash, typename Traits::Equal> Slots;
			Slots.reserve(Count);
			for (size_t I = 0; I < Count; ++I) require(Slots.emplace(Next[I], I).second);
			ReconcileRows(Begin, Count, [&](size_t I) -> std::optional<size_t> {
				if (Mounted.empty()) return {};
				const auto It = Slots.find(Mounted[I]);
				return It == Slots.end() ? std::nullopt : std::optional(It->second);
			}, [&](int32 Index, const std::shared_ptr<MTableViewBase>& Owner) {
				return Generate(Next[Index - Begin], Owner);
			});
			Mounted = std::move(Next);
			BindRows();
		}
	};

	// The model owns flat order. Refresh reconciles view state and mounted rows.
	template<typename ItemType>
	class MListView : public TTypedTableView<ItemType>
	{
	public:
		using Super = TTypedTableView<ItemType>;
		using FItemsSource = TMonaItemsSource<ItemType>;
		struct FArguments
		{
			float ItemHeight = Super::DefaultItemHeight;
			FItemsSource ListItemsSource{};
			typename Super::FGenerateItem OnGenerateRow;
			MListViewBase::FRowReleased OnRowReleased;
			EMonaSelectionMode SelectionMode = EMonaSelectionMode::None;
			typename Super::FSelectionChanged OnSelectionChanged;
		};
		auto Construct(FArguments Args) -> void
		{
			this->ConstructList(Args.ItemHeight, std::move(Args.OnGenerateRow), std::move(Args.OnRowReleased), Args.SelectionMode,
				std::move(Args.OnSelectionChanged));
			this->Source.Observe(std::move(Args.ListItemsSource));
			this->RequestListRefresh();
		}
		auto GetItemsSource() const -> const FItemsSource& { return this->Source.GetItemsSource(); }
		auto SetItemsSource(FItemsSource Source) -> bool
		{
			if (!this->CanChange()) return false;
			if (GetItemsSource().IsSame(Source)) return true;
			this->Source.Observe(std::move(Source));
			this->ReplaceSource = true;
			this->RebuildList();
			return true;
		}
	};
}
