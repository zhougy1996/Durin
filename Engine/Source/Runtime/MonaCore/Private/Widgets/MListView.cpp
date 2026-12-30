#include "Widgets/MListView.h"
#include "Framework/Commands/InputBindingManager.h"

namespace Durin
{
	MListViewBase::MListViewBase() = default;

	auto MListViewBase::ConstructList(float Height, FRowReleased Released, EMonaSelectionMode Mode, FSelectionChanged Changed) -> void
	{
		LineHeight = std::isfinite(Height) ? std::max(1.f, Height) : 1.f;
		Source = BoundSource = FMonaListItemsSource::Create({});
		OnRowReleased = std::move(Released);
		SetSelectionMode(Mode);
		SetOnSelectionChanged(std::move(Changed));
	}

	auto MListViewBase::CaptureScrollAnchor() const -> FScrollAnchor
	{
		const auto Line = GetLineAtOffset(GetOffset());
		const auto Index = int64(Line) * ItemsPerLine;
		return {Index < ItemCount() ? Source->ItemAt(Index) : FMonaListItemId{},
			GetOffset(), GetOffset() - GetLineOffset(Line)};
	}

	auto MListViewBase::RestoreScrollAnchor(FScrollAnchor Anchor) -> void
	{
		if (auto Index = Source->FindIndex(Anchor.Item))
			Anchor.Offset = GetLineOffset(*Index / ItemsPerLine) + Anchor.WithinLine;
		SetScrollOffset(Anchor.Offset);
	}

	auto MListViewBase::SetItemOrder(FSource Items) -> bool
	{
		if (!CanChange() || !Items) return false;
		if (Source == Items) return true;
		if (!LineOffsets.empty())
		{
			std::vector<float> Next;
			Next.reserve(Items->Num() + 1);
			Next.push_back(0);
			for (const auto Id : Items->GetItems())
			{
				const auto Old = Source->FindIndex(Id);
				Next.push_back(Next.back() + (Old ? LineOffsets[*Old + 1] - LineOffsets[*Old] : GetLineHeight()));
			}
			LineOffsets = std::move(Next);
		}
		Source = std::move(Items);
		std::erase_if(HighlightedItems, [this](uint64 Id) { return !IndexOfItem({Id}); });
		if (ScrollTarget && !Source->FindIndex(*ScrollTarget)) ScrollTarget.reset();
		MTableViewBase::RequestListRefresh();
		NotifySelection(Selection.Reconcile(*Source), EMonaSelectInfo::Direct);
		return true;
	}

	auto MListViewBase::EnableMeasuredRows() -> void
	{
		if (!CanChange() || IsTileView() || !LineOffsets.empty()) return;
		LineOffsets.resize(Source->Num() + 1);
		for (size_t I = 0; I < LineOffsets.size(); ++I) LineOffsets[I] = I * GetLineHeight();
		Invalidate(EMonaInvalidateWidgetReason::Arrange);
	}

	auto MListViewBase::RebuildList() -> void
	{
		if (!CanChange()) return;
		BoundSource.reset();
		ScrollTarget.reset();
		RequestListRefresh();
	}

	auto MListViewBase::RequestScrollIntoView(FMonaListItemId Item) -> bool
	{
		if (!CanChange() || !Source->FindIndex(Item)) return false;
		ScrollTarget = Item;
		Invalidate(EMonaInvalidateWidgetReason::Arrange);
		return true;
	}

