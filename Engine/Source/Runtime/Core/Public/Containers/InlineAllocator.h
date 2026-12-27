#pragma once

#include "Misc/CoreStd.h"

namespace Durin
{
	// Storage policy for a contiguous array. Its owner constructs and destroys the live elements.
	template<size_t NumInlineElements>
	struct TInlineAllocator
	{
		static_assert(NumInlineElements > 0);

		template<typename T>
		class ForElementType
		{
		public:
			ForElementType() = default;
			ForElementType(const ForElementType&) = delete;
			auto operator=(const ForElementType&) -> ForElementType& = delete;

			~ForElementType() { ReleaseHeap(); }

			auto Data() -> T* { return Heap ? Heap : reinterpret_cast<T*>(Inline); }
			auto Data() const -> const T* { return Heap ? Heap : reinterpret_cast<const T*>(Inline); }
			auto Capacity() const -> size_t { return Heap ? HeapCapacity : NumInlineElements; }

			// Called with a full allocation. Relocate only constructed elements.
			auto Grow(size_t Count) -> void
			{
				assert(Count == Capacity());
				constexpr size_t Max = std::numeric_limits<std::ptrdiff_t>::max() / sizeof(T);
				if (Count >= Max) throw std::length_error("Inline array capacity exceeded");
				const size_t NewCapacity = Count + std::min(Count, Max - Count);
				auto* NewHeap = std::allocator<T>{}.allocate(NewCapacity);
				try { Relocate(Data(), Count, NewHeap); }
				catch (...)
				{
					std::allocator<T>{}.deallocate(NewHeap, NewCapacity);
					throw;
				}
				ReleaseHeap();
				Heap = NewHeap;
				HeapCapacity = NewCapacity;
			}

			// Destination has no live elements. A spilled array transfers its allocation intact.
			auto MoveToEmpty(ForElementType& Source, size_t Count) noexcept(std::is_nothrow_move_constructible_v<T>) -> void
			{
				ReleaseHeap();
				if (Source.Heap)
				{
					Heap = std::exchange(Source.Heap, nullptr);
					HeapCapacity = std::exchange(Source.HeapCapacity, 0);
				}
				else Relocate(Source.Data(), Count, Data());
			}

		private:
			static auto Relocate(T* From, size_t Count, T* To) -> void
			{
				if constexpr (std::is_nothrow_move_constructible_v<T> || !std::is_copy_constructible_v<T>)
					std::uninitialized_move_n(From, Count, To);
				else
					std::uninitialized_copy_n(From, Count, To);
				std::destroy_n(From, Count);
			}
			auto ReleaseHeap() -> void
			{
				if (!Heap) return;
				std::allocator<T>{}.deallocate(Heap, HeapCapacity);
				Heap = nullptr;
				HeapCapacity = 0;
			}

			alignas(T) std::byte Inline[sizeof(T) * NumInlineElements];
			T* Heap = nullptr;
			size_t HeapCapacity = 0;
		};
	};

	template<typename T, size_t NumInlineElements>
	class TInlineArray
	{
	public:
		TInlineArray() = default;
		TInlineArray(TInlineArray&& Source) noexcept(std::is_nothrow_move_constructible_v<T>)
		{
			Storage.MoveToEmpty(Source.Storage, Source.Count);
			Count = std::exchange(Source.Count, 0);
		}
		auto operator=(TInlineArray&& Source) noexcept(std::is_nothrow_move_constructible_v<T>) -> TInlineArray&
		{
			if (this != &Source)
			{
				std::destroy_n(Storage.Data(), std::exchange(Count, 0));
				Storage.MoveToEmpty(Source.Storage, Source.Count);
				Count = std::exchange(Source.Count, 0);
			}
			return *this;
		}
		~TInlineArray() { std::destroy_n(Storage.Data(), Count); }

		auto Push(T Value) -> void
		{
			if (Count == Storage.Capacity()) Storage.Grow(Count);
			std::construct_at(Storage.Data() + Count, std::move_if_noexcept(Value));
			++Count;
		}
		auto Pop() -> void
		{
			assert(Count);
			std::destroy_at(Storage.Data() + --Count);
		}
		auto View() & -> std::span<T> { return {Storage.Data(), Count}; }
		auto View() const & -> std::span<const T> { return {Storage.Data(), Count}; }
		auto View() const && -> std::span<const T> = delete;

	private:
		typename TInlineAllocator<NumInlineElements>::template ForElementType<T> Storage;
		size_t Count = 0;
	};
}
