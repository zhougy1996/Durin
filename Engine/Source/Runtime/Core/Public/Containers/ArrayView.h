#pragma once

#include "Misc/CoreStd.h"
#include "Misc/AssertionMacros.h"
#include "Misc/CoreTypes.h"

namespace Durin
{
	namespace Private
	{
		template<typename R>
		inline constexpr bool IsArrayStorage = std::is_bounded_array_v<R>;

		template<typename T, size_t N>
		inline constexpr bool IsArrayStorage<std::array<T, N>> = true;

		template<typename T, typename Allocator>
		inline constexpr bool IsArrayStorage<std::vector<T, Allocator>> = !std::is_same_v<T, bool>;

		template<typename R>
		concept CArrayStorage = std::is_lvalue_reference_v<R> && IsArrayStorage<std::remove_cvref_t<R>>;

		template<typename R>
		using TStorageElement = std::remove_pointer_t<decltype(std::data(std::declval<R>()))>;

		// Pointer conversion alone would permit indexing an array of derived objects at the wrong stride.
		template<typename From, typename To>
		concept CArrayViewElement = std::is_convertible_v<From(*)[], To(*)[]>;
	}

	// Non-owning. The owner must keep its elements alive and at stable addresses.
	// Constness of the element type controls writes, independently of the view object.
	template<typename T, typename InSizeType = int32>
	class TArrayView
	{
	public:
		using ElementType = T;
		using SizeType = InSizeType;
		static_assert(std::is_same_v<SizeType, int32> || std::is_same_v<SizeType, int64>);

		constexpr TArrayView() = default;

		template<typename U> requires Private::CArrayViewElement<U, T>
		constexpr TArrayView(U* Data, size_t Count) : Ptr(Data)
		{
			require((Data || !Count) && Count <= size_t(std::numeric_limits<SizeType>::max()));
			Length = static_cast<SizeType>(Count);
		}

		template<Private::CArrayStorage R> requires Private::CArrayViewElement<Private::TStorageElement<R>, T>
		constexpr TArrayView(R&& Array) : TArrayView(std::data(Array), std::size(Array)) {}

		template<typename U, typename OtherSize> requires Private::CArrayViewElement<U, T>
		constexpr TArrayView(TArrayView<U, OtherSize> Other) : TArrayView(Other.GetData(), Other.size()) {}

		constexpr auto GetData() const -> T* { return Ptr; }
		constexpr auto Num() const -> SizeType { return Length; }
		constexpr auto IsEmpty() const -> bool { return Length == 0; }
		constexpr auto IsValidIndex(size_t Index) const -> bool { return Index < size(); }

		constexpr auto operator[](size_t Index) const -> T&
		{
			check(IsValidIndex(Index));
			return Ptr[Index];
		}

		constexpr auto Slice(size_t Start, size_t Count) const -> TArrayView
		{
			check(Start <= size() && Count <= size() - Start);
			return {Start ? Ptr + Start : Ptr, Count};
		}

		constexpr auto begin() const -> T* { return Ptr; }
		constexpr auto end() const -> T* { return Length ? Ptr + Length : Ptr; }
		constexpr auto size() const -> size_t { return static_cast<size_t>(Length); }

	private:
		T* Ptr = nullptr;
		SizeType Length = 0;
	};

	template<typename T> TArrayView(T*, size_t) -> TArrayView<T>;
	template<Private::CArrayStorage R>
	TArrayView(R&&) -> TArrayView<Private::TStorageElement<R>>;

	template<typename T, typename SizeType = int32>
	using TConstArrayView = TArrayView<const T, SizeType>;
	template<typename T>
	using TArrayView64 = TArrayView<T, int64>;
	template<typename T>
	using TConstArrayView64 = TConstArrayView<T, int64>;
}

template<typename T, typename SizeType>
inline constexpr bool std::ranges::enable_borrowed_range<Durin::TArrayView<T, SizeType>> = true;
