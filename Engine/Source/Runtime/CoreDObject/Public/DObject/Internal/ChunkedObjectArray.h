#pragma once

#include "CoreMinimal.h"
#include "DObject/ObjectMacros.h"

#include <bitset>

namespace Durin
{
	class DObject;

	struct FDObjectItem
	{
		DObject* Object = nullptr;

	private:
		// One atomic snapshot: internal flags in the high word, native pins in the low word.
		static_assert(std::atomic<uint64>::is_always_lock_free);
		static constexpr uint64 RefCountMask = std::numeric_limits<uint32>::max();
		std::atomic<uint64> FlagsAndRefCount{0};
		static constexpr uint64 AlternateMark = uint64{1} << 63;

		static constexpr auto FlagBits(EObjectInternalFlags Flags) -> uint64
		{
			return static_cast<uint64>(static_cast<uint32>(Flags)) << 32;
		}

	public:
		uint32 ObjectSerialNumber = 1;
		// Unlike the public serial, suspended mark work must not follow a named overwrite.
		uint32 BindingVersion = 0;

		struct FRootState
		{
			bool Rooted;
			bool Pinned;
		};

		auto GetRootState() const -> FRootState
		{
			const uint64 State = FlagsAndRefCount.load(std::memory_order_acquire);
			return {(State & FlagBits(EObjectInternalFlags::RootSet)) != 0, (State & RefCountMask) != 0};
		}

		// Only expose the current mark as Reachable. A new or detached slot has neither mark.
		auto GetFlags(bool Alternate = false) const -> EObjectInternalFlags
		{
			uint64 State = FlagsAndRefCount.load(std::memory_order_relaxed);
			if (Alternate)
			{
				State &= ~FlagBits(EObjectInternalFlags::Reachable);
				if (State & AlternateMark) State |= FlagBits(EObjectInternalFlags::Reachable);
			}
			return static_cast<EObjectInternalFlags>((State & ~AlternateMark) >> 32);
		}

		auto SetFlags(EObjectInternalFlags Flags) -> EObjectInternalFlags
		{
			check(!EnumHasAnyFlags(Flags, EObjectInternalFlags::Reachable));
			const uint64 Bits = FlagBits(Flags);
			const uint64 Previous = FlagsAndRefCount.fetch_or(Bits, std::memory_order_relaxed);
			return static_cast<EObjectInternalFlags>((Bits & ~Previous) >> 32);
		}

		enum class EMarkPolicy { LiveOnly, IncludeGarbage };
		enum class EMarkResult { Garbage, Unchanged, Marked };

		auto TryMarkReachable(bool Alternate, EMarkPolicy Policy) -> EMarkResult
		{
			const uint64 Mark = FlagBits(EObjectInternalFlags::Reachable);
			const uint64 Set = Alternate ? AlternateMark : Mark;
			const uint64 Clear = Alternate ? Mark : AlternateMark;
			const uint64 Garbage = FlagBits(EObjectInternalFlags::Garbage | EObjectInternalFlags::Unreachable);
			uint64 Old = FlagsAndRefCount.load(std::memory_order_relaxed);
			for (;;)
			{
				// A pinned target can already be marked and still require edge elimination.
				if (Policy == EMarkPolicy::LiveOnly && (Old & Garbage)) return EMarkResult::Garbage;
				if (Old & Set) return EMarkResult::Unchanged;
				if (FlagsAndRefCount.compare_exchange_weak(Old, (Old & ~Clear) | Set, std::memory_order_relaxed))
					return EMarkResult::Marked;
			}
		}

		auto ClearFlags(EObjectInternalFlags Flags) -> void
		{
			uint64 Clear = FlagBits(Flags);
			if (EnumHasAnyFlags(Flags, EObjectInternalFlags::Reachable)) Clear |= AlternateMark;
			FlagsAndRefCount.fetch_and(~Clear, std::memory_order_relaxed);
		}

		auto GetRefCount() const -> uint32
		{
			return static_cast<uint32>(FlagsAndRefCount.load(std::memory_order_acquire));
		}

