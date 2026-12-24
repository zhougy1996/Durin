#include "Containers/PagedSparseArray.h"
#include <gtest/gtest.h>

namespace Durin
{
	namespace
	{
		struct alignas(64) FValue
		{
			int& Live;
			explicit FValue(int& Counter, bool Fail = false) : Live(Counter)
			{
				if (Fail) throw std::runtime_error("construction failed");
				++Live;
			}
			FValue(const FValue&) = delete;
			~FValue() { --Live; }
		};

		struct FCountingResource final : std::pmr::memory_resource
		{
			size_t Calls = 0;
			size_t PageCalls = 0;
			size_t Bytes = 0;
			bool RejectPages = false;

			auto do_allocate(size_t Size, size_t Alignment) -> void* override
			{
				if (RejectPages && Alignment == alignof(FValue)) throw std::bad_alloc();
				auto* Result = std::pmr::new_delete_resource()->allocate(Size, Alignment);
				++Calls;
				if (Alignment == alignof(FValue)) ++PageCalls;
				Bytes += Size;
				return Result;
			}
			auto do_deallocate(void* Pointer, size_t Size, size_t Alignment) -> void override
			{
				Bytes -= Size;
				std::pmr::new_delete_resource()->deallocate(Pointer, Size, Alignment);
			}
			auto do_is_equal(const std::pmr::memory_resource& Other) const noexcept -> bool override
			{
				return this == &Other;
			}
		};
	}

	TEST(FPagedSparseArrayTests, GrowthAndReusePreserveLiveAddressesAndReleasePages)
	{
		FCountingResource Memory;
		int Live = 0;
		{
			TPagedSparseArray<FValue> Values(&Memory);
			const auto Initial = Memory.Bytes;
			const auto Start = Memory.Calls;
			EXPECT_EQ(Values.capacity(), 0u);
			Memory.RejectPages = true;
			EXPECT_THROW(Values.Emplace(Live), std::bad_alloc);
			EXPECT_EQ(Values.capacity(), 0u);
			Memory.RejectPages = false;
			const auto First = Values.Emplace(Live);
			const auto* Address = Values.Find(First);
			ASSERT_NE(Address, nullptr);
			EXPECT_EQ(reinterpret_cast<std::uintptr_t>(Address) % alignof(FValue), 0u);
			EXPECT_EQ(Values.capacity(), 8u);
			EXPECT_EQ(Values.Find(1), nullptr);
			EXPECT_FALSE(Values.Erase(8));
			for (int Index = 1; Index < 256; ++Index) EXPECT_EQ(Values.Emplace(Live), Index);
			EXPECT_EQ(Values.capacity(), 256u);
			EXPECT_EQ(std::as_const(Values).Find(First), Address);
			const auto Calls = Memory.Calls;
			// 32 pages plus geometric directory growth.
			EXPECT_EQ(Memory.PageCalls, 32u);
			EXPECT_LT(Calls - Start, 2u * Memory.PageCalls);
			for (int Index = 1; Index < 256; Index += 2) EXPECT_TRUE(Values.Erase(Index));
			EXPECT_EQ(Live, 128);
			for (int Index = 0; Index < 128; ++Index) Values.Emplace(Live);
			EXPECT_EQ(Memory.Calls, Calls);
			EXPECT_EQ(Values.Find(First), Address);
			EXPECT_EQ(Live, 256);
			Values.Reset();
			EXPECT_EQ(Live, 0);
			EXPECT_EQ(Values.size(), 0u);
			EXPECT_EQ(Values.capacity(), 0u);
			EXPECT_EQ(Memory.Bytes, Initial);
			EXPECT_EQ(Values.Emplace(Live), 0);
		}
		EXPECT_EQ(Live, 0);
		EXPECT_EQ(Memory.Bytes, 0u);
	}

	TEST(FPagedSparseArrayTests, FailedConstructionPreservesHolesAndLiveValues)
	{
		int Live = 0;
		TPagedSparseArray<FValue, 2> Values;
		EXPECT_THROW(Values.Emplace(Live, true), std::runtime_error);
		EXPECT_EQ(Values.size(), 0u);
		const auto First = Values.Emplace(Live);
		const auto Second = Values.Emplace(Live);
		const auto Third = Values.Emplace(Live);
		const auto* Address = Values.Find(Third);
		EXPECT_TRUE(Values.Erase(First));
		EXPECT_TRUE(Values.Erase(Second));
		EXPECT_FALSE(Values.Erase(Second));
		EXPECT_THROW(Values.Emplace(Live, true), std::runtime_error);
		EXPECT_EQ(Values.Find(Second), nullptr);
		EXPECT_EQ(Values.size(), 1u);
		EXPECT_EQ(Live, 1);
		Values.Emplace(Live);
		Values.Emplace(Live);
		EXPECT_NE(Values.Find(First), nullptr);
		EXPECT_NE(Values.Find(Second), nullptr);
		EXPECT_EQ(Values.Find(Third), Address);
	}

	TEST(FPagedSparseArrayTests, ExhaustionStillAllowsHoleReuse)
	{
		TPagedSparseArray<int, 3, std::int8_t> Values;
		EXPECT_FALSE(Values.Erase(-1));
		EXPECT_EQ(Values.Find(127), nullptr);
		for (int Index = 0; Index <= 127; ++Index) EXPECT_EQ(Values.Emplace(Index), Index);
		EXPECT_THROW(Values.Emplace(128), std::length_error);
		EXPECT_TRUE(Values.Erase(42));
		EXPECT_EQ(Values.Emplace(900), 42);
		ASSERT_NE(Values.Find(42), nullptr);
		EXPECT_EQ(*Values.Find(42), 900);
		EXPECT_EQ(Values.size(), 128u);
	}
}
