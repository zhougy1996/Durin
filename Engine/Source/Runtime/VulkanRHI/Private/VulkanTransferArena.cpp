#include "VulkanTransferArena.h"
#include "Backend/RHICompletionBackend.h"

#include "VulkanBuffer.h"
#include "VulkanDevice.h"
#include "VulkanQueue.h"
#include "VulkanRHIPrivate.h"

namespace Durin::VulkanRHI
{
	namespace
	{
		auto AlignUp(uint64 Value, uint64 Alignment) -> uint64
		{
			check(Alignment > 0);
			const uint64 Remainder = Value % Alignment;
			if (Remainder == 0)
			{
				return Value;
			}
			const uint64 Padding = Alignment - Remainder;
			check(Value <= std::numeric_limits<uint64>::max() - Padding);
			return Value + Padding;
		}
	}

	FVulkanTransferRange::FVulkanTransferRange(
		FVulkanTransferRange&& Other) noexcept
	{
		*this = std::move(Other);
	}

	auto FVulkanTransferRange::operator=(
		FVulkanTransferRange&& Other) noexcept -> FVulkanTransferRange&
	{
		if (this == &Other)
		{
			return *this;
		}
		if (Owner)
		{
			Owner->Cancel(*this);
		}
		Owner = std::exchange(Other.Owner, nullptr);
		Page = std::exchange(Other.Page, nullptr);
		Buffer = std::exchange(Other.Buffer, nullptr);
		Offset = std::exchange(Other.Offset, 0);
		Size = std::exchange(Other.Size, 0);
		SyncPoint = std::exchange(Other.SyncPoint, {});
		AllocationOwner = std::move(Other.AllocationOwner);
		bOversize = std::exchange(Other.bOversize, false);
		return *this;
	}

	FVulkanTransferRange::~FVulkanTransferRange()
	{
		if (Owner)
		{
			Owner->Cancel(*this);
		}
	}

	auto FVulkanTransferRange::GetMappedPointer() const -> std::byte*
	{
		check(Buffer);
		return static_cast<std::byte*>(Buffer->GetMappedPointer()) + Offset;
	}

	auto FVulkanTransferRange::Flush() const -> void
	{
		check(Buffer && Offset <= std::numeric_limits<uint32>::max()
			&& Size <= std::numeric_limits<uint32>::max());
		Buffer->FlushMappedMemory(static_cast<uint32>(Offset),
			static_cast<uint32>(Size));
	}

	auto FVulkanTransferRange::Invalidate() const -> void
	{
		check(Buffer && Offset <= std::numeric_limits<uint32>::max()
			&& Size <= std::numeric_limits<uint32>::max());
		Buffer->InvalidateMappedMemory(static_cast<uint32>(Offset),
			static_cast<uint32>(Size));
	}

	auto FVulkanTransferRange::Retire() -> void
	{
		check(Owner);
		Owner->Retire(*this);
	}

	FVulkanTransferArena::FVulkanTransferArena(FVulkanDevice& InDevice,
		FVulkanTransferArenaConfig InConfig)
		: Device(InDevice)
		, Config(InConfig)
	{
		check(!Config.MaxCachedUploadBytes || (!Config.MaxCapacity
			&& Config.AllocationClass == EVulkanAllocationClassCandidate::TransferUpload));
		check(Config.PageSize > 0 && Config.MaxPageCount > 0
			&& Config.PageSize <= std::numeric_limits<uint32>::max());
		check(Config.AllocationClass
			== EVulkanAllocationClassCandidate::TransferUpload
			|| Config.AllocationClass == EVulkanAllocationClassCandidate::DynamicUpload
			|| Config.AllocationClass
				== EVulkanAllocationClassCandidate::TransferReadback);
	}

	FVulkanTransferArena::~FVulkanTransferArena()
	{
		CheckRHIExecutionThread();
		for (auto* Queue : Device.GetPhysicalQueues()) Queue->WaitForAll();
		ReclaimCompleted();
		for (auto& Page : OversizePages)
		{
			DestroyPage(*Page);
		}
		OversizePages.clear();
		for (auto& Page : CachedUploads) DestroyPage(*Page);
		for (auto& Page : Pages)
		{
			DestroyPage(*Page);
		}
		Pages.clear();
	}

