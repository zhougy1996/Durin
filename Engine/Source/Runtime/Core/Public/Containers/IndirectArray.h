#pragma once

#include "Misc/CoreStd.h"

namespace Durin
{
	// Owns non-null elements in insertion order. Growing the pointer array
	// invalidates iterators but preserves element addresses.
	template<typename T>
	class TIndirectArray
	{
		using FStorage = std::vector<std::unique_ptr<T>>;
		FStorage Elements;

		template<typename Element>
		class TIterator
		{
			typename FStorage::const_iterator Position;

		public:
			using value_type = T;
			using difference_type = std::ptrdiff_t;
			using reference = Element&;
			using pointer = Element*;
			using iterator_category = std::forward_iterator_tag;

			TIterator() = default;
			explicit TIterator(typename FStorage::const_iterator InPosition) : Position(InPosition) {}
			auto operator*() const -> reference { return **Position; }
			auto operator->() const -> pointer { return Position->get(); }
			auto operator++() -> TIterator& { ++Position; return *this; }
			auto operator++(int) -> TIterator { auto Previous = *this; ++Position; return Previous; }
			bool operator==(const TIterator&) const = default;
		};

	public:
		TIndirectArray() = default;
		TIndirectArray(const TIndirectArray&) = delete;
		auto operator=(const TIndirectArray&) -> TIndirectArray& = delete;
		TIndirectArray(TIndirectArray&&) noexcept = default;
		auto operator=(TIndirectArray&&) noexcept -> TIndirectArray& = default;

		auto size() const noexcept -> size_t { return Elements.size(); }
		auto empty() const noexcept -> bool { return Elements.empty(); }
		auto operator[](size_t Index) -> T& { return *Elements[Index]; }
		auto operator[](size_t Index) const -> const T& { return *Elements[Index]; }
		auto begin() { return TIterator<T>(Elements.cbegin()); }
		auto end() { return TIterator<T>(Elements.cend()); }
		auto begin() const { return TIterator<const T>(Elements.cbegin()); }
		auto end() const { return TIterator<const T>(Elements.cend()); }

		template<typename... Args>
		auto Emplace(Args&&... Arguments) -> T&
		{
			return *Elements.emplace_back(std::make_unique<T>(std::forward<Args>(Arguments)...));
		}

		auto Pop() -> void
		{
			// Publish the shortened array before invoking the element's destructor.
			auto Last = std::move(Elements.back());
			Elements.pop_back();
		}

		// Direct allocations only. Elements may report their own nested allocations separately.
		auto GetAllocatedSize() const noexcept -> size_t
		{
			return Elements.capacity() * sizeof(typename FStorage::value_type) + Elements.size() * sizeof(T);
		}
	};
}
