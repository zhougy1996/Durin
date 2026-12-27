#include "Backend/RHICompletionBackend.h"
#include "DynamicRHI.h"

namespace Durin
{
	// Shared RHI metadata has no backend vtable, native handle or device pointer.
	struct FRHIGPUTimelineState final
	{
		FRHIQueueId Queue;
		std::atomic<uint64> RetiredThrough = 0;
		std::atomic<ERHIGPUSubmissionState> Failure = ERHIGPUSubmissionState::Invalid;
	};

	FRHIGPUQueueTimeline::FRHIGPUQueueTimeline(FRHIQueueId Queue)
		: State(std::make_shared<FRHIGPUTimelineState>())
	{
		State->Queue = Queue;
	}

	FRHIGPUQueueTimeline::~FRHIGPUQueueTimeline()
	{
		// Destruction is not completion evidence, including for abandoned recordings.
		Fail();
	}

	auto FRHIGPUQueueTimeline::CreateSyncPoint() -> FRHIGPUSyncPointRef
	{
		auto Signal = FRHIGPUSyncPoint::Create();
		if (!RegisterSyncPoint(Signal)) return {};
		return Signal;
	}

	auto FRHIGPUQueueTimeline::RegisterSyncPoint(const FRHIGPUSyncPointRef& Signal) -> bool
	{
		if (!Signal || Signal->Status.load() != ERHIGPUSubmissionState::Invalid
			|| State->Failure.load() != ERHIGPUSubmissionState::Invalid) return false;
		Signal->Timeline = State;
		Signal->Status.store(ERHIGPUSubmissionState::Pending, std::memory_order_release);
		return true;
	}

	auto FRHIGPUQueueTimeline::Owns(const FRHIGPUSyncPointRef& SyncPoint) const -> bool
	{
		return SyncPoint && SyncPoint->GetTimeline() == State.get();
	}

	auto FRHIGPUQueueTimeline::IsPending(const FRHIGPUSyncPointRef& Signal) const -> bool
	{
		return Owns(Signal) && Signal.GetState() == ERHIGPUSubmissionState::Pending;
	}

	auto FRHIGPUQueueTimeline::Publish(const FRHIGPUSyncPointRef& Signal, uint64 Value) -> void
	{
		Signal->Value = Value;
		Signal->Status.store(ERHIGPUSubmissionState::Submitted, std::memory_order_release);
	}

	auto FRHIGPUQueueTimeline::MarkSubmitted(const FRHIGPUSyncPointRef& Signal) -> bool
	{
		if (!IsPending(Signal) || NextValue == UINT64_MAX) return false;
		Submitted.push_back(Signal);
		Publish(Signal, NextValue++);
		return true;
	}

	auto FRHIGPUQueueTimeline::MarkSubmittedInOrder(const FRHIGPUSyncPointRef& Signal, uint64 Value,
		std::span<const FRHIGPUSyncPointRef> Additional) -> bool
	{
		if (Value != NextValue || Value == UINT64_MAX || !IsPending(Signal)) return false;
		for (const auto& Point : Additional)
			if (!IsPending(Point)) return false;

		// The backend validates unique payload membership before native submission.
		Publish(Signal, Value);
		for (const auto& Point : Additional) Publish(Point, Value);
		++NextValue;
		return true;
	}

	auto FRHIGPUQueueTimeline::GetCompletedValue() const -> uint64
	{
		return State->RetiredThrough.load(std::memory_order_acquire);
	}

	auto FRHIGPUQueueTimeline::ObserveCompletedInOrder(const FRHIGPUSyncPointRef& Signal) -> bool
	{
		if (!Owns(Signal) || Signal.GetState() != ERHIGPUSubmissionState::Submitted
			|| Signal->Value != State->RetiredThrough.load() + 1) return false;
		State->RetiredThrough.store(Signal->Value, std::memory_order_release);
		return true;
	}

	auto FRHIGPUQueueTimeline::ObserveCompleted(const FRHIGPUSyncPointRef& SyncPoint) -> bool
	{
		if (!Owns(SyncPoint)) return false;
		const auto Current = SyncPoint.GetState();
		if (Current == ERHIGPUSubmissionState::Complete) return true;
		if (Current != ERHIGPUSubmissionState::Submitted) return false;
		SyncPoint->bObserved = true;
		while (!Submitted.empty() && Submitted.front()->bObserved)
		{
			State->RetiredThrough.store(Submitted.front()->Value, std::memory_order_release);
			Submitted.pop_front();
		}
		return true;
	}

	auto FRHIGPUQueueTimeline::Cancel(const FRHIGPUSyncPointRef& SyncPoint) -> bool
	{
		if (!IsPending(SyncPoint)) return false;
		SyncPoint->Status.store(ERHIGPUSubmissionState::Canceled, std::memory_order_release);
		return true;
	}