	auto MListViewBase::RequestAdjacentChild(const MWidget& Child, EMonaNavigation Direction) const -> FNavigationRequest
	{
		const bool Sequential = Direction == EMonaNavigation::Next || Direction == EMonaNavigation::Previous;
		if ((Sequential && !bTabThroughRows) || IsPendingRefresh() || GetChildren().empty()) return {};
		const bool Reverse = Direction == EMonaNavigation::Previous || Direction == EMonaNavigation::Up;
		// Tab has already searched every mounted control. A disabled or read-only row
		// between the focus and the viewport edge must not prevent revealing the next row.
		if (!Sequential && (Reverse ? GetChildren().front() : GetChildren().back()).get() != &Child) return {};
		const int32 Index = Reverse ? First - 1 : First + static_cast<int32>(GetChildren().size());
		if (Index < 0 || Index >= ItemCount()) return {};
		const auto It = std::ranges::find(GetChildren(), &Child, &std::shared_ptr<MWidget>::get);
		if (It == GetChildren().end()) return {};
		const int32 SourceIndex = First + static_cast<int32>(It - GetChildren().begin());
		return {LineBounds(Index / ItemsPerLine), [this, Index, SourceIndex, Version = GetRefreshVersion()](bool LostSource) -> std::shared_ptr<MWidget> {
			if (Version != GetRefreshVersion() || (LostSource && GetVisibleRow(SourceIndex))) return {};
			return GetVisibleRow(Index);
		}};
	}

	auto MListViewBase::GetSelectedItems() const -> std::vector<FMonaListItemId>
	{
		std::vector<FMonaListItemId> Items;
		if (!Selection.GetSelectedCount()) return Items;
		Items.reserve(Selection.GetSelectedCount());
		for (auto Value : Selection.Selected) Items.push_back({Value});
		std::ranges::sort(Items, {}, [this](FMonaListItemId Id) { return *Source->FindIndex(Id); });
		return Items;
	}

	auto MListViewBase::SetSelectionMode(EMonaSelectionMode Mode) -> bool
	{
		if (!CanChange()) return false;
		if (Selection.GetMode() == Mode) return true;
		const bool Changed = Selection.SetMode(Mode);
		if (Mode == EMonaSelectionMode::None) ReleaseFocus();
		NotifySelection(Changed, EMonaSelectInfo::Direct, true);
		return true;
	}

	auto MListViewBase::SetOnSelectionChanged(FSelectionChanged Callback) -> void
	{
		if (CanChange()) OnSelectionChanged = std::move(Callback);
	}

	auto MListViewBase::SetItemHighlighted(FMonaListItemId Item, bool Highlighted) -> void
	{
		if (!CanChange()) return;
		if (Highlighted ? IndexOfItem(Item) && HighlightedItems.insert(Item.Value).second : HighlightedItems.erase(Item.Value) != 0)
			Invalidate(EMonaInvalidateWidgetReason::Paint);
	}

	auto MListViewBase::SignalSelectionChanged(EMonaSelectInfo Info) -> void
	{
		auto Callback = OnSelectionChanged;
		if (!Callback) return;
		auto Item = Selection.GetSelectorItem().value_or(FMonaListItemId{});
		if (!Selection.IsSelected(Item))
			Item = Selection.Selected.empty() ? FMonaListItemId{} : FMonaListItemId{*Selection.Selected.begin()};
		Callback(Item, Info);
	}

	auto MListViewBase::NotifySelection(bool Changed, EMonaSelectInfo Info, bool PresentationChanged) -> void
	{
		if (Changed || PresentationChanged)
		{
			++RowInteractionRevision;
			Invalidate(EMonaInvalidateWidgetReason::Paint);
		}
		if (Changed) SignalSelectionChanged(Info);
	}

	auto MListViewBase::ApplySelection(EOperation Operation, FMonaListItemId Item, EMonaSelectInfo Info, bool DeferSignal) -> bool
	{
		if (!CanChange()) return false;
		const auto Previous = Selection.GetSelectorItem();
		const bool Changed = Selection.Apply(*Source, Operation, Item, Info);
		NotifySelection(false, Info, Changed || Previous != Selection.GetSelectorItem());
		// The domain can have hidden members even if the visible selection stays the same.
		if (!DeferSignal && (Changed || Info != EMonaSelectInfo::Direct)) SignalSelectionChanged(Info);
		return Changed;
	}

	auto MListViewBase::SetSelection(FMonaListItemId Item, EMonaSelectInfo Info) -> bool
	{
		return ApplySelection(EOperation::Replace, Item, Info);
	}

