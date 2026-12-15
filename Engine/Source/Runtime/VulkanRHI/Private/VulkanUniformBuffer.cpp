#include "VulkanUniformBuffer.h"
#include "VulkanUniformBufferPool.h"
#include "VulkanDevice.h"
#include "VulkanDiagnostics.h"
#include "VulkanDynamicRHI.h"
#include "RHIThread.h"

namespace Durin::VulkanRHI
{
	auto FVulkanDynamicRHI::RHICreateUniformBuffer(const FRHIUniformBufferLayout& Layout,
		ERHIBufferLifetimeUsage Usage, FByteView Data, std::span<FRHIResource* const> References)
		-> TRefCountPtr<FRHIUniformBuffer>
	{
		return new FVulkanUniformBuffer(*Device, Layout, Usage, Data, References);
	}

	FVulkanUniformAllocation::~FVulkanUniformAllocation()
	{
		if (Size) GVulkanMemoryBaselineTracker.RecordArenaRangeReclaimed(
			EVulkanAllocationClassCandidate::DynamicUpload, Size);
	}

	FVulkanUniformBuffer::FVulkanUniformBuffer(FVulkanDevice& InDevice, const FRHIUniformBufferLayout& Layout,
		ERHIBufferLifetimeUsage Usage, FByteView Data, std::span<FRHIResource* const> References)
		: FRHIUniformBuffer(Layout, Usage, References), Device(InDevice)
	{
		Allocate(Data, References);
	}

	auto FVulkanUniformBuffer::UpdateContents(FByteView Data, std::span<FRHIResource* const> References) -> void
	{
		CheckRHIExecutionThread();
		Allocate(Data, References);
	}

	auto FVulkanUniformBuffer::Allocate(FByteView Data, std::span<FRHIResource* const> References) -> void
	{
		require(Data.size() == GetSize());
		auto Next = std::make_shared<FVulkanUniformAllocation>();
		auto& Pool = Device.GetUniformBufferPool();
		Next->Reservation = Pool.Reserve(Data.size());
		Next->Buffer = Pool.Upload(*Next->Reservation, Data);
		Next->Offset = Next->Reservation->Slot.Offset;
		for (auto* Reference : References) Next->References.emplace_back(Reference);
		Next->Size = Next->Reservation->Slot.Size;
		GVulkanMemoryBaselineTracker.RecordArenaRangeAllocated(
			EVulkanAllocationClassCandidate::DynamicUpload, Next->Size, false, false);
		Allocation = std::move(Next);
	}
}
