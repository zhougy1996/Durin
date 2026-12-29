#pragma once

#include "Diagnostics/ProcessCrashContext.h"

namespace Durin::Testing
{
	// Only for tests running one logger. Observe dispatch without consuming the batch.
	inline auto WaitForLogDispatch() -> bool
	{
		const auto Sequence = ReadProcessCrashContext().LastAcceptedLogSequence;
		const auto Deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
		while (ReadProcessCrashContext().LastProcessedLogSequence < Sequence)
		{
			if (std::chrono::steady_clock::now() >= Deadline) return false;
			std::this_thread::sleep_for(std::chrono::milliseconds(1));
		}
		return true;
	}
}
