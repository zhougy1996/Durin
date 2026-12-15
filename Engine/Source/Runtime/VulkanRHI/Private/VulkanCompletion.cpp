#include "VulkanCompletion.h"
#include "Backend/RHICompletionBackend.h"

#include "VulkanCommandBuffer.h"
#include "VulkanDevice.h"
#include "VulkanGPUTiming.h"
#include "VulkanDiagnostics.h"
#include "VulkanMemory.h"
#include "VulkanRHIPrivate.h"
#include "VulkanSubmission.h"
#include "Profiling/Profiling.h"

namespace Durin::VulkanRHI
{
	FVulkanCompletionTracker::FVulkanCompletionTracker(FVulkanDevice& InDevice,
		uint64 InDeviceGeneration, FRHIQueueId InQueue)
		: Device(InDevice)
		, DeviceGeneration(InDeviceGeneration)
		, Timeline(DeviceGeneration, InQueue)
	{
	}

	auto FVulkanCompletionTracker::CreateSyncPoint() -> FRHIGPUSyncPointRef
	{
		auto Signal = Timeline.CreateSyncPoint();
		require(Signal);
		return Signal;
	}

	auto FVulkanCompletionTracker::AssignTimelineValue(const FRHIGPUSyncPointRef& Signal) -> void
	{
		CheckRHIExecutionThread();
		std::lock_guard Lock(SyncPointMutex);
		require(Timeline.AssignTimelineValue(Signal));
		LastAssignedSyncPoint = Signal;
	}

	auto FVulkanCompletionTracker::AppendOutstandingUses(FRHIRetirementPrerequisites& Uses) const -> void
	{
		// Assignment moves a recording into the ordered prefix atomically with this snapshot.
		std::lock_guard Lock(SyncPointMutex);
		if (LastAssignedSyncPoint && !LastAssignedSyncPoint.IsRetirementEligible())
			require(Uses.Add(LastAssignedSyncPoint));
		Timeline.AppendUnassignedUses(Uses);
	}

	auto FVulkanCompletionTracker::CancelUnsubmitted(const FRHIGPUSyncPointRef& SyncPoint) -> void
	{
		CheckRHIExecutionThread();
		require(Timeline.Cancel(SyncPoint));
	}

	auto FVulkanCompletionTracker::GetLastAssignedSyncPoint() const -> FRHIGPUSyncPointRef
	{
		std::lock_guard Lock(SyncPointMutex);
		return LastAssignedSyncPoint;
	}

	auto FVulkanCompletionTracker::PrepareSubmission(
		FVulkanFence* Fence,
		std::span<FVulkanPayload* const> Payloads) -> void
	{
		CheckRHIExecutionThread();
		require(!bFailed && Fence && !Payloads.empty());
		require(Submissions.empty() || Submissions.back().bSubmitted);
		FSubmission Submission;
		Submission.Fence = Fence;
		Submission.Payloads.assign(Payloads.begin(), Payloads.end());
		// The native group shares one fence, including its final timeline value.
		Submission.SyncPoint = Payloads.back()->GetSyncPoint();
		Submission.Token = FRHIGPUSyncPointBackend::GetPoint(Submission.SyncPoint).Value;
		require(Timeline.CanSubmit(Payloads.front()->GetSyncPoint()));
		Submissions.push_back(std::move(Submission));
	}

	auto FVulkanCompletionTracker::CommitSubmission() -> FVulkanCompletionToken
	{
		CheckRHIExecutionThread();
		require(!bFailed && !Submissions.empty() && !Submissions.back().bSubmitted);
		auto& Submission = Submissions.back();
		for (auto* Payload : Submission.Payloads)
		{
			const bool bAccepted = Timeline.MarkSubmitted(Payload->GetSyncPoint());
			require(bAccepted);
		}
		Submission.bSubmitted = true;
		LastSubmittedToken = Submission.Token;
		return Submission.Token;
	}

	auto FVulkanCompletionTracker::FailSubmission(bool bDeviceLost) -> void
	{
		CheckRHIExecutionThread();
		bFailed = true;
		Timeline.Fail(bDeviceLost);
	}

