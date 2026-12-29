#pragma once

#include "Widgets/MWidget.h"
#include "Widgets/MListSelection.h"

namespace Durin
{
	class MListView;
	enum class EMonaItemDropZone { AboveItem, OntoItem, BelowItem };

	// Optional direct child of a keyed list. Selection and keyboard focus belong to the list.
	class MTableRowBase : public MCompoundWidget
	{
		auto GetClipping() const -> EMonaClipping override { return EMonaClipping::OnDemand; }

	public:
		auto SetContent(const std::shared_ptr<MWidget>& Child, FMonaSlot Slot = {}) -> bool { return ReplaceContent(Child, Slot); }
		MONACORE_API auto GetOwnerList() const -> std::shared_ptr<MListView>;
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
		MONACORE_API auto OnDragOver(const FMonaDragDropEvent& Event) -> bool override;
		MONACORE_API auto OnDrop(const FMonaDragDropEvent& Event) -> bool override;
		MONACORE_API auto OnDragAutoScroll(const FMonaDragDropEvent& Event, float DeltaSeconds) -> void override;
		virtual auto InitializeRow() -> void {}
		virtual auto ResetRow() -> void {}
		MONACORE_API virtual auto OnDragDetected(const FMonaInput&) -> std::shared_ptr<FMonaDragDropOperation>;
		MONACORE_API auto OnInput(const FMonaInput& Event) -> FMonaReply override;

	private:
		friend class MListView;
		MONACORE_API auto IsCaptureGeometryValid() const -> bool override;
		auto ResolveDropZone(const FMonaDragDropEvent& Event) const -> std::optional<EMonaItemDropZone>;
		std::optional<EMonaItemDropZone> DropZone;
		float HoverSeconds = 0;
		std::weak_ptr<MListView> Owner;
		int32 Index = -1;
		FMonaListItemId Item;
		FVector2f PressPosition{};
		uint64 PressRevision = 0;
		bool bDeferred = false;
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
		MONACORE_API explicit MTableViewBase(float InLineHeight);
		enum class ERowEdge { Start, End };
		MONACORE_API auto InsertRow(ERowEdge Edge, std::shared_ptr<MWidget> Row) -> bool;
		MONACORE_API auto RemoveRow(const std::shared_ptr<MWidget>& Row) -> bool;
		MONACORE_API auto RequestListRefresh() -> void;
		auto GetRefreshVersion() const -> uint64 { return Generation; }
		MONACORE_API auto LineBounds(int32 Index) const -> FMonaRect;
		virtual auto GetLineCount() const -> int32 = 0;
		virtual auto ResolveOffset(bool Reset) -> float { return Offset; }
		virtual auto OnManualScroll() -> void {}
		virtual auto RegenerateItems(int32 Begin, int32 End, bool Reset) -> void = 0;
		MONACORE_API auto UpdateChildrenAfterLayout() -> void override;
		auto ComputeDesiredSize() const -> FVector2f override { return {}; }
		MONACORE_API auto OnInput(const FMonaInput& Event) -> FMonaReply override;

	private:
		auto GetClipping() const -> EMonaClipping final { return EMonaClipping::ClipToBounds; }
		auto IsVerticalScrollOwner() const -> bool final { return true; }
		MONACORE_API auto RevealRect(FMonaRect Target) -> float final;
		auto HasDynamicChildren() const -> bool final { return true; }
		auto ApplyOffset(float Value) -> bool;
		friend class MListView;
		// Empty for uniform tables. Otherwise includes a trailing total-height sentinel.
		std::vector<float> LineOffsets;
		const float LineHeight;
		float Offset = 0, PublishedOffset = 0;
		uint64 Generation = 0;
		bool bRefresh = false;
		FOnScrolled OnScrolled;
	};

