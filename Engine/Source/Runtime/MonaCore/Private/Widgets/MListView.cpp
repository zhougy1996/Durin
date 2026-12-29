#include "Widgets/MListView.h"
#include "Application/MonaInputBindingManager.h"

namespace Durin
{
	MListView::MListView(float Height) : MTableViewBase(Height) {}

	MListView::MListView(float InRowHeight, FGenerate InGenerate)
		: MTableViewBase(InRowHeight), Generate(std::move(InGenerate))
	{
	}

	MListView::MListView(float InRowHeight, FSource Items, FGenerateItem InGenerate)
		: MListView(InRowHeight, FGenerate{})
	{
		Generate = std::move(InGenerate);
		BoundSource = Source = std::move(Items);
	}

	auto MListView::Construct(FArguments Args) -> bool
	{
		if (!std::visit([](const auto& Callback) { return bool(Callback); }, Args.OnGenerateRow)) return false;
		if (std::holds_alternative<FGenerateItem>(Args.OnGenerateRow))
			Source = BoundSource = Args.ListItemsSource ? std::move(Args.ListItemsSource) : FMonaListItemsSource::Create({});
		else if (Args.ListItemsSource || Args.SelectionMode != EMonaSelectionMode::None || Args.OnSelectionChanged) return false;
		Generate = std::move(Args.OnGenerateRow);
		OnRowReleased = std::move(Args.OnRowReleased);
		SetSelectionMode(Args.SelectionMode);
		SetOnSelectionChanged(std::move(Args.OnSelectionChanged));
		return true;
	}

	auto MListView::CaptureScrollAnchor() const -> FScrollAnchor
	{
		const auto Line = GetLineAtOffset(GetOffset());
		const auto Index = int64(Line) * ItemsPerLine;
		return {Source && Index < ItemCount() ? Source->GetItems()[Index] : FMonaListItemId{},
			GetOffset(), GetOffset() - GetLineOffset(Line)};
	}

	auto MListView::RestoreScrollAnchor(FScrollAnchor Anchor) -> void
	{
		if (Source)
			if (auto Index = Source->FindIndex(Anchor.Item))
				Anchor.Offset = GetLineOffset(*Index / ItemsPerLine) + Anchor.WithinLine;
		SetScrollOffset(Anchor.Offset);
	}

	auto MListView::RequestRefresh() -> void
	{
		RequestListRefresh();
		++RowInteractionRevision;
	}

	auto MListView::RefreshItems(int32 InCount) -> bool
	{
		if (!CanChange() || !std::holds_alternative<FGenerate>(Generate)) return false;
		Count = std::max(0, InCount);
		RequestRefresh();
		return true;
	}

	auto MListView::RefreshItems(FSource Items) -> bool
	{
		if (!CanChange() || !Items || !std::holds_alternative<FGenerateItem>(Generate)) return false;
		if (Source == Items) return true;
		if (!LineOffsets.empty())
		{
			std::vector<float> Next;
			Next.reserve(Items->GetItems().size() + 1);
			Next.push_back(0);
			for (const auto Id : Items->GetItems())
			{
				const auto Old = Source->FindIndex(Id);
				Next.push_back(Next.back() + (Old ? LineOffsets[*Old + 1] - LineOffsets[*Old] : GetLineHeight()));
			}
			LineOffsets = std::move(Next);
		}
		Source = std::move(Items);
		if (!Source->FindIndex(LocalHighlight) || Source->IsSelectable(LocalHighlight)) LocalHighlight = {};
		if (ScrollTarget && !Source->FindIndex(*ScrollTarget)) ScrollTarget.reset();
		RequestRefresh();
		NotifySelection(Selection.Reconcile(*Source), EMonaSelectInfo::Refresh);
		return true;
	}

	auto MListView::EnableMeasuredRows() -> void
	{
		if (!CanChange() || !Source || IsTileView() || !LineOffsets.empty()) return;
		LineOffsets.resize(Source->GetItems().size() + 1);
		for (size_t I = 0; I < LineOffsets.size(); ++I) LineOffsets[I] = I * GetLineHeight();
		Invalidate(EMonaInvalidateWidgetReason::Arrange);
	}

	auto MListView::RebuildList() -> void
	{
		if (!CanChange()) return;
		BoundSource.reset();
		SpareRows.clear();
		ScrollTarget.reset();
		RequestRefresh();
	}

