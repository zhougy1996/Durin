#pragma once

#include "Widgets/MWidget.h"
#include "Widgets/MListSelection.h"

namespace Durin
{
	class MListViewBase;
	enum class EMonaItemDropZone { AboveItem, OntoItem, BelowItem };

	// Optional direct child of a keyed list. Selection and keyboard focus belong to the list.
	class MTableRowBase : public MCompoundWidget
	{
		auto GetClipping() const -> EMonaClipping override { return EMonaClipping::OnDemand; }

	public:
		auto SetContent(const std::shared_ptr<MWidget>& Child, FMonaSlot Slot = {}) -> bool { return ReplaceContent(Child, Slot); }
		MONACORE_API auto GetOwnerList() const -> std::shared_ptr<MListViewBase>;
		MONACORE_API auto GetIndexInList() const -> std::optional<int32>;
		MONACORE_API auto IsItemSelected() const -> bool;
		MONACORE_API auto IsItemSelectable() const -> bool;
		MONACORE_API auto HasSelectorFocus() const -> bool;
		MONACORE_API auto GetItemDropZone() const -> std::optional<EMonaItemDropZone>;

	protected:
		// Return the proposed zone, redirect it, or reject with nullopt. Commit only in OnAcceptDrop.
		MONACORE_API virtual auto OnCanAcceptDrop(const FMonaDragDropEvent&, EMonaItemDropZone) const
			-> std::optional<EMonaItemDropZone>;
		MONACORE_API virtual auto OnAcceptDrop(const FMonaDragDropEvent&, EMonaItemDropZone) -> bool;
		auto OnDragLeave(const FMonaDragDropEvent&) -> void override { DropZone.reset(); }
		MONACORE_API auto OnDragOver(const FMonaGeometry& Geometry, const FMonaDragDropEvent& Event) -> FMonaReply override;
		MONACORE_API auto OnDrop(const FMonaGeometry& Geometry, const FMonaDragDropEvent& Event) -> FMonaReply override;
		MONACORE_API auto OnDragAutoScroll(const FMonaDragDropEvent& Event, float DeltaSeconds) -> void override;
		virtual auto InitializeRow() -> void {}
		virtual auto ResetRow() -> void {}
		virtual auto CanReuseRow() const -> bool { return true; }
		MONACORE_API virtual auto CreateDragOperation(const FMonaPointerEvent&) -> std::shared_ptr<FMonaDragDropOperation>;
		MONACORE_API auto OnMouseButtonDoubleClick(const FMonaGeometry& Geometry, const FMonaPointerEvent& Event) -> FMonaReply override;
		MONACORE_API auto OnMouseButtonDown(const FMonaGeometry& Geometry, const FMonaPointerEvent& Event) -> FMonaReply override;
		MONACORE_API auto OnMouseMove(const FMonaGeometry& Geometry, const FMonaPointerEvent& Event) -> FMonaReply override;
		MONACORE_API auto OnDragDetected(const FMonaGeometry& Geometry, const FMonaPointerEvent& Event) -> FMonaReply override;
		MONACORE_API auto OnMouseButtonUp(const FMonaGeometry& Geometry, const FMonaPointerEvent& Event) -> FMonaReply override;

	private:
		friend class MListViewBase;
		template<typename> friend class TTypedTableView;
		MONACORE_API auto IsCaptureGeometryValid() const -> bool override;
		auto ResolveDropZone(const FMonaGeometry& Geometry, const FMonaDragDropEvent& Event) const -> std::optional<EMonaItemDropZone>;
		std::optional<EMonaItemDropZone> DropZone;
		float HoverSeconds = 0;
		std::weak_ptr<MListViewBase> Owner;
		int32 Index = -1;
		FVector2f PressPosition{};
		uint64 PressRevision = 0;
		bool bChangedSelectionOnMouseDown = false;
		bool bDragDetected = false;
	};

	// Logical units. Offset and viewport describe the scrolling body only.
	struct FMonaTableScrollMetrics
	{
		float Offset, Viewport, Content;
		auto MaxOffset() const -> float { return std::max(0.f, Content - Viewport); }
		auto ThumbFraction() const -> float { return Content > Viewport ? Viewport / Content : 1.f; }
		auto Position() const -> float { return MaxOffset() > 0 ? std::clamp(Offset / MaxOffset(), 0.f, 1.f) : 0.f; }
	};

