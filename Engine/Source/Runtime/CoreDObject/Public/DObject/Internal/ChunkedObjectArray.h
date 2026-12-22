#pragma once

#include "CoreMinimal.h"
#include "DObject/ObjectMacros.h"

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

		static constexpr auto FlagBits(EObjectInternalFlags Flags) -> uint64
		{
			return static_cast<uint64>(static_cast<uint32>(Flags)) << 32;
		}

	public:
		uint32 ObjectSerialNumber = 1;
		uint32 DenseIndex = 0;
		// Back-pointers for swap removal, not stable object IDs.
		uint32 ClassIndex = std::numeric_limits<uint32>::max();
		uint32 OuterIndex = std::numeric_limits<uint32>::max();
		size_t OriginalAllocationAlignment = 0;

		auto GetFlags() const -> EObjectInternalFlags
		{
			return static_cast<EObjectInternalFlags>(FlagsAndRefCount.load(std::memory_order_relaxed) >> 32);
		}

		auto SetFlags(EObjectInternalFlags Flags) -> void
		{
			FlagsAndRefCount.fetch_or(FlagBits(Flags), std::memory_order_relaxed);
		}

		// GC samples the owner count at the instant the old mark is cleared.
		auto ClearFlags(EObjectInternalFlags Flags) -> uint32
		{
			return static_cast<uint32>(FlagsAndRefCount.fetch_and(~FlagBits(Flags), std::memory_order_acquire));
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
			const uint32 Previous = static_cast<uint32>(FlagsAndRefCount.fetch_sub(1, std::memory_order_release));
			require(Previous > 0);
		}

		auto ResetForDetach() -> void { FlagsAndRefCount.store(0, std::memory_order_relaxed); }
		auto RetireExitPins() -> void { FlagsAndRefCount.fetch_and(~RefCountMask, std::memory_order_relaxed); }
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
				Chunks[Index / NumElementsPerChunk] = std::make_unique<FDObjectItem[]>(NumElementsPerChunk);
			NumElements.store(Index + 1, std::memory_order_release);
			return Index;
		}

		auto operator[](uint32 Index) const -> const FDObjectItem&
		{
			check(Index < Num());
			return Chunks[Index / NumElementsPerChunk][Index % NumElementsPerChunk];
		}

		auto operator[](uint32 Index) -> FDObjectItem&
		{
			return const_cast<FDObjectItem&>(std::as_const(*this)[Index]);
		}

	private:
		static constexpr size_t MaxChunks = std::numeric_limits<uint32>::max() / NumElementsPerChunk + 1;
		std::array<std::unique_ptr<FDObjectItem[]>, MaxChunks> Chunks;
		std::atomic<uint32> NumElements{0};
	};
}
