#include "Widgets/MListView.h"

namespace Durin
{
	auto MTableRowBase::GetOwnerList() const -> std::shared_ptr<MListView>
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
		return List && (List->GetSelection().IsSelected(Item) || List->LocalHighlight == Item);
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

	auto MTableRowBase::OnDragDetected(const FMonaInput&) -> std::shared_ptr<FMonaDragDropOperation>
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

	auto MTableRowBase::ResolveDropZone(const FMonaDragDropEvent& Event) const -> std::optional<EMonaItemDropZone>
	{
		const auto Id = GetItemId();
		const auto& Geometry = Event.Pointer.Geometry;
		if (!Id || !Geometry.Clip.Contains(Event.Pointer.Position)) return {};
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

	auto MTableRowBase::OnDragOver(const FMonaDragDropEvent& Event) -> bool
	{
		const auto Zone = ResolveDropZone(Event);
		if (DropZone != Zone) HoverSeconds = 0;
		DropZone = Zone;
		return DropZone.has_value();
	}

	auto MTableRowBase::OnDrop(const FMonaDragDropEvent& Event) -> bool
	{
		const auto Zone = ResolveDropZone(Event);
		return Zone && OnAcceptDrop(Event, *Zone, Item);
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
		return List && List->RowInteractionRevision == PressRevision && GetArrangedClip().Contains(PressPosition);
	}

	auto MTableRowBase::OnInput(const FMonaInput& Event) -> FMonaReply
	{
		auto List = GetOwnerList();
		if (!List) return {};
		const auto& Selection = List->GetSelection();
		if (Event.Type == EMonaInput::Down)
		{
			if (auto Intent = List->OnSelectionIntent)
			{
				List->RequestFocus();
				const auto Result = Intent(MListView::ESelectionIntent::Press, Item, Event.Mods);
				if (Result == MListView::EPressResult::Reject || !GetOwnerList()) return {true};
				bDeferred = Result == MListView::EPressResult::Defer;
			}
			else if (IsItemSelectable())
			{
				// Preserve a selected group until release so it can be dragged together.
				bDeferred = Selection.IsSelected(Item) && (Selection.GetMode() == EMonaSelectionMode::SingleToggle
					|| (Selection.GetMode() == EMonaSelectionMode::Multi && Selection.GetSelectedCount() > 1
						&& !Event.Has(EKeyModFlags::Control | EKeyModFlags::Shift)));
				List->RequestFocus();
				if (!bDeferred) List->SelectOnClick(Item, Event.Mods);
			}
			else return {};
			PressPosition = Event.Position;
			PressRevision = List->RowInteractionRevision;
			return {.bHandled = true, .bDetectDrag = true};
		}
		if (!HasCapture()) return {};
		// Programmatic changes can invalidate a deferred click without a layout pass.
		if (PressRevision != List->RowInteractionRevision)
			return {.bHandled = true, .bRelease = true};
		if (Event.Type == EMonaInput::DragDetected)
		{
			bDeferred = false;
			return {.bHandled = true, .DragDrop = OnDragDetected(Event)};
		}
		if (Event.Type == EMonaInput::Move) return {true};
		if (Event.Type == EMonaInput::Up)
		{
			if (bDeferred && IsHovered())
			{
				if (auto Intent = List->OnSelectionIntent) Intent(MListView::ESelectionIntent::Release, Item, Event.Mods);
				else if (Selection.IsSelected(Item)) List->SelectOnClick(Item, EKeyModFlags::None);
			}
			// Owners can accept local rows (for example folders) outside the selectable range.
			if (Event.bDoubleClick && GetOwnerList() == List && (List->OnSelectionIntent || IsItemSelectable()))
				List->NotifyDoubleClick(Item);
			return {.bHandled = true, .bRelease = true};
		}
		return {};
	}
}
