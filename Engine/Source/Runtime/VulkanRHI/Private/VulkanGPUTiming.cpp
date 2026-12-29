#include "VulkanGPUTiming.h"
#include "Backend/RHICreation.h"

#include "RHICommandList.h"
#include "VulkanCommandBuffer.h"
#include "VulkanDevice.h"
#include "VulkanQueue.h"
#include "VulkanRHIPrivate.h"

namespace Durin::VulkanRHI
{
	FVulkanGPUTimingQuery::FVulkanGPUTimingQuery(
		FVulkanGPUTimingManager& InManager, uint32 InPageIndex,
		uint32 InIntervalIndex, uint32 InGeneration)
		: Manager(InManager), PageIndex(InPageIndex),
		  IntervalIndex(InIntervalIndex), Generation(InGeneration)
	{
	}

	FVulkanGPUTimingQuery::~FVulkanGPUTimingQuery()
	{
		Manager.ReleaseSlot(PageIndex, IntervalIndex, Generation);
	}

	FVulkanGPUTimingManager::FVulkanGPUTimingManager(FVulkanDevice& InDevice)
		: Device(InDevice)
	{
		NanosecondsPerTick = Device.GetGpuProperties().limits.timestampPeriod;
	}

	FVulkanGPUTimingManager::~FVulkanGPUTimingManager()
	{
		for (const FPage& Page : Pages)
		{
			check(Page.Used.none());
			Device.GetHandle().destroyQueryPool(Page.Handle);
		}
	}

	auto FVulkanGPUTimingManager::AddPage() -> void
	{
		vk::QueryPoolCreateInfo Info;
		Info.setQueryType(vk::QueryType::eTimestamp)
			.setQueryCount(IntervalsPerPage * 2);
		FPage Page;

			Page.Handle = Device.GetHandle().createQueryPool(Info);
			Device.NameObjectf(Page.Handle, "Durin.TimestampQueryPool.{}", Pages.size());
			Pages.push_back(std::move(Page));
	}

	auto FVulkanGPUTimingManager::CreateQuery() noexcept -> TRefCountPtr<FVulkanGPUTimingQuery>
	{
		std::lock_guard Lock(Mutex);
		CheckRHIExecutionThread();
		for (;;)
		{
			for (uint32 PageIndex = 0; PageIndex < Pages.size(); ++PageIndex)
			{
				FPage& Page = Pages[PageIndex];
				for (uint32 Interval = 0; Interval < IntervalsPerPage; ++Interval)
				{
					if (Page.Used.test(Interval)) continue;
					Page.Used.set(Interval);
					const uint32 Generation = ++Page.Generations[Interval];
					return new FVulkanGPUTimingQuery(
						*this, PageIndex, Interval, Generation
					);
				}
			}
			AddPage();
		}
	}

	auto FVulkanGPUTimingManager::Begin(FVulkanQueue& Queue, FVulkanCommandBuffer& CommandBuffer,
		FVulkanGPUTimingQuery& Query) -> void
	{
		std::lock_guard Lock(Mutex);
		Query.TimestampValidBits = Device.GetQueueFamilyProperties(Queue.GetFamilyIndex()).timestampValidBits;
		require(Query.TimestampValidBits > 0 && Query.TimestampValidBits <= 64 && !Query.bNeedsResult);
		Query.RecordingQueue = Queue.GetId();
		FPage& Page = Pages[Query.PageIndex];
		const uint32 First = Query.IntervalIndex * 2;
		CommandBuffer.GetHandle().resetQueryPool(Page.Handle, First, 2);
		CommandBuffer.GetHandle().writeTimestamp(
			vk::PipelineStageFlagBits::eTopOfPipe, Page.Handle, First);
	}

	auto FVulkanGPUTimingManager::End(FVulkanQueue& Queue, FVulkanCommandBuffer& CommandBuffer,
		FVulkanGPUTimingQuery& Query) -> void
	{
		std::lock_guard Lock(Mutex);
		require(Query.RecordingQueue == Queue.GetId());
		FPage& Page = Pages[Query.PageIndex];
		CommandBuffer.GetHandle().writeTimestamp(
			vk::PipelineStageFlagBits::eBottomOfPipe, Page.Handle,
			Query.IntervalIndex * 2 + 1);
		require(Query.CommitRecording());
		Query.bNeedsResult = true;
	}

	auto FVulkanGPUTimingManager::ResolveCompleted(std::vector<TRefCountPtr<FVulkanGPUTimingQuery>>& Queries) -> bool
	{
		std::lock_guard Lock(Mutex);
		// Consume each generation once, even if a later result needs another poll.
		while (!Queries.empty())
		{
			const auto& Query = Queries.back();
			require(Query->bNeedsResult);
			const FPage& Page = Pages[Query->PageIndex];
			std::array<uint64, 2> Values{};
			const VkResult Result = vkGetQueryPoolResults(
				static_cast<VkDevice>(Device.GetHandle()),
				static_cast<VkQueryPool>(Page.Handle), Query->IntervalIndex * 2, 2,
				sizeof(Values), Values.data(), sizeof(uint64), VK_QUERY_RESULT_64_BIT);
			if (Result == VK_NOT_READY) return false;
			Query->bNeedsResult = false;
			if (Result != VK_SUCCESS)
			{
				Query->SetInvalid();
				Queries.pop_back();
				continue;
			}
			Query->SetReady(Values, NanosecondsPerTick, Device.SupportsCalibratedTimestamps());
			Queries.pop_back();
		}
		return true;
	}

	auto FVulkanGPUTimingManager::Discard(std::span<const TRefCountPtr<FVulkanGPUTimingQuery>> Queries) -> void
	{
		std::lock_guard Lock(Mutex);
		for (const auto& Query : Queries)
		{
			if (!Query->bNeedsResult) continue;
			Query->bNeedsResult = false;
			Query->SetInvalid();
		}
	}

	auto FVulkanGPUTimingManager::ReleaseSlot(uint32 PageIndex,
		uint32 IntervalIndex, uint32 Generation) -> void
	{
		std::lock_guard Lock(Mutex);
		CheckRHIExecutionThread();
		check(PageIndex < Pages.size());
		FPage& Page = Pages[PageIndex];
		check(Page.Generations[IntervalIndex] == Generation);
		check(Page.Used.test(IntervalIndex));
		Page.Used.reset(IntervalIndex);
	}
}
