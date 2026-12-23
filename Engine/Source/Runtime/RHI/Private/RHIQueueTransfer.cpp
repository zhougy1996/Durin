#include "RHIQueueTransfer.h"
#include "RHIContext.h"
#include "Experimental/RHITransition.h"

namespace Durin
{
	FRHIQueueTransfer::~FRHIQueueTransfer() = default;

	// Direct backend callers do not have a list executor. Use the pair's
	// identity for both halves and preserve validation through the wrapper.
	void IRHICommandContext::RHIReleaseQueueOwnership(const std::shared_ptr<FRHIQueueTransfer>& Transfer)
	{
		require(Transfer && Transfer->Transition);
		Transfer->Transition->ExecuteParticipant(GetHighestLevelContext(), Transfer->DirectOpen, Transfer->Transition, true);
	}

	void IRHICommandContext::RHIAcquireQueueOwnership(const std::shared_ptr<FRHIQueueTransfer>& Transfer)
	{
		require(Transfer && Transfer->Transition);
		Transfer->Transition->ExecuteParticipant(GetHighestLevelContext(), Transfer->DirectOpen, Transfer->Transition, false);
	}
}
