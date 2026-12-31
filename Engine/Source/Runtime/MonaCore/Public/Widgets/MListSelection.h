#pragma once

#include "CoreMinimal.h"

namespace Durin
{
	template<typename ItemType>
	struct TMonaListTypeTraits
	{
		using Hash = std::hash<ItemType>;
		using Equal = std::equal_to<ItemType>;
		using NullableType = std::optional<ItemType>;
		static auto IsValid(const ItemType&) -> bool { return true; }
	};

	template<typename Pointer>
	struct TMonaPointerListTraits
	{
		using Hash = std::hash<Pointer>;
		using Equal = std::equal_to<Pointer>;
		using NullableType = Pointer;
		static auto IsValid(const Pointer& Item) -> bool { return bool(Item); }
	};

	template<typename T> struct TMonaListTypeTraits<T*> : TMonaPointerListTraits<T*> {};
	template<typename T> struct TMonaListTypeTraits<std::shared_ptr<T>> : TMonaPointerListTraits<std::shared_ptr<T>> {};

	template<typename T>
	using TMonaItemSet = std::unordered_set<T, typename TMonaListTypeTraits<T>::Hash, typename TMonaListTypeTraits<T>::Equal>;

	// The range need only remain valid for the duration of a model read.
	template<typename ItemType>
	class TMonaItemsSource
	{
	public:
		using FRead = std::function<std::span<const ItemType>()>;
		using FFind = std::function<std::optional<int32>(std::span<const ItemType>, const ItemType&)>;
		TMonaItemsSource(const std::vector<ItemType>* Items = nullptr, FFind InFind = {})
			: Array(Items), Find(std::move(InFind)) {}
		explicit TMonaItemsSource(FRead InRead, FFind InFind = {}) : Read(std::move(InRead)), Find(std::move(InFind)) {}
		auto HasLookup() const -> bool { return bool(Find); }
		auto GetItems() const -> std::span<const ItemType>
		{
			if (Read) return Read();
			return Array ? std::span<const ItemType>(*Array) : std::span<const ItemType>{};
		}
		auto FindIndex(const ItemType& Item) const -> std::optional<int32>
		{
			const auto Items = GetItems();
			if (Find) return Find(Items, Item);
			const auto It = std::ranges::find_if(Items, [&](const auto& Value) {
				return typename TMonaListTypeTraits<ItemType>::Equal{}(Value, Item);
			});
			if (It == Items.end()) return {};
			return static_cast<int32>(It - Items.begin());
		}
		auto IsSame(const TMonaItemsSource& Other) const -> bool { return !Read && !Other.Read && !Find && !Other.Find && Array == Other.Array; }

	private:
		const std::vector<ItemType>* Array = nullptr;
		FRead Read;
		FFind Find;
	};

	// Flat views borrow their source. Trees own their flattened hierarchy and reverse lookup.
	template<typename T>
	class TMonaItemOrder
	{
		using Traits = TMonaListTypeTraits<T>;
	public:
		auto Observe(TMonaItemsSource<T> Model) -> void { Borrowed = std::move(Model); }
		auto GetItemsSource() const -> const TMonaItemsSource<T>& { return *Borrowed; }
		auto Reserve(size_t Count) -> void
		{
			Order.reserve(Count);
			Indices.reserve(Count);
		}
		auto Add(const T& Item) -> bool
		{
			if (!Traits::IsValid(Item) || !Indices.try_emplace(Item, static_cast<int32>(Order.size())).second) return false;
			Order.push_back(Item);
			return true;
		}
		auto Num() const -> int32 { return IndexCount ? IndexCount : static_cast<int32>(Borrowed ? Borrowed->GetItems().size() : Order.size()); }
		auto ItemAt(int32 Index) const -> T
		{
			if constexpr (std::is_same_v<T, int32>)
				if (IndexCount) return Index;
			return Borrowed ? Borrowed->GetItems()[Index] : Order[Index];
		}
		auto GetItems(size_t Start = 0, size_t Count = std::dynamic_extent) const
		{
			const size_t Size = Num();
			Start = std::min(Start, Size);
			const auto End = Start + std::min(Count, Size - Start);
			return std::views::iota(static_cast<int32>(Start), static_cast<int32>(End))
				| std::views::transform([this](int32 Index) { return ItemAt(Index); });
		}
		auto FindIndex(const T& Item) const -> std::optional<int32>
		{
			if constexpr (std::is_same_v<T, int32>)
				if (IndexCount) return Item >= 0 && Item < IndexCount ? std::optional(Item) : std::nullopt;
			if (Borrowed) return Borrowed->FindIndex(Item);
			auto It = Indices.find(Item);
			return It != Indices.end() ? std::optional(It->second) : std::nullopt;
		}
		auto AllowsSelection(const T& Item) const -> bool { return !Excluded.contains(Item); }
		auto IsSelectable(const T& Item) const -> bool { return AllowsSelection(Item) && FindIndex(Item).has_value(); }
		auto Prune(TMonaItemSet<T>& Values) const -> bool
		{
			if (Values.empty()) return false;
			if (!Borrowed || Borrowed->HasLookup() || Values.size() == 1)
				return std::erase_if(Values, [this](const T& Item) { return !IsSelectable(Item); }) != 0;
			// A plain array has no reverse lookup. Intersect once for multi-selection.
			TMonaItemSet<T> Present;
			for (const auto& Item : Borrowed->GetItems())
			{
				if (!Values.contains(Item)) continue;
				Present.insert(Item);
				if (Present.size() == Values.size()) return false;
			}
			Values = std::move(Present);
			return true;
		}
		auto Exclude(const T& Item) -> void { Excluded.insert(Item); }
		auto SetCount(int32 Count) -> void requires std::is_same_v<T, int32> { IndexCount = Count; }