		auto AddRef() -> uint32
		{
			const uint32 Previous = static_cast<uint32>(FlagsAndRefCount.fetch_add(1, std::memory_order_relaxed));
			require(Previous != RefCountMask);
			return Previous + 1;
		}

		auto ReleaseRef() -> void
		{
			const uint64 Previous = FlagsAndRefCount.fetch_sub(1, std::memory_order_release);
			require((Previous & RefCountMask) > 0);
		}

		auto ResetForDetach() -> void
		{
			++BindingVersion;
			FlagsAndRefCount.store(0, std::memory_order_relaxed);
		}
		auto RetireExitPins() -> void { FlagsAndRefCount.fetch_and(~RefCountMask, std::memory_order_relaxed); }
	};

	// Registration, rename and detachment are game-thread operations. Neither
	// reachability nor a slot scan needs these reverse positions and name links.
	struct FDObjectIndexData
	{
		uint32 DenseIndex = 0;
		// Back-pointers for swap removal, not stable object IDs.
		uint32 ClassIndex = std::numeric_limits<uint32>::max();
		uint32 OuterIndex = std::numeric_limits<uint32>::max();
		// Links in the (Outer, Name) hash chain, valid only while registered.
		uint32 PreviousName = std::numeric_limits<uint32>::max();
		uint32 NextName = std::numeric_limits<uint32>::max();
		uint32 OriginalAllocationAlignment = 0;
	};

	// One writer appends. Directory entries are assigned once and never relocated.
	// Publishing the high-water mark makes initialized chunks visible to readers.
	class FChunkedFixedDObjectArray
	{
	public:
		static constexpr uint32 NumElementsPerChunk = 64 * 1024;

		auto Num() const -> uint32 { return NumElements.load(std::memory_order_acquire); }

		auto AddSingle() -> uint32
		{
			const uint32 Index = NumElements.load(std::memory_order_relaxed);
			require(Index != std::numeric_limits<uint32>::max());
			if (Index % NumElementsPerChunk == 0)
				Chunks[Index / NumElementsPerChunk] = std::make_unique<FChunk>();
			NumElements.store(Index + 1, std::memory_order_release);
			return Index;
		}

		auto operator[](uint32 Index) const -> const FDObjectItem&
		{
			return ChunkFor(Index).Items[Index % NumElementsPerChunk];
		}

		auto operator[](uint32 Index) -> FDObjectItem&
		{
			return ChunkFor(Index).Items[Index % NumElementsPerChunk];
		}

		auto IndexData(uint32 Index) const -> const FDObjectIndexData&
		{
			return ChunkFor(Index).Indexes[Index % NumElementsPerChunk];
		}

		auto IndexData(uint32 Index) -> FDObjectIndexData&
		{
			return ChunkFor(Index).Indexes[Index % NumElementsPerChunk];
		}

		auto RootCandidate(uint32 Index) -> std::bitset<NumElementsPerChunk>::reference
		{
			return ChunkFor(Index).RootCandidates[Index % NumElementsPerChunk];
		}

		// A gather window is wholly contained in one published chunk.
		auto ItemsInChunk(uint32 First, uint32 Count) const -> std::span<const FDObjectItem>
		{
			const uint32 Offset = First % NumElementsPerChunk;
			check(Count <= NumElementsPerChunk - Offset && uint64{First} + Count <= Num());
			return {ChunkFor(First).Items.data() + Offset, Count};
		}

	private:
		// One allocation and one publication point for both arrays and the root bitmap.
		struct FChunk
		{
			std::array<FDObjectItem, NumElementsPerChunk> Items;
			std::array<FDObjectIndexData, NumElementsPerChunk> Indexes;
			std::bitset<NumElementsPerChunk> RootCandidates;
		};

		auto ChunkFor(uint32 Index) const -> FChunk&
		{
			check(Index < Num());
			return *Chunks[Index / NumElementsPerChunk];
		}

		static constexpr size_t MaxChunks = std::numeric_limits<uint32>::max() / NumElementsPerChunk + 1;
		std::array<std::unique_ptr<FChunk>, MaxChunks> Chunks;
		std::atomic<uint32> NumElements{0};
	};
}
