#include "Widgets/MWidget.h"

namespace Durin
{
	MListView::MListView(float InRowHeight, FGenerate InGenerate)
		: Generate(std::move(InGenerate)), RowHeight(std::isfinite(InRowHeight) ? std::max(1.f, InRowHeight) : 1.f)
	{
	}

	MListView::MListView(float InRowHeight, FSource Items, FGenerateItem InGenerate)
		: MListView(InRowHeight, FGenerate{})
	{
		Generate = std::move(InGenerate);
		BoundSource = Source = std::move(Items);
	}

	auto MListView::RequestRefresh() -> void
	{
		++Generation;
		++RowInteractionRevision;
		bRefresh = true;
		Invalidate(EMonaDirty::Arrange);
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
		Source = std::move(Items);
		if (ScrollTarget && !Source->FindIndex(*ScrollTarget)) ScrollTarget.reset();
		RequestRefresh();
		NotifySelection(Selection.Reconcile(*Source), EMonaSelectInfo::Refresh);
		return true;
	}

	auto MListView::RebuildList() -> void
	{
		if (!CanChange()) return;
		BoundSource.reset();
		ScrollTarget.reset();
		RequestRefresh();
	}

	auto MListView::RequestScrollIntoView(FMonaListItemId Item) -> bool
	{
		if (!CanChange() || !Source || !Source->FindIndex(Item)) return false;
		ScrollTarget = Item;
		Invalidate(EMonaDirty::Arrange);
		return true;
	}

	auto MListView::RowBounds(int32 Index) const -> FMonaRect
	{
		auto Row = GetArrangedBounds();
		Row.Min.y += Index * RowHeight - Offset;
		Row.Max.y = Row.Min.y + RowHeight;
		return Row;
	}

	auto MListView::ScrollBy(float Delta) -> bool
	{
		if (!CanChange() || !std::isfinite(Delta)) return false;
		const auto Bounds = GetArrangedBounds();
		const float Height = Bounds.Max.y - Bounds.Min.y;
		const float Next = std::clamp(Offset + Delta, 0.f, std::max(0.f, ItemCount() * RowHeight - Height));
		if (Next == Offset) return false;
		ScrollTarget.reset();
		Offset = Next;
		Invalidate(EMonaDirty::Arrange);
		return true;
	}

	auto MListView::RevealRect(FMonaRect Target) -> float
	{
		const auto Before = Offset;
		ScrollBy(RevealDelta(Target));
		return Offset - Before;
	}

