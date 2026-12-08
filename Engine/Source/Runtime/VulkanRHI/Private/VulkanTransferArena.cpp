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
		for (const auto& Queue : Device.GetQueueCapabilities().Queues)
			Device.FindQueue(Queue.Id)->GetCompletionTracker().WaitForAll();
		ReclaimCompleted();
		for (auto& Page : OversizePages)
		{
			DestroyPage(*Page);
		}
		OversizePages.clear();
		for (auto& Page : Pages)
		{
			DestroyPage(*Page);
		}
		Pages.clear();
	}

	auto FVulkanTransferArena::Acquire(uint64 Size, uint64 Alignment,
		const FRHIGPUSyncPointRef& SyncPoint) -> FVulkanTransferAcquireResult
	{
		CheckRHIExecutionThread();
		check(Size > 0 && Size <= std::numeric_limits<uint32>::max()
			&& Alignment > 0);
		auto* Queue = Device.FindQueue(FRHIGPUSyncPointBackend::GetPoint(SyncPoint).Queue);
		require(Queue && Queue->GetCompletionTracker().Owns(SyncPoint));
		require(SyncPoint.GetState() == ERHIGPUSubmissionState::Pending
			|| SyncPoint.GetState() == ERHIGPUSubmissionState::Submitted
			|| SyncPoint.GetState() == ERHIGPUSubmissionState::Complete);
		ReclaimCompleted();
		if (Config.AllocationClass == EVulkanAllocationClassCandidate::DynamicUpload)
		{
			for (const auto& Page : OversizePages)
				if (auto Range = TryAllocateFromPage(*Page, Size, Alignment, SyncPoint))
					return {.Range = std::move(Range)};
		}
		const auto Pressure = [&]() -> FVulkanTransferAcquireResult {
			GVulkanMemoryBaselineTracker.RecordArenaOverflow(Config.AllocationClass);
			const auto* Oldest = Config.AllocationClass == EVulkanAllocationClassCandidate::DynamicUpload
				? GetOldestRetiredRange(Size, FRHIGPUSyncPointBackend::GetPoint(SyncPoint).Queue)
				: GetOldestRetiredRange();
			if (!Oldest) return {};
			return {.WaitSyncPoint = Oldest->SyncPoint, .WaitOwner = Oldest->AllocationOwner};
		};
		if (Size > Config.PageSize)
		{
			if (Config.MaxCapacity && Size > Config.MaxCapacity - GetCapacity()) return Pressure();
			return {.Range = AllocateDedicatedRange(Size, Alignment, SyncPoint)};
		}

		for (const auto& Page : Pages)
		{
			if (auto Range = TryAllocateFromPage(*Page, Size, Alignment, SyncPoint))
			{
				return {.Range = std::move(Range)};
			}
		}
		if (Pages.size() >= Config.MaxPageCount && Config.AllocationClass != EVulkanAllocationClassCandidate::DynamicUpload)
			std::erase_if(Pages, [&](const auto& Page) {
				if (Page->Queue == FRHIGPUSyncPointBackend::GetPoint(SyncPoint).Queue || !Page->RetiredRanges.empty()
					|| Page->FreeRanges.size() != 1 || Page->FreeRanges[0].Size != Page->Size) return false;
				DestroyPage(*Page);
				return true;
			});
		if (Pages.size() < Config.MaxPageCount
			&& (!Config.MaxCapacity || Config.PageSize <= Config.MaxCapacity - GetCapacity()))
		{
			try
			{
				FPage* Page = CreatePage(Config.PageSize, false, FRHIGPUSyncPointBackend::GetPoint(SyncPoint).Queue);
				auto Range = TryAllocateFromPage(*Page, Size, Alignment, SyncPoint);
				check(Range);
				return {.Range = std::move(Range)};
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
		if (Result.Range) return std::move(Result.Range);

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
		CheckRHIExecutionThread();
		Device.PollQueues();
		for (auto& Page : Pages)
		{
			std::erase_if(Page->RetiredRanges,
				[this, &Page](const FRetiredRange& Range) {
					if (!Range.AllocationOwner.expired())
					{
						return false;
					}
					InsertFreeRange(*Page, {Range.Offset, Range.Size});
					GVulkanMemoryBaselineTracker.RecordArenaRangeReclaimed(
						Config.AllocationClass, Range.Size);
					return true;
				});
		}
		std::erase_if(OversizePages,
			[this](const std::unique_ptr<FPage>& Page) {
				if (Config.AllocationClass == EVulkanAllocationClassCandidate::DynamicUpload)
				{
					std::erase_if(Page->RetiredRanges, [&](const FRetiredRange& Range) {
						if (!Range.AllocationOwner.expired()) return false;
						InsertFreeRange(*Page, {Range.Offset, Range.Size});
						GVulkanMemoryBaselineTracker.RecordArenaRangeReclaimed(Config.AllocationClass, Range.Size);
						return true;
					});
					return false;
				}
				if (Page->RetiredRanges.empty()
					|| !Page->RetiredRanges.front().AllocationOwner.expired())
				{
					return false;
				}
				GVulkanMemoryBaselineTracker.RecordArenaRangeReclaimed(
					Config.AllocationClass, Page->RetiredRanges.front().Size);
				DestroyPage(*Page);
				return true;
			});
	}

	auto FVulkanTransferArena::GetPageCount() const -> uint32
	{
		return static_cast<uint32>(Pages.size());
	}

	auto FVulkanTransferArena::MarkUsed(const std::shared_ptr<void>& Owner,
		const FRHIGPUSyncPointRef& SyncPoint) -> void
	{
		CheckRHIExecutionThread();
		const auto Update = [&](auto& Pool) {
			for (auto& Page : Pool)
				for (auto& Range : Page->RetiredRanges)
					if (Range.AllocationOwner.lock() == Owner)
					{
						require(Page->Queue == FRHIGPUSyncPointBackend::GetPoint(SyncPoint).Queue);
						Range.SyncPoint = SyncPoint;
						return true;
					}
			return false;
		};
		require(Update(Pages) || Update(OversizePages));
	}

	auto FVulkanTransferArena::GetCapacity() const -> uint64
	{
		uint64 Bytes = 0;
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
		if (bOversize)
		{
			OversizePages.push_back(std::move(Page));
			if (Config.AllocationClass == EVulkanAllocationClassCandidate::DynamicUpload)
				GVulkanMemoryBaselineTracker.RecordArenaPageAllocated(Config.AllocationClass, Size);
		}
		else
		{
			Pages.push_back(std::move(Page));
			GVulkanMemoryBaselineTracker.RecordArenaPageAllocated(
				Config.AllocationClass, Size);
		}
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

	auto FVulkanTransferArena::GetOldestRetiredRange(uint64 RequiredSize, FRHIQueueId Queue) const
		-> const FRetiredRange*
	{
		const FRetiredRange* Oldest = nullptr;
		uint64 Order = UINT64_MAX;
		auto Consider = [&Oldest, &Order, RequiredSize, Queue](const FPage& Page) {
			if (RequiredSize && (Page.Size < RequiredSize || Page.Queue != Queue)) return;
			for (const FRetiredRange& Range : Page.RetiredRanges)
			{
				if (Range.RetirementOrder < Order)
				{
					Oldest = &Range;
					Order = Range.RetirementOrder;
				}
			}
		};
		for (const auto& Page : Pages) Consider(*Page);
		if (Config.AllocationClass == EVulkanAllocationClassCandidate::DynamicUpload)
			for (const auto& Page : OversizePages) Consider(*Page);
		return Oldest;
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
		Page.RetiredRanges.push_back({Range.Offset, Range.Size, Range.SyncPoint,
			Range.AllocationOwner, NextRetirementOrder++});
		Range.Owner = nullptr;
		Range.Page = nullptr;
		Range.Buffer = nullptr;
		Range.AllocationOwner.reset();
	}

	auto FVulkanTransferArena::InsertFreeRange(FPage& Page, FFreeRange Range)
		-> void
	{
		Page.FreeRanges.push_back(Range);
		std::ranges::sort(Page.FreeRanges, {}, &FFreeRange::Offset);
		std::vector<FFreeRange> Coalesced;
		for (const FFreeRange& Candidate : Page.FreeRanges)
		{
			if (!Coalesced.empty()
				&& Coalesced.back().Offset + Coalesced.back().Size
					== Candidate.Offset)
			{
				Coalesced.back().Size += Candidate.Size;
			}
			else
			{
				Coalesced.push_back(Candidate);
			}
		}
		Page.FreeRanges = std::move(Coalesced);
	}

	auto FVulkanTransferArena::DestroyPage(FPage& Page) -> void
	{
		if (!Page.bOversize || Config.AllocationClass == EVulkanAllocationClassCandidate::DynamicUpload)
		{
			GVulkanMemoryBaselineTracker.RecordArenaPageFreed(
				Config.AllocationClass, Page.Size);
		}
		Page.Buffer = nullptr;
	}
}
