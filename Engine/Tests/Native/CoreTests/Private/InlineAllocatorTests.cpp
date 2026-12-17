#include "Containers/InlineAllocator.h"
#include <gtest/gtest.h>

namespace Durin
{
	TEST(FInlineAllocatorTests, OverAlignedMoveOnlyElementsSpillAfterInlineCapacity)
	{
		struct alignas(64) FValue
		{
			std::unique_ptr<int> Payload;
		};
		TInlineArray<FValue, 2> Values;
		Values.Push({std::make_unique<int>(1)});
		Values.Push({std::make_unique<int>(2)});
		const auto Inline = reinterpret_cast<uintptr_t>(Values.View().data());
		const auto Start = reinterpret_cast<uintptr_t>(&Values);
		EXPECT_GE(Inline, Start);
		EXPECT_LT(Inline, Start + sizeof(Values));
		EXPECT_EQ(Inline % alignof(FValue), 0u);

		auto Taken = std::move(Values);
		EXPECT_TRUE(Values.View().empty());
		EXPECT_NE(Taken.View().data(), Values.View().data());
		Taken.Push({std::make_unique<int>(3)});
		auto* Heap = Taken.View().data();
		EXPECT_EQ(reinterpret_cast<uintptr_t>(Heap) % alignof(FValue), 0u);
		Values.Push({std::make_unique<int>(4)});
		Values = std::move(Taken);
		EXPECT_TRUE(Taken.View().empty());
		EXPECT_EQ(Values.View().data(), Heap);
		ASSERT_EQ(Values.View().size(), 3u);
		for (size_t Index = 0; Index < 3; ++Index)
			EXPECT_EQ(*Values.View()[Index].Payload, static_cast<int>(Index + 1));
	}

}
