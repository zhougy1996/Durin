#pragma once

#include "CoreMinimal.h"

#include "RHI.h"

#include "VulkanPlatform.h"

#include <bitset>

#include "RHIResources.h"

namespace Durin::VulkanRHI
{
	class FVulkanCommandBuffer;
	class FVulkanDevice;
	class FVulkanQueue;
	class FVulkanGPUTimingManager;

	class FVulkanGPUTimingQuery final : public FRHIGPUTimingQuery
	{
	public:
		~FVulkanGPUTimingQuery() override;

	private:
		FVulkanGPUTimingQuery(FVulkanGPUTimingManager& InManager,
			uint32 InPageIndex, uint32 InIntervalIndex, uint32 InGeneration);

		FVulkanGPUTimingManager& Manager;
		uint32 PageIndex = 0;
		uint32 IntervalIndex = 0;
		uint32 Generation = 0;
		FRHIQueueId RecordingQueue;
		uint32 TimestampValidBits = 0;
		bool bNeedsResult = false;
		auto SetReady(const std::array<uint64, 2>& Ticks, double Period, bool bSharedClock) -> void
		{
			PublishTimestamps(RecordingQueue, Ticks[0], Ticks[1], TimestampValidBits, Period, bSharedClock);
		}
		auto SetInvalid() -> void { PublishInvalid(); }

		friend class FVulkanGPUTimingManager;
	};

	class FVulkanGPUTimingManager
	{
	public:
		explicit FVulkanGPUTimingManager(FVulkanDevice& InDevice);
		~FVulkanGPUTimingManager();

		auto CreateQuery() noexcept -> TRefCountPtr<FVulkanGPUTimingQuery>;
		auto Begin(FVulkanQueue& Queue, FVulkanCommandBuffer& CommandBuffer,
			FVulkanGPUTimingQuery& Query) -> void;
		auto End(FVulkanQueue& Queue, FVulkanCommandBuffer& CommandBuffer,
			FVulkanGPUTimingQuery& Query) -> void;
		auto ResolveCompleted(std::vector<TRefCountPtr<FVulkanGPUTimingQuery>>& Queries) -> bool;
		auto Discard(std::span<const TRefCountPtr<FVulkanGPUTimingQuery>> Queries) -> void;

	private:
		static constexpr uint32 IntervalsPerPage = 64;
		struct FPage
		{
			vk::QueryPool Handle;
			std::bitset<IntervalsPerPage> Used;
			std::array<uint32, IntervalsPerPage> Generations{};
		};

		auto AddPage() -> void;
		auto ReleaseSlot(uint32 PageIndex, uint32 IntervalIndex,
			uint32 Generation) -> void;

		FVulkanDevice& Device;
		std::mutex Mutex;
		std::vector<FPage> Pages;
		double NanosecondsPerTick = 0.0;

		friend class FVulkanGPUTimingQuery;
	};
}
