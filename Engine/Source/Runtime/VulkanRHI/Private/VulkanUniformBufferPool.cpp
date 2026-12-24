#include "VulkanUniformBufferPool.h"

#include "RHIBufferUploadData.h"
#include "VulkanDevice.h"
#include "VulkanDiagnostics.h"
#include "VulkanDynamicRHI.h"
#include "VulkanRHIPrivate.h"

namespace Durin::VulkanRHI
{
	FVulkanUniformBufferAdmission::FReservation::~FReservation()
	{
		if (Owner && Slot.Size) Owner->Release(Slot);
	}

	auto FVulkanUniformBufferAdmission::FPage::TryReserve(uint64 Bytes) -> std::optional<uint64>
	{
		for (auto It = Free.begin(); It != Free.end(); ++It)
		{
			if (It->End - It->Begin < Bytes) continue;
			const auto Offset = It->Begin;
			It->Begin += Bytes;
			if (It->Begin == It->End) Free.erase(It);
			return Offset;
		}
		return {};
	}

	auto FVulkanUniformBufferAdmission::FPage::Release(FRange Range) -> void
	{
		auto Next = std::ranges::lower_bound(Free, Range.Begin, {}, &FRange::Begin);
		check(Next == Free.end() || Range.End <= Next->Begin);
		if (Next != Free.begin())
		{
			auto& Previous = *std::prev(Next);
			check(Previous.End <= Range.Begin);
			if (Previous.End == Range.Begin)
			{
				Previous.End = Range.End;
				if (Next != Free.end() && Previous.End == Next->Begin)
				{
					Previous.End = Next->End;
					Free.erase(Next);
				}
				return;
			}
		}
		if (Next != Free.end() && Range.End == Next->Begin) Next->Begin = Range.Begin;
		else Free.insert(Next, Range);
	}

	auto FVulkanUniformBufferAdmission::Release(const FSlot& Slot) -> void
	{
		std::lock_guard Lock(Mutex);
		Pages[Slot.Page].Release({Slot.Offset, Slot.Offset + Slot.Size});
		FRHIBufferUploadAccounting::RecordBackingAdmission(Slot.Size, 0, false);
	}

	FVulkanUniformBufferAdmission::~FVulkanUniformBufferAdmission()
	{
		FRHIBufferUploadAccounting::RecordBackingAdmission(0, Capacity, false);
	}

	auto FVulkanUniformBufferAdmission::Reserve(uint64 Size) -> std::shared_ptr<FReservation>
	{
		require(Size != 0 && Size <= UINT32_MAX - (Alignment - 1));
		Size = (Size + Alignment - 1) / Alignment * Alignment;
		auto Result = std::make_shared<FReservation>();
		Result->Owner = shared_from_this();
		std::lock_guard Lock(Mutex);
		for (uint32 Index = 0; Index < Pages.size(); ++Index)
		{
			auto& Page = Pages[Index];
			const auto Offset = Page.TryReserve(Size);
			if (!Offset) continue;
			Result->Slot = {Index, Page.Size, *Offset, Size};
			FRHIBufferUploadAccounting::RecordBackingAdmission(Size, 0, true);
			return Result;
		}
		const uint64 PageSize = std::max<uint64>(4ull * 1024 * 1024, Size);
		FPage Page{PageSize};
		if (Size < PageSize) Page.Free.push_back({Size, PageSize});
		Pages.push_back(std::move(Page));
		Capacity += PageSize;
		Result->Slot = {static_cast<uint32>(Pages.size() - 1), PageSize, 0, Size};
		FRHIBufferUploadAccounting::RecordBackingAdmission(Size, PageSize, true);
		return Result;
	}


	FVulkanUniformBufferPool::FVulkanUniformBufferPool(FVulkanDevice& InDevice)
		: Device(InDevice)
	{
		const auto& Limits = Device.GetGpuProperties().limits;
		Admission = std::make_shared<FVulkanUniformBufferAdmission>(std::max<uint64>({16, Limits.nonCoherentAtomSize,
			Limits.minUniformBufferOffsetAlignment}));
	}

	FVulkanUniformBufferPool::~FVulkanUniformBufferPool()
	{
		CheckRHIExecutionThread();
		for (const auto& [Index, Buffer] : Buffers)
			if (Buffer) GVulkanMemoryBaselineTracker.RecordArenaPageFreed(EVulkanAllocationClassCandidate::DynamicUpload, Buffer->GetSize());
	}

	auto FVulkanUniformBufferPool::Upload(const FVulkanUniformBufferAdmission::FReservation& Reservation,
		FByteView Data) -> TRefCountPtr<FVulkanBuffer>
	{
		const auto& Slot = Reservation.Slot;
		require(Reservation.Owner == Admission && !Data.empty() && Data.size() <= Slot.Size);
		// Serialize page creation and mapped flushes on the same VMA allocation.
		// Published slots remain immutable and readers never take this lock.
		std::lock_guard Lock(PageMutex);
		auto& Buffer = Buffers[Slot.Page];
		if (!Buffer)
		{
			const auto Usage = EBufferUsageFlags::Dynamic | EBufferUsageFlags::UniformBuffer;
			Buffer = new FVulkanBuffer(Device, FRHIBufferCreateDesc::Create("UniformBindingPage",
				static_cast<uint32>(Slot.PageSize), 0, Usage), true);
			GVulkanMemoryBaselineTracker.RecordArenaPageAllocated(EVulkanAllocationClassCandidate::DynamicUpload, Slot.PageSize);
		}
		auto* Mapped = static_cast<std::byte*>(Buffer->GetMappedPointer());
		require(Mapped && Slot.Offset <= Buffer->GetSize() && Slot.Size <= Buffer->GetSize() - Slot.Offset);
		std::memcpy(Mapped + Slot.Offset, Data.data(), Data.size());
		Buffer->FlushMappedMemory(static_cast<uint32>(Slot.Offset), static_cast<uint32>(Data.size()));
		return Buffer;
	}

}