	// Fixed-height by default. A generator receives only detached widgets for recycling.
	class MListView : public MTableViewBase
	{
	public:
		using FGenerate = std::function<std::shared_ptr<MWidget>(int32, std::shared_ptr<MWidget>)>;
		using FGenerateItem = std::function<std::shared_ptr<MWidget>(FMonaListItemId, std::shared_ptr<MWidget>)>;
		using FSource = std::shared_ptr<const FMonaListItemsSource>;
		using FGenerator = std::variant<FGenerate, FGenerateItem>;
		using FSelectionChanged = std::function<void(const FMonaListSelectionModel&, EMonaSelectInfo)>;
		using FRowReleased = std::function<void(const std::shared_ptr<MWidget>&)>;
		using FRequired = float;
		struct FArguments
		{
			FSource ListItemsSource;
			FGenerator OnGenerateRow;
			FRowReleased OnRowReleased;
			EMonaSelectionMode SelectionMode = EMonaSelectionMode::None;
			FSelectionChanged OnSelectionChanged;
		};
		// Stable IDs survive reorder. Owners that regenerate IDs remap Item before restoration.
		struct FScrollAnchor
		{
			FMonaListItemId Item;
			float Offset = 0;
			float WithinLine = 0;
		};
		MONACORE_API auto CaptureScrollAnchor() const -> FScrollAnchor;
		MONACORE_API auto RestoreScrollAnchor(FScrollAnchor Anchor) -> void;
		MONACORE_API MListView(float InRowHeight, FGenerate InGenerate);
		MONACORE_API MListView(float InRowHeight, FSource Items, FGenerateItem InGenerate);
		// Count refresh resets index bindings. Snapshot refresh retains rows by identity.
		MONACORE_API auto RefreshItems(int32 Count) -> bool;
		MONACORE_API virtual auto RefreshItems(FSource Items) -> bool;
		auto GetItemsSource() const -> FSource { return Source; }
		// Keyed lists can retain measured heights across source refreshes.
		MONACORE_API auto EnableMeasuredRows() -> void;
		// Forms can tab across unrealized rows. Ordinary lists keep tab traversal local.
		auto SetTabThroughRows(bool Enabled) -> void { bTabThroughRows = Enabled; }
		MONACORE_API auto RebuildList() -> void;

		auto GetSelection() const -> const FMonaListSelectionModel& { return Selection; }
		MONACORE_API auto GetSelectedItems() const -> std::vector<FMonaListItemId>;
		MONACORE_API auto SetSelectionMode(EMonaSelectionMode Mode) -> bool;
		MONACORE_API auto SetOnSelectionChanged(FSelectionChanged Callback) -> void;
		// An owner may consume user gestures before the list changes membership.
		enum class ESelectionIntent { Press, Release, Clear, SelectAll, Navigate, Activate };
		enum class EPressResult { Reject, Handle, Defer };
		using FSelectionIntent = std::function<EPressResult(ESelectionIntent, FMonaListItemId, EKeyModFlags)>;
		MONACORE_API auto SetOnSelectionIntent(FSelectionIntent Callback) -> void;
		using FOnMouseButtonDoubleClick = std::function<void(FMonaListItemId)>;
		auto SetOnMouseButtonDoubleClick(FOnMouseButtonDoubleClick Callback) -> void
		{
			if (CanChange()) OnMouseButtonDoubleClick = std::move(Callback);
		}
		// Hosts may reserve Ctrl+Space for an enclosing command scope.
		auto SetControlSpaceSelectionEnabled(bool Enabled) -> void
		{
			if (CanChange()) bControlSpaceSelection = Enabled;
		}
		auto SetSelectAllCommand(std::shared_ptr<const FMonaUICommandInfo> Command) -> void
		{
			if (CanChange()) SelectAllCommand = std::move(Command);
		}
		// Project unique IDs and cursor together. A local highlight is outside selectable ranges.
		MONACORE_API auto SetSelectionProjection(std::span<const FMonaListItemId> Items, FMonaListItemId Cursor,
			FMonaListItemId Local = {}) -> void;
		// Selection commands return whether membership changed.
		MONACORE_API auto SetSelection(FMonaListItemId Item) -> bool;
		MONACORE_API auto SetItemSelection(FMonaListItemId Item, bool Selected) -> bool;
		MONACORE_API auto SetItemsSelection(std::span<const FMonaListItemId> Items, bool Selected) -> bool;
		MONACORE_API auto SelectRange(FMonaListItemId To, bool Additive = false) -> bool;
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
		friend struct FMonaBuilder;
		MONACORE_API explicit MListView(float Height);
		MONACORE_API auto Construct(FArguments Args) -> bool;
		virtual auto IsTileView() const -> bool { return false; }
		int32 ItemsPerLine = 1;
		FMonaSlot ItemSlot{};
		auto HasPendingReveal() const -> bool { return ScrollTarget.has_value(); }
		MONACORE_API auto ResolveOffset(bool Reset) -> float override;
		auto NotifyDoubleClick(FMonaListItemId Item) -> void
		{
			if (auto Callback = OnMouseButtonDoubleClick) Callback(Item);
		}
		auto CancelRowPress() -> void { ++RowInteractionRevision; }
		// Default table rows defer drag policy to the view. Custom row overrides take priority.
		virtual auto BeginRowDrag(FMonaListItemId) -> std::shared_ptr<FMonaDragDropOperation> { return {}; }
		virtual auto CanDropOnRow(const FMonaDragDropEvent&, EMonaItemDropZone, FMonaListItemId) const -> bool { return false; }
		virtual auto DropOnRow(const FMonaDragDropEvent&, EMonaItemDropZone, FMonaListItemId) -> bool { return false; }
		virtual auto UpdateRowHover(const FMonaDragDropEvent&, EMonaItemDropZone, FMonaListItemId, float) -> void {}
		MONACORE_API auto NavigationSelect(FMonaListItemId Item, const FMonaInput& Event) -> void;
		MONACORE_API auto OnArrangeChildren(FMonaRect Bounds, const FArrangeChild& Arrange) const -> void override;
		MONACORE_API auto OnInput(const FMonaInput& Event) -> FMonaReply override;