	auto MListViewBase::SetSelection(std::span<const FMonaListItemId> Items) -> bool
	{
		if (!CanChange() || Selection.GetMode() == EMonaSelectionMode::None) return false;
		const auto Previous = Selection.GetSelectorItem();
		const bool Changed = Selection.Replace(*Source, Items);
		NotifySelection(Changed, EMonaSelectInfo::Direct, Previous != Selection.GetSelectorItem());
		return Changed;
	}

	auto MListViewBase::SetItemSelection(FMonaListItemId Item, bool Selected, EMonaSelectInfo Info) -> bool
	{
		return ApplySelection(Selected ? EOperation::Add : EOperation::Remove, Item, Info);
	}

	auto MListViewBase::SelectAll() -> bool
	{
		return ApplySelection(EOperation::All, {}, EMonaSelectInfo::Direct);
	}

	auto MListViewBase::ClearSelection() -> bool
	{
		return ApplySelection(EOperation::Clear, {}, EMonaSelectInfo::Direct);
	}

	auto MListViewBase::SelectOnClick(FMonaListItemId Item, EKeyModFlags Mods, bool DeferSignal) -> bool
	{
		const auto Mode = Selection.GetMode();
		auto Operation = EOperation::Replace;
		if (Mode == EMonaSelectionMode::Multi && (Mods & EKeyModFlags::Shift) != EKeyModFlags::None) Operation = EOperation::AddRange;
		else if (Mode == EMonaSelectionMode::SingleToggle
			|| (Mode == EMonaSelectionMode::Multi && (Mods & EKeyModFlags::Control) != EKeyModFlags::None)) Operation = EOperation::Toggle;
		return ApplySelection(Operation, Item, EMonaSelectInfo::MouseClick, DeferSignal);
	}

	auto MListViewBase::OnMouseButtonDown(const FMonaGeometry& Geometry, const FMonaPointerEvent& Event) -> FMonaReply
	{
		if (Event.Button != EMouseButton::Left) return FMonaReply::Unhandled();
		const auto Mode = Selection.GetMode();
		if (Mode == EMonaSelectionMode::None || !ItemCount()) return FMonaReply::Unhandled();
		// Only an unhandled hit on a published row reaches the list.
		const auto Row = std::ranges::find_if(GetChildren(), [](const auto& Child) { return Child->IsHovered(); });
		if (Row == GetChildren().end())
		{
			if (!Event.Has(EKeyModFlags::Control | EKeyModFlags::Shift))
				ApplySelection(EOperation::Clear, {}, EMonaSelectInfo::MouseClick);
		}
		else
		{
			const auto Item = GetItemId(**Row);
			if (!Item || !IsItemSelectable(*Item)) return FMonaReply::Unhandled();
			SelectOnClick(*Item, Event.Mods, false);
		}
		return FMonaReply::Handled().SetUserFocus(shared_from_this());
	}

