#pragma once

#include "DynamicRHI.h"
#include "RHIGlobals.h"
#include "RHICompletion.h"

namespace Durin::Testing
{
	// A replay fence can finish before the submission thread publishes the point.
	inline auto WaitForGPUCompletion(const FRHIGPUSyncPointRef& Point) -> ERHIGPUWaitResult
	{
		using namespace std::chrono;
		const auto Deadline = steady_clock::now() + seconds(1);
		while (Point.GetState() == ERHIGPUSubmissionState::Pending)
		{
			if (steady_clock::now() >= Deadline) return ERHIGPUWaitResult::Timeout;
			std::this_thread::sleep_for(milliseconds(1));
		}
		const auto Remaining = duration_cast<nanoseconds>(Deadline - steady_clock::now());
		return GDynamicRHI->RHIWaitForCompletion(Point, Remaining > nanoseconds::zero() ? Remaining.count() : 0);
	}
}