	auto MListView::RequestAdjacentRow(const MWidget& Child, bool Reverse) const -> FRowRequest
	{
		if (bRefresh || Children.empty() || (Reverse ? Children.front() : Children.back()).get() != &Child) return {};
		const int32 Index = Reverse ? First - 1 : First + static_cast<int32>(Children.size());
		if (Index < 0 || Index >= ItemCount()) return {};
		const int32 SourceIndex = Reverse ? Index + 1 : Index - 1;
		return {RowBounds(Index), [this, Index, SourceIndex, Version = Generation](bool LostSource) -> std::shared_ptr<MWidget> {
			if (Version != Generation || (LostSource && GetVisibleRow(SourceIndex))) return {};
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
		const bool Changed = Selection.SetMode(Mode);
		if (Mode == EMonaSelectionMode::None) ReleaseFocus();
		NotifySelection(Changed, EMonaSelectInfo::Direct, true);
		return true;
	}

	auto MListView::SetOnSelectionChanged(FSelectionChanged Callback) -> void
	{
		if (CanChange()) OnSelectionChanged = std::move(Callback);
	}

	auto MListView::NotifySelection(bool Changed, EMonaSelectInfo Info, bool PresentationChanged) -> void
	{
		if (Changed || PresentationChanged)
		{
			++RowInteractionRevision;
			Invalidate(EMonaDirty::Paint);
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
		if (Event.Type == EMonaInput::Wheel) return {ScrollBy(-Event.WheelDelta * RowHeight)};
		const auto Mode = Selection.GetMode();
		if (Mode == EMonaSelectionMode::None || !ItemCount()) return {};
		const bool Multi = Mode == EMonaSelectionMode::Multi;
		const bool Shift = Event.Has(EKeyModFlags::Shift);
		const bool Control = Event.Has(EKeyModFlags::Control);
		const bool Toggle = Mode == EMonaSelectionMode::SingleToggle || (Multi && Control);
		if (Event.Type == EMonaInput::Down)
		{
			// Only an unhandled hit on a published row reaches the list.
			const auto Row = std::ranges::find_if(Children, [](const auto& Child) { return Child->IsHovered(); });
			if (Row == Children.end()) return {};
			const auto Item = GetItemId(**Row);
			if (!Item || !Source->IsSelectable(*Item)) return {};
			SelectOnClick(*Item, Event.Mods);
			return {true, true};
		}

		if (!HasFocus() || Event.Has(EKeyModFlags::Alt | EKeyModFlags::Super)) return {};
		const bool KeyDown = Event.Type == EMonaInput::KeyDown;
		if (KeyDown && Multi && Control && !Shift && Event.Key == EKey::A)
		{
			if (!Event.bRepeat) ApplySelection(EOperation::All, {}, EMonaSelectInfo::KeyPress);
			return {true};
		}
		const auto Selector = Selection.GetSelectorItem();
		if (Event.GetAction() == EMonaAction::Accept || (KeyDown && Event.Key == EKey::Space && Control))
		{
			if (!Selector) return {};
			if (!Event.bRepeat)
			{
				RequestScrollIntoView(*Selector);
				ApplySelection(Toggle ? EOperation::Toggle : EOperation::Add, *Selector, EMonaSelectInfo::KeyPress);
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
		case EKey::Up: Index = std::max(0, Index - 1); break;
		case EKey::Down: Index = std::min(Last, Index + 1); break;
		default: return {};
		}
		const int32 Step = Event.Key == EKey::End || (Selector && Event.Key == EKey::Up) ? -1 : 1;
		while (!Source->IsSelectable(Source->GetItems()[Index]))
		{
			Index += Step;
			if (Index < 0 || Index > Last) return {true};
		}
		const auto Item = Source->GetItems()[Index];
		RequestScrollIntoView(Item);
		auto Operation = Multi && Control ? EOperation::Add : EOperation::Replace;
		if (Multi && Shift) Operation = Control ? EOperation::AddRange : EOperation::Range;
		ApplySelection(Operation, Item, EMonaSelectInfo::Navigation);
		return {true};
	}

	auto MListView::GetVisibleRow(int32 Index) const -> std::shared_ptr<MWidget>
	{
		if (bRefresh || Source != BoundSource || Index < First) return {};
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
		if (!Source || bRefresh || Source != BoundSource) return {};
		const auto It = std::ranges::find(Children, &Row, &std::shared_ptr<MWidget>::get);
		if (It == Children.end()) return {};
		return Source->GetItems()[First + (It - Children.begin())];
	}

	auto MListView::OnArrangeChildren(FMonaRect Bounds, const FArrangeChild& Arrange) const -> void
	{
		float Y = Bounds.Min.y + First * RowHeight - Offset;
		for (const auto& Child : GetChildren())
		{
			Arrange(*Child, {{Bounds.Min.x, Y}, {Bounds.Max.x, Y + RowHeight}});
			Y += RowHeight;
		}
	}

	auto MListView::AdjustOffset(const FSource& Old) -> void
	{
		const auto Bounds = GetArrangedBounds();
		const auto Clip = GetArrangedClip();
		const float Height = Bounds.Max.y - Bounds.Min.y;
		const float Previous = Offset;
		if (ScrollTarget && Clip.Max.y > Clip.Min.y)
		{
			const auto Index = Source->FindIndex(*ScrollTarget);
			ScrollTarget.reset();
			if (Index) Offset += RevealDelta(RowBounds(*Index));
		}
		else if (Old && Clip.Max.y > Clip.Min.y && HasFocusWithin())
		{
			for (size_t I = 0; I < Children.size(); ++I)
			{
				if (!Children[I]->HasFocusWithin()) continue;
				const int32 Index = First + static_cast<int32>(I);
				if (auto Next = Source->FindIndex(Old->GetItems()[Index]))
					Offset += (*Next - Index) * RowHeight;
				break;
			}
		}
		Offset = std::clamp(Offset, 0.f, std::max(0.f, ItemCount() * RowHeight - Height));
		if (Offset != Previous) Invalidate(EMonaDirty::Arrange);
	}

	auto MListView::GenerateRow(int32 Index, std::shared_ptr<MWidget> Row) const -> std::shared_ptr<MWidget>
	{
		if (auto* ByIndex = std::get_if<FGenerate>(&Generate))
			return *ByIndex ? (*ByIndex)(Index, std::move(Row)) : nullptr;
		const auto& ByItem = std::get<FGenerateItem>(Generate);
		return ByItem ? ByItem(Source->GetItems()[Index], std::move(Row)) : nullptr;
	}

	auto MListView::UpdateChildrenAfterLayout() -> void
	{
		UpdateRows();
		// Publish only after reorder and insertion have produced a contiguous mapping.
		if (!Source || Source != BoundSource || bRefresh) return;
		for (size_t I = 0; I < Children.size(); ++I)
		{
			auto* Row = dynamic_cast<MTableRowBase*>(Children[I].get());
			if (!Row) continue;
			const bool NewBinding = Row->Owner.expired();
			if (NewBinding) Row->Owner = std::static_pointer_cast<MListView>(shared_from_this());
			Row->Index = First + static_cast<int32>(I);
			Row->Item = Source->GetItems()[Row->Index];
			if (NewBinding) Row->InitializeRow();
			if (bRefresh) return;
		}
	}

	auto MListView::UpdateRows() -> void
	{
		const bool Reset = std::exchange(bRefresh, false);
		// Withdraw the old mapping before callbacks. A reentrant refresh cannot
		// treat a partially reordered child array as a published snapshot.
		auto Old = Reset ? std::move(BoundSource) : nullptr;
		AdjustOffset(Old);
		const auto Bounds = GetArrangedBounds();
		const auto Clip = GetArrangedClip();
		const double Top = static_cast<double>(Offset) - Bounds.Min.y;
		auto ClampIndex = [this](double Index) {
			return static_cast<int32>(std::clamp(Index, 0., static_cast<double>(ItemCount())));
		};
		const auto Begin = ClampIndex(std::floor((Top + Clip.Min.y) / RowHeight));
		const auto End = Clip.Max.y > Clip.Min.y ? ClampIndex(std::ceil((Top + Clip.Max.y) / RowHeight)) : Begin;
		// Detach before rebinding so capture/focus loss reaches the previous item.
		std::vector<std::shared_ptr<MWidget>> Pool;
		auto Release = [&](std::shared_ptr<MWidget> Row) {
			EditChild(EEdit::Remove, Row);
			if (auto* TableRow = dynamic_cast<MTableRowBase*>(Row.get()); TableRow && !TableRow->Owner.expired())
			{
				TableRow->Owner.reset();
				TableRow->Index = -1;
				TableRow->Item = {};
				TableRow->ResetRow();
			}
			Pool.push_back(std::move(Row));
		};
		auto Insert = [&](EEdit Edit, int32 Index) {
			// A cancellation callback may have replaced the data source.
			if (bRefresh) return false;
			std::shared_ptr<MWidget> Row;
			if (!Pool.empty())
			{
				Row = std::move(Pool.back());
				Pool.pop_back();
			}
			Row = GenerateRow(Index, std::move(Row));
			return !bRefresh && EditChild(Edit, std::move(Row));
		};

		if (Old)
		{
			// Move surviving subtrees to their new slots without detaching them.
			// Release other rows first so the generator can reuse them immediately.
			std::vector<std::shared_ptr<MWidget>> Ordered(End - Begin);
			for (size_t I = Children.size(); I-- > 0;)
			{
				const auto Next = Source->FindIndex(Old->GetItems()[First + I]);
				if (Next && *Next >= Begin && *Next < End)
					Ordered[*Next - Begin] = Children[I];
				else Release(Children[I]);
				if (bRefresh) return;
			}
			for (size_t I = 0; I < Ordered.size(); ++I)
			{
				if (Ordered[I]) continue;
				if (Insert(EEdit::Append, Begin + static_cast<int32>(I)))
				{
					Ordered[I] = Children.back();
					continue;
				}
				if (bRefresh) return;
				// A failed generator leaves a contiguous prefix, never a hole.
				for (size_t J = I + 1; J < Ordered.size(); ++J)
					if (Ordered[J]) Release(Ordered[J]);
				Ordered.resize(I);
				break;
			}
			if (bRefresh) return;
			if (First != Begin || Children != Ordered)
			{
				Children.swap(Ordered);
				First = Begin;
				Invalidate(EMonaDirty::Arrange);
			}
			BoundSource = Source;
			return;
		}

		while (!Children.empty() && (Reset || First + static_cast<int32>(Children.size()) > End))
			Release(Children.back());
		while (!Children.empty() && First < Begin)
		{
			Release(Children.front());
			++First;
		}
		if (Children.empty()) First = Begin;
		if (bRefresh) return;
		if (Reset) BoundSource = Source;
		while (First > Begin)
		{
			if (!Insert(EEdit::Prepend, First - 1)) return;
			--First;
		}
		while (First + static_cast<int32>(Children.size()) < End)
			if (!Insert(EEdit::Append, First + static_cast<int32>(Children.size()))) return;
	}
}
