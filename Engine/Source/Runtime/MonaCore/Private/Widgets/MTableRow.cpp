#include "Widgets/MWidget.h"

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
		return List && List->GetSelection().IsSelected(Item);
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
		if (Event.Type == EMonaInput::Down && IsItemSelectable())
		{
			PressPosition = Event.Position;
			bDragged = false;
			// Preserve a selected group until release so it can be dragged together.
			bDeferred = Selection.IsSelected(Item) && (Selection.GetMode() == EMonaSelectionMode::SingleToggle
				|| (Selection.GetMode() == EMonaSelectionMode::Multi && Selection.GetSelectedCount() > 1
					&& !Event.Has(EKeyModFlags::Control | EKeyModFlags::Shift)));
			List->RequestFocus();
			if (!bDeferred) List->SelectOnClick(Item, Event.Mods);
			PressRevision = List->RowInteractionRevision;
			return {.bHandled = true, .bCapture = true};
		}
		if (!HasCapture()) return {};
		// Programmatic changes can invalidate a deferred click without a layout pass.
		if (PressRevision != List->RowInteractionRevision)
			return {.bHandled = true, .bRelease = true};
		if (Event.Type == EMonaInput::Move)
		{
			const auto Delta = Event.Position - PressPosition;
			constexpr float DragThreshold = 5.f;
			if (!bDragged && Delta.x * Delta.x + Delta.y * Delta.y >= DragThreshold * DragThreshold)
			{
				bDragged = true;
				OnDragDetected(Event);
			}
			return {true};
		}
		if (Event.Type == EMonaInput::Up)
		{
			if (bDeferred && !bDragged && IsHovered() && Selection.IsSelected(Item))
				List->SelectOnClick(Item, EKeyModFlags::None);
			return {.bHandled = true, .bRelease = true};
		}
		return {};
	}
}
