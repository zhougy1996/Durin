#include "Widgets/MListView.h"

namespace Durin
{
	auto MTableRowBase::GetOwnerList() const -> std::shared_ptr<MListViewBase>
	{
		auto List = Owner.lock();
		if (!List || List->GetVisibleRow(Index).get() != this) return {};
		return List;
	}

	auto MTableRowBase::GetIndexInList() const -> std::optional<int32>
	{
		if (!GetOwnerList()) return {};
		return Index;
	}

	auto MTableRowBase::GetItemId() const -> std::optional<FMonaListItemId>
	{
		if (!GetOwnerList()) return {};
		return Item;
	}

	auto MTableRowBase::IsItemSelected() const -> bool
	{
		auto List = GetOwnerList();
		return List && (List->GetSelection().IsSelected(Item) || List->HighlightedItems.contains(Item.Value));
	}

	auto MTableRowBase::IsItemSelectable() const -> bool
	{
		auto List = GetOwnerList();
		return List && List->GetSelection().GetMode() != EMonaSelectionMode::None && List->Source->IsSelectable(Item);
	}

	auto MTableRowBase::HasSelectorFocus() const -> bool
	{
		auto List = GetOwnerList();
		return List && List->HasFocus() && List->GetSelection().GetSelectorItem() == Item;
	}

	auto MTableRowBase::GetItemDropZone() const -> std::optional<EMonaItemDropZone>
	{
		return IsDragOverHandler() && GetOwnerList() ? DropZone : std::nullopt;
	}

	auto MTableRowBase::CreateDragOperation(const FMonaPointerEvent&) -> std::shared_ptr<FMonaDragDropOperation>
	{
		auto List = GetOwnerList();
		return List ? List->BeginRowDrag(Item) : nullptr;
	}

	auto MTableRowBase::OnCanAcceptDrop(const FMonaDragDropEvent& Event, EMonaItemDropZone Zone, FMonaListItemId Id) const
		-> std::optional<EMonaItemDropZone>
	{
		auto List = GetOwnerList();
		if (List && List->CanDropOnRow(Event, Zone, Id)) return Zone;
		return {};
	}

	auto MTableRowBase::OnAcceptDrop(const FMonaDragDropEvent& Event, EMonaItemDropZone Zone, FMonaListItemId Id) -> bool
	{
		auto List = GetOwnerList();
		return List && List->DropOnRow(Event, Zone, Id);
	}

	auto MTableRowBase::ResolveDropZone(const FMonaGeometry& Geometry, const FMonaDragDropEvent& Event) const -> std::optional<EMonaItemDropZone>
	{
		const auto Id = GetItemId();
		if (!Id || !Geometry.Contains(Event.Pointer.Position)) return {};
		const float Height = Geometry.GetLocalSize().y;
		const float Y = Geometry.SurfaceToLocal(Event.Pointer.Position).y;
		const float Boundary = std::clamp(Height * 0.25f, 3.f, 10.f);
		auto Proposed = EMonaItemDropZone::OntoItem;
		if (Y < Boundary) Proposed = EMonaItemDropZone::AboveItem;
		else if (Y > Height - Boundary) Proposed = EMonaItemDropZone::BelowItem;
		auto Zone = OnCanAcceptDrop(Event, Proposed, *Id);
		// A callback can publish a replacement snapshot before the next layout.
		return GetItemId() == Id ? Zone : std::nullopt;
	}

	auto MTableRowBase::OnDragOver(const FMonaGeometry& Geometry, const FMonaDragDropEvent& Event) -> FMonaReply
	{
		const auto Zone = ResolveDropZone(Geometry, Event);
		if (DropZone != Zone) HoverSeconds = 0;
		DropZone = Zone;
		return DropZone.has_value() ? FMonaReply::Handled() : FMonaReply::Unhandled();
	}

	auto MTableRowBase::OnDrop(const FMonaGeometry& Geometry, const FMonaDragDropEvent& Event) -> FMonaReply
	{
		const auto Zone = ResolveDropZone(Geometry, Event);
		return Zone && OnAcceptDrop(Event, *Zone, Item) ? FMonaReply::Handled() : FMonaReply::Unhandled();
	}

	auto MTableRowBase::OnDragAutoScroll(const FMonaDragDropEvent& Event, float DeltaSeconds) -> void
	{
		auto List = GetOwnerList();
		if (!List || !DropZone) return;
		if (!List->ScrollAtEdge(Event.Pointer.Position, DeltaSeconds))
		{
			HoverSeconds += DeltaSeconds;
			List->UpdateRowHover(Event, *DropZone, Item, HoverSeconds);
		}
	}