	auto MListView::RequestScrollIntoView(FMonaListItemId Item) -> bool
	{
		if (!CanChange() || !Source || !Source->FindIndex(Item)) return false;
		ScrollTarget = Item;
		Invalidate(EMonaInvalidateWidgetReason::Arrange);
		return true;
	}

	auto MListView::RequestAdjacentChild(const MWidget& Child, EMonaNavigation Direction) const -> FNavigationRequest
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

	auto MListView::GetSelectedItems() const -> std::vector<FMonaListItemId>
	{
		std::vector<FMonaListItemId> Items;
		if (!Selection.GetSelectedCount()) return Items;
		Items.reserve(Selection.GetSelectedCount());
		for (auto Id : Source->GetItems())
			if (Selection.IsSelected(Id)) Items.push_back(Id);
		return Items;
	}

	auto MListView::SetSelectionMode(EMonaSelectionMode Mode) -> bool
	{
		if (!CanChange() || !Source) return false;
		if (Selection.GetMode() == Mode) return true;
		LocalHighlight = {};
		const bool Changed = Selection.SetMode(Mode);
		if (Mode == EMonaSelectionMode::None) ReleaseFocus();
		NotifySelection(Changed, EMonaSelectInfo::Direct, true);
		return true;
	}

	auto MListView::SetOnSelectionChanged(FSelectionChanged Callback) -> void
	{
		if (CanChange()) OnSelectionChanged = std::move(Callback);
	}

	auto MListView::SetOnSelectionIntent(FSelectionIntent Callback) -> void
	{
		if (!CanChange()) return;
		OnSelectionIntent = std::move(Callback);
		++RowInteractionRevision;
	}

	auto MListView::SetSelectionProjection(std::span<const FMonaListItemId> Items, FMonaListItemId Cursor,
		FMonaListItemId Local) -> void
	{
		if (!CanChange() || !Source || Selection.GetMode() != EMonaSelectionMode::Multi) return;
		if (Local.Value && (!Source->FindIndex(Local) || Source->IsSelectable(Local) || !Items.empty())) return;
		const auto Next = Source->IsSelectable(Cursor) ? std::optional(Cursor) : std::nullopt;
		const bool Presentation = Selection.Selector != Next || LocalHighlight != Local;
		// The owner supplies unique IDs. Avoid allocating on unchanged frames.
		bool Changed = Items.size() != Selection.Selected.size();
		for (auto Id : Items)
		{
			if (!Source->IsSelectable(Id)) return;
			Changed |= !Selection.IsSelected(Id);
		}
		if (Changed)
		{
			Selection.Selected.clear();
			for (auto Id : Items) Selection.Selected.insert(Id.Value);
		}
		Selection.Selector = Selection.Anchor = Next;
		LocalHighlight = Local;
		NotifySelection(Changed, EMonaSelectInfo::Direct, Presentation);
	}

	auto MListView::NotifySelection(bool Changed, EMonaSelectInfo Info, bool PresentationChanged) -> void
	{
		if (Changed || PresentationChanged)
		{
			++RowInteractionRevision;
			Invalidate(EMonaInvalidateWidgetReason::Paint);
		}
		if (!Changed) return;
		// The handler can replace itself or publish a new source.
		if (auto Callback = OnSelectionChanged) Callback(Selection, Info);
	}

	auto MListView::ApplySelection(EOperation Operation, FMonaListItemId Item, EMonaSelectInfo Info) -> bool
	{
		if (!CanChange() || !Source) return false;
		const auto Previous = Selection.GetSelectorItem();
		const bool Changed = Selection.Apply(*Source, Operation, Item, Info);
		NotifySelection(Changed, Info, Previous != Selection.GetSelectorItem());
		return Changed;
	}

	auto MListView::SetSelection(FMonaListItemId Item) -> bool
	{
		return ApplySelection(EOperation::Replace, Item, EMonaSelectInfo::Direct);
	}

	auto MListView::SetItemSelection(FMonaListItemId Item, bool Selected) -> bool
	{
		return ApplySelection(Selected ? EOperation::Add : EOperation::Remove, Item, EMonaSelectInfo::Direct);
	}

	auto MListView::SetItemsSelection(std::span<const FMonaListItemId> Items, bool Selected) -> bool
	{
		if (!CanChange() || !Source) return false;
		const bool Changed = Selection.ApplyBatch(*Source, Items, Selected);
		NotifySelection(Changed, EMonaSelectInfo::Direct);
		return Changed;
	}

