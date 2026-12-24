#pragma once

#include "CoreMinimal.h"
#include "VulkanRHIAPI.h"

#include "RHI.h"

#include "VulkanPlatform.h"

#include <bitset>

#include "RHIResources.h"

namespace Durin::VulkanRHI
{
	class FVulkanCommandBuffer;
	class FVulkanDevice;
	class FVulkanDynamicRHI;
	class FVulkanQueue;
	class FVulkanGPUTimingManager;

	VULKANRHI_API auto ConvertVulkanTimestampDuration(
		uint64 Begin, uint64 End, uint32 ValidBits, double NanosecondsPerTick,
		bool& bOutOverflow) -> uint64;

	struct FVulkanGPUTimingStatistics
	{
		uint64 IntervalCapacity = 0;
		uint64 AllocatedPages = 0;
		uint64 LiveIntervals = 0;
		uint64 PendingIntervals = 0;
		uint64 ReadyIntervals = 0;
		uint64 IntervalHighWater = 0;
		uint64 ExhaustionCount = 0;
		uint64 AllocationFailureCount = 0;
		uint64 InvalidRecordingCount = 0;
		uint64 ReuseCount = 0;
		uint64 ResultPollCount = 0;
		uint64 ReadyResultCount = 0;
		uint64 ConversionOverflowCount = 0;
	};

	// Comparable only on the same logical device, within one common counter period.
	struct FVulkanDeviceInterval
	{
		FRHIQueueId Queue;
		uint64 Begin;
		uint64 End;
		uint32 ValidBits;
		double NanosecondsPerTick;
		uint64 EndSubmissionValue = 0;
	};

	class FVulkanGPUTimingQuery final : public FRHIGPUTimingQuery
	{
	public:
		~FVulkanGPUTimingQuery() override;
		VULKANRHI_API auto GetDeviceInterval() const -> std::optional<FVulkanDeviceInterval>;

	private:
		FVulkanGPUTimingQuery(FVulkanGPUTimingManager& InManager,
			uint32 InPageIndex, uint32 InIntervalIndex, uint32 InGeneration);

		FVulkanGPUTimingManager& Manager;
		uint32 PageIndex = 0;
		uint32 IntervalIndex = 0;
		uint32 Generation = 0;
		FRHIQueueId RecordingQueue;
		uint32 TimestampValidBits = 0;
		uint64 EndSubmissionValue = 0;
		std::array<uint64, 2> Ticks{};
		bool bNeedsResult = false;
		bool bSubmitted = false;
		bool bCountedReady = false;
		auto SetReady(uint64 DurationNanoseconds) -> void
		{
			PublishReady(DurationNanoseconds);
		}
		auto SetInvalid() -> void { PublishInvalid(); }

		friend class FVulkanGPUTimingManager;
	};

	class FVulkanGPUTimingManager
	{
	public:
		explicit FVulkanGPUTimingManager(FVulkanDevice& InDevice);
		~FVulkanGPUTimingManager();

		VULKANRHI_API auto CreateQuery() noexcept -> TRefCountPtr<FVulkanGPUTimingQuery>;
		auto Begin(FVulkanQueue& Queue, FVulkanCommandBuffer& CommandBuffer,
			FVulkanGPUTimingQuery& Query) -> void;
		auto End(FVulkanQueue& Queue, FVulkanCommandBuffer& CommandBuffer,
			FVulkanGPUTimingQuery& Query) -> void;
		auto MarkSubmitted(std::span<const TRefCountPtr<FVulkanGPUTimingQuery>> Queries, uint64 Value) -> void;
		auto ResolveCompleted(std::vector<TRefCountPtr<FVulkanGPUTimingQuery>>& Queries) -> bool;
		auto Discard(std::span<const TRefCountPtr<FVulkanGPUTimingQuery>> Queries) -> void;
		VULKANRHI_API auto Snapshot() const -> FVulkanGPUTimingStatistics;
		auto ResetStatistics() -> void;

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
			uint32 Generation, bool bWasReady) -> void;

		FVulkanDevice& Device;
		mutable std::mutex Mutex;
		std::vector<FPage> Pages;
		double NanosecondsPerTick = 0.0;
		FVulkanGPUTimingStatistics Statistics;

		friend class FVulkanGPUTimingQuery;
	};
}
