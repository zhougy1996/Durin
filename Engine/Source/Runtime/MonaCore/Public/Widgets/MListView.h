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
		MONACORE_API auto GetItemId() const -> std::optional<FMonaListItemId>;
		MONACORE_API auto IsItemSelected() const -> bool;
		MONACORE_API auto IsItemSelectable() const -> bool;
		MONACORE_API auto HasSelectorFocus() const -> bool;
		MONACORE_API auto GetItemDropZone() const -> std::optional<EMonaItemDropZone>;

	protected:
		// Return the proposed zone, redirect it, or reject with nullopt. Commit only in OnAcceptDrop.
		MONACORE_API virtual auto OnCanAcceptDrop(const FMonaDragDropEvent&, EMonaItemDropZone, FMonaListItemId) const
			-> std::optional<EMonaItemDropZone>;
		MONACORE_API virtual auto OnAcceptDrop(const FMonaDragDropEvent&, EMonaItemDropZone, FMonaListItemId) -> bool;
		auto OnDragLeave(const FMonaDragDropEvent&) -> void override { DropZone.reset(); }
		MONACORE_API auto OnDragOver(const FMonaGeometry& Geometry, const FMonaDragDropEvent& Event) -> FMonaReply override;
		MONACORE_API auto OnDrop(const FMonaGeometry& Geometry, const FMonaDragDropEvent& Event) -> FMonaReply override;
		MONACORE_API auto OnDragAutoScroll(const FMonaDragDropEvent& Event, float DeltaSeconds) -> void override;
		virtual auto InitializeRow() -> void {}
		virtual auto ResetRow() -> void {}
		MONACORE_API virtual auto CreateDragOperation(const FMonaPointerEvent&) -> std::shared_ptr<FMonaDragDropOperation>;
		MONACORE_API auto OnMouseButtonDoubleClick(const FMonaGeometry& Geometry, const FMonaPointerEvent& Event) -> FMonaReply override;
		MONACORE_API auto OnMouseButtonDown(const FMonaGeometry& Geometry, const FMonaPointerEvent& Event) -> FMonaReply override;
		MONACORE_API auto OnMouseMove(const FMonaGeometry& Geometry, const FMonaPointerEvent& Event) -> FMonaReply override;
		MONACORE_API auto OnDragDetected(const FMonaGeometry& Geometry, const FMonaPointerEvent& Event) -> FMonaReply override;
		MONACORE_API auto OnMouseButtonUp(const FMonaGeometry& Geometry, const FMonaPointerEvent& Event) -> FMonaReply override;

	private:
		friend class MListViewBase;
		MONACORE_API auto IsCaptureGeometryValid() const -> bool override;
		auto ResolveDropZone(const FMonaGeometry& Geometry, const FMonaDragDropEvent& Event) const -> std::optional<EMonaItemDropZone>;
		std::optional<EMonaItemDropZone> DropZone;
		float HoverSeconds = 0;
		std::weak_ptr<MListViewBase> Owner;
		int32 Index = -1;
		FMonaListItemId Item;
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
		friend class MTableRowBase;
		// Empty for uniform tables. Otherwise includes a trailing total-height sentinel.
		std::vector<float> LineOffsets;
		float LineHeight = DefaultItemHeight;
		float Offset = 0, PublishedOffset = 0;
		uint64 Generation = 0;
		uint64 RowInteractionRevision = 0;
		bool bRefresh = false;
		bool bRefreshDeferred = false;
		FOnScrolled OnScrolled;
	};

	// Shared selection, measurement and realization over a view-owned display order.
	class MListViewBase : public MTableViewBase
	{
	public:
		template<typename ItemType>
		using TGenerateRow = std::function<std::shared_ptr<MWidget>(ItemType, const std::shared_ptr<MTableViewBase>&)>;
		using FGenerateItem = TGenerateRow<FMonaListItemId>;
		using FSource = std::shared_ptr<const FMonaListItemsSource>;
		using FSelectionChanged = std::function<void(FMonaListItemId, EMonaSelectInfo)>;
		using FRowReleased = std::function<void(const std::shared_ptr<MWidget>&)>;
		// Stable IDs survive reorder. Owners that regenerate IDs remap Item before restoration.
		struct FScrollAnchor
		{
			FMonaListItemId Item;
			float Offset = 0;
			float WithinLine = 0;
		};
		MONACORE_API auto CaptureScrollAnchor() const -> FScrollAnchor;
		MONACORE_API auto RestoreScrollAnchor(FScrollAnchor Anchor) -> void;
		auto GetItems(size_t Start = 0, size_t Count = std::dynamic_extent) const { return Source->GetItems(Start, Count); }
		auto IndexOfItem(FMonaListItemId Id) const -> std::optional<int32> { return Source->FindIndex(Id); }
		auto IsItemSelectable(FMonaListItemId Id) const -> bool { return Source->IsSelectable(Id); }
		// Keyed lists can retain measured heights across source refreshes.
		MONACORE_API auto EnableMeasuredRows() -> void;
		// Forms can tab across unrealized rows. Ordinary lists keep tab traversal local.
		auto SetTabThroughRows(bool Enabled) -> void { bTabThroughRows = Enabled; }
		MONACORE_API auto RebuildList() -> void override;

		auto GetSelection() const -> const FMonaListSelectionModel& { return Selection; }
		MONACORE_API auto GetSelectedItems() const -> std::vector<FMonaListItemId>;
		MONACORE_API auto SetSelectionMode(EMonaSelectionMode Mode) -> bool;
		MONACORE_API auto SetOnSelectionChanged(FSelectionChanged Callback) -> void;
		using FOnItemClicked = std::function<void(FMonaListItemId)>;
		auto SetOnItemClicked(FOnItemClicked Callback) -> void
		{
			if (CanChange()) OnItemClicked = std::move(Callback);
		}
		using FOnMouseButtonDoubleClick = std::function<void(FMonaListItemId)>;
		auto SetOnMouseButtonDoubleClick(FOnMouseButtonDoubleClick Callback) -> void
		{
			if (CanChange()) DoubleClickHandler = std::move(Callback);
		}
		// Hosts may reserve Ctrl+Space for an enclosing command scope.
		auto SetControlSpaceSelectionEnabled(bool Enabled) -> void
		{
			if (CanChange()) bControlSpaceSelection = Enabled;
		}
		auto SetSelectAllCommand(std::shared_ptr<const FUICommandInfo> Command) -> void
		{
			if (CanChange()) SelectAllCommand = std::move(Command);
		}
		MONACORE_API auto SetItemHighlighted(FMonaListItemId Item, bool Highlighted) -> void;
		MONACORE_API auto SetSelection(FMonaListItemId Item, EMonaSelectInfo Info = EMonaSelectInfo::Direct) -> bool;
		// Restore visible membership in one Direct change. Put the primary item first.
		MONACORE_API auto SetSelection(std::span<const FMonaListItemId> Items) -> bool;
		MONACORE_API auto SetItemSelection(FMonaListItemId Item, bool Selected, EMonaSelectInfo Info = EMonaSelectInfo::Direct) -> bool;
		MONACORE_API auto SelectAll() -> bool;
		MONACORE_API auto ClearSelection() -> bool;

		MONACORE_API auto RequestScrollIntoView(FMonaListItemId Item) -> bool;
		// Lookups describe mounted rows only. A pending refresh revokes the old mapping.
		// Borrow the mounted rows only until the next layout or source change.
		auto GetRealizedRows() const -> const FMonaChildView&
		{
			if (IsPendingRefresh() || Source != BoundSource) return MWidget::GetChildren();
			return GetChildren();
		}
		MONACORE_API auto GetVisibleRow(int32 Index) const -> std::shared_ptr<MWidget>;
		MONACORE_API auto GetVisibleRow(FMonaListItemId Item) const -> std::shared_ptr<MWidget>;
		MONACORE_API auto GetItemId(const MWidget& Row) const -> std::optional<FMonaListItemId>;

	protected:
		MONACORE_API MListViewBase();
		MONACORE_API auto ConstructList(float Height, FRowReleased Released, EMonaSelectionMode Mode, FSelectionChanged Changed) -> void;
		MONACORE_API auto SetItemOrder(FSource Items) -> bool;
		auto GetItemOrder() const -> const FSource& { return Source; }
		virtual auto GenerateRow(int32 Index, const std::shared_ptr<MTableViewBase>& Owner) -> std::shared_ptr<MWidget> = 0;
		virtual auto IsTileView() const -> bool { return false; }
		int32 ItemsPerLine = 1;
		FMonaSlot ItemSlot{};
		auto HasPendingReveal() const -> bool { return ScrollTarget.has_value(); }
		MONACORE_API auto ResolveOffset(bool Reset) -> float override;
		auto NotifyDoubleClick(FMonaListItemId Item) -> void
		{
			if (auto Callback = DoubleClickHandler) Callback(Item);
		}
		auto CancelRowPress() -> void { ++RowInteractionRevision; }
		// Default table rows defer drag policy to the view. Custom row overrides take priority.
		virtual auto BeginRowDrag(FMonaListItemId) -> std::shared_ptr<FMonaDragDropOperation> { return {}; }
		virtual auto CanDropOnRow(const FMonaDragDropEvent&, EMonaItemDropZone, FMonaListItemId) const -> bool { return false; }
		virtual auto DropOnRow(const FMonaDragDropEvent&, EMonaItemDropZone, FMonaListItemId) -> bool { return false; }
		virtual auto UpdateRowHover(const FMonaDragDropEvent&, EMonaItemDropZone, FMonaListItemId, float) -> void {}
		MONACORE_API auto NavigationSelect(FMonaListItemId Item, const FMonaKeyEvent& Event) -> void;
		MONACORE_API auto OnArrangeChildren(FMonaRect Bounds, const FArrangeChild& Arrange) const -> void override;
		MONACORE_API auto OnMouseButtonDown(const FMonaGeometry& Geometry, const FMonaPointerEvent& Event) -> FMonaReply override;
		MONACORE_API auto OnKeyDown(const FMonaGeometry& Geometry, const FMonaKeyEvent& Event) -> FMonaReply override;

	private:
		MONACORE_API auto RequestAdjacentChild(const MWidget& Child, EMonaNavigation Direction) const -> FNavigationRequest override;
		auto GetLineCount() const -> int32 override { return ItemCount() ? 1 + (ItemCount() - 1) / ItemsPerLine : 0; }
		auto OnManualScroll() -> void override { ScrollTarget.reset(); }
		MONACORE_API auto RegenerateItems(int32 Begin, int32 End, bool Reset) -> void override;
		friend class MTableRowBase;
		FOnMouseButtonDoubleClick DoubleClickHandler;
		auto MeasureRows() -> float;
		auto ReleaseRow(std::shared_ptr<MWidget> Row) -> void;
		auto UpdateRows(int32 Begin, int32 End, bool Reset) -> void;
		auto SelectOnClick(FMonaListItemId Item, EKeyModFlags Mods, bool DeferSignal) -> bool;
		auto SignalSelectionChanged(EMonaSelectInfo Info) -> void;
		using EOperation = FMonaListSelectionModel::EOperation;
		auto SupportsKeyboardFocus() const -> bool override { return Selection.GetMode() != EMonaSelectionMode::None; }
		auto ApplySelection(EOperation Operation, FMonaListItemId Item, EMonaSelectInfo Info, bool DeferSignal = false) -> bool;
		auto NotifySelection(bool Changed, EMonaSelectInfo Info, bool PresentationChanged = false) -> void;
		FMonaListSelectionModel Selection;
		FSelectionChanged OnSelectionChanged;
		FRowReleased OnRowReleased;
		FOnItemClicked OnItemClicked;
		std::shared_ptr<const FUICommandInfo> SelectAllCommand;
		std::unordered_set<uint64> HighlightedItems;
		auto ItemCount() const -> int32 { return static_cast<int32>(Source->Num()); }
		FSource Source, BoundSource;
		std::optional<FMonaListItemId> ScrollTarget;
		int32 First = 0;
		bool bControlSpaceSelection = true;
		bool bTabThroughRows = false;
	};

	struct FMonaIndexRange
	{
		int32 Count = 0;
	};

	template<typename ItemType>
	class MListView : public MListViewBase
	{
		static_assert(std::is_same_v<ItemType, int32> || std::is_same_v<ItemType, FMonaListItemId>);

	public:
		using FItemsSource = std::conditional_t<std::is_same_v<ItemType, int32>, FMonaIndexRange, FSource>;
		struct FArguments
		{
			float ItemHeight = DefaultItemHeight;
			FItemsSource ListItemsSource{};
			TGenerateRow<ItemType> OnGenerateRow;
			FRowReleased OnRowReleased;
			EMonaSelectionMode SelectionMode = EMonaSelectionMode::None;
			FSelectionChanged OnSelectionChanged;
		};
		auto Construct(FArguments Args) -> void
		{
			Generate = std::move(Args.OnGenerateRow);
			require(Generate);
			ConstructList(Args.ItemHeight, std::move(Args.OnRowReleased), Args.SelectionMode, std::move(Args.OnSelectionChanged));
			SetItemsSource(std::move(Args.ListItemsSource));
		}

		auto SetItemsSource(FItemsSource Items) -> bool
		{
			if constexpr (std::is_same_v<ItemType, int32>)
			{
				if (!CanChange() || Items.Count < 0) return false;
				// Index identity is local to this assignment.
				RebuildList();
				if (Items.Count == static_cast<int32>(GetItemOrder()->Num())) return true;
				return SetItemOrder(FMonaListItemsSource::CreateIndices(Items.Count));
			}
			else return SetItemOrder(std::move(Items));
		}

		auto GetItemsSource() const -> FItemsSource
		{
			if constexpr (std::is_same_v<ItemType, int32>) return {static_cast<int32>(GetItemOrder()->Num())};
			else return GetItemOrder();
		}

	private:
		auto GenerateRow(int32 Index, const std::shared_ptr<MTableViewBase>& Owner) -> std::shared_ptr<MWidget> final
		{
			if constexpr (std::is_same_v<ItemType, int32>) return Generate(Index, Owner);
			else return Generate(GetItemOrder()->ItemAt(Index), Owner);
		}
		TGenerateRow<ItemType> Generate;
	};
}