	auto MListView::SelectRange(FMonaListItemId To, bool Additive) -> bool
	{
		return ApplySelection(Additive ? EOperation::AddRange : EOperation::Range, To, EMonaSelectInfo::Direct);
	}

	auto MListView::SelectAll() -> bool
	{
		return ApplySelection(EOperation::All, {}, EMonaSelectInfo::Direct);
	}

	auto MListView::ClearSelection() -> bool
	{
		return ApplySelection(EOperation::Clear, {}, EMonaSelectInfo::Direct);
	}

	auto MListView::SelectOnClick(FMonaListItemId Item, EKeyModFlags Mods) -> void
	{
		const auto Mode = Selection.GetMode();
		auto Operation = EOperation::Replace;
		if (Mode == EMonaSelectionMode::Multi && (Mods & EKeyModFlags::Shift) != EKeyModFlags::None) Operation = EOperation::AddRange;
		else if (Mode == EMonaSelectionMode::SingleToggle
			|| (Mode == EMonaSelectionMode::Multi && (Mods & EKeyModFlags::Control) != EKeyModFlags::None)) Operation = EOperation::Toggle;
		ApplySelection(Operation, Item, EMonaSelectInfo::MouseClick);
	}

	auto MListView::OnInput(const FMonaInput& Event) -> FMonaReply
	{
		if (Event.Type == EMonaInput::Wheel) return MTableViewBase::OnInput(Event);
		const auto Mode = Selection.GetMode();
		if (Mode == EMonaSelectionMode::None || !ItemCount()) return {};
		const bool Multi = Mode == EMonaSelectionMode::Multi;
		const bool Shift = Event.Has(EKeyModFlags::Shift);
		const bool Control = Event.Has(EKeyModFlags::Control);
		const bool Toggle = Mode == EMonaSelectionMode::SingleToggle || (Multi && Control);
		if (Event.Type == EMonaInput::Down)
		{
			// Only an unhandled hit on a published row reaches the list.
			const auto Row = std::ranges::find_if(GetChildren(), [](const auto& Child) { return Child->IsHovered(); });
			if (Row == GetChildren().end())
			{
				if (auto Intent = OnSelectionIntent)
				{
					Intent(ESelectionIntent::Clear, {}, Event.Mods);
					return {true, true};
				}
				return {};
			}
			const auto Item = GetItemId(**Row);
			if (!Item) return {};
			if (auto Intent = OnSelectionIntent)
			{
				Intent(ESelectionIntent::Press, *Item, Event.Mods);
				return {true, true};
			}
			if (!Source->IsSelectable(*Item)) return {};
			SelectOnClick(*Item, Event.Mods);
			return {true, true};
		}

		if (!HasFocus()) return {};
		const bool KeyDown = Event.Type == EMonaInput::KeyDown;
		const auto SelectAllChord = SelectAllCommand ? SelectAllCommand->ActiveChord : MonaSelectAllChord;
		if (KeyDown && Multi && (!SelectAllCommand || SelectAllCommand->bRegistered)
			&& Event.Key != EKey::None && SelectAllChord == FMonaInputChord{Event.Key, Event.Mods})
		{
			if (!Event.bRepeat)
			{
				if (auto Intent = OnSelectionIntent) Intent(ESelectionIntent::SelectAll, {}, Event.Mods);
				else ApplySelection(EOperation::All, {}, EMonaSelectInfo::KeyPress);
			}
			return {true};
		}
		if (Event.Has(EKeyModFlags::Alt | EKeyModFlags::Super)) return {};
		const auto Selector = Selection.GetSelectorItem();
		if (Event.GetAction() == EMonaAction::Accept || (bControlSpaceSelection && KeyDown && Event.Key == EKey::Space && Control))
		{
			if (!Selector) return {};
			if (!Event.bRepeat)
			{
				RequestScrollIntoView(*Selector);
				if (auto Intent = OnSelectionIntent) Intent(ESelectionIntent::Activate, *Selector, Event.Mods);
				else ApplySelection(Toggle ? EOperation::Toggle : EOperation::Add, *Selector, EMonaSelectInfo::KeyPress);
			}
			return {true};
		}
		if (!KeyDown) return {};
		const int32 Last = ItemCount() - 1;
		int32 Index = Selector ? *Source->FindIndex(*Selector) : -1;
		switch (Event.Key)
		{
		case EKey::Home: Index = 0; break;
		case EKey::End: Index = Last; break;
		case EKey::Left:
			if (!IsTileView()) return {};
			Index = std::max(0, Index - 1);
			break;
		case EKey::Right:
			if (!IsTileView()) return {};
			Index = std::min(Last, Index + 1);
			break;
		case EKey::Up: Index = std::max(0, Index - ItemsPerLine); break;
		case EKey::Down: Index = Index < 0 ? 0 : Index + std::min(Last - Index, ItemsPerLine); break;
		default: return {};
		}
		const int32 Step = Event.Key == EKey::End || (Selector && (Event.Key == EKey::Up || Event.Key == EKey::Left)) ? -1 : 1;
		while (!Source->IsSelectable(Source->GetItems()[Index]))
		{
			Index += Step;
			if (Index < 0 || Index > Last) return {true};
		}
		NavigationSelect(Source->GetItems()[Index], Event);
		return {true};
	}