	auto MTableRowBase::IsCaptureGeometryValid() const -> bool
	{
		auto List = GetOwnerList();
		return List && List->RowInteractionRevision == PressRevision && GetArrangedGeometry().Contains(PressPosition);
	}

	auto MTableRowBase::OnMouseButtonDoubleClick(const FMonaGeometry& Geometry, const FMonaPointerEvent& Event) -> FMonaReply
	{
		auto List = GetOwnerList();
		if (!List || Event.Button != EMouseButton::Left || (!List->OnItemClicked && !IsItemSelectable()))
			return FMonaReply::Unhandled();
		List->NotifyDoubleClick(Item);
		return FMonaReply::Handled();
	}

	auto MTableRowBase::OnMouseButtonDown(const FMonaGeometry& Geometry, const FMonaPointerEvent& Event) -> FMonaReply
	{
		if (Event.Button != EMouseButton::Left) return FMonaReply::Unhandled();
		auto List = GetOwnerList();
		if (!List) return FMonaReply::Unhandled();
		const bool Selectable = IsItemSelectable();
		if (!Selectable && !List->OnItemClicked) return FMonaReply::Unhandled();
		// Dragging a selected group preserves its membership. Notify after the click or before drag creation.
		const auto& Selection = List->GetSelection();
		const bool Modified = Selection.GetMode() == EMonaSelectionMode::Multi
			&& Event.Has(EKeyModFlags::Control | EKeyModFlags::Shift);
		bDragDetected = false;
		bChangedSelectionOnMouseDown = Selectable && (Modified || !Selection.IsSelected(Item));
		if (bChangedSelectionOnMouseDown) List->SelectOnClick(Item, Event.Mods, true);
		PressPosition = Event.Position;
		PressRevision = List->RowInteractionRevision;
		return FMonaReply::Handled().SetUserFocus(List)
			.CaptureMouse(shared_from_this()).DetectDrag(shared_from_this(), EMouseButton::Left);
	}

	auto MTableRowBase::OnMouseMove(const FMonaGeometry& Geometry, const FMonaPointerEvent& Event) -> FMonaReply
	{
		if (!HasCapture()) return FMonaReply::Unhandled();
		auto List = GetOwnerList();
		if (!List || PressRevision != List->RowInteractionRevision) return FMonaReply::Handled().ReleaseMouseCapture();
		return FMonaReply::Handled();
	}

	auto MTableRowBase::OnDragDetected(const FMonaGeometry& Geometry, const FMonaPointerEvent& Event) -> FMonaReply
	{
		if (!HasCapture()) return FMonaReply::Unhandled();
		auto List = GetOwnerList();
		if (!List || PressRevision != List->RowInteractionRevision) return FMonaReply::Handled().ReleaseMouseCapture();
		bDragDetected = true;
		if (bChangedSelectionOnMouseDown) List->SignalSelectionChanged(EMonaSelectInfo::MouseClick);
		if (!GetOwnerList() || PressRevision != List->RowInteractionRevision) return FMonaReply::Handled().ReleaseMouseCapture();
		return FMonaReply::Handled().BeginDragDrop(CreateDragOperation(Event));
	}

	auto MTableRowBase::OnMouseButtonUp(const FMonaGeometry& Geometry, const FMonaPointerEvent& Event) -> FMonaReply
	{
		if (Event.Button != EMouseButton::Left) return FMonaReply::Unhandled();
		if (!HasCapture()) return FMonaReply::Unhandled();
		auto List = GetOwnerList();
		if (!List || PressRevision != List->RowInteractionRevision) return FMonaReply::Handled().ReleaseMouseCapture();
		if (bDragDetected) return FMonaReply::Handled().ReleaseMouseCapture();
		const auto& Selection = List->GetSelection();
		if (bChangedSelectionOnMouseDown)
			List->SignalSelectionChanged(EMonaSelectInfo::MouseClick);
		else if (IsHovered() && Selection.IsSelected(Item))
		{
			if (Selection.GetMode() == EMonaSelectionMode::SingleToggle)
				List->SetItemSelection(Item, false, EMonaSelectInfo::MouseClick);
			else if (Selection.GetMode() == EMonaSelectionMode::Multi && !Event.Has(EKeyModFlags::Control | EKeyModFlags::Shift))
				List->SetSelection(Item, EMonaSelectInfo::MouseClick);
		}
		if (IsHovered() && GetOwnerList())
			if (auto Click = List->OnItemClicked) Click(Item);
		return FMonaReply::Handled().ReleaseMouseCapture();
	}
}
