#pragma once

#include "Misc/CoreStd.h"
#include "Tasks/Private/LowLevelTask.h"

namespace Durin::LowLevelTasks
{
	// Each successful launch requires exactly one queue consumer, even if a helper runs the body.
	class FTaskDelivery final
	{
	public:
		static auto TryPrepareLaunch(FTask& Task) -> bool
		{
			auto Expected = FTask::EState::Ready;
			return Task.State.compare_exchange_strong(Expected, FTask::EState::Scheduled, std::memory_order_acq_rel);
		}

		static auto Execute(FTask& Task) -> void
		{
			if (!Task.TryClaimScheduled()) return Task.FinishExpedition(FTask::EState::Expediting);
			Task.RunEntry();
			Task.Complete();
		}
	};
}
