#pragma once

#include "CoreMinimal.h"

#include "RHI.h"

#include "VulkanRHIAPI.h"
#include "Backend/RHICompletionBackend.h"
#include "RHICompletion.h"

namespace Durin::VulkanRHI
{
	class FVulkanDevice;
	class FVulkanFence;
	class FVulkanPayload;

	using FVulkanCompletionToken = uint64;

	// Owns per-submit fences and releases payload storage in queue-token order.
	class FVulkanCompletionTracker
	{
	public:
		FVulkanCompletionTracker(FVulkanDevice& InDevice, uint64 InDeviceGeneration, FRHIQueueId InQueue);

		VULKANRHI_API auto ReserveSyncPoint() -> FRHIGPUSyncPointRef;
		auto CancelUnsubmitted(const FRHIGPUSyncPointRef& SyncPoint) -> void;
		// Allocate ownership storage before vkQueueSubmit; commit never allocates.
		auto PrepareSubmission(FVulkanFence* Fence,
			std::span<FVulkanPayload* const> Payloads) -> void;
		auto CommitSubmission() -> FVulkanCompletionToken;
		// Quarantine ambiguous native failure until device teardown, without recycling.
		auto FailSubmission(bool bDeviceLost = false) -> void;
		auto ReleaseAfterDeviceStopped() -> void;
		VULKANRHI_API auto GetLastReservedSyncPoint() const -> FRHIGPUSyncPointRef;
		VULKANRHI_API auto WaitForSyncPoint(const FRHIGPUSyncPointRef& SyncPoint, uint64 TimeoutNanoseconds)
			-> ERHIGPUWaitResult;
		auto GetDeviceGeneration() const -> uint64 { return DeviceGeneration; }
		auto HasFailed() const -> bool { return bFailed; }
		auto Owns(const FRHIGPUSyncPointRef& SyncPoint) const -> bool { return Timeline.Owns(SyncPoint); }
		auto CanSubmitBatch(std::span<const FRHIGPUSyncPointRef> SyncPoints) const -> bool { return Timeline.CanSubmitBatch(SyncPoints); }
		auto Poll() -> void;
		auto WaitForToken(FVulkanCompletionToken Token) -> void;
		VULKANRHI_API auto WaitForAll() -> void;
		auto AppendAllocationUses(const std::shared_ptr<void>& Owner, FRHIRetirementPrerequisites& Uses) const -> void;

		VULKANRHI_API auto GetLastSubmittedToken() const -> FVulkanCompletionToken;
		VULKANRHI_API auto GetLastReservedToken() const -> FVulkanCompletionToken;
		VULKANRHI_API auto GetCompletedToken() const -> FVulkanCompletionToken;
		VULKANRHI_API auto GetPendingSubmissionCount() const -> uint64;

	private:
		struct FSubmission
		{
			FVulkanCompletionToken Token = 0;
			FVulkanFence* Fence = nullptr;
			std::vector<FVulkanPayload*> Payloads;
			FRHIGPUSyncPointRef SyncPoint;
			bool bSubmitted = false;
		};

		auto ObserveThrough(FVulkanCompletionToken Token) -> void;
		auto PublishCompletion(FSubmission& Submission) -> bool;
		auto ReleaseCompleted() -> void;

		FVulkanDevice& Device;
		// Compatibility observation for existing one-queue arenas and statistics.
		std::atomic<FVulkanCompletionToken> CompletedToken = 0;
		const uint64 DeviceGeneration;
		FRHIGPUQueueTimeline Timeline;
		mutable std::mutex SyncPointMutex;
		FRHIGPUSyncPointRef LastReservedSyncPoint;
		bool bFailed = false;
		std::deque<FSubmission> Submissions;
		std::atomic<FVulkanCompletionToken> LastSubmittedToken = 0;
		std::atomic<FVulkanCompletionToken> LastReservedToken = 0;
	};
} // namespace Durin::VulkanRHI
