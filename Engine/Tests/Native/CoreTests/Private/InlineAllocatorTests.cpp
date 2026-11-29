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

	TEST(FInlineAllocatorTests, FailedSpillPreservesCopyableInlineElements)
	{
		struct FValue
		{
			explicit FValue(int Id) : Id(Id) {}
			FValue(FValue&& Other) noexcept(false) : Id(Other.Id) {}
			FValue(const FValue& Other) : Id(Other.Id)
			{
				if (Other.FailCopy) throw std::runtime_error("copy failed");
			}
			int Id;
			bool FailCopy = false;
		};
		TInlineArray<FValue, 2> Values;
		Values.Push(FValue(1));
		Values.Push(FValue(2));
		auto* Inline = Values.View().data();
		Values.View()[1].FailCopy = true;
		EXPECT_THROW(Values.Push(FValue(3)), std::runtime_error);
		ASSERT_EQ(Values.View().size(), 2u);
		EXPECT_EQ(Values.View().data(), Inline);
		EXPECT_EQ(Values.View()[0].Id, 1);
		EXPECT_EQ(Values.View()[1].Id, 2);
		Values.View()[1].FailCopy = false;
		Values.Push(FValue(3));
		EXPECT_EQ(Values.View().size(), 3u);
	}
}
