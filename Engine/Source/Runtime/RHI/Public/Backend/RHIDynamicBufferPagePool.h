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
			return FPage::Acquire(*Placement, Request.Size);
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
			struct FSpan { uint32 Offset, Size; };
		public:
			FPage(std::shared_ptr<void> InOwner, std::byte* InData, uint32 Size)
				: Owner(std::move(InOwner)), Data(InData), Free{{0, Size}} {}

			struct FPlacement { FPage& Page; size_t Index; FSpan Span; };
			auto FindFreeSpan(uint32 PaddedSize, uint32 Alignment) -> std::optional<FPlacement>
			{
				for (size_t Index = 0; Index < Free.size(); ++Index)
				{
					const auto Span = Free[Index];
					const uint64 Start = AlignUp(Span.Offset, Alignment);
					if (Start + PaddedSize <= uint64(Span.Offset) + Span.Size)
						return FPlacement{*this, Index, {static_cast<uint32>(Start), PaddedSize}};
				}
				return {};
			}

			static auto Acquire(const FPlacement& Placement, uint32 Size) -> std::shared_ptr<FRHIDynamicBufferWriteRange>
			{
				const auto& [Page, Index, Span] = Placement;
				auto Range = std::make_shared<FRHIDynamicBufferWriteRange>(Page.Owner, Page.Data, Span.Offset, Size);
				// Publish allocation ownership before modifying the free list.
				Page.Allocations.push_back({Span.Size, Range});
				Page.ConsumeFreeSpan(Index, Span);
				return Range;
			}

			auto Reclaim() -> void
			{
				const auto Reclaimed = std::erase_if(Allocations, [this](const FAllocation& Allocation) {
					if (!FRHIDynamicBufferWriteRange::IsReusable(Allocation.Range)) return false;
					Free.push_back({Allocation.Range->GetOffset(), Allocation.PaddedSize});
					return true;
				});
				if (Reclaimed) CoalesceFreeSpans();
			}
		private:
			struct FAllocation { uint32 PaddedSize; std::shared_ptr<FRHIDynamicBufferWriteRange> Range; };

			auto ConsumeFreeSpan(size_t Index, FSpan Consumed) -> void
			{
				const auto Span = Free[Index];
				const uint32 End = Consumed.Offset + Consumed.Size;
				const uint32 SpanEnd = Span.Offset + Span.Size;
				// Preserve first-fit order: untouched spans, then the prefix and suffix.
				Free.erase(Free.begin() + Index);
				if (Consumed.Offset > Span.Offset) Free.push_back({Span.Offset, Consumed.Offset - Span.Offset});
				if (End < SpanEnd) Free.push_back({End, SpanEnd - End});
			}

			auto CoalesceFreeSpans() -> void
			{
				if (Free.size() < 2) return;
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
