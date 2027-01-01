#include "Widgets/MListViewBase.h"
#include "Widgets/MListTypes.h"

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

	auto MTableRowBase::IsItemSelected() const -> bool
	{
		auto List = GetOwnerList();
		return List && List->RowSelected(Index);
	}

	auto MTableRowBase::IsItemSelectable() const -> bool
	{
		auto List = GetOwnerList();
		return List && List->RowSelectable(Index);
	}

	auto MTableRowBase::HasSelectorFocus() const -> bool
	{
		auto List = GetOwnerList();
		return List && List->HasFocus() && List->RowHasSelector(Index);
	}

	auto MTableRowBase::GetItemDropZone() const -> std::optional<EMonaItemDropZone>
	{
		return IsDragOverHandler() && GetOwnerList() ? DropZone : std::nullopt;
	}

	auto MTableRowBase::CreateDragOperation(const FMonaPointerEvent&) -> std::shared_ptr<FMonaDragDropOperation>
	{
		auto List = GetOwnerList();
		return List ? List->BeginRowDrag(Index) : nullptr;
	}

	auto MTableRowBase::OnCanAcceptDrop(const FMonaDragDropEvent& Event, EMonaItemDropZone Zone) const
		-> std::optional<EMonaItemDropZone>
	{
		auto List = GetOwnerList();
		if (List && List->CanDropOnRow(Event, Zone, Index)) return Zone;
		return {};
	}

	auto MTableRowBase::OnAcceptDrop(const FMonaDragDropEvent& Event, EMonaItemDropZone Zone) -> bool
	{
		auto List = GetOwnerList();
		return List && List->DropOnRow(Event, Zone, Index);
	}

	auto MTableRowBase::ResolveDropZone(const FMonaGeometry& Geometry, const FMonaDragDropEvent& Event) const -> std::optional<EMonaItemDropZone>
	{
		auto List = GetOwnerList();
		if (!List || !Geometry.Contains(Event.Pointer.Position)) return {};
		const float Height = Geometry.GetLocalSize().y;
		const float Y = Geometry.SurfaceToLocal(Event.Pointer.Position).y;
		const float Boundary = std::clamp(Height * 0.25f, 3.f, 10.f);
		auto Proposed = EMonaItemDropZone::OntoItem;
		if (Y < Boundary) Proposed = EMonaItemDropZone::AboveItem;
		else if (Y > Height - Boundary) Proposed = EMonaItemDropZone::BelowItem;
		auto Zone = OnCanAcceptDrop(Event, Proposed);
		// A callback can publish a replacement snapshot before the next layout.
		return GetOwnerList() == List ? Zone : std::nullopt;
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
		return Zone && OnAcceptDrop(Event, *Zone) ? FMonaReply::Handled() : FMonaReply::Unhandled();
	}

	auto MTableRowBase::OnDragAutoScroll(const FMonaDragDropEvent& Event, float DeltaSeconds) -> void
	{
		auto List = GetOwnerList();
		if (!List || !DropZone) return;
		if (!List->ScrollAtEdge(Event.Pointer.Position, DeltaSeconds))
		{
			HoverSeconds += DeltaSeconds;
			List->UpdateRowHover(Event, *DropZone, Index, HoverSeconds);
		}
	}

	auto MTableRowBase::IsCaptureGeometryValid() const -> bool
	{
		// Geometry is checked before realization. A pending refresh still owns
		// this row until the generator detaches it or its geometry moves.
		auto List = Owner.lock();
		return List && List->RowInteractionRevision == PressRevision && GetArrangedGeometry().Contains(PressPosition);
	}

	auto MTableRowBase::OnMouseButtonDoubleClick(const FMonaGeometry& Geometry, const FMonaPointerEvent& Event) -> FMonaReply
	{
		auto List = GetOwnerList();
		if (!List || Event.Button != EMouseButton::Left || (!List->HandlesClick() && !IsItemSelectable()))
			return FMonaReply::Unhandled();
		List->NotifyDoubleClick(Index);
		return FMonaReply::Handled();
	}

	auto MTableRowBase::OnMouseButtonDown(const FMonaGeometry& Geometry, const FMonaPointerEvent& Event) -> FMonaReply
	{
		if (Event.Button != EMouseButton::Left) return FMonaReply::Unhandled();
		auto List = GetOwnerList();
		if (!List) return FMonaReply::Unhandled();
		const bool Selectable = IsItemSelectable();
		if (!Selectable && !List->HandlesClick()) return FMonaReply::Unhandled();
		// Dragging a selected group preserves its membership. Notify after the click or before drag creation.
		bDragDetected = false;
		bChangedSelectionOnMouseDown = Selectable && List->PressRow(Index, Event);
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
		List->ReleasePress(Index, Event, bChangedSelectionOnMouseDown, IsHovered());
		return FMonaReply::Handled().ReleaseMouseCapture();
	}
}
