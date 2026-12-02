#include "Containers/IndirectArray.h"
#include <gtest/gtest.h>

namespace Durin
{
	TEST(FIndirectArrayTests, GrowthAndMovePreserveElementAddresses)
	{
		TIndirectArray<int> Values;
		static_assert(std::ranges::forward_range<const TIndirectArray<int>>);
		static_assert(std::same_as<std::ranges::range_reference_t<const TIndirectArray<int>>, const int&>);
		static_assert(!std::copy_constructible<TIndirectArray<int>>);

		int* First = &Values.Emplace(0);
		const auto InitialBytes = Values.GetAllocatedSize();
		while (Values.size() <= InitialBytes)
			Values.Emplace(static_cast<int>(Values.size()));
		auto Moved = std::move(Values);
		EXPECT_EQ(&Moved[0], First);
		int Expected = 0;
		for (const int Value : Moved) EXPECT_EQ(Value, Expected++);

		const auto Count = Moved.size();
		const auto Bytes = Moved.GetAllocatedSize();
		Moved.Pop();
		EXPECT_EQ(Moved.GetAllocatedSize(), Bytes - sizeof(int));
		EXPECT_EQ(Moved.size(), Count - 1);
		EXPECT_EQ(&Moved[0], First);
	}

	TEST(FIndirectArrayTests, FailedConstructionPreservesContentsAndPopUnlinksBeforeDestruction)
	{
		struct FProbe
		{
			explicit FProbe(std::function<void()> OnDestroy) : OnDestroy(std::move(OnDestroy))
			{
				if (!this->OnDestroy) throw std::runtime_error("Missing callback");
			}
			FProbe(const FProbe&) = delete;
			~FProbe() { OnDestroy(); }
			std::function<void()> OnDestroy;
		};
		bool Destroyed = false;
		TIndirectArray<FProbe> Values;
		auto* First = &Values.Emplace([&] { Destroyed = true; EXPECT_TRUE(Values.empty()); });
		EXPECT_THROW(Values.Emplace(nullptr), std::runtime_error);
		ASSERT_EQ(Values.size(), 1u);
		EXPECT_EQ(&Values[0], First);
		EXPECT_FALSE(Destroyed);
		Values.Pop();
		EXPECT_TRUE(Destroyed);
	}
}
