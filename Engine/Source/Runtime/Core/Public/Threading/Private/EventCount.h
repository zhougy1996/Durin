#pragma once

#include "CoreAPI.h"
#include "Misc/CoreStd.h"
#include "Misc/CoreTypes.h"

namespace Durin::Private
{
	// The low bit records interest. The remaining bits identify the generation
	// observed before the caller inspects its wait condition.
	class FEventCount
	{
	public:
		auto PrepareWait() -> uint64
		{
			return Count.fetch_or(HasWaiter, std::memory_order_acq_rel) & ~HasWaiter;
		}

		CORE_API auto Notify() -> void;
		CORE_API auto WaitFor(uint64 Token, double TimeoutSeconds) -> bool;

	private:
		static constexpr uint64 HasWaiter = 1;
		std::atomic<uint64> Count{0};
	};
}