	auto FVulkanCompletionTracker::ReleaseAfterDeviceStopped() -> void
	{
		CheckRHIExecutionThread();
		// Teardown is not successful completion. Command buffers remain in their
		// owning pool; quarantined fences are destroyed without reuse or reset.
		Timeline.Fail();
		for (auto& Submission : Submissions)
		{
			for (auto* Payload : Submission.Payloads) delete Payload;
			Device.GetFenceManager().DestroyFenceAfterDeviceStopped(Submission.Fence);
		}
		Submissions.clear();
	}

	auto FVulkanCompletionTracker::Poll() -> void
	{
		DURIN_PROFILE_CPU_ZONE_NAMED("Vulkan.Completion.Poll");
		CheckRHIExecutionThread();
		if (bFailed) return;
		for (FSubmission& Submission : Submissions)
		{
			if (!Submission.bSubmitted) break;
			if (!Device.GetFenceManager().IsFenceSignaled(Submission.Fence))
			{
				break;
			}
			if (!PublishCompletion(Submission)) break;
		}
		ReleaseCompleted();
	}

	auto FVulkanCompletionTracker::WaitForToken(
		FVulkanCompletionToken Token) -> void
	{
		CheckRHIExecutionThread();
		requiref(!bFailed, "Cannot wait for failed Vulkan submission as normal GPU completion.");
		if (Token == 0 || Token <= CompletedToken.load(std::memory_order_acquire))
		{
			return;
		}
		const auto It = std::ranges::lower_bound(Submissions, Token, {}, &FSubmission::Token);
		requiref(It != Submissions.end(),
			"Unknown Vulkan completion token: token={}, completed={}, submitted={}",
			Token, CompletedToken.load(std::memory_order_acquire), LastSubmittedToken.load());
		const auto WaitStart = std::chrono::steady_clock::now();
		const bool bCompleted = [&] {
			DURIN_PROFILE_CPU_ZONE_NAMED("Vulkan.Completion.WaitFenceNative");
			return Device.GetFenceManager().WaitForFence(It->Fence, UINT64_MAX);
		}();
		requiref(bCompleted, "Failed to wait for Vulkan completion token {}.", Token);
		const auto WaitDuration = std::chrono::steady_clock::now() - WaitStart;
		GVulkanMemoryBaselineTracker.RecordFrameFenceWait(
			std::chrono::duration_cast<std::chrono::nanoseconds>(WaitDuration).count());
		ObserveThrough(It->Token);
		ReleaseCompleted();
	}

	auto FVulkanCompletionTracker::WaitForSyncPoint(const FRHIGPUSyncPointRef& SyncPoint,
		uint64 TimeoutNanoseconds) -> ERHIGPUWaitResult
	{
		DURIN_PROFILE_CPU_ZONE_NAMED("Vulkan.Completion.WaitForSyncPoint");
		CheckRHIExecutionThread();
		if (!Timeline.Owns(SyncPoint)) return ERHIGPUWaitResult::Invalid;
		DURIN_PROFILE_CPU_ZONE_TEXT(std::format("queue={} token={}",
			FRHIGPUSyncPointBackend::GetPoint(SyncPoint).Queue.Index,
			FRHIGPUSyncPointBackend::GetPoint(SyncPoint).Value));
		try
		{
			Poll();
			switch (SyncPoint.GetState())
			{
			case ERHIGPUSubmissionState::Complete: return ERHIGPUWaitResult::Complete;
			case ERHIGPUSubmissionState::Pending: return ERHIGPUWaitResult::Pending;
			case ERHIGPUSubmissionState::Canceled: return ERHIGPUWaitResult::Canceled;
			case ERHIGPUSubmissionState::Failed: return ERHIGPUWaitResult::Failed;
			case ERHIGPUSubmissionState::DeviceLost: return ERHIGPUWaitResult::DeviceLost;
			case ERHIGPUSubmissionState::Invalid: return ERHIGPUWaitResult::Invalid;
			case ERHIGPUSubmissionState::Submitted: break;
			}
			const auto Token = FRHIGPUSyncPointBackend::GetPoint(SyncPoint).Value;
			const auto It = std::ranges::lower_bound(Submissions, Token, {}, &FSubmission::Token);
			require(It != Submissions.end() && It->bSubmitted);
			const auto Start = std::chrono::steady_clock::now();
			const bool bComplete = [&] {
				DURIN_PROFILE_CPU_ZONE_NAMED("Vulkan.Completion.WaitFenceNative");
				return Device.GetFenceManager().WaitForFence(It->Fence, TimeoutNanoseconds);
			}();
			GVulkanMemoryBaselineTracker.RecordFrameFenceWait(std::chrono::duration_cast<std::chrono::nanoseconds>(
				std::chrono::steady_clock::now() - Start).count());
			if (!bComplete) return ERHIGPUWaitResult::Timeout;
			ObserveThrough(It->Token);
			ReleaseCompleted();
			return SyncPoint.IsComplete() ? ERHIGPUWaitResult::Complete : ERHIGPUWaitResult::Timeout;
		}
		catch (const vk::SystemError& Error)
		{
			const bool bDeviceLost = Error.code().value() == static_cast<int>(vk::Result::eErrorDeviceLost);
			FailSubmission(bDeviceLost);
			return bDeviceLost ? ERHIGPUWaitResult::DeviceLost : ERHIGPUWaitResult::Failed;
		}
	}

