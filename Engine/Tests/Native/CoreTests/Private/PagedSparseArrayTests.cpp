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
			size_t Bytes = 0;
			std::optional<size_t> RemainingAllocations;

			auto do_allocate(size_t Size, size_t Alignment) -> void* override
			{
				if (RemainingAllocations)
				{
					if (*RemainingAllocations == 0) throw std::bad_alloc();
					--*RemainingAllocations;
				}
				auto* Result = std::pmr::new_delete_resource()->allocate(Size, Alignment);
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

	TEST(FPagedSparseArrayTests, GrowthAndReusePreserveLiveAddresses)
	{
		int Live = 0;
		TPagedSparseArray<FValue> Values;
		const auto First = Values.Emplace(Live);
		const auto* Address = Values.Find(First);
		ASSERT_NE(Address, nullptr);
		EXPECT_EQ(reinterpret_cast<std::uintptr_t>(Address) % alignof(FValue), 0u);
		EXPECT_EQ(Values.Find(First + 1), nullptr);
		EXPECT_FALSE(Values.Erase(First + 1));

		std::vector<int> Removed;
		for (int Index = 1; Index < 256; ++Index)
		{
			const auto Added = Values.Emplace(Live);
			if (Index % 2) Removed.push_back(Added);
		}
		EXPECT_EQ(std::as_const(Values).Find(First), Address);
		for (auto Index : Removed) EXPECT_TRUE(Values.Erase(Index));
		EXPECT_EQ(Live, 128);
		for (size_t Index = 0; Index < Removed.size(); ++Index) Values.Emplace(Live);
		for (auto Index : Removed) EXPECT_NE(Values.Find(Index), nullptr);
		EXPECT_EQ(Values.Find(First), Address);
		EXPECT_EQ(Live, 256);
		Values.Reset();
		EXPECT_EQ(Live, 0);
		EXPECT_EQ(Values.size(), 0u);
		EXPECT_EQ(Values.Find(First), nullptr);
		EXPECT_EQ(Values.Emplace(Live), 0);
	}

	TEST(FPagedSparseArrayTests, AllocationFailurePreservesLiveValuesAndAllowsRetry)
	{
		// Fail each allocation in turn until the entire batch succeeds.
		for (size_t Budget = 0; ; ++Budget)
		{
			FCountingResource Memory;
			int Live = 0;
			bool Completed = false;
			{
				TPagedSparseArray<FValue> Values(&Memory);
				Memory.RemainingAllocations = Budget;
				int Inserted = 0;
				try
				{
					for (; Inserted < 32; ++Inserted) Values.Emplace(Live);
					Completed = true;
				}
				catch (const std::bad_alloc&)
				{
					Memory.RemainingAllocations.reset();
					ASSERT_EQ(Values.size(), static_cast<size_t>(Inserted));
					EXPECT_EQ(Live, Inserted);
					for (int Index = 0; Index < Inserted; ++Index) EXPECT_NE(Values.Find(Index), nullptr);
					EXPECT_EQ(Values.Find(Inserted), nullptr);
					EXPECT_EQ(Values.Emplace(Live), Inserted);
					EXPECT_EQ(Live, Inserted + 1);
				}
			}
			EXPECT_EQ(Live, 0);
			EXPECT_EQ(Memory.Bytes, 0u);
			if (Completed) break;
		}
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
