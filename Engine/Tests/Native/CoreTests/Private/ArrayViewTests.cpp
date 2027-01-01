#include "Containers/ArrayView.h"

#include <gtest/gtest.h>

namespace Durin
{
	namespace
	{
		struct FBase { int Value; };
		struct FDerived : FBase { int Extra; };

		static_assert(std::is_trivially_copyable_v<TArrayView<int>>);
		static_assert(!std::is_constructible_v<TArrayView<int>, const std::vector<int>&>);
		static_assert(!std::is_constructible_v<TArrayView<int>, TConstArrayView<int>>);
		static_assert(!std::is_constructible_v<TConstArrayView<int>, std::vector<int>&&>);
		static_assert(!std::is_constructible_v<TConstArrayView<int>, std::array<int, 2>&&>);
		static_assert(!std::is_constructible_v<TConstArrayView<int>, const std::array<int, 2>&&>);
		static_assert(!std::is_constructible_v<TConstArrayView<int>, const std::vector<int>&&>);
		static_assert(!std::is_constructible_v<TConstArrayView<int>, const int(&&)[2]>);
		static_assert(!std::is_constructible_v<TConstArrayView<bool>, std::vector<bool>&>);
		static_assert(!std::is_constructible_v<TConstArrayView<FBase>, FDerived*, size_t>);
		static_assert(!std::is_constructible_v<TConstArrayView<FBase>, std::vector<FDerived>&>);
		static_assert(std::is_same_v<TConstArrayView<int*>::ElementType, int* const>);
	}

	TEST(FArrayViewTests, SlicesBorrowStorageAndPreserveElementConstness)
	{
		std::vector<int> Values{1, 2, 3};
		const auto View = TArrayView(Values);
		TConstArrayView64<int> Read = View;
		View.Slice(1, 2)[0] = 7;
		EXPECT_EQ(Read[1], 7);
		EXPECT_EQ(Read.GetData(), Values.data());
		EXPECT_EQ(Read.Num(), 3);
		EXPECT_FALSE(Read.IsValidIndex(3));
		EXPECT_EQ(View.Slice(3, 0).begin(), Read.end());
		EXPECT_TRUE(TArrayView<int>{}.Slice(0, 0).IsEmpty());

		const std::array Source{4, 5};
		int Output[2]{};
		std::ranges::copy(TArrayView(Source), TArrayView(Output).begin());
		EXPECT_EQ(Output[1], 5);
	}
}
