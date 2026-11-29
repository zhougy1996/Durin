#include "Threading/Private/EventCount.h"
#include "Threading/ParkingLot.h"

namespace Durin::Private
{
	auto FEventCount::Notify() -> void
	{
		// The RMW orders notification against PrepareWait even on weakly ordered CPUs.
		uint64 Value = Count.fetch_add(0, std::memory_order_acq_rel);
		if (!(Value & HasWaiter) || !Count.compare_exchange_strong(Value, Value + 1, std::memory_order_acq_rel)) return;

		ParkingLot::WakeAll(this);
	}

	auto FEventCount::WaitFor(uint64 Token, double TimeoutSeconds) -> bool
	{
		auto Changed = [&] { return (Count.load(std::memory_order_acquire) & ~HasWaiter) != Token; };
		if (Changed()) return true;
		if (!(TimeoutSeconds > 0)) return false;

		using FClock = std::chrono::steady_clock;
		const auto Start = FClock::now();
		const auto MaxWait = std::chrono::duration<double>(FClock::time_point::max() - Start).count();
		const auto Deadline = TimeoutSeconds >= MaxWait ? FClock::time_point::max()
			: Start + std::chrono::duration_cast<FClock::duration>(std::chrono::duration<double>(TimeoutSeconds));

		for (;;)
		{
			auto State = ParkingLot::WaitUntil(this, [&] { return !Changed(); }, Deadline);
			if (!State.bDidWait || Changed()) return true;
			if (!State.bDidWake) return false;
			// A delayed broadcast for the previous generation may have taken this waiter.
		}
	}
}
