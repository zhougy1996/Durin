#pragma once

#include "CoreMinimal.h"
#include "VulkanRHIAPI.h"

#include "RHI.h"
#include "Backend/RHISubmission.h"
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

	// The native producer schedules and submits. Pressure planning and host
	// waits run on the RHI owner. No callback may retain views or reenter.
	class IVulkanSubmissionObserver
	{
	public:
		using FClock = std::chrono::steady_clock;
		enum class EWait { Native, Publication, DeviceIdle, Acceptance, Backpressure };
		// Only waits that survive a planning pass count as parked. Depth
		// includes the blocked head and its entire physical queue suffix.
		enum class EStall { Park, Grow, Wake, Abandon };
		virtual void OnQueueStall(FRHIQueueId Queue, EStall Event, size_t Depth, FClock::time_point At) noexcept {}
		virtual void OnInboxTake(size_t Count, FClock::time_point Taken) noexcept {}
		virtual void OnRequestStart(FClock::time_point Enqueued, FClock::time_point Started) noexcept {}
		virtual void OnSchedule(size_t PayloadCount, FClock::time_point Begin, FClock::time_point End) noexcept = 0;
		virtual void OnSubmit(FRHIQueueId Queue, uint64 FirstValue, std::span<const vk::SubmitInfo> Infos,
			FClock::time_point Begin, FClock::time_point End) noexcept = 0;
		virtual void OnWait(EWait Kind, FClock::time_point Begin, FClock::time_point End) noexcept = 0;
	protected:
		~IVulkanSubmissionObserver() = default;
	};

	// Owns one queue submission's command buffers, waits, signals, and completion fence.
	class FVulkanPayload
	{
		friend class FVulkanQueue;
		friend class FVulkanCommandListContext;
		friend class FVulkanFrame;
		friend class FVulkanSubmissionCoordinator;

	public:
		VULKANRHI_API FVulkanPayload(FVulkanQueue& InQueue, FRHIGPUSyncPointRef InSyncPoint);
		VULKANRHI_API ~FVulkanPayload();
		FVulkanPayload(const FVulkanPayload&) = delete;
		auto operator=(const FVulkanPayload&) -> FVulkanPayload& = delete;
		auto GetSyncPoint() const -> const FRHIGPUSyncPointRef& { return SyncPoint; }
		VULKANRHI_API auto AddSyncPoint(const FRHIGPUSyncPointRef& Signal) -> bool;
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
		explicit FVulkanPlatformCommandBatch(std::vector<std::unique_ptr<FVulkanPayload>>&& InPayloads)
			: Payloads(std::move(InPayloads)) {}
		FVulkanRecordedAccess RecordedAccess;
		uint32 Family = VK_QUEUE_FAMILY_IGNORED;
		std::vector<std::unique_ptr<FVulkanPayload>> Payloads;
	};

	// Replay hands off ordered prefixes. One native producer resolves dependencies and submits.
	class FVulkanSubmissionCoordinator final : public IRHICommandSubmission, public IRHISubmissionDrain
	{
	public:
		explicit FVulkanSubmissionCoordinator(FVulkanDevice& InDevice);
		~FVulkanSubmissionCoordinator() override;
		void StartThread();
		// The task runs in chain order even on failure. Only published markers authorize deletion.
		VULKANRHI_API void EnqueueEndOfPipeTask(TMoveOnlyFunction<void(bool)> Task);
		void WaitForEndOfPipe() const;
		void StopThread();
		VULKANRHI_API void DrainSubmissions() override;
		auto SealSubmissions() -> std::shared_ptr<FRHISubmissionAcceptance> override;
		bool UsesSubmissionThread() const { return Thread != nullptr; }
		VULKANRHI_API static bool IsSubmissionThread(const FVulkanDevice& Device);
		VULKANRHI_API auto EnqueueContext(FVulkanCommandListContext& Context) -> FRHIGPUSyncPointRef;
		VULKANRHI_API auto DiscardPending() -> void;
		VULKANRHI_API void Submit(FBatches Batches) override;
		// Sealing a recording and waiting for driver acceptance are separate
		// decisions. Only replay with a registered CPU fence can defer the join.
		enum class EAcceptance { BeforeReturn, ReplayBoundary };
		VULKANRHI_API auto SubmitPendingContexts(FVulkanCommandListContext* CallingContext = nullptr,
			EAcceptance Acceptance = EAcceptance::BeforeReturn) -> void;
		// Drain dispatched work, then submit only the sealed producer and its required queue prefixes.
		VULKANRHI_API auto TrySubmitPending(const FRHIGPUSyncPointRef& Target) -> bool;
		VULKANRHI_API void WaitForUpload(const FRHIGPUSyncPointRef& Target);
	private:
		friend bool TestVulkanInterruptFailure();
		friend class FVulkanCommandListContext;
		auto FinalizePendingContexts(FVulkanCommandListContext* CallingContext) -> std::unique_ptr<FVulkanPlatformCommandBatch>;
		using FBatch = std::vector<std::unique_ptr<FVulkanPayload>>;
		enum class EDispatch { Deferred, Immediate, Preordered };
		class FSchedule;
		class FSubmissionThread;
		std::unique_ptr<FSubmissionThread> Thread;
		Tasks::FTask EndOfPipeTask;
		auto Append(std::unique_ptr<FVulkanPayload> Payload) -> void;
		auto CollectPending(std::vector<std::unique_ptr<FVulkanPayload>> Payloads) -> std::unique_ptr<FVulkanPlatformCommandBatch>;
		VULKANRHI_API void Dispatch(FBatch&& Batch, EDispatch Mode);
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