	// A vertical virtual viewport. Derived views map visible lines to model items and widgets.
	class MTableViewBase : public MFixedPanel
	{
	public:
		MONACORE_API virtual auto RequestListRefresh() -> void;
		virtual auto RebuildList() -> void = 0;
		using FOnScrolled = std::function<void(FMonaTableScrollMetrics)>;
		auto GetOffset() const -> float { return Offset; }
		auto GetLineHeight() const -> float { return LineHeight; }
		auto IsPendingRefresh() const -> bool { return bRefresh; }
		// Measured lists use the line height as a minimum and an offscreen estimate.
		MONACORE_API auto GetLineOffset(int32 Index) const -> float;
		MONACORE_API auto GetLineAtOffset(float Position) const -> int32;
		MONACORE_API auto GetContentHeight() const -> float;
		MONACORE_API auto GetScrollMetrics() const -> FMonaTableScrollMetrics;
		MONACORE_API auto SetScrollOffset(float Value) -> bool;
		MONACORE_API auto ScrollBy(float Delta) -> bool;
		MONACORE_API auto SetOnScrolled(FOnScrolled Callback) -> void;
		MONACORE_API auto ScrollAtEdge(FVector2f Position, float DeltaSeconds) -> bool;

	protected:
		static constexpr float DefaultItemHeight = 20;
		auto GetRefreshVersion() const -> uint64 { return Generation; }
		MONACORE_API auto LineBounds(int32 Index) const -> FMonaRect;
		virtual auto GetLineCount() const -> int32 = 0;
		virtual auto PrepareRefresh() -> void {}
		virtual auto ResolveOffset(bool Reset) -> float { return Offset; }
		virtual auto OnManualScroll() -> void {}
		virtual auto RegenerateItems(int32 Begin, int32 End, bool Reset) -> void = 0;
		MONACORE_API auto UpdateChildrenAfterLayout() -> void override;
		auto ComputeDesiredSize() const -> FVector2f override { return {}; }
		MONACORE_API auto OnMouseWheel(const FMonaGeometry& Geometry, const FMonaPointerEvent& Event) -> FMonaReply override;

	private:
		auto GetClipping() const -> EMonaClipping final { return EMonaClipping::ClipToBounds; }
		auto IsVerticalScrollOwner() const -> bool final { return true; }
		MONACORE_API auto RevealRect(FMonaRect Target) -> float final;
		auto HasDynamicChildren() const -> bool final { return true; }
		auto OnRootChanged() -> void override { bRefreshDeferred = false; }
		auto OnWidgetUpdate() -> void override
		{
			if (std::exchange(bRefreshDeferred, false)) Invalidate(EMonaInvalidateWidgetReason::Arrange);
		}
		auto ApplyOffset(float Value) -> bool;
		friend class MListViewBase;
		template<typename> friend class TTypedTableView;
		friend class MTableRowBase;
		// Only rows taller than the estimate contribute to subsequent offsets.
		struct FLineExtra { int32 Index; float Cumulative; };
		std::vector<FLineExtra> LineExtras;
		bool bMeasureRows = false;
		float LineHeight = DefaultItemHeight;
		float Offset = 0, PublishedOffset = 0;
		uint64 Generation = 0;
		uint64 RowInteractionRevision = 0;
		bool bRefresh = false;
		bool bRefreshDeferred = false;
		FOnScrolled OnScrolled;
	};

	// Geometry and pointer gestures only address mounted rows. The typed owner resolves
	// the current item before selection, drag or click callbacks.
	class MListViewBase : public MTableViewBase
	{
	public:
		using FRowReleased = std::function<void(const std::shared_ptr<MWidget>&)>;
		virtual auto ItemCount() const -> int32 = 0;
		MONACORE_API auto EnableMeasuredRows() -> void;
		auto SetTabThroughRows(bool Enabled) -> void { bTabThroughRows = Enabled; }
		auto GetRealizedRows() const -> const FMonaChildView&
		{
			if (IsPendingRefresh() || !Bound) return MWidget::GetChildren();
			return GetChildren();
		}
		MONACORE_API auto GetVisibleRow(int32 Index) const -> std::shared_ptr<MWidget>;
		virtual auto ScrollToRow(int32 Index) -> void = 0;
		// Hosts may reserve Ctrl+Space for an enclosing command scope.
		auto SetControlSpaceSelectionEnabled(bool Enabled) -> void
		{
			if (CanChange()) bControlSpaceSelection = Enabled;
		}
		auto SetSelectAllCommand(std::shared_ptr<const FUICommandInfo> Command) -> void
		{
			if (CanChange()) SelectAllCommand = std::move(Command);
		}