	private:
		std::optional<TMonaItemsSource<T>> Borrowed;
		int32 IndexCount = 0;
		std::vector<T> Order;
		std::unordered_map<T, int32, typename Traits::Hash, typename Traits::Equal> Indices;
		TMonaItemSet<T> Excluded;
	};

	enum class EMonaSelectionMode { None, Single, SingleToggle, Multi };
	enum class EMonaSelectInfo { Direct, MouseClick, KeyPress, Navigation };

	template<typename T>
	class TMonaListSelectionModel
	{
		template<typename> friend class TTypedTableView;
		enum class EOperation { Replace, Add, Remove, Toggle, Range, AddRange };
		EMonaSelectionMode Mode = EMonaSelectionMode::None;
		TMonaItemSet<T> Selected;
		std::optional<T> Selector, Anchor;

		auto GetMode() const -> EMonaSelectionMode { return Mode; }
		auto GetSelectorItem() const -> std::optional<T> { return Selector; }
		auto SelectorChanged(const std::optional<T>& Previous) const -> bool
		{
			if (!Previous || !Selector) return Previous.has_value() != Selector.has_value();
			return !Selected.key_eq()(*Previous, *Selector);
		}
		auto IsSelected(const T& Item) const -> bool { return Selected.contains(Item); }

		auto SetMode(EMonaSelectionMode NewMode) -> bool
		{
			Mode = NewMode;
			if (Mode == EMonaSelectionMode::Multi) return false;
			if (Mode != EMonaSelectionMode::None && Selected.size() == 1)
			{
				Selector = Anchor = *Selected.begin();
				return false;
			}
			Selector.reset();
			Anchor.reset();
			const bool Changed = !Selected.empty();
			Selected.clear();
			return Changed;
		}

		auto Reconcile(const TMonaItemOrder<T>& Source) -> bool
		{
			const bool Changed = Source.Prune(Selected);
			auto Missing = [&](const T& Id) { return !Selected.contains(Id) && !Source.IsSelectable(Id); };
			if (Selector && Missing(*Selector)) Selector.reset();
			if (Anchor && Missing(*Anchor)) Anchor.reset();
			return Changed;
		}

		auto Replace(const TMonaItemOrder<T>& Source, std::span<const T> Items) -> bool
		{
			TMonaItemSet<T> Next;
			std::optional<T> Primary;
			if (Mode == EMonaSelectionMode::Multi)
			{
				Next.insert(Items.begin(), Items.end());
				Source.Prune(Next);
			}
			for (const auto& Id : Items)
			{
				if (Mode == EMonaSelectionMode::Multi ? !Next.contains(Id) : !Source.IsSelectable(Id)) continue;
				Primary = Id;
				Next.insert(Id);
				break;
			}
			// A Ctrl toggle leaves the cursor on a valid deselected row. A removed row has no cursor.
			const bool Changed = Selected.size() != Next.size() || std::ranges::any_of(Next, [this](const T& Item) { return !Selected.contains(Item); });
			if (Changed || !Selector || IsSelected(*Selector)) Selector = Anchor = Primary;
			if (!Changed) return false;
			Selected = std::move(Next);
			return true;
		}

		auto Apply(const TMonaItemOrder<T>& Source, EOperation Operation, T Item, EMonaSelectInfo Info) -> bool
		{
			if (Mode == EMonaSelectionMode::None) return false;
			const auto& Items = Source.GetItems();
			if (!Source.IsSelectable(Item)) return false;
			if (Operation == EOperation::Range || Operation == EOperation::AddRange)
			{
				if (Mode != EMonaSelectionMode::Multi) return false;
				const auto Index = Source.FindIndex(Item);
				auto Start = Anchor ? Source.FindIndex(*Anchor) : std::nullopt;
				if (!Start)
				{
					const auto It = std::ranges::find_if(Items, [&](auto Id) { return Source.AllowsSelection(Id); });
					Anchor = *It;
					Start = static_cast<int32>(It - Items.begin());
				}
				Selector = Item;
				const auto Range = Source.GetItems(std::min(*Start, *Index), std::abs(*Start - *Index) + 1);
				const auto Before = Selected.size();
				if (Operation == EOperation::Range)
				{
					TMonaItemSet<T> InRange;
					for (auto Id : Range)
						if (Source.AllowsSelection(Id)) InRange.insert(Id);
					const bool Changed = InRange.size() != Before || std::ranges::any_of(InRange, [&](const T& Id) { return !Selected.contains(Id); });
					Selected = std::move(InRange);
					return Changed;
				}
				for (auto Id : Range)
					if (Source.AllowsSelection(Id)) Selected.insert(Id);
				return Selected.size() != Before;
			}

			const bool WasSelected = IsSelected(Item);
			if (Operation == EOperation::Remove && !WasSelected) return false;
			if (Mode != EMonaSelectionMode::Multi || Info != EMonaSelectInfo::Direct)
				Selector = Anchor = Item;
			if (Operation == EOperation::Remove || (Operation == EOperation::Toggle && WasSelected))
				return Selected.erase(Item) != 0;
			if (Mode != EMonaSelectionMode::Multi || Operation == EOperation::Replace)
			{
				if (WasSelected && Selected.size() == 1) return false;
				Selected.clear();
			}
			return Selected.insert(Item).second;
		}
	};
}