	auto FVulkanCompletionTracker::WaitForAll() -> void
	{
		if (bFailed) return;
		WaitForToken(LastSubmittedToken.load());
	}

	auto FVulkanCompletionTracker::GetLastSubmittedToken() const
		-> FVulkanCompletionToken
	{
		return LastSubmittedToken.load();
	}

	auto FVulkanCompletionTracker::GetCompletedToken() const
		-> FVulkanCompletionToken
	{
		return CompletedToken.load(std::memory_order_acquire);
	}

	auto FVulkanCompletionTracker::GetPendingSubmissionCount() const -> uint64
	{
		CheckRHIExecutionThread();
		return Submissions.size();
	}

	auto FVulkanCompletionTracker::ObserveThrough(
		FVulkanCompletionToken Token) -> void
	{
		DURIN_PROFILE_CPU_ZONE_NAMED("Vulkan.Completion.ObserveThrough");
		for (FSubmission& Submission : Submissions)
		{
			if (Submission.Token > Token)
			{
				break;
			}
			requiref(Device.GetFenceManager().IsFenceSignaled(Submission.Fence),
				"Vulkan queue completion was not contiguous at token {}.",
				Submission.Token);
			if (!PublishCompletion(Submission)) break;
		}
	}

	auto FVulkanCompletionTracker::AppendAllocationUses(const std::shared_ptr<void>& Owner,
		FRHIRetirementPrerequisites& Uses) const -> void
	{
		CheckRHIExecutionThread();
		for (const auto& Submission : Submissions)
			for (const auto* Payload : Submission.Payloads)
				if (Payload->AllocationOwners.contains(Owner))
				{
					require(Uses.Add(Submission.SyncPoint));
					break;
				}
	}

	auto FVulkanCompletionTracker::PublishCompletion(FSubmission& Submission) -> bool
	{
		DURIN_PROFILE_CPU_ZONE_NAMED("Vulkan.Completion.ResolveResults");
		for (auto* Payload : Submission.Payloads)
			if (!Payload->TimingQueries.empty()
				&& !Device.GetGPUTimingManager().ResolveCompleted(Payload->TimingQueries)) return false;
		// The fence covers the group. Publish every reservation in order after resolving results.
		for (auto* Payload : Submission.Payloads)
		{
			const bool bObserved = Timeline.ObserveCompleted(Payload->GetSyncPoint());
			require(bObserved);
		}
		CompletedToken.store(Submission.Token, std::memory_order_release);
		return true;
	}

	auto FVulkanCompletionTracker::ReleaseCompleted() -> void
	{
		DURIN_PROFILE_CPU_ZONE_NAMED("Vulkan.Completion.ReleaseCompleted");
		while (!Submissions.empty()
			&& Submissions.front().SyncPoint.IsRetirementEligible())
		{
			FSubmission& Submission = Submissions.front();
			for (FVulkanPayload* Payload : Submission.Payloads)
			{
				for (FVulkanCommandBuffer* CommandBuffer : Payload->CommandBuffers)
				{
					CommandBuffer->Retire();
				}
				delete Payload;
			}
			Device.GetFenceManager().ReleaseFence(Submission.Fence);
			Submissions.pop_front();
		}
	}
} // namespace Durin::VulkanRHI
