#include "Threading/Mutex.h"
#include "Threading/ParkingLot.h"
#include "Threading/Oversubscription.h"

namespace Durin
{
	auto FMutex::LockSlow() -> void
	{
		uint8 Current = State.load(std::memory_order_relaxed);
		for (unsigned Spins = 0;;)
		{
			if (!(Current & Locked))
			{
				if (State.compare_exchange_weak(Current, Current | Locked,
					std::memory_order_acquire, std::memory_order_relaxed)) return;
				continue;
			}
			if (!(Current & MayHaveWaiters))
			{
				if (Spins < 40)
				{
					++Spins;
					std::this_thread::yield();
					Current = State.load(std::memory_order_relaxed);
					continue;
				}
				if (!State.compare_exchange_weak(Current, Locked | MayHaveWaiters, std::memory_order_relaxed))
					continue;
			}

			LowLevelTasks::Private::FOversubscriptionAllowedScope NoCompensation(false);
			ParkingLot::Wait(this, [&] {
				return State.load(std::memory_order_relaxed) == (Locked | MayHaveWaiters);
			});
			Current = State.load(std::memory_order_relaxed);
		}
	}

	auto FMutex::WakeWaitingThread() -> void
	{
		ParkingLot::WakeOne(this, [&](ParkingLot::FWakeState Wake) {
			// A miss proves this address is empty even when another address shares the bucket.
			// New contenders must recheck the flag under this bucket lock before parking.
			if (!Wake.bDidWake || !Wake.bHasWaitingThreads)
				State.fetch_and(static_cast<uint8>(~MayHaveWaiters), std::memory_order_relaxed);
		});
	}
}
