#pragma once

#include "CoreMinimal.h"
#include "Backend/RHIDynamicBufferWrite.h"

namespace Durin
{
	// Shared mapped pages with atom-aligned slices. Native allocation is supplied
	// externally; acquisition only observes published GPU metadata and never waits.
	class FRHIDynamicBufferPagePool final
	{
		static auto AlignUp(uint32 Value, uint32 Alignment) -> uint64
		{
			require(Alignment);
			return (uint64(Value) + Alignment - 1) / Alignment * Alignment;
		}
	public:
		struct FRequest
		{
			FRequest(uint32 InSize, uint32 InAlignment)
				: Size(InSize), Alignment(InAlignment), PaddedSize(GetPaddedSize(InSize, InAlignment)) {}
			const uint32 Size, Alignment, PaddedSize;
		private:
			static auto GetPaddedSize(uint32 Size, uint32 Alignment) -> uint32
			{
				require(Size);
				const uint64 Padded = AlignUp(Size, Alignment);
				return Padded <= UINT32_MAX ? static_cast<uint32>(Padded) : 0;
			}
		};
		FRHIDynamicBufferPagePool(uint32 InMaxPages, uint64 InMaxBytes)
			: MaxPages(InMaxPages), MaxBytes(InMaxBytes) {}
		auto AddPage(std::shared_ptr<void> Owner, void* Data, uint32 Size) -> bool
		{
			require(Owner && Data && Size);
			std::lock_guard Lock(Mutex);
			if (!Size || Size > MaxPageSizeLocked()) return false;
			Pages.emplace_back(std::move(Owner), static_cast<std::byte*>(Data), Size);
			ReservedBytes += Size;
			return true;
		}
		// Returns zero if the minimum cannot fit. AddPage rechecks the limit after native allocation.
		auto SelectPageSize(uint64 MinimumSize, uint32 PreferredSize) -> uint32
		{
			std::lock_guard Lock(Mutex);
			const uint32 Limit = MaxPageSizeLocked();
			if (!MinimumSize || MinimumSize > Limit) return 0;
			if (PreferredSize >= MinimumSize && PreferredSize <= Limit) return PreferredSize;
			return static_cast<uint32>(MinimumSize);
		}
		auto IsEmpty() -> bool { std::lock_guard Lock(Mutex); return Pages.empty(); }
		auto TryAcquire(FRequest Request) -> std::shared_ptr<FRHIDynamicBufferWriteRange>
		{
			if (!Request.PaddedSize) return {};
			std::lock_guard Lock(Mutex);
			const auto Placement = ReclaimAndFindFreeSpanLocked(Request.PaddedSize, Request.Alignment);
			if (!Placement) return {};
			return Placement->Page->Acquire(Placement->Index, Placement->Start, Request);
		}
		// Reclaims completed slices but neither reserves a range nor changes the
		// remaining free spans. Used to decide whether native growth is necessary.
		auto CanAcquireAligned(uint32 PaddedSize, uint32 Alignment) -> bool
		{
			require(PaddedSize && Alignment && PaddedSize % Alignment == 0);
			std::lock_guard Lock(Mutex);
			return ReclaimAndFindFreeSpanLocked(PaddedSize, Alignment).has_value();
		}
	private:
		auto MaxPageSizeLocked() const -> uint32
		{
			if (Pages.size() >= MaxPages) return 0;
			return static_cast<uint32>(std::min<uint64>(MaxBytes - ReservedBytes, UINT32_MAX));
		}
		class FPage
		{
		public:
			FPage(std::shared_ptr<void> InOwner, std::byte* InData, uint32 Size)
				: Owner(std::move(InOwner)), Data(InData), Free{{0, Size}} {}

			struct FPlacement { FPage* Page; size_t Index; uint32 Start; };
			auto FindFreeSpan(uint32 PaddedSize, uint32 Alignment) -> std::optional<FPlacement>
			{
				for (size_t Index = 0; Index < Free.size(); ++Index)
				{
					const auto Span = Free[Index];
					const uint64 Start = AlignUp(Span.Offset, Alignment);
					if (Start + PaddedSize <= uint64(Span.Offset) + Span.Size)
						return FPlacement{this, Index, static_cast<uint32>(Start)};
				}
				return {};
			}

			auto Acquire(size_t Index, uint32 Start, FRequest Request) -> std::shared_ptr<FRHIDynamicBufferWriteRange>
			{
				auto Range = std::make_shared<FRHIDynamicBufferWriteRange>(Owner, Data + Start);
				Range->Offset = Start;
				Range->Size = Request.Size;
				// Publish allocation ownership before modifying the free list.
				Allocations.push_back({Start, Request.PaddedSize, Range});
				const auto Span = Free[Index];
				const uint32 End = Start + Request.PaddedSize;
				const uint32 SpanEnd = Span.Offset + Span.Size;
				// Preserve first-fit order: untouched spans, then the prefix and suffix.
				Free.erase(Free.begin() + Index);
				if (Start > Span.Offset) Free.push_back({Span.Offset, Start - Span.Offset});
				if (End < SpanEnd) Free.push_back({End, SpanEnd - End});
				return Range;
			}

			auto Reclaim() -> void
			{
				const auto Reclaimed = std::erase_if(Allocations, [this](const FAllocation& Allocation) {
					if (Allocation.Range.use_count() != 1) return false;
					bool bReusable;
					{
						std::lock_guard RangeLock(Allocation.Range->Mutex);
						bReusable = Allocation.Range.use_count() == 1 && Allocation.Range->Uses.IsRetirementEligible();
					}
					if (!bReusable) return false;
					Free.push_back({Allocation.Offset, Allocation.Size});
					return true;
				});
				if (!Reclaimed) return;
				std::ranges::sort(Free, {}, &FSpan::Offset);
				size_t Count = 0;
				for (const auto Span : Free)
				{
					if (Count && uint64(Free[Count - 1].Offset) + Free[Count - 1].Size == Span.Offset)
						Free[Count - 1].Size += Span.Size;
					else Free[Count++] = Span;
				}
				Free.resize(Count);
			}
		private:
			struct FSpan { uint32 Offset, Size; };
			struct FAllocation { uint32 Offset, Size; std::shared_ptr<FRHIDynamicBufferWriteRange> Range; };
			std::shared_ptr<void> Owner;
			std::byte* Data;
			std::vector<FSpan> Free;
			std::vector<FAllocation> Allocations;
		};

		// The placement is valid only while the caller holds Mutex.
		auto ReclaimAndFindFreeSpanLocked(uint32 PaddedSize, uint32 Alignment) -> std::optional<FPage::FPlacement>
		{
			for (auto& Page : Pages) Page.Reclaim();
			for (auto& Page : Pages)
				if (auto Placement = Page.FindFreeSpan(PaddedSize, Alignment)) return Placement;
			return {};
		}
		std::mutex Mutex;
		uint32 MaxPages;
		uint64 MaxBytes, ReservedBytes = 0;
		std::vector<FPage> Pages;
	};
}
