#include "Widgets/MListSelection.h"

namespace Durin
{
	auto FMonaListItemsSource::FIndex::Build(std::span<const FMonaListItemId> Items) -> bool
	{
		if (Items.empty()) return true;
		if (Items.size() > std::numeric_limits<int32>::max()) return false;
		const auto [Min, Max] = std::ranges::minmax_element(Items, {}, &FMonaListItemId::Value);
		First = Min->Value;
		if (!First) return false;
		const uint64 Range = Max->Value - First;
		if (Range < 2 * Items.size())
		{
			Dense.assign(Range + 1, -1);
			for (int32 I = 0; I < static_cast<int32>(Items.size()); ++I)
				if (std::exchange(Dense[Items[I].Value - First], I) != -1) return false;
		}
		else
		{
			Sparse.reserve(Items.size());
			for (int32 I = 0; I < static_cast<int32>(Items.size()); ++I)
				if (!Sparse.emplace(Items[I].Value, I).second) return false;
		}
		return true;
	}

	auto FMonaListItemsSource::CreateIndices(int32 Count) -> std::shared_ptr<const FMonaListItemsSource>
	{
		auto Result = std::shared_ptr<FMonaListItemsSource>(new FMonaListItemsSource);
		Result->IndexCount = std::max(0, Count);
		return Result;
	}

	auto FMonaListItemsSource::Create(std::span<const FMonaListItemId> Items,
		std::span<const FMonaListItemId> NonSelectable) -> std::shared_ptr<const FMonaListItemsSource>
	{
		auto Result = std::shared_ptr<FMonaListItemsSource>(new FMonaListItemsSource);
		if (!Result->Indices.Build(Items)) return {};
		Result->Order.assign(Items.begin(), Items.end());
		for (auto Item : NonSelectable)
			if (Result->Indices.Find(Item) < 0 || !Result->Excluded.insert(Item.Value).second) return {};
		return Result;
	}

	auto FMonaListItemsSource::FindIndex(FMonaListItemId Item) const -> std::optional<int32>
	{
		if (IndexCount)
		{
			if (!Item.Value || Item.Value > IndexCount) return {};
			return static_cast<int32>(Item.Value - 1);
		}
		const int32 Index = Indices.Find(Item);
		if (Index < 0) return {};
		return Index;
	}

	auto FMonaListSelectionModel::SetMode(EMonaSelectionMode NewMode) -> bool
	{
		Mode = NewMode;
		if (Mode == EMonaSelectionMode::Multi) return false;
		if (Mode != EMonaSelectionMode::None && Selected.size() == 1)
		{
			Selector = Anchor = FMonaListItemId{*Selected.begin()};
			return false;
		}
		Selector.reset();
		Anchor.reset();
		const bool Changed = !Selected.empty();
		Selected.clear();
		return Changed;
	}

	auto FMonaListSelectionModel::Reconcile(const FMonaListItemsSource& Source) -> bool
	{
		if (Selector && !Source.IsSelectable(*Selector)) Selector.reset();
		if (Anchor && !Source.IsSelectable(*Anchor)) Anchor.reset();
		return std::erase_if(Selected, [&](uint64 Value) { return !Source.IsSelectable({Value}); }) != 0;
	}

	auto FMonaListSelectionModel::Replace(const FMonaListItemsSource& Source, std::span<const FMonaListItemId> Items) -> bool
	{
		std::unordered_set<uint64> Next;
		std::optional<FMonaListItemId> Primary;
		for (auto Id : Items)
		{
			if (!Source.IsSelectable(Id)) continue;
			if (!Primary) Primary = Id;
			Next.insert(Id.Value);
			if (Mode != EMonaSelectionMode::Multi) break;
		}
		// A Ctrl toggle leaves the cursor on a valid deselected row. A removed row has no cursor.
		const bool Changed = Selected != Next;
		if (Selector != Primary && (Changed || !Selector || IsSelected(*Selector))) Selector = Anchor = Primary;
		if (!Changed) return false;
		Selected = std::move(Next);
		return true;
	}

	auto FMonaListSelectionModel::Apply(const FMonaListItemsSource& Source, EOperation Operation, FMonaListItemId Item, EMonaSelectInfo Info) -> bool
	{
		if (Mode == EMonaSelectionMode::None) return false;
		const auto& Items = Source.GetItems();
		if (Operation == EOperation::Clear)
		{
			const bool Changed = !Selected.empty();
			Selected.clear();
			return Changed;
		}
		if (Operation == EOperation::All)
		{
			if (Mode != EMonaSelectionMode::Multi) return false;
			const auto Before = Selected.size();
			for (auto Id : Items)
				if (Source.IsSelectable(Id)) Selected.insert(Id.Value);
			return Selected.size() != Before;
		}

		if (!Source.IsSelectable(Item)) return false;
		if (Operation == EOperation::Range || Operation == EOperation::AddRange)
		{
			if (Mode != EMonaSelectionMode::Multi) return false;
			const auto Index = Source.FindIndex(Item);
			if (!Anchor) Anchor = *std::ranges::find_if(Items, [&](auto Id) { return Source.IsSelectable(Id); });
			Selector = Item;
			const int32 Start = *Source.FindIndex(*Anchor);
			const auto Range = Source.GetItems(std::min(Start, *Index), std::abs(Start - *Index) + 1);
			const auto Before = Selected.size();
			if (Operation == EOperation::Range)
				std::erase_if(Selected, [&](uint64 Value) {
					const auto Position = *Source.FindIndex({Value});
					return Position < std::min(Start, *Index) || Position > std::max(Start, *Index);
				});
			const bool Removed = Selected.size() != Before;
			for (auto Id : Range)
				if (Source.IsSelectable(Id)) Selected.insert(Id.Value);
			return Removed || Selected.size() != Before;
		}

		const bool WasSelected = IsSelected(Item);
		if (Operation == EOperation::Remove && !WasSelected) return false;
		if (Mode != EMonaSelectionMode::Multi || Info != EMonaSelectInfo::Direct)
			Selector = Anchor = Item;
		if (Operation == EOperation::Remove || (Operation == EOperation::Toggle && WasSelected))
			return Selected.erase(Item.Value) != 0;
		if (Mode != EMonaSelectionMode::Multi || Operation == EOperation::Replace)
		{
			if (WasSelected && Selected.size() == 1) return false;
			Selected.clear();
		}
		return Selected.insert(Item.Value).second;
	}
}