	protected:
		MONACORE_API MListViewBase();
		MONACORE_API auto ResolveTileOffset(float ItemWidth, bool Reset) -> float;
		virtual auto IsTileView() const -> bool { return false; }
		virtual auto ResolveListOffset(bool Reset) -> float = 0;
		auto ResolveOffset(bool Reset) -> float override { return ResolveListOffset(Reset); }
		virtual auto SelectorIndex() const -> std::optional<int32> = 0;
		virtual auto HasPendingReveal() const -> bool = 0;
		virtual auto RowHasSelector(int32 Index) const -> bool = 0;
		virtual auto BeginRowDrag(int32) -> std::shared_ptr<FMonaDragDropOperation> { return {}; }
		virtual auto CanDropOnRow(const FMonaDragDropEvent&, EMonaItemDropZone, int32) const -> bool { return false; }
		virtual auto DropOnRow(const FMonaDragDropEvent&, EMonaItemDropZone, int32) -> bool { return false; }
		virtual auto UpdateRowHover(const FMonaDragDropEvent&, EMonaItemDropZone, int32, float) -> void {}
		MONACORE_API auto OnArrangeChildren(FMonaRect Bounds, const FArrangeChild& Arrange) const -> void override;
		MONACORE_API auto MeasureRows() -> float;
		MONACORE_API auto ReleaseRow(std::shared_ptr<MWidget> Row) -> void;
		MONACORE_API auto IsSelectAll(const FMonaKeyEvent& Event) const -> bool;
		int32 First = 0;
		int32 ItemsPerLine = 1;
		FMonaSlot ItemSlot{};
		FRowReleased OnRowReleased;
		bool Bound = false;
		bool bControlSpaceSelection = true;

	private:
		friend class MTableRowBase;
		virtual auto RowSelected(int32 Index) const -> bool = 0;
		virtual auto RowSelectable(int32 Index) const -> bool = 0;
		virtual auto HandlesClick() const -> bool = 0;
		virtual auto PressRow(int32 Index, const FMonaPointerEvent& Event) -> bool = 0;
		virtual auto ReleasePress(int32 Index, const FMonaPointerEvent& Event, bool Changed, bool Hovered) -> void = 0;
		virtual auto SignalSelectionChanged(EMonaSelectInfo Info) -> void = 0;
		virtual auto NotifyDoubleClick(int32 Index) -> void = 0;
		MONACORE_API auto RequestAdjacentChild(const MWidget& Child, EMonaNavigation Direction) const -> FNavigationRequest override;
		auto GetLineCount() const -> int32 override { return ItemCount() ? 1 + (ItemCount() - 1) / ItemsPerLine : 0; }
		std::shared_ptr<const FUICommandInfo> SelectAllCommand;
		bool bTabThroughRows = false;
	};

