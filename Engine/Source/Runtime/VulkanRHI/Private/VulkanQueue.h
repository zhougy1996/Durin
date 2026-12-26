#pragma once

#include "CoreMinimal.h"
#include "VulkanRHIAPI.h"

#include "RHI.h"

#include "VulkanPlatform.h"

#include "RHICompletion.h"
#include "Backend/RHICompletionBackend.h"

namespace Durin::VulkanRHI
{
	class FVulkanDevice;
	class FVulkanCommandBufferPool;
	class FVulkanPayload;
	class FVulkanFence;
	class FVulkanInterruptThread;

	// One timeline and interrupt FIFO per physical queue, including aliased roles.
	class FVulkanQueue
	{
	public:
		VULKANRHI_API FVulkanQueue(FVulkanDevice* InDevice, uint32 InFamilyIndex, uint32 InQueueIndex, FRHIQueueId InId);
		VULKANRHI_API ~FVulkanQueue();

		auto AcquireCommandBufferPool(vk::CommandBufferLevel Level) -> FVulkanCommandBufferPool&;
		auto ReleaseCommandBufferPool(FVulkanCommandBufferPool& Pool) -> void;

		VULKANRHI_API auto GetHandle() const -> vk::Queue;

		VULKANRHI_API auto GetFamilyIndex() const -> uint32;

		auto GetIndex() const -> uint32 { return QueueIndex; }
		auto GetId() const -> FRHIQueueId { return Id; }
		auto GetDevice() const -> FVulkanDevice& { return *Device; }
		auto GetTimelineSemaphore() const -> vk::Semaphore { return TimelineSemaphore; }

		// Logical queue progress also covers fence fallback. Completion includes payload release.
		uint64 GetLastSubmittedTimelineSemaphoreValue() const { return LastSubmittedValue.load(); }
		uint64 GetCompletedTimelineSemaphoreValue() const { return Timeline.GetCompletedValue(); }
		VULKANRHI_API auto GetPendingSubmissionCount() const -> uint64;
		VULKANRHI_API auto CreateSyncPoint() -> FRHIGPUSyncPointRef;
		VULKANRHI_API auto GetLastAssignedSyncPoint() const -> FRHIGPUSyncPointRef;
		bool Owns(const FRHIGPUSyncPointRef& Signal) const { return Timeline.Owns(Signal); }
		bool HasFailed() const { return bFailed; }
		void CancelUnsubmitted(const FRHIGPUSyncPointRef& Signal);
		VULKANRHI_API auto WaitForSyncPoint(const FRHIGPUSyncPointRef& Signal, uint64 TimeoutNanoseconds)
			-> ERHIGPUWaitResult;
		VULKANRHI_API void WaitForSubmission();
		VULKANRHI_API void WaitForAll();

	private:
		friend class FVulkanDevice;
		friend class FVulkanPayload;
		friend class FVulkanSubmissionCoordinator;

		// Only the submission owner touches this FIFO. On rejection the RHI
		// owner takes over after the worker has stopped consuming requests.
		std::deque<std::unique_ptr<FVulkanPayload>> PendingSubmission;
		size_t NextWait = 0;
		size_t ReportedDepth = 0;
		void CollectReady(std::vector<std::unique_ptr<FVulkanPayload>>& Batch);
		auto SubmitPayloads(std::span<std::unique_ptr<FVulkanPayload>> Payloads) -> bool;
		void ReportDepth(size_t Depth, bool Abandon = false);

		friend class FVulkanInterruptThread;
		friend bool TestVulkanInterruptFailure();
		bool NeedsSubmitFence(const FVulkanPayload& Payload) const;
		// Only the retirement consumer may borrow the head fence, until its next poll.
		struct FPendingWait
		{
			uint64 Token = 0;
			FVulkanFence* Fence = nullptr;
		};
		auto ProcessInterruptQueue() -> FPendingWait;
		bool WaitForPublication(uint64 Token, uint64 Timeout);
		bool WaitNative(FPendingWait Next, uint64 Timeout);
		VULKANRHI_API void FailSubmission(bool bDeviceLost = false);
		void ReleaseAfterDeviceStopped();

		auto FreePools(vk::CommandBufferLevel Level) -> FVulkanCommandBufferPool*&
		{
			return Level == vk::CommandBufferLevel::ePrimary ? FreePrimary : FreeSecondary;
		}

		vk::Queue Queue;

		uint32 FamilyIndex;
		uint32 QueueIndex;

		FVulkanDevice* Device;
		const FRHIQueueId Id;
		vk::Semaphore TimelineSemaphore;
		FRHIGPUQueueTimeline Timeline;
		FRHIGPUSyncPointRef LastEnqueued;
		FRHIGPUSyncPointRef LastAssignedSyncPoint;
		mutable std::mutex SubmissionMutex;
		std::mutex PublicationMutex;

		// One reusable node per native submit. Only the producer grows Storage.
		// Count publishes links and detects the idle transition in one operation.
		struct FPayloadQueue
		{
			struct FNode
			{
				FVulkanPayload* First = nullptr;
				FNode* Next = nullptr;
			};

			void Reserve();
			bool Enqueue(std::span<std::unique_ptr<FVulkanPayload>> Payloads);
			FVulkanPayload* Peek() const;
			FVulkanPayload* Pop();

			std::deque<FNode> Storage{1};
			FNode* Head = &Storage.front();
			FNode* Free = Head;
			std::atomic<FNode*> Tail{Head};
			std::atomic<uint64> Count{0};
		} PendingInterrupt;
		std::atomic<uint64> LastSubmittedValue{0};
		std::atomic<bool> bFailed{false};
		std::condition_variable Published;

		std::mutex CommandPoolMutex;
		FVulkanCommandBufferPool* FreePrimary = nullptr;
		FVulkanCommandBufferPool* FreeSecondary = nullptr;
		std::vector<std::unique_ptr<FVulkanCommandBufferPool>> CommandPools;
	};
}
