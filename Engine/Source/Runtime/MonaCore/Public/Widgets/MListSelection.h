#pragma once

#include "CoreMinimal.h"
#include "MonaCoreAPI.h"

namespace Durin
{
	// Identity is scoped to a list's data model. Zero is reserved for an invalid item.
	struct FMonaListItemId
	{
		uint64 Value = 0;
		auto operator==(const FMonaListItemId&) const -> bool = default;
	};

	// Immutable display order. Models own the payload and can share a snapshot across views.
	class FMonaListItemsSource final
	{
	public:
		MONACORE_API static auto Create(std::span<const FMonaListItemId> Items,
			std::span<const FMonaListItemId> NonSelectable = {})
			-> std::shared_ptr<const FMonaListItemsSource>;
		auto GetItems() const -> const std::vector<FMonaListItemId>& { return Order; }
		auto IsSelectable(FMonaListItemId Item) const -> bool
		{
			return Indices.Find(Item) >= 0 && !Excluded.contains(Item.Value);
		}
		MONACORE_API auto FindIndex(FMonaListItemId Item) const -> std::optional<int32>;

	private:
		friend class MTreeView;
		friend class FMonaTreeItemsSource;

		// Shared by the forest and visible order. Bound dense storage by row count, never by the largest ID.
		class FIndex
		{
		public:
			auto Build(std::span<const FMonaListItemId> Items) -> bool;
			auto Find(FMonaListItemId Item) const -> int32
			{
				if (!Dense.empty())
				{
					const uint64 Offset = Item.Value - First;
					return Offset < Dense.size() ? Dense[Offset] : -1;
				}
				const auto It = Sparse.find(Item.Value);
				return It == Sparse.end() ? -1 : It->second;
			}

		private:
			uint64 First = 0;
			std::vector<int32> Dense;
			std::unordered_map<uint64, int32> Sparse;
		};

		FMonaListItemsSource() = default;
		DURIN_NONCOPYABLE(FMonaListItemsSource)
		std::vector<FMonaListItemId> Order;
		FIndex Indices;
		std::unordered_set<uint64> Excluded;
	};

	enum class EMonaSelectionMode { None, Single, SingleToggle, Multi };
	enum class EMonaSelectInfo { Direct, MouseClick, KeyPress, Navigation, Refresh };

	// Per-view state. The selector can remain on a deselected item.
	class FMonaListSelectionModel final
	{
	public:
		auto GetMode() const -> EMonaSelectionMode { return Mode; }
		auto GetSelectorItem() const -> std::optional<FMonaListItemId> { return Selector; }
		auto GetRangeAnchor() const -> std::optional<FMonaListItemId> { return Anchor; }
		auto GetSelectedCount() const -> int32 { return static_cast<int32>(Selected.size()); }
		auto IsSelected(FMonaListItemId Item) const -> bool { return Selected.contains(Item.Value); }

	private:
		friend class MListView;
		enum class EOperation { Replace, Add, Remove, Toggle, Range, AddRange, All, Clear };
		// Mutations report membership changes only.
		auto Apply(const FMonaListItemsSource& Source, EOperation Operation, FMonaListItemId Item, EMonaSelectInfo Info) -> bool;
		auto ApplyBatch(const FMonaListItemsSource& Source, std::span<const FMonaListItemId> Items, bool Select) -> bool;
		auto SetMode(EMonaSelectionMode NewMode) -> bool;
		auto Reconcile(const FMonaListItemsSource& Source) -> bool;

		EMonaSelectionMode Mode = EMonaSelectionMode::None;
		std::unordered_set<uint64> Selected;
		std::optional<FMonaListItemId> Selector, Anchor;
	};
}