	private:
		MONACORE_API auto RequestAdjacentChild(const MWidget& Child, EMonaNavigation Direction) const -> FNavigationRequest override;
		auto GetLineCount() const -> int32 override { return ItemCount() ? 1 + (ItemCount() - 1) / ItemsPerLine : 0; }
		auto OnManualScroll() -> void override { ScrollTarget.reset(); }
		MONACORE_API auto RegenerateItems(int32 Begin, int32 End, bool Reset) -> void override;
		friend class MTableRowBase;
		FOnMouseButtonDoubleClick OnMouseButtonDoubleClick;
		uint64 RowInteractionRevision = 0;
		auto MeasureRows() -> float;
		auto UpdateRows(int32 Begin, int32 End, bool Reset) -> void;
		auto SelectOnClick(FMonaListItemId Item, EKeyModFlags Mods) -> void;
		auto RequestRefresh() -> void;
		auto GenerateRow(int32 Index, std::shared_ptr<MWidget> Row) const -> std::shared_ptr<MWidget>;
		using EOperation = FMonaListSelectionModel::EOperation;
		auto SupportsKeyboardFocus() const -> bool override { return Selection.GetMode() != EMonaSelectionMode::None; }
		auto ApplySelection(EOperation Operation, FMonaListItemId Item, EMonaSelectInfo Info) -> bool;
		auto NotifySelection(bool Changed, EMonaSelectInfo Info, bool PresentationChanged = false) -> void;
		FMonaListSelectionModel Selection;
		FSelectionChanged OnSelectionChanged;
		FRowReleased OnRowReleased;
		FSelectionIntent OnSelectionIntent;
		std::shared_ptr<const FMonaUICommandInfo> SelectAllCommand;
		FMonaListItemId LocalHighlight;
		auto ItemCount() const -> int32 { return Source ? static_cast<int32>(Source->GetItems().size()) : Count; }
		FGenerator Generate;
		FSource Source, BoundSource;
		std::vector<std::shared_ptr<MWidget>> SpareRows;
		std::optional<FMonaListItemId> ScrollTarget;
		int32 Count = 0;
		int32 First = 0;
		bool bControlSpaceSelection = true;
		bool bTabThroughRows = false;
	};
}