	auto MListViewBase::OnKeyDown(const FMonaGeometry& Geometry, const FMonaKeyEvent& Event) -> FMonaReply
	{
		const auto Mode = Selection.GetMode();
		if (Mode == EMonaSelectionMode::None || !ItemCount()) return FMonaReply::Unhandled();
		const bool Multi = Mode == EMonaSelectionMode::Multi;
		const bool Control = Event.Has(EKeyModFlags::Control);
		const bool Toggle = Mode == EMonaSelectionMode::SingleToggle || (Multi && Control);
		if (!HasFocus()) return FMonaReply::Unhandled();
		const auto SelectAllChord = SelectAllCommand ? SelectAllCommand->ActiveChord : MonaSelectAllChord;
		if (Multi && (!SelectAllCommand || SelectAllCommand->bRegistered)
			&& Event.Key != EKey::None && SelectAllChord == FInputChord{Event.Key, Event.Mods})
		{
			if (!Event.bRepeat) ApplySelection(EOperation::All, {}, EMonaSelectInfo::KeyPress);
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
		int32 Index = Selector ? *Source->FindIndex(*Selector) : -1;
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
		while (!Source->IsSelectable(Source->ItemAt(Index)))
		{
			Index += Step;
			if (Index < 0 || Index > Last) return FMonaReply::Handled();
		}
		NavigationSelect(Source->ItemAt(Index), Event);
		return FMonaReply::Handled();
	}

	auto MListViewBase::NavigationSelect(FMonaListItemId Item, const FMonaKeyEvent& Event) -> void
	{
		if (!Source->IsSelectable(Item) || !RequestScrollIntoView(Item)) return;
		const bool Multi = Selection.GetMode() == EMonaSelectionMode::Multi;
		const bool Control = Event.Has(EKeyModFlags::Control);
		auto Operation = Multi && Control ? EOperation::Add : EOperation::Replace;
		if (Multi && Event.Has(EKeyModFlags::Shift)) Operation = Control ? EOperation::AddRange : EOperation::Range;
		ApplySelection(Operation, Item, EMonaSelectInfo::Navigation);
	}

	auto MListViewBase::GetVisibleRow(int32 Index) const -> std::shared_ptr<MWidget>
	{
		if (IsPendingRefresh() || Source != BoundSource || Index < First) return {};
		const auto Slot = static_cast<size_t>(Index - First);
		return Slot < GetChildren().size() ? GetChildren()[Slot] : nullptr;
	}

	auto MListViewBase::GetVisibleRow(FMonaListItemId Item) const -> std::shared_ptr<MWidget>
	{
		if (const auto Index = Source->FindIndex(Item)) return GetVisibleRow(*Index);
		return {};
	}

	auto MListViewBase::GetItemId(const MWidget& Row) const -> std::optional<FMonaListItemId>
	{
		if (IsPendingRefresh() || Source != BoundSource) return {};
		const auto It = std::ranges::find(GetChildren(), &Row, &std::shared_ptr<MWidget>::get);
		if (It == GetChildren().end()) return {};
		return Source->ItemAt(First + (It - GetChildren().begin()));
	}

	auto MListViewBase::OnArrangeChildren(FMonaRect Bounds, const FArrangeChild& Arrange) const -> void
	{
		int32 Index = First;
		const float Width = (Bounds.Max.x - Bounds.Min.x) / ItemsPerLine;
		for (const auto& Child : GetChildren())
		{
			const int32 Line = Index / ItemsPerLine, Column = Index % ItemsPerLine;
			const float Top = Bounds.Min.y + GetLineOffset(Line) - GetOffset();
			const float Bottom = Bounds.Min.y + GetLineOffset(Line + 1) - GetOffset();
			const float Left = Bounds.Min.x + Column * Width;
			const float Right = Column + 1 == ItemsPerLine ? Bounds.Max.x : Bounds.Min.x + (Column + 1) * Width;
			Arrange(*Child, ItemSlot.Align({}, {{Left, Top}, {Right, Bottom}}));
			++Index;
		}
	}

	auto MListViewBase::MeasureRows() -> float
	{
		const auto Rows = GetRealizedRows();
		if (Rows.empty()) return GetOffset();
		const auto Before = GetScrollMetrics();
		const auto Anchor = GetLineAtOffset(Before.Offset);
		const auto Within = Before.Offset - LineOffsets[Anchor];
		float Delta = 0;
		bool Changed = false;
		size_t Index = First;
		for (const auto& Row : Rows)
		{
			const float Height = std::max(GetLineHeight(), Row->GetCachedDesiredSize().y);
			const float Bottom = LineOffsets[Index] + Height;
			++Index;
			Delta = Bottom - LineOffsets[Index];
			Changed |= Delta != 0;
			LineOffsets[Index] = Bottom;
		}
		if (!Changed) return Before.Offset;
		Invalidate(EMonaInvalidateWidgetReason::Arrange);
		if (Delta != 0)
			for (++Index; Index < LineOffsets.size(); ++Index) LineOffsets[Index] += Delta;
		if (Before.MaxOffset() > 0 && Before.Offset == Before.MaxOffset()) return GetScrollMetrics().MaxOffset();
		return LineOffsets[Anchor] + Within;
	}

	auto MListViewBase::ResolveOffset(bool Reset) -> float
	{
		const auto Clip = GetArrangedClip();
		if (Clip.Max.y <= Clip.Min.y) return GetOffset();
		const float Measured = LineOffsets.empty() || Reset ? GetOffset() : MeasureRows();
		if (ScrollTarget)
		{
			const auto Index = Source->FindIndex(*ScrollTarget);
			ScrollTarget.reset();
			if (Index) return GetOffset() + RevealDelta(LineBounds(*Index / ItemsPerLine));
		}
		else if (Reset && BoundSource && HasFocusWithin() && LineOffsets.empty())
		{
			for (size_t I = 0; I < GetChildren().size(); ++I)
			{
				if (!GetChildren()[I]->HasFocusWithin()) continue;
				const int32 Index = First + static_cast<int32>(I);
				if (auto Next = Source->FindIndex(BoundSource->ItemAt(Index)))
					return GetOffset() + (*Next / ItemsPerLine - Index / ItemsPerLine) * GetLineHeight();
				break;
			}
		}
		return Measured;
	}

	auto MListViewBase::RegenerateItems(int32 Begin, int32 End, bool Reset) -> void
	{
		const int32 Count = ItemCount();
		UpdateRows(static_cast<int32>(std::min<int64>(Count, int64(Begin) * ItemsPerLine)),
			static_cast<int32>(std::min<int64>(Count, int64(End) * ItemsPerLine)), Reset);
		// Only a contiguous mapping can be published. Never leave a partial binding in the hit grid.
		const auto Rows = Source == BoundSource ? GetChildren().size() : 0;
		for (size_t I = 0; I < Rows && !IsPendingRefresh(); ++I)
		{
			auto* Row = dynamic_cast<MTableRowBase*>(GetChildren()[I].get());
			if (!Row) continue;
			const bool NewBinding = Row->Owner.expired();
			if (NewBinding) Row->Owner = std::static_pointer_cast<MListViewBase>(shared_from_this());
			Row->Index = First + static_cast<int32>(I);
			Row->Item = Source->ItemAt(Row->Index);
			if (NewBinding) Row->InitializeRow();
		}
		if (IsPendingRefresh())
		{
			BoundSource.reset();
			while (!GetChildren().empty()) ReleaseRow(GetChildren().back());
		}
	}

	auto MListViewBase::ReleaseRow(std::shared_ptr<MWidget> Row) -> void
	{
		DetachChild(Row);
		if (auto* TableRow = dynamic_cast<MTableRowBase*>(Row.get()); TableRow && !TableRow->Owner.expired())
		{
			TableRow->Owner.reset();
			TableRow->Index = -1;
			TableRow->Item = {};
			TableRow->ResetRow();
		}
		if (OnRowReleased) OnRowReleased(Row);
	}

	auto MListViewBase::UpdateRows(int32 Begin, int32 End, bool Reset) -> void
	{
		if (!Reset && First == Begin && GetChildren().size() == size_t(End - Begin)) return;
		const auto Old = std::move(BoundSource);
		const auto Owner = std::static_pointer_cast<MTableViewBase>(shared_from_this());
		std::vector<std::shared_ptr<MWidget>> Ordered(End - Begin);
		for (size_t I = GetChildren().size(); I-- > 0;)
		{
			const auto Next = Old ? Source->FindIndex(Old->ItemAt(First + I)) : std::nullopt;
			if (Next && *Next >= Begin && *Next < End)
				Ordered[*Next - Begin] = GetChildren()[I];
			else ReleaseRow(GetChildren()[I]);
			if (IsPendingRefresh()) return;
		}
		for (size_t I = 0; I < Ordered.size(); ++I)
		{
			if (Ordered[I]) continue;
			auto Row = GenerateRow(Begin + static_cast<int32>(I), Owner);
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
		BoundSource = Source;
	}
}