	auto FVulkanTransferArena::Acquire(uint64 Size, uint64 Alignment,
		const FRHIGPUSyncPointRef& SyncPoint) -> FVulkanTransferRange
	{
		CheckRHIExecutionThread();
		check(Size > 0 && Size <= std::numeric_limits<uint32>::max()
			&& Alignment > 0);
		auto* Queue = Device.FindQueue(FRHIGPUSyncPointBackend::GetPoint(SyncPoint).Queue);
		require(Queue && Queue->Owns(SyncPoint));
		require(SyncPoint.GetState() == ERHIGPUSubmissionState::Pending
			|| SyncPoint.GetState() == ERHIGPUSubmissionState::Submitted
			|| SyncPoint.GetState() == ERHIGPUSubmissionState::Complete);
		const auto TryReuse = [&]() -> FVulkanTransferRange {
			if (Size <= Config.PageSize)
			{
				for (const auto& Page : Pages)
					if (auto Range = TryAllocateFromPage(*Page, Size, Alignment, SyncPoint))
						return Range;
			}
			else
			{
				for (auto It = CachedUploads.begin(); It != CachedUploads.end(); ++It)
				{
					if ((*It)->Size != Size || (*It)->Queue != FRHIGPUSyncPointBackend::GetPoint(SyncPoint).Queue)
						continue;
					OversizePages.push_back(std::move(*It));
					CachedUploads.erase(It);
					CachedUploadBytes -= Size;
					return TryAllocateFromPage(*OversizePages.back(), Size, Alignment, SyncPoint);
				}
			}
			return {};
		};
		// Avoid polling all queues for every small write in an upload burst.
		if (Config.AllocationClass == EVulkanAllocationClassCandidate::TransferUpload)
		{
			if (auto Range = TryReuse()) return Range;
		}
		ReclaimRanges();
		if (Config.AllocationClass == EVulkanAllocationClassCandidate::DynamicUpload)
		{
			for (const auto& Page : OversizePages)
				if (auto Range = TryAllocateFromPage(*Page, Size, Alignment, SyncPoint))
					return Range;
		}
		const auto Pressure = [&]() -> FVulkanTransferRange {
			GVulkanMemoryBaselineTracker.RecordArenaOverflow(Config.AllocationClass);
			return {};
		};
		if (auto Range = TryReuse()) return Range;
		if (Size > Config.PageSize)
		{
			if (Config.MaxCapacity && Size > Config.MaxCapacity - GetCapacity()) return Pressure();
			return AllocateDedicatedRange(Size, Alignment, SyncPoint);
		}

		if (Pages.size() >= Config.MaxPageCount && Config.AllocationClass != EVulkanAllocationClassCandidate::DynamicUpload)
			std::erase_if(Pages, [&](const auto& Page) {
				if (Page->Queue == FRHIGPUSyncPointBackend::GetPoint(SyncPoint).Queue || !Page->IsFree()) return false;
				DestroyPage(*Page);
				return true;
			});
		const bool Burst = Pages.size() >= Config.MaxPageCount;
		if ((!Burst || Config.AllocationClass == EVulkanAllocationClassCandidate::TransferUpload)
			&& (!Config.MaxCapacity || Config.PageSize <= Config.MaxCapacity - GetCapacity()))
		{
			try
			{
				if (Burst) GVulkanMemoryBaselineTracker.RecordArenaOverflow(Config.AllocationClass);
				FPage* Page = CreatePage(Config.PageSize, false, FRHIGPUSyncPointBackend::GetPoint(SyncPoint).Queue);
				auto Range = TryAllocateFromPage(*Page, Size, Alignment, SyncPoint);
				check(Range);
				return Range;
			}
			catch (const vk::SystemError& Error)
			{
				TerminateVulkanFailure(static_cast<vk::Result>(Error.code().value()), "Vulkan native allocation");
			}
		}

		return Pressure();
	}

	auto FVulkanTransferArena::AcquireSynchronousReadback(uint64 Size, uint64 Alignment,
		const FRHIGPUSyncPointRef& SyncPoint) -> FVulkanTransferRange
	{
		check(Config.AllocationClass == EVulkanAllocationClassCandidate::TransferReadback);
		auto Result = Acquire(Size, Alignment, SyncPoint);
		if (Result) return Result;

		// A synchronous caller can have only one copy outstanding on the replay lane.
		// Give it a private page rather than waiting for another request to release a range.
		return AllocateDedicatedRange(Size, Alignment, SyncPoint);
	}

	auto FVulkanTransferArena::AllocateDedicatedRange(uint64 Size, uint64 Alignment,
		const FRHIGPUSyncPointRef& SyncPoint) -> FVulkanTransferRange
	{
		try
		{
			FPage* Page = CreatePage(Size, true, FRHIGPUSyncPointBackend::GetPoint(SyncPoint).Queue);
			auto Range = TryAllocateFromPage(*Page, Size, Alignment, SyncPoint);
			check(Range);
			return Range;
		}
		catch (const vk::SystemError& Error)
		{
			TerminateVulkanFailure(static_cast<vk::Result>(Error.code().value()), "Vulkan native allocation");
		}
	}