	auto FRHIGPUQueueTimeline::Fail(bool bDeviceLost) -> void
	{
		if (State->Failure.load() != ERHIGPUSubmissionState::Invalid) return;
		State->Failure.store(bDeviceLost ? ERHIGPUSubmissionState::DeviceLost
			: ERHIGPUSubmissionState::Failed, std::memory_order_release);
		Submitted.clear();
	}

	auto FRHIGPUSyncPoint::Create() -> FRHIGPUSyncPointRef
	{ return FRHIGPUSyncPointRef(new FRHIGPUSyncPoint); }

	auto FRHIGPUSyncPoint::Release() const -> uint32
	{
		const auto Remaining = References.fetch_sub(1, std::memory_order_acq_rel) - 1;
		if (!Remaining) delete this;
		return Remaining;
	}

	auto FRHIGPUSyncPoint::GetTimeline() const -> const FRHIGPUTimelineState*
	{
		return Status.load(std::memory_order_acquire) == ERHIGPUSubmissionState::Invalid ? nullptr : Timeline.get();
	}

	auto FRHIGPUSyncPoint::GetState() const -> ERHIGPUSubmissionState
	{
		auto Current = Status.load(std::memory_order_acquire);
		if (Current == ERHIGPUSubmissionState::Invalid) return ERHIGPUSubmissionState::Pending;
		if (Current == ERHIGPUSubmissionState::Canceled) return Current;
		const auto Failure = Timeline->Failure.load(std::memory_order_acquire);
		// Failure closes both writers. Recheck a recording that raced acceptance or discard.
		if (Failure != ERHIGPUSubmissionState::Invalid && Current == ERHIGPUSubmissionState::Pending)
		{
			Current = Status.load();
			if (Current == ERHIGPUSubmissionState::Canceled) return Current;
		}
		if (Current == ERHIGPUSubmissionState::Submitted
			&& Timeline->RetiredThrough.load(std::memory_order_acquire) >= Value)
			return ERHIGPUSubmissionState::Complete;
		return Failure == ERHIGPUSubmissionState::Invalid ? Current : Failure;
	}

	auto FRHIGPUSyncPoint::IsRetirementEligible() const -> bool
	{
		const auto Current = GetState();
		return Current == ERHIGPUSubmissionState::Complete || Current == ERHIGPUSubmissionState::Canceled;
	}

	auto FRHIGPUSyncPointBackend::GetPoint(const FRHIGPUSyncPointRef& Signal) -> FRHIGPUCompletionPoint
	{
		if (!Signal) return {};
		const auto Status = Signal->Status.load(std::memory_order_acquire);
		if (Status == ERHIGPUSubmissionState::Invalid || !Signal->Timeline) return {};
		return {Signal->Timeline->Queue, Status == ERHIGPUSubmissionState::Submitted ? Signal->Value : 0};
	}

	auto FRHIGPUSyncPointBackend::CancelUnassociated(const FRHIGPUSyncPointRef& Signal) -> void
	{
		if (Signal && Signal->Status.load() == ERHIGPUSubmissionState::Invalid)
			Signal->Status.store(ERHIGPUSubmissionState::Canceled, std::memory_order_release);
	}

	auto FRHIRetirementPrerequisites::Add(const FRHIGPUSyncPointRef& Signal) -> bool
	{
		if (!Signal) return false;
		if (std::ranges::contains(Signals, Signal)) return true;
		std::erase_if(Signals, [](const auto& Existing) { return Existing.IsRetirementEligible(); });
		Signals.push_back(Signal);
		return true;
	}

	auto FRHIRetirementPrerequisites::IsRetirementEligible() const -> bool
	{ return std::ranges::all_of(Signals, &FRHIGPUSyncPointRef::IsRetirementEligible); }

	auto WaitForRHIGPUSyncPoint(const FRHIGPUSyncPointRef& Signal, uint64 TimeoutNanoseconds) -> ERHIGPUWaitResult
	{
		switch (Signal.GetState())
		{
		case ERHIGPUSubmissionState::Complete: return ERHIGPUWaitResult::Complete;
		case ERHIGPUSubmissionState::Pending: return ERHIGPUWaitResult::Pending;
		case ERHIGPUSubmissionState::Canceled: return ERHIGPUWaitResult::Canceled;
		case ERHIGPUSubmissionState::Failed: return ERHIGPUWaitResult::Failed;
		case ERHIGPUSubmissionState::DeviceLost: return ERHIGPUWaitResult::DeviceLost;
		case ERHIGPUSubmissionState::Invalid: return ERHIGPUWaitResult::Invalid;
		case ERHIGPUSubmissionState::Submitted: break;
		}
		return GDynamicRHI ? GDynamicRHI->RHIWaitForCompletion(Signal, TimeoutNanoseconds) : ERHIGPUWaitResult::Invalid;
	}
}
