#pragma once

#include "CoreMinimal.h"

#include "RHI.h"
#include "RHIContext.h"

#include "VulkanPlatform.h"
#include "VulkanTransition.h"

#include "RHICompletion.h"
#include "Tasks/Task.h"
#include "Templates/MoveOnlyFunction.h"

namespace Durin::VulkanRHI
{
	class FVulkanDevice;
	class FVulkanDescriptorPoolSetContainer;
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
		friend class FVulkanSubmissionCoordinator;

	public:
		FVulkanPayload(FVulkanQueue& InQueue, FRHIGPUSyncPointRef InSyncPoint);
		~FVulkanPayload();
		FVulkanPayload(const FVulkanPayload&) = delete;
		auto operator=(const FVulkanPayload&) -> FVulkanPayload& = delete;
		auto GetSyncPoint() const -> const FRHIGPUSyncPointRef& { return SyncPoint; }
		auto AddSyncPoint(const FRHIGPUSyncPointRef& Signal) -> bool;
		bool HasSyncPoint(const FRHIGPUSyncPointRef& Point) const
		{
			return SyncPoint == Point || std::ranges::contains(SyncPoints, Point);
		}
		auto RetainAllocation(const std::shared_ptr<void>& Owner) -> void
		{
			require(Owner);
			Owners.insert(Owner);
		}
		auto AddCompletionWait(const FRHIGPUSyncPointRef& SyncPoint) -> void
		{
			// Preserve every success dependency until its authority/state is validated.
			if (!std::ranges::contains(CompletionWaits, SyncPoint))
				CompletionWaits.push_back(SyncPoint);
		}

	private:
		// Intrusive FIFO storage makes handoff allocation-free after vkQueueSubmit.
		FVulkanPayload* NextInterrupt = nullptr;
		// Move this off the payload before releasing GPU owners. On rejection
		// or device teardown the event must also be closed exactly once.
		struct FCompletionEvent
		{
			Tasks::FTaskEvent Ready{"Vulkan.EndOfPipeSignal"};
			~FCompletionEvent() { Ready.Trigger(); }
		};
		std::unique_ptr<FCompletionEvent> CompletionEvent;
		FVulkanFence* Fence = nullptr;
		uint64 TimelineSemaphoreValue = 0;
		bool bRequiresSignal = false;
		bool bEndsSubmit = true;
		FVulkanQueue& Queue;
		FRHIGPUSyncPointRef SyncPoint;
		std::vector<FRHIGPUSyncPointRef> SyncPoints;
		std::vector<FVulkanDescriptorPoolSetContainer*> DescriptorPoolSetContainers;
		std::vector<TRefCountPtr<FVulkanGPUTimingQuery>> TimingQueries;
		// Native handles retire in deletion batches. Regions that can be
		// reused, events and recording reservations need payload ownership.
		std::unordered_set<std::shared_ptr<const void>> Owners;
		std::vector<FRHIGPUSyncPointRef> CompletionWaits;

		std::vector<vk::PipelineStageFlags> WaitFlags; // Pipeline stages to wait on for each wait semaphore. Must match 1:1 with WaitSemaphores.
		std::vector<FVulkanSemaphore*> WaitSemaphores;

		std::vector<FVulkanCommandBuffer*> CommandBuffers;

		std::vector<FVulkanSemaphore*> SignalSemaphores;

	};

	struct FVulkanPlatformCommandBatch final : IRHIPlatformCommandBatch
	{
		FVulkanPlatformCommandBatch(std::unique_ptr<FVulkanPayload> Payload, FVulkanRecordedAccess&& Access)
			: LocalAccess(std::move(Access)) { Payloads.push_back(std::move(Payload)); }
		explicit FVulkanPlatformCommandBatch(std::vector<std::unique_ptr<FVulkanPayload>>&& InPayloads)
			: Payloads(std::move(InPayloads)) {}
		// A local encoder produces one payload. A complete prefix has already resolved ownership.
		std::optional<FVulkanRecordedAccess> LocalAccess;
		std::vector<std::unique_ptr<FVulkanPayload>> Payloads;
	};

	// Replay hands off ordered prefixes. One native producer resolves dependencies and submits.
	class FVulkanSubmissionCoordinator final : public IRHICommandSubmission
	{
	public:
		explicit FVulkanSubmissionCoordinator(FVulkanDevice& InDevice);
		~FVulkanSubmissionCoordinator() override;
		void StartThread();
		// The task runs in chain order even on failure. Only published markers authorize deletion.
		void EnqueueEndOfPipeTask(TMoveOnlyFunction<void(bool)> Task);
		void PollInlineEndOfPipe();
		void WaitForEndOfPipe();
		void StopThread();
		void DrainSubmissions();
		void WaitForSubmission(const FVulkanQueue& Queue, const FRHIGPUSyncPointRef& Target);
		static bool IsSubmissionThread(const FVulkanDevice& Device);
		auto EnqueueContext(FVulkanCommandListContext& Context) -> FRHIGPUSyncPointRef;
		auto DiscardPending() -> void;
		void Submit(FBatches Batches) override;
	private:
		friend class FVulkanCommandListContext;
		auto FinalizePendingContexts(FVulkanCommandListContext& CallingContext) -> std::unique_ptr<FVulkanPlatformCommandBatch>;
		using FBatch = std::vector<std::unique_ptr<FVulkanPayload>>;
		bool HasPendingSubmissions() const;
		void SubmitQueued(FBatch& Batch);
		void DiscardQueued();
		class FSubmissionThread;
		std::unique_ptr<FSubmissionThread> Thread;
		Tasks::FTask EndOfPipeTask;
		struct FInlineRetirement
		{
			std::vector<Tasks::FTask> Markers;
			TMoveOnlyFunction<void()> Complete;
		};
		std::deque<FInlineRetirement> InlineRetirements;
		auto Append(std::unique_ptr<FVulkanPayload> Payload) -> void;
		auto CollectPending(std::vector<std::unique_ptr<FVulkanPayload>> Payloads) -> std::unique_ptr<FVulkanPlatformCommandBatch>;
		void Enqueue(FBatch&& Batch);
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

		auto Prepare() -> void;

		auto SetRetirementUses(FRHIRetirementPrerequisites Uses) -> void;

	private:
		FVulkanDevice& Device;
		FRHIRetirementPrerequisites RetirementUses;
	};
}