	auto FVulkanTransferArena::ReclaimCompleted() -> void
	{
		++FrameNumber;
		ReclaimRanges();
		// Trim at collection boundaries, leaving free pages available for reuse during a burst.
		for (size_t I = Pages.size(); I && Pages.size() > Config.MaxPageCount;)
		{
			auto& Page = Pages[--I];
			if (!Page->IsFree()) continue;
			DestroyPage(*Page);
			Page.swap(Pages.back());
			Pages.pop_back();
		}
	}

	auto FVulkanTransferArena::ReclaimRanges() -> void
	{
		CheckRHIExecutionThread();
		Device.PollQueues();
		const auto Reclaim = [&](FPage& Page) {
			std::erase_if(Page.RetiredRanges, [&](const FRetiredRange& Range) {
				if (!Range.AllocationOwner.expired()) return false;
				InsertFreeRange(Page, {Range.Offset, Range.Size});
				GVulkanMemoryBaselineTracker.RecordArenaRangeReclaimed(Config.AllocationClass, Range.Size);
				return true;
			});
		};
		for (auto& Page : Pages) Reclaim(*Page);
		for (auto& Page : OversizePages)
		{
			Reclaim(*Page);
			if (Config.AllocationClass == EVulkanAllocationClassCandidate::DynamicUpload || !Page->IsFree())
				continue;
			if (Page->Size <= Config.MaxCachedUploadBytes)
			{
				Page->FreeFrame = FrameNumber;
				CachedUploadBytes += Page->Size;
				CachedUploads.push_back(std::move(Page));
			}
			else
			{
				DestroyPage(*Page);
				Page.reset();
			}
		}
		std::erase(OversizePages, nullptr);
		TrimCachedUploads();
	}

	auto FVulkanTransferArena::TrimCachedUploads() -> void
	{
		constexpr uint64 KeepFrames = 2;
		auto FirstKept = CachedUploads.begin();
		while (FirstKept != CachedUploads.end())
		{
			auto& Page = **FirstKept;
			if (CachedUploadBytes <= Config.MaxCachedUploadBytes && FrameNumber - Page.FreeFrame <= KeepFrames)
				break;
			CachedUploadBytes -= Page.Size;
			DestroyPage(Page);
			++FirstKept;
		}
		CachedUploads.erase(CachedUploads.begin(), FirstKept);
	}

	auto FVulkanTransferArena::GetPageCount() const -> uint32
	{
		return static_cast<uint32>(Pages.size());
	}

	auto FVulkanTransferArena::GetCapacity() const -> uint64
	{
		uint64 Bytes = CachedUploadBytes;
		for (const auto& Page : Pages) Bytes += Page->Size;
		for (const auto& Page : OversizePages) Bytes += Page->Size;
		return Bytes;
	}

	auto FVulkanTransferArena::CreatePage(uint64 Size, bool bOversize, FRHIQueueId Queue) -> FPage*
	{
		check(Size <= std::numeric_limits<uint32>::max());
		EBufferUsageFlags Usage = EBufferUsageFlags::Dynamic;
		if (Config.AllocationClass == EVulkanAllocationClassCandidate::DynamicUpload)
		{
			Usage |= Config.BindingUsage;
		}
		else if (Config.AllocationClass
			== EVulkanAllocationClassCandidate::TransferUpload)
		{
			Usage |= EBufferUsageFlags::SourceCopy;
		}
		else
		{
			Usage |= EBufferUsageFlags::DestinationCopy
				| EBufferUsageFlags::KeepCPUAccessible;
		}
		auto Page = std::make_unique<FPage>();
		Page->Queue = Queue;
		Page->Size = Size;
		Page->bOversize = bOversize;
		Page->Buffer = new FVulkanBuffer(Device, FRHIBufferCreateDesc::Create(
			Config.DebugName, static_cast<uint32>(Size), 0, Usage));
		Page->FreeRanges.push_back({0, Size});
		FPage* Result = Page.get();
		(bOversize ? OversizePages : Pages).push_back(std::move(Page));
		if (!bOversize || Config.AllocationClass != EVulkanAllocationClassCandidate::TransferReadback)
			GVulkanMemoryBaselineTracker.RecordArenaPageAllocated(Config.AllocationClass, Size);
		return Result;
	}

