#include "Widgets/MListSelection.h"

namespace Durin
{
	auto FMonaListItemsSource::Create(std::span<const FMonaListItemId> Items,
		std::span<const FMonaListItemId> NonSelectable) -> std::shared_ptr<const FMonaListItemsSource>
	{
		if (Items.size() > std::numeric_limits<int32>::max()) return {};
		auto Result = std::shared_ptr<FMonaListItemsSource>(new FMonaListItemsSource);
		Result->Order.reserve(Items.size());
		Result->Indices.reserve(Items.size());
		for (auto Item : Items)
		{
			if (!Item.Value || !Result->Indices.emplace(Item.Value, static_cast<int32>(Result->Order.size())).second)
				return {};
			Result->Order.push_back(Item);
		}
		for (auto Item : NonSelectable)
			if (!Result->Indices.contains(Item.Value) || !Result->Excluded.insert(Item.Value).second) return {};
		return Result;
	}

	auto FMonaListItemsSource::FindIndex(FMonaListItemId Item) const -> std::optional<int32>
	{
		const auto It = Indices.find(Item.Value);
		if (It == Indices.end()) return {};
		return It->second;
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

	auto FMonaListSelectionModel::ApplyBatch(const FMonaListItemsSource& Source, std::span<const FMonaListItemId> Items, bool Select) -> bool
	{
		if (Mode != EMonaSelectionMode::Multi) return false;
		for (auto Id : Items)
			if (!Source.IsSelectable(Id)) return false;
		const auto Before = Selected.size();
		for (auto Id : Items)
		{
			if (Select) Selected.insert(Id.Value);
			else Selected.erase(Id.Value);
		}
		return Selected.size() != Before;
	}

	auto FMonaListSelectionModel::Apply(const FMonaListItemsSource& Source, EOperation Operation, FMonaListItemId Item, EMonaSelectInfo Info) -> bool
	{
		if (Mode == EMonaSelectionMode::None) return false;
		const auto Items = Source.GetItems();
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
			const auto Range = Items.subspan(std::min(Start, *Index), std::abs(Start - *Index) + 1);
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
