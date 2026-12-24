#pragma once

#include "Misc/CoreStd.h"
#include <memory_resource>

namespace Durin
{
	// Indices and addresses survive unrelated mutations. Erased indices can be
	// reused immediately and do not identify a particular lifetime.
	template<typename T, size_t PageSize = 8, std::signed_integral IndexType = std::int32_t>
	class TPagedSparseArray
	{
		static_assert(PageSize > 0);
		using FSlot = std::variant<IndexType, T>;
		using FPage = std::array<FSlot, PageSize>;
		std::pmr::vector<FPage*> Pages;
		size_t Count = 0;
		IndexType FirstFree = -1;

		auto Slot(size_t Index) const -> FSlot&
		{
			return (*Pages[Index / PageSize])[Index % PageSize];
		}

		auto DestroyPages() noexcept -> void
		{
			for (auto* Page : Pages) Pages.get_allocator().delete_object(Page);
		}

	public:
		explicit TPagedSparseArray(std::pmr::memory_resource* Resource = std::pmr::get_default_resource())
			: Pages(Resource) {}
		~TPagedSparseArray() { DestroyPages(); }
		TPagedSparseArray(const TPagedSparseArray&) = delete;
		auto operator=(const TPagedSparseArray&) -> TPagedSparseArray& = delete;

		auto size() const noexcept -> size_t { return Count; }
		auto capacity() const noexcept -> size_t { return Pages.size() * PageSize; }

		template<typename... Args>
		auto Emplace(Args&&... Arguments) -> IndexType
		{
			const bool Reuse = FirstFree >= 0;
			// With no holes the live count is also the next unused index.
			if (!Reuse && Count > static_cast<size_t>(std::numeric_limits<IndexType>::max()))
				throw std::length_error("Paged sparse array index exhausted");
			if (Count == capacity())
			{
				// Grow the directory before taking ownership of the new page.
				Pages.push_back(nullptr);
				try
				{
					Pages.back() = Pages.get_allocator().template new_object<FPage>();
				}
				catch (...)
				{
					Pages.pop_back();
					throw;
				}
			}

			const auto Index = Reuse ? FirstFree : static_cast<IndexType>(Count);
			auto& Destination = Slot(Index);
			const auto Next = std::get<0>(Destination);
			try
			{
				Destination.template emplace<1>(std::forward<Args>(Arguments)...);
			}
			catch (...)
			{
				// A throwing constructor can leave the variant valueless.
				Destination.template emplace<0>(Next);
				throw;
			}
			if (Reuse) FirstFree = Next;
			++Count;
			return Index;
		}

		auto Find(IndexType Index) const noexcept -> const T*
		{
			if (Index < 0 || static_cast<size_t>(Index) >= capacity()) return nullptr;
			return std::get_if<1>(&Slot(Index));
		}

		auto Find(IndexType Index) noexcept -> T*
		{
			return const_cast<T*>(std::as_const(*this).Find(Index));
		}

		auto Erase(IndexType Index) -> bool
		{
			if (!Find(Index)) return false;
			Slot(Index).template emplace<0>(FirstFree);
			FirstFree = Index;
			--Count;
			return true;
		}

		auto Reset() -> void
		{
			decltype(Pages) Empty(Pages.get_allocator());
			DestroyPages();
			Pages.swap(Empty);
			Count = 0;
			FirstFree = -1;
		}
	};
}
