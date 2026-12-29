#include "VulkanDynamicBufferPool.h"

#include "VulkanBuffer.h"
#include "VulkanDevice.h"
#include "VulkanRHIPrivate.h"

namespace Durin::VulkanRHI
{
	FVulkanDynamicBufferPool::FVulkanDynamicBufferPool(FVulkanDevice& InDevice)
		: Device(InDevice), WriteAlignment([&] {
			const auto& Limits = Device.GetGpuProperties().limits;
			const uint64 Alignment = std::max<uint64>({16, Limits.nonCoherentAtomSize,
				Limits.minStorageBufferOffsetAlignment, Limits.minTexelBufferOffsetAlignment});
			require(Alignment <= UINT32_MAX);
			return static_cast<uint32>(Alignment);
		}()), Pool(MaxPages, MaxBytes) {}
	auto FVulkanDynamicBufferPool::EnsureInitialPage() -> void
	{
		std::lock_guard Lock(GrowthMutex);
		if (Pool.IsEmpty()) EnsurePage(PageGranularity);
	}
	auto FVulkanDynamicBufferPool::ProcessGrowthRequest() -> void
	{
		std::lock_guard Lock(GrowthMutex);
		if (const uint32 Requested = RequestedGrowth.exchange(0, std::memory_order_relaxed))
		{
			// Frame pacing or releasing the previous active slice can have made space
			// available since the recording-thread miss. Probe before allocating a page.
			if (!Pool.CanAcquireAligned(Requested, WriteAlignment)) EnsurePage(Requested);
		}
	}
	auto FVulkanDynamicBufferPool::EnsurePage(uint32 Size) -> void
	{
		const uint64 MinimumCapacity = (uint64(Size) + PageGranularity - 1) / PageGranularity * PageGranularity;
		const uint32 Capacity = Pool.SelectPageSize(MinimumCapacity, NextPageSize);
		if (!Capacity) return;
		auto Desc = FRHIBufferCreateDesc::Create("VulkanDynamicBufferPage", Capacity, 0,
			EBufferUsageFlags::Dynamic | EBufferUsageFlags::VertexBuffer | EBufferUsageFlags::IndexBuffer
				| EBufferUsageFlags::ShaderResource | EBufferUsageFlags::FormattedBuffer
				| EBufferUsageFlags::SourceCopy | EBufferUsageFlags::DrawIndirect);
		vk::Result Result;
		auto Owner = std::make_shared<TRefCountPtr<FVulkanBuffer>>(new FVulkanBuffer(Device, Desc, false, &Result));
		if (Result != vk::Result::eSuccess)
		{
			TerminateVulkanFailure(Result, "Dynamic buffer page allocation");
		}
		void* Mapped = (*Owner)->GetMappedPointer();
		if (Mapped && Pool.AddPage(Owner, Mapped, Desc.Size))
		{
			NextPageSize = static_cast<uint32>(std::min<uint64>(uint64(Capacity) * 2, MaxBytes));
		}
	}
	auto FVulkanDynamicBufferPool::TryAcquire(uint32 Size) -> std::shared_ptr<FRHIDynamicBufferWriteRange>
	{
		const FRHIDynamicBufferPagePool::FRequest Request(Size, WriteAlignment);
		auto Range = Pool.TryAcquire(Request);
		if (!Range && Request.PaddedSize)
		{
			uint32 Current = RequestedGrowth.load(std::memory_order_relaxed);
			while (Current < Request.PaddedSize && !RequestedGrowth.compare_exchange_weak(Current,
				Request.PaddedSize, std::memory_order_relaxed)) {}
		}
		return Range;
	}
}
