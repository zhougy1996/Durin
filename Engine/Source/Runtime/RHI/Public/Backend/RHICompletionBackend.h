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
		RHI_API static auto GetPoint(const FRHIGPUSyncPointRef& Signal) -> FRHIGPUCompletionPoint;
		// Only the recorder or its end command may discard an unbound signal.
		RHI_API static auto CancelUnassociated(const FRHIGPUSyncPointRef& Signal) -> void;
	};

	// One backend writer serializes native submission on a queue.
	// SyncPoint observations are thread safe. Mutations must follow native acceptance;
	// cancel only after detaching every executable owner of the pending work.
	class FRHIGPUQueueTimeline final
	{
	public:
		RHI_API explicit FRHIGPUQueueTimeline(FRHIQueueId Queue);
		RHI_API ~FRHIGPUQueueTimeline();
		FRHIGPUQueueTimeline(const FRHIGPUQueueTimeline&) = delete;
		auto operator=(const FRHIGPUQueueTimeline&) -> FRHIGPUQueueTimeline& = delete;
		// Recording binds queue identity only. The payload owns the pending signal.
		RHI_API auto CreateSyncPoint() -> FRHIGPUSyncPointRef;
		// Only the unique recording owner may register or discard a signal.
		RHI_API auto RegisterSyncPoint(const FRHIGPUSyncPointRef& Signal) -> bool;
		// Publish in acceptance order. Completed callbacks may arrive out of order.
		RHI_API auto MarkSubmitted(const FRHIGPUSyncPointRef& SyncPoint) -> bool;
		RHI_API auto ObserveCompleted(const FRHIGPUSyncPointRef& SyncPoint) -> bool;
		// Alternative for a strictly FIFO backend. Use this pair exclusively on
		// that queue instead of MarkSubmitted/ObserveCompleted.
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

	private:
		auto IsPending(const FRHIGPUSyncPointRef& Signal) const -> bool;
		static auto Publish(const FRHIGPUSyncPointRef& Signal, uint64 Value) -> void;
		std::shared_ptr<FRHIGPUTimelineState> State;
		std::deque<FRHIGPUSyncPointRef> Submitted;
		uint64 NextValue = 1;
	};
}