	auto MListView::NavigationSelect(FMonaListItemId Item, const FMonaInput& Event) -> void
	{
		if (!Source || !Source->IsSelectable(Item) || !RequestScrollIntoView(Item)) return;
		if (auto Intent = OnSelectionIntent)
		{
			Intent(ESelectionIntent::Navigate, Item, Event.Mods);
			return;
		}
		const bool Multi = Selection.GetMode() == EMonaSelectionMode::Multi;
		const bool Control = Event.Has(EKeyModFlags::Control);
		auto Operation = Multi && Control ? EOperation::Add : EOperation::Replace;
		if (Multi && Event.Has(EKeyModFlags::Shift)) Operation = Control ? EOperation::AddRange : EOperation::Range;
		ApplySelection(Operation, Item, EMonaSelectInfo::Navigation);
	}

	auto MListView::GetVisibleRow(int32 Index) const -> std::shared_ptr<MWidget>
	{
		if (IsPendingRefresh() || Source != BoundSource || Index < First) return {};
		const auto Slot = static_cast<size_t>(Index - First);
		return Slot < GetChildren().size() ? GetChildren()[Slot] : nullptr;
	}

	auto MListView::GetVisibleRow(FMonaListItemId Item) const -> std::shared_ptr<MWidget>
	{
		if (Source)
			if (const auto Index = Source->FindIndex(Item)) return GetVisibleRow(*Index);
		return {};
	}

	auto MListView::GetItemId(const MWidget& Row) const -> std::optional<FMonaListItemId>
	{
		if (!Source || IsPendingRefresh() || Source != BoundSource) return {};
		const auto It = std::ranges::find(GetChildren(), &Row, &std::shared_ptr<MWidget>::get);
		if (It == GetChildren().end()) return {};
		return Source->GetItems()[First + (It - GetChildren().begin())];
	}

	auto MListView::OnArrangeChildren(FMonaRect Bounds, const FArrangeChild& Arrange) const -> void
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

	auto MListView::MeasureRows() -> float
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

