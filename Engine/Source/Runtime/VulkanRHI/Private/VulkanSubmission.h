#pragma once

#include "CoreMinimal.h"
#include "VulkanRHIAPI.h"

#include "RHI.h"
#include "RHIContext.h"

#include "VulkanPlatform.h"
#include "VulkanTransition.h"

#include "RHICompletion.h"

namespace Durin::VulkanRHI
{
	class FVulkanDevice;
	class FVulkanCommandBuffer;
	class FVulkanFence;
	class FVulkanQueue;
	class FVulkanSemaphore;
	class FVulkanCommandListContext;
	class FVulkanGPUTimingQuery;

	// Owns one queue submission's command buffers, waits, signals, and completion fence.
	class FVulkanPayload
	{
		friend class FVulkanQueue;
		friend class FVulkanCommandListContext;
		friend class FVulkanFrame;
		friend class FVulkanCompletionTracker;
		friend class FVulkanSubmissionCoordinator;

	public:
		VULKANRHI_API FVulkanPayload(FVulkanQueue& InQueue, FRHIGPUSyncPointRef InSyncPoint);
		VULKANRHI_API ~FVulkanPayload();
		FVulkanPayload(const FVulkanPayload&) = delete;
		auto operator=(const FVulkanPayload&) -> FVulkanPayload& = delete;
		auto GetSyncPoint() const -> const FRHIGPUSyncPointRef& { return SyncPoint; }
		VULKANRHI_API auto AttachSignal(const FRHIGPUSyncPointRef& Signal) -> bool;
		auto RetainAllocation(const std::shared_ptr<void>& Owner) -> void
		{
			require(Owner);
			AllocationOwners.insert(Owner);
		}
		auto AddCompletionWait(const FRHIGPUSyncPointRef& SyncPoint) -> void
		{
			// Preserve every success dependency until its authority/state is validated.
			if (!std::ranges::contains(CompletionWaits, SyncPoint))
				CompletionWaits.push_back(SyncPoint);
		}

	private:
		FVulkanQueue& Queue;
		FRHIGPUSyncPointRef SyncPoint;
		std::vector<FRHIGPUSyncPointRef> Signals;
		std::unordered_set<std::shared_ptr<void>> AllocationOwners;
		std::vector<TRefCountPtr<FVulkanGPUTimingQuery>> TimingQueries;
		std::vector<std::shared_ptr<void>> ReplayStorageOwners;
		std::vector<std::shared_ptr<void>> RetainedTransitions;
		std::vector<FRHIGPUSyncPointRef> CompletionWaits;

		std::vector<vk::PipelineStageFlags> WaitFlags; // Pipeline stages to wait on for each wait semaphore. Must match 1:1 with WaitSemaphores.
		std::vector<FVulkanSemaphore*> WaitSemaphores;

		std::vector<FVulkanCommandBuffer*> CommandBuffers;

		std::vector<FVulkanSemaphore*> SignalSemaphores;

	};

	struct FVulkanPlatformCommandBatch final : IRHIPlatformCommandBatch
	{
		explicit FVulkanPlatformCommandBatch(std::vector<std::unique_ptr<FVulkanPayload>>&& InPayloads)
			: Payloads(std::move(InPayloads)) {}
		FVulkanRecordedAccess RecordedAccess;
		uint32 Family = VK_QUEUE_FAMILY_IGNORED;
		void ReplayAccess();
		std::vector<std::unique_ptr<FVulkanPayload>> Payloads;
	};

	// Runs on the RHI thread and owns the native submission boundary.
	class FVulkanSubmissionCoordinator final : public IRHICommandSubmission
	{
	public:
		explicit FVulkanSubmissionCoordinator(FVulkanDevice& InDevice) : Device(InDevice) {}
		VULKANRHI_API auto EnqueueContext(FVulkanCommandListContext& Context) -> FRHIGPUSyncPointRef;
		auto Enqueue(std::unique_ptr<IRHIPlatformCommandBatch> Batch) -> void override;
		VULKANRHI_API auto DiscardPending() -> void;
		VULKANRHI_API auto Submit(std::unique_ptr<FVulkanPayload> Payload) -> FRHIGPUSyncPointRef;
		VULKANRHI_API auto SubmitBatch(std::vector<std::unique_ptr<FVulkanPayload>> Payloads) -> void;
		auto FinalizePendingContexts(FVulkanCommandListContext* CallingContext) -> std::unique_ptr<FVulkanPlatformCommandBatch>;
		auto Submit(std::unique_ptr<IRHIPlatformCommandBatch> Batch) -> void override;
		VULKANRHI_API auto SubmitPendingContexts(FVulkanCommandListContext* CallingContext = nullptr) -> void;
		VULKANRHI_API auto GetAllocationUses(const std::shared_ptr<void>& Owner) const -> FRHIRetirementPrerequisites;
		VULKANRHI_API auto WaitForAllocation(const std::weak_ptr<void>& Owner) -> void;
		// Only sealed work is eligible; failure leaves recordings and pending ownership intact.
		VULKANRHI_API auto TrySubmitPendingAllocation(const std::weak_ptr<void>& Owner, const FRHIGPUSyncPointRef& LatestUse) -> bool;
	private:
		auto Append(std::unique_ptr<FVulkanPayload> Payload) -> void;
		auto CollectPending(std::vector<std::unique_ptr<FVulkanPayload>> Payloads) -> std::unique_ptr<FVulkanPlatformCommandBatch>;
		auto BuildSubmissionOrder(const std::vector<FVulkanPayload*>& Payloads) -> std::vector<size_t>;
		auto SubmitNative(std::span<std::unique_ptr<FVulkanPayload>> Ordered) -> void;
		FVulkanDevice& Device;
		std::vector<std::unique_ptr<FVulkanPayload>> PendingPayloads;
	};

	// Bounds graphics frames in flight. Resource recycling is owned by submissions
	// and allocation leases, independently of this pacing prerequisite.
	class FVulkanFrame
	{
	public:
		explicit FVulkanFrame(FVulkanDevice& Device);
		~FVulkanFrame() = default;

		VULKANRHI_API auto Prepare() -> void;

		auto SetRetirementUses(FRHIRetirementPrerequisites Uses) -> void;

	private:
		FVulkanDevice& Device;
		FRHIRetirementPrerequisites RetirementUses;
	};
}
