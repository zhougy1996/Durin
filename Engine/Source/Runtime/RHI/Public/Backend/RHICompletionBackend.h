#pragma once

#include "CoreMinimal.h"
#include "RHICompletion.h"

// Backend implementation seam. Do not include from RHI/renderer consumer APIs.
namespace Durin
{
	// A GPU timeline coordinate, never a CPU replay serial or graph pass index.
	struct FRHIGPUCompletionPoint final
	{
		FRHIQueueId Queue;
		uint64 Value = 0;
		auto operator==(const FRHIGPUCompletionPoint&) const -> bool = default;
	};

	class FRHIGPUSyncPointBackend final
	{
	public:
		static auto IsRegistered(const FRHIGPUSyncPointRef& Signal) -> bool
		{
			return Signal && Signal->GetTimeline();
		}
		RHI_API static auto GetPoint(const FRHIGPUSyncPointRef& Signal) -> FRHIGPUCompletionPoint;
		// Only executable recording leases may cancel an unassociated recording.
		RHI_API static auto CancelUnassociated(const FRHIGPUSyncPointRef& Signal) -> void;
	};

	// One backend writer serializes reservations and native submission on a queue.
	// SyncPoint observations are thread safe. Mutations must follow native acceptance;
	// cancel only after detaching every executable owner of the pending work.
	class FRHIGPUQueueTimeline final
	{
	public:
		RHI_API explicit FRHIGPUQueueTimeline(FRHIQueueId Queue);
		RHI_API ~FRHIGPUQueueTimeline();
		FRHIGPUQueueTimeline(const FRHIGPUQueueTimeline&) = delete;
		auto operator=(const FRHIGPUQueueTimeline&) -> FRHIGPUQueueTimeline& = delete;
		// Recording allocates identity and queue authority only. One submission owner
		// assigns physical values in validated queue order before native submission.
		RHI_API auto CreateSyncPoint() -> FRHIGPUSyncPointRef;
		// Only the unique recording owner may register or discard a signal.
		RHI_API auto RegisterSyncPoint(const FRHIGPUSyncPointRef& Signal) -> bool;
		RHI_API auto AssignTimelineValue(const FRHIGPUSyncPointRef& Signal) -> bool;
		RHI_API auto AppendUnassignedUses(FRHIRetirementPrerequisites& Uses) const -> void;
		// Convenience for callers that already own an ordered submission position.
		RHI_API auto Reserve() -> FRHIGPUSyncPointRef;
		RHI_API auto CanSubmit(const FRHIGPUSyncPointRef& SyncPoint) const -> bool;
		// Read-only preflight of an ordered prefix of outstanding reservations.
		// Submitted/canceled holes are allowed; missing pending work is not.
		RHI_API auto CanSubmitBatch(std::span<const FRHIGPUSyncPointRef> SyncPoints) const -> bool;
		RHI_API auto MarkSubmitted(const FRHIGPUSyncPointRef& SyncPoint) -> bool;
		RHI_API auto ObserveCompleted(const FRHIGPUSyncPointRef& SyncPoint) -> bool;
		// Alternative for a strictly FIFO backend. Use this pair exclusively on
		// that queue instead of AssignTimelineValue/MarkSubmitted/ObserveCompleted.
		// Accept unassigned signals after native success. A single consumer retires
		// them in order. Fail must exclude both writers.
		RHI_API auto MarkSubmittedInOrder(const FRHIGPUSyncPointRef& Signal, uint64 Value,
			std::span<const FRHIGPUSyncPointRef> Additional = {}) -> bool;
		RHI_API auto GetCompletedValue() const -> uint64;
		RHI_API auto ObserveCompletedInOrder(const FRHIGPUSyncPointRef& Signal) -> bool;
		RHI_API auto Cancel(const FRHIGPUSyncPointRef& SyncPoint) -> bool;
		// Failure closes admission; outstanding metadata becomes terminal without
		// granting normal retirement. Native owners require backend teardown.
		RHI_API auto Fail(bool bDeviceLost = false) -> void;
		RHI_API auto Owns(const FRHIGPUSyncPointRef& SyncPoint) const -> bool;
		auto GetPendingCount() const -> size_t
		{
			std::lock_guard Lock(RecordingMutex);
			return Pending.size() + Unassigned.size();
		}

	private:
		auto AdvanceRetirement() -> void;
		std::shared_ptr<FRHIGPUTimelineState> State;
		std::deque<FRHIGPUSyncPointRef> Pending;
		mutable std::mutex RecordingMutex;
		std::unordered_map<FRHIGPUSyncPoint*, FRHIGPUSyncPointRef> Unassigned;
		uint64 NextValue = 1;
		bool bClosed = false;
	};

}
