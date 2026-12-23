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
		std::lock_guard Lock(RecordingMutex);
		if (bClosed || !Signal || Signal->Status.load() != ERHIGPUSubmissionState::Invalid) return false;
		Unassigned.emplace(Signal.GetReference(), Signal);
		Signal->Timeline = State;
		Signal->Status.store(ERHIGPUSubmissionState::Pending, std::memory_order_release);
		return true;
	}

	auto FRHIGPUQueueTimeline::AssignTimelineValue(const FRHIGPUSyncPointRef& Signal) -> bool
	{
		std::lock_guard Lock(RecordingMutex);
		const auto It = Unassigned.find(Signal.GetReference());
		if (bClosed || It == Unassigned.end()) return false;
		require(NextValue != UINT64_MAX);
		Pending.push_back(Signal);
		Signal->Value.store(NextValue++, std::memory_order_release);
		Unassigned.erase(It);
		return true;
	}

	auto FRHIGPUQueueTimeline::AppendUnassignedUses(FRHIRetirementPrerequisites& Uses) const -> void
	{
		std::lock_guard Lock(RecordingMutex);
		for (const auto& Entry : Unassigned) require(Uses.Add(Entry.second));
	}

	auto FRHIGPUQueueTimeline::Reserve() -> FRHIGPUSyncPointRef
	{
		auto Signal = CreateSyncPoint();
		if (Signal && !AssignTimelineValue(Signal)) return {};
		return Signal;
	}

	auto FRHIGPUQueueTimeline::Owns(const FRHIGPUSyncPointRef& SyncPoint) const -> bool
	{
		return SyncPoint && SyncPoint->GetTimeline() == State.get();
	}

	auto FRHIGPUQueueTimeline::CanSubmit(const FRHIGPUSyncPointRef& SyncPoint) const -> bool
	{
		return CanSubmitBatch(std::span{&SyncPoint, 1});
	}

	auto FRHIGPUQueueTimeline::CanSubmitBatch(std::span<const FRHIGPUSyncPointRef> SyncPoints) const -> bool
	{
		if (bClosed) return false;
		if (SyncPoints.empty()) return true;
		size_t Index = 0;
		for (const auto& Signal : Pending)
		{
			if (Signal->Status.load() != ERHIGPUSubmissionState::Pending) continue;
			if (Signal != SyncPoints[Index]) return false;
			if (++Index == SyncPoints.size()) return true;
		}
		return false;
	}

	auto FRHIGPUQueueTimeline::MarkSubmitted(const FRHIGPUSyncPointRef& SyncPoint) -> bool
	{
		if (!CanSubmit(SyncPoint)) return false;
		SyncPoint->Status.store(ERHIGPUSubmissionState::Submitted, std::memory_order_release);
		return true;
	}

	auto FRHIGPUQueueTimeline::MarkSubmittedInOrder(const FRHIGPUSyncPointRef& Signal, uint64 Value,
		std::span<const FRHIGPUSyncPointRef> Additional) -> bool
	{
		std::lock_guard Lock(RecordingMutex);
		if (bClosed || Value != NextValue || Value == UINT64_MAX || !Unassigned.contains(Signal.GetReference()))
			return false;
		for (const auto& Point : Additional)
			if (!Unassigned.contains(Point.GetReference())) return false;

		// Payload membership is unique by registration. All its signals share
		// the same native value and become complete with one watermark store.
		auto Publish = [&](const FRHIGPUSyncPointRef& Point) {
			Unassigned.erase(Point.GetReference());
			Point->Value.store(Value, std::memory_order_release);
			Point->Status.store(ERHIGPUSubmissionState::Submitted, std::memory_order_release);
		};
		Publish(Signal);
		for (const auto& Point : Additional) Publish(Point);
		++NextValue;
		return true;
	}

	auto FRHIGPUQueueTimeline::GetCompletedValue() const -> uint64
	{
		return State->RetiredThrough.load(std::memory_order_acquire);
	}

	auto FRHIGPUQueueTimeline::ObserveCompletedInOrder(const FRHIGPUSyncPointRef& Signal) -> bool
	{
		if (bClosed || !Owns(Signal) || Signal->Status.load() != ERHIGPUSubmissionState::Submitted
			|| Signal->Value.load() != State->RetiredThrough.load() + 1) return false;
		State->RetiredThrough.store(Signal->Value.load(), std::memory_order_release);
		return true;
	}

	auto FRHIGPUQueueTimeline::ObserveCompleted(const FRHIGPUSyncPointRef& SyncPoint) -> bool
	{
		if (!Owns(SyncPoint)) return false;
		if (SyncPoint.GetState() == ERHIGPUSubmissionState::Complete) return true;
		if (bClosed || SyncPoint.GetState() != ERHIGPUSubmissionState::Submitted) return false;
		SyncPoint->bObserved = true;
		AdvanceRetirement();
		return true;
	}

	auto FRHIGPUQueueTimeline::Cancel(const FRHIGPUSyncPointRef& SyncPoint) -> bool
	{
		if (bClosed || !Owns(SyncPoint) || SyncPoint.GetState() != ERHIGPUSubmissionState::Pending)
			return false;
		SyncPoint->Status.store(ERHIGPUSubmissionState::Canceled, std::memory_order_release);
		if (!SyncPoint->Value.load())
		{
			std::lock_guard Lock(RecordingMutex);
			Unassigned.erase(SyncPoint.GetReference());
		}
		else AdvanceRetirement();
		return true;
	}

	auto FRHIGPUQueueTimeline::AdvanceRetirement() -> void
	{
		while (!Pending.empty())
		{
			const auto& SyncPoint = Pending.front();
			if (SyncPoint->Status.load() != ERHIGPUSubmissionState::Canceled && !SyncPoint->bObserved)
				break;
			State->RetiredThrough.store(SyncPoint->Value, std::memory_order_release);
			Pending.pop_front();
		}
	}

	auto FRHIGPUQueueTimeline::Fail(bool bDeviceLost) -> void
	{
		std::lock_guard Lock(RecordingMutex);
		if (bClosed) return;
		bClosed = true;
		State->Failure.store(bDeviceLost ? ERHIGPUSubmissionState::DeviceLost
			: ERHIGPUSubmissionState::Failed, std::memory_order_release);
		Unassigned.clear();
		Pending.clear();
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
			&& Timeline->RetiredThrough.load(std::memory_order_acquire) >= Value.load())
			return ERHIGPUSubmissionState::Complete;
		return Failure == ERHIGPUSubmissionState::Invalid ? Current : Failure;
	}

	auto FRHIGPUSyncPoint::IsRetirementEligible() const -> bool
	{
		const auto Current = GetState();
		if (Current == ERHIGPUSubmissionState::Complete) return true;
		return Current == ERHIGPUSubmissionState::Canceled
			&& (!Timeline || Timeline->RetiredThrough.load(std::memory_order_acquire) >= Value.load());
	}

	auto FRHIGPUSyncPointBackend::GetPoint(const FRHIGPUSyncPointRef& Signal) -> FRHIGPUCompletionPoint
	{
		const auto* Timeline = Signal ? Signal->GetTimeline() : nullptr;
		return Timeline ? FRHIGPUCompletionPoint{Timeline->Queue, Signal->Value.load(std::memory_order_acquire)} : FRHIGPUCompletionPoint{};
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