	auto MListView::ResolveOffset(bool Reset) -> float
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
				if (auto Next = Source->FindIndex(BoundSource->GetItems()[Index]))
					return GetOffset() + (*Next / ItemsPerLine - Index / ItemsPerLine) * GetLineHeight();
				break;
			}
		}
		return Measured;
	}

	auto MListView::GenerateRow(int32 Index, std::shared_ptr<MWidget> Row) const -> std::shared_ptr<MWidget>
	{
		if (auto* ByIndex = std::get_if<FGenerate>(&Generate))
			return *ByIndex ? (*ByIndex)(Index, std::move(Row)) : nullptr;
		const auto& ByItem = std::get<FGenerateItem>(Generate);
		return ByItem ? ByItem(Source->GetItems()[Index], std::move(Row)) : nullptr;
	}

	auto MListView::RegenerateItems(int32 Begin, int32 End, bool Reset) -> void
	{
		const int32 Count = ItemCount();
		UpdateRows(static_cast<int32>(std::min<int64>(Count, int64(Begin) * ItemsPerLine)),
			static_cast<int32>(std::min<int64>(Count, int64(End) * ItemsPerLine)), Reset);
		// Publish only after reorder and insertion have produced a contiguous mapping.
		if (!Source || Source != BoundSource || IsPendingRefresh()) return;
		for (size_t I = 0; I < GetChildren().size(); ++I)
		{
			auto* Row = dynamic_cast<MTableRowBase*>(GetChildren()[I].get());
			if (!Row) continue;
			const bool NewBinding = Row->Owner.expired();
			if (NewBinding) Row->Owner = std::static_pointer_cast<MListView>(shared_from_this());
			Row->Index = First + static_cast<int32>(I);
			Row->Item = Source->GetItems()[Row->Index];
			if (NewBinding) Row->InitializeRow();
			if (IsPendingRefresh()) return;
		}
	}

	auto MListView::UpdateRows(int32 Begin, int32 End, bool Reset) -> void
	{
		// Revoke old bindings before callbacks can publish a replacement source.
		auto Old = Reset ? std::move(BoundSource) : nullptr;
		// Detach before rebinding so capture/focus loss reaches the previous item.
		std::vector<std::shared_ptr<MWidget>> Pool;
		if (Old) Pool.swap(SpareRows);
		auto Detached = [](const auto& Row) { return !Row->IsMounted() && !Row->GetParent(); };
		auto Release = [&](std::shared_ptr<MWidget> Row) {
			RemoveRow(Row);
			if (auto* TableRow = dynamic_cast<MTableRowBase*>(Row.get()); TableRow && !TableRow->Owner.expired())
			{
				TableRow->Owner.reset();
				TableRow->Index = -1;
				TableRow->Item = {};
				TableRow->ResetRow();
			}
			if (OnRowReleased) OnRowReleased(Row);
			Pool.push_back(std::move(Row));
		};
		auto Insert = [&](ERowEdge Edge, int32 Index) {
			// A cancellation callback may have replaced the data source.
			if (IsPendingRefresh()) return false;
			std::shared_ptr<MWidget> Row;
			// A release callback may have attached a row to another host.
			while (!Pool.empty() && !Detached(Pool.back())) Pool.pop_back();
			if (!Pool.empty())
			{
				Row = std::move(Pool.back());
				Pool.pop_back();
			}
			Row = GenerateRow(Index, std::move(Row));
			return !IsPendingRefresh() && InsertRow(Edge, std::move(Row));
		};

		if (Old)
		{
			// Move surviving subtrees to their new slots without detaching them.
			// Release other rows first so the generator can reuse them immediately.
			std::vector<std::shared_ptr<MWidget>> Ordered(End - Begin);
			for (size_t I = GetChildren().size(); I-- > 0;)
			{
				const auto Next = Source->FindIndex(Old->GetItems()[First + I]);
				if (Next && *Next >= Begin && *Next < End)
					Ordered[*Next - Begin] = GetChildren()[I];
				else Release(GetChildren()[I]);
				if (IsPendingRefresh()) return;
			}
			for (size_t I = 0; I < Ordered.size(); ++I)
			{
				if (Ordered[I]) continue;
				if (Insert(ERowEdge::End, Begin + static_cast<int32>(I)))
				{
					Ordered[I] = GetChildren().back();
					continue;
				}
				if (IsPendingRefresh()) return;
				// A failed generator leaves a contiguous prefix, never a hole.
				for (size_t J = I + 1; J < Ordered.size(); ++J)
					if (Ordered[J]) Release(Ordered[J]);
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
			// Retain a bounded set of table rows for reopening collapsed branches.
			for (auto& Row : std::span(Pool).last(std::min<size_t>(Pool.size(), 32)))
				if (Detached(Row) && dynamic_cast<MTableRowBase*>(Row.get())) SpareRows.push_back(std::move(Row));
			return;
		}

		while (!GetChildren().empty() && (Reset || First + static_cast<int32>(GetChildren().size()) > End))
			Release(GetChildren().back());
		while (!GetChildren().empty() && First < Begin)
		{
			Release(GetChildren().front());
			++First;
		}
		if (GetChildren().empty()) First = Begin;
		if (IsPendingRefresh()) return;
		if (Reset) BoundSource = Source;
		while (First > Begin)
		{
			if (!Insert(ERowEdge::Start, First - 1)) return;
			--First;
		}
		while (First + static_cast<int32>(GetChildren().size()) < End)
			if (!Insert(ERowEdge::End, First + static_cast<int32>(GetChildren().size()))) return;
	}
}