	auto FVulkanTransferArena::TryAllocateFromPage(FPage& Page, uint64 Size,
		uint64 Alignment, const FRHIGPUSyncPointRef& SyncPoint) -> FVulkanTransferRange
	{
		if (Page.Queue != FRHIGPUSyncPointBackend::GetPoint(SyncPoint).Queue) return {};
		for (auto It = Page.FreeRanges.begin(); It != Page.FreeRanges.end(); ++It)
		{
			const uint64 AlignedOffset = AlignUp(It->Offset, Alignment);
			if (AlignedOffset < It->Offset || AlignedOffset - It->Offset > It->Size
				|| Size > It->Size - (AlignedOffset - It->Offset))
			{
				continue;
			}
			const FFreeRange Original = *It;
			// Allocate the lease before removing the free interval.
			auto AllocationOwner = std::make_shared<uint8>(0);
			It = Page.FreeRanges.erase(It);
			if (AlignedOffset > Original.Offset)
			{
				It = Page.FreeRanges.insert(It,
					{Original.Offset, AlignedOffset - Original.Offset});
				++It;
			}
			const uint64 AllocatedEnd = AlignedOffset + Size;
			const uint64 OriginalEnd = Original.Offset + Original.Size;
			if (AllocatedEnd < OriginalEnd)
			{
				Page.FreeRanges.insert(It,
					{AllocatedEnd, OriginalEnd - AllocatedEnd});
			}
			const bool bReuse = Page.bHasServedAllocation;
			Page.bHasServedAllocation = true;
			GVulkanMemoryBaselineTracker.RecordArenaRangeAllocated(
				Config.AllocationClass, Size, bReuse, Page.bOversize);
			FVulkanTransferRange Result;
			Result.Owner = this;
			Result.Page = &Page;
			Result.Buffer = Page.Buffer.GetReference();
			Result.Offset = AlignedOffset;
			Result.Size = Size;
			Result.SyncPoint = SyncPoint;
			Result.AllocationOwner = std::move(AllocationOwner);
			Result.bOversize = Page.bOversize;
			return Result;
		}
		return {};
	}

	auto FVulkanTransferArena::Cancel(FVulkanTransferRange& Range) -> void
	{
		check(Range.Owner == this && Range.Page);
		if (Range.AllocationOwner.use_count() > 1)
		{
			Retire(Range);
			return;
		}
		auto& Page = *static_cast<FPage*>(Range.Page);
		GVulkanMemoryBaselineTracker.RecordArenaRangeReclaimed(
			Config.AllocationClass, Range.Size);
		if (Range.bOversize && Config.AllocationClass != EVulkanAllocationClassCandidate::DynamicUpload)
		{
			const FPage* PageAddress = &Page;
			std::erase_if(OversizePages,
				[this, PageAddress](const std::unique_ptr<FPage>& Candidate) {
					if (Candidate.get() != PageAddress) return false;
					DestroyPage(*Candidate);
					return true;
				});
		}
		else
		{
			InsertFreeRange(Page, {Range.Offset, Range.Size});
		}
		Range.Owner = nullptr;
		Range.Page = nullptr;
		Range.Buffer = nullptr;
		Range.AllocationOwner.reset();
	}

	auto FVulkanTransferArena::Retire(FVulkanTransferRange& Range) -> void
	{
		check(Range.Owner == this && Range.Page);
		auto& Page = *static_cast<FPage*>(Range.Page);
		Page.RetiredRanges.push_back({Range.Offset, Range.Size, Range.AllocationOwner});
		Range.Owner = nullptr;
		Range.Page = nullptr;
		Range.Buffer = nullptr;
		Range.AllocationOwner.reset();
	}

	auto FVulkanTransferArena::InsertFreeRange(FPage& Page, FFreeRange Range)
		-> void
	{
		auto& Free = Page.FreeRanges;
		auto Next = std::ranges::lower_bound(Free, Range.Offset, {}, &FFreeRange::Offset);
		const uint64 End = Range.Offset + Range.Size;
		check(End <= Page.Size && (Next == Free.end() || End <= Next->Offset));
		if (Next != Free.begin())
		{
			auto& Previous = *(Next - 1);
			check(Previous.Offset + Previous.Size <= Range.Offset);
			if (Previous.Offset + Previous.Size == Range.Offset)
			{
				Previous.Size += Range.Size;
				if (Next != Free.end() && End == Next->Offset)
				{
					Previous.Size += Next->Size;
					Free.erase(Next);
				}
				return;
			}
		}
		if (Next != Free.end() && End == Next->Offset)
		{
			Next->Offset = Range.Offset;
			Next->Size += Range.Size;
			return;
		}
		Free.insert(Next, Range);
	}

	auto FVulkanTransferArena::DestroyPage(FPage& Page) -> void
	{
		if (!Page.bOversize || Config.AllocationClass != EVulkanAllocationClassCandidate::TransferReadback)
		{
			GVulkanMemoryBaselineTracker.RecordArenaPageFreed(
				Config.AllocationClass, Page.Size);
		}
		Page.Buffer = nullptr;
	}
}