	template<typename ItemType>
	class TTypedTableView : public MListViewBase
	{
	public:
		using FItem = ItemType;
		using Traits = TMonaListTypeTraits<ItemType>;
		using NullableItemType = typename Traits::NullableType;
		using FSelectionChanged = std::function<void(NullableItemType, EMonaSelectInfo)>;
		using FGenerateItem = std::function<std::shared_ptr<MWidget>(ItemType, const std::shared_ptr<MTableViewBase>&)>;
		using FOrder = TMonaItemOrder<ItemType>;
		struct FScrollAnchor
		{
			NullableItemType Item{};
			float Offset = 0;
			float WithinLine = 0;
		};
		auto ItemCount() const -> int32 final { return Source.Num(); }
		auto GetItems(size_t Start = 0, size_t Count = std::dynamic_extent) const { return Source.GetItems(Start, Count); }
		auto IndexOfItem(const ItemType& Item) const { return Source.FindIndex(Item); }
		auto IsItemSelectable(const ItemType& Item) const -> bool { return Source.IsSelectable(Item); }
		auto IsItemSelected(const ItemType& Item) const -> bool { return Selection.IsSelected(Item); }
		auto GetNumItemsSelected() const -> int32 { return static_cast<int32>(Selection.Selected.size()); }
		auto GetSelectorItem() const -> NullableItemType
		{
			return Selection.Selector ? NullableItemType(*Selection.Selector) : NullableItemType{};
		}
		auto WidgetFromItem(const ItemType& Item) const -> std::shared_ptr<MWidget>
		{
			if (!Bound || IsPendingRefresh()) return {};
			const auto It = std::ranges::find_if(Mounted, [&](const ItemType& Value) { return typename Traits::Equal{}(Value, Item); });
			return It == Mounted.end() ? nullptr : GetChildren()[It - Mounted.begin()];
		}
		auto ItemFromWidget(const MWidget& Row) const -> NullableItemType
		{
			if (!Bound || IsPendingRefresh()) return {};
			if (auto* TableRow = dynamic_cast<const MTableRowBase*>(&Row))
			{
				if (GetVisibleRow(TableRow->Index).get() != &Row) return {};
				return Mounted[TableRow->Index - First];
			}
			const auto It = std::ranges::find(GetChildren(), &Row, &std::shared_ptr<MWidget>::get);
			if (It == GetChildren().end()) return {};
			return Mounted[It - GetChildren().begin()];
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

		auto SetSelection(std::span<const ItemType> Items) -> bool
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
			LineHeight = std::isfinite(Height) ? std::max(1.f, Height) : 1.f;
			require(Generator);
			Generate = std::move(Generator);
			OnRowReleased = std::move(Released);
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
			// Only an unhandled hit on a published row reaches the list.
			const auto Row = std::ranges::find_if(GetChildren(), [](const auto& Child) { return Child->IsHovered(); });
			if (Row == GetChildren().end())
			{
				if (!Event.Has(EKeyModFlags::Control | EKeyModFlags::Shift))
					ClearSelection(EMonaSelectInfo::MouseClick);
			}
			else
			{
				const auto Item = ItemFromWidget(**Row);
				if (!Item || !IsItemSelectable(Unwrap(Item))) return FMonaReply::Unhandled();
				SelectOnClick(Unwrap(Item), Event.Mods, false);
			}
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
			const bool Modified = Selection.Mode == EMonaSelectionMode::Multi && Event.Has(EKeyModFlags::Control | EKeyModFlags::Shift);
			if (!Modified && IsItemSelected(Item)) return false;
			SelectOnClick(Item, Event.Mods, true);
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

		auto SelectOnClick(ItemType Item, EKeyModFlags Mods, bool DeferSignal) -> bool
		{
			const auto Mode = Selection.GetMode();
			auto Operation = EOperation::Replace;
			if (Mode == EMonaSelectionMode::Multi && (Mods & EKeyModFlags::Shift) != EKeyModFlags::None) Operation = EOperation::AddRange;
			else if (Mode == EMonaSelectionMode::SingleToggle
				|| (Mode == EMonaSelectionMode::Multi && (Mods & EKeyModFlags::Control) != EKeyModFlags::None)) Operation = EOperation::Toggle;
			return ApplySelection(Operation, Item, EMonaSelectInfo::MouseClick, DeferSignal);
		}

		auto ResolveListOffset(bool Reset) -> float override
		{
			const auto Clip = GetArrangedClip();
			if (Clip.Max.y <= Clip.Min.y) return GetOffset();
			const float Measured = !bMeasureRows || Reset ? GetOffset() : MeasureRows();
			if (ScrollTarget)
			{
				const auto Index = Source.FindIndex(*ScrollTarget);
				ScrollTarget.reset();
				if (Index) return GetOffset() + RevealDelta(LineBounds(*Index / ItemsPerLine));
			}
			else if (Reset && !Mounted.empty() && HasFocusWithin() && !bMeasureRows)
			{
				for (size_t I = 0; I < GetChildren().size(); ++I)
				{
					if (!GetChildren()[I]->HasFocusWithin()) continue;
					const int32 Index = First + static_cast<int32>(I);
					if (auto Next = Source.FindIndex(Mounted[I]))
						return GetOffset() + (*Next / ItemsPerLine - Index / ItemsPerLine) * GetLineHeight();
					break;
				}
			}
			return Measured;
		}

		auto RegenerateItems(int32 Begin, int32 End, bool Reset) -> void override
		{
			const int32 Count = ItemCount();
			UpdateRows(static_cast<int32>(std::min<int64>(Count, int64(Begin) * ItemsPerLine)),
				static_cast<int32>(std::min<int64>(Count, int64(End) * ItemsPerLine)), Reset);
			if (IsPendingRefresh())
			{
				Bound = false;
				Mounted.clear();
				while (!GetChildren().empty()) ReleaseRow(GetChildren().back());
			}
		}

		auto UpdateRows(int32 Begin, int32 End, bool Reset) -> void
		{
			const auto Count = size_t(End - Begin);
			if (Bound && First == Begin && Mounted.size() == Count)
			{
				if (!Reset) return;
				size_t I = 0;
				for (; I < Count; ++I)
				{
					const auto* Row = dynamic_cast<const MTableRowBase*>(GetChildren()[I].get());
					if (!typename Traits::Equal{}(Mounted[I], Source.ItemAt(Begin + int32(I))) || (Row && !Row->CanReuseRow())) break;
				}
				if (I == Count) return;
			}

			// Match only the next clipped window against previously mounted identities.
			std::unordered_map<ItemType, size_t, typename Traits::Hash, typename Traits::Equal> Slots;
			Slots.reserve(Count);
			std::vector<ItemType> Next;
			Next.reserve(Count);
			for (int32 Index = Begin; Index < End; ++Index)
			{
				Next.push_back(Source.ItemAt(Index));
				Slots.emplace(Next.back(), Next.size() - 1);
			}
			Bound = false;
			const auto Owner = std::static_pointer_cast<MTableViewBase>(shared_from_this());
			std::vector<std::shared_ptr<MWidget>> Ordered(Count);
			for (size_t I = GetChildren().size(); I-- > 0;)
			{
				const auto It = Mounted.empty() ? Slots.end() : Slots.find(Mounted[I]);
				const auto* Row = dynamic_cast<const MTableRowBase*>(GetChildren()[I].get());
				if (It != Slots.end() && (!Row || Row->CanReuseRow()))
					Ordered[It->second] = GetChildren()[I];
				else ReleaseRow(GetChildren()[I]);
				if (IsPendingRefresh()) return;
			}
			for (size_t I = 0; I < Ordered.size(); ++I)
			{
				if (Ordered[I]) continue;
				auto Row = Generate(Next[I], Owner);
				if (IsPendingRefresh()) return;
				if (Row && AppendChild(Row))
				{
					Ordered[I] = GetChildren().back();
					continue;
				}
				if (IsPendingRefresh()) return;
				// A failed generator leaves a contiguous prefix, never a hole.
				for (size_t J = I + 1; J < Ordered.size(); ++J)
					if (Ordered[J]) ReleaseRow(Ordered[J]);
				Ordered.resize(I);
				break;
			}
			if (IsPendingRefresh()) return;
			if (First != Begin || !std::ranges::equal(GetChildren(), Ordered))
			{
				SetChildOrder(std::move(Ordered));
				First = Begin;
				Invalidate(EMonaInvalidateWidgetReason::Arrange);
			}
			Next.erase(Next.begin() + GetChildren().size(), Next.end());
			Mounted = std::move(Next);
			Bound = true;
			const auto Rows = Mounted.size();
			for (size_t I = 0; I < Rows && !IsPendingRefresh(); ++I)
			{
				auto* Row = dynamic_cast<MTableRowBase*>(GetChildren()[I].get());
				if (!Row) continue;
				const bool NewBinding = Row->Owner.expired();
				if (NewBinding) Row->Owner = std::static_pointer_cast<MListViewBase>(shared_from_this());
				const int32 Index = First + static_cast<int32>(I);
				if (Row->Index != Index) Row->Index = Index;
				if (NewBinding) Row->InitializeRow();
			}
		}
	};

	// Count-only output has no model identity. Replacing it always retires the old rows.
	class MIndexListView final : public TTypedTableView<int32>
	{
	public:
		struct FArguments
		{
			float ItemHeight = DefaultItemHeight;
			FGenerateItem OnGenerateRow;
			FRowReleased OnRowReleased;
		};
		auto Construct(FArguments Args) -> void
		{
			ConstructList(Args.ItemHeight, std::move(Args.OnGenerateRow), std::move(Args.OnRowReleased), EMonaSelectionMode::None, {});
		}
		auto SetItemCount(int32 Count) -> bool
		{
			if (!CanChange() || Count < 0) return false;
			RebuildList();
			FOrder Order;
			Order.SetCount(Count);
			Source = std::move(Order);
			return true;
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
