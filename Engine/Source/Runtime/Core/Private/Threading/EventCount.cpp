#include "Threading/Private/EventCount.h"

namespace Durin::Private
{
	namespace
	{
		struct FParkedWaiter;

		struct FParkingBucket
		{
			std::mutex Mutex;
			FParkedWaiter* Head = nullptr;
		};

		auto GetParkingBucket(const FEventCount* Event) -> FParkingBucket&
		{
			// One shared table in Core, including waits originating in other modules.
			static std::array<FParkingBucket, 64> Buckets;
			const auto Address = reinterpret_cast<std::uintptr_t>(Event) / alignof(FEventCount);
			return Buckets[(Address ^ (Address >> 7) ^ (Address >> 17)) % Buckets.size()];
		}

		// Linked and unlinked under the bucket lock. The condition variable and
		// entry live on the waiting thread until it reacquires that lock.
		struct FParkedWaiter
		{
			FParkedWaiter(FParkingBucket& Bucket, const FEventCount* InEvent)
				: Event(InEvent), Next(Bucket.Head), PreviousLink(&Bucket.Head)
			{
				if (Next) Next->PreviousLink = &Next;
				Bucket.Head = this;
			}

			~FParkedWaiter()
			{
				*PreviousLink = Next;
				if (Next) Next->PreviousLink = PreviousLink;
			}

			const FEventCount* Event;
			FParkedWaiter* Next;
			FParkedWaiter** PreviousLink;
			std::condition_variable Wake;
		};
	}

	auto FEventCount::Notify() -> void
	{
		// The RMW orders notification against PrepareWait even on weakly ordered CPUs.
		uint64 Value = Count.fetch_add(0, std::memory_order_acq_rel);
		if (!(Value & HasWaiter) || !Count.compare_exchange_strong(Value, Value + 1, std::memory_order_acq_rel)) return;

		auto& Bucket = GetParkingBucket(this);
		std::lock_guard Lock(Bucket.Mutex);
		for (auto* Waiter = Bucket.Head; Waiter; Waiter = Waiter->Next)
			if (Waiter->Event == this) Waiter->Wake.notify_one();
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

		auto& Bucket = GetParkingBucket(this);
		std::unique_lock Lock(Bucket.Mutex);
		if (Changed()) return true;
		FParkedWaiter Waiter(Bucket, this);
		if (Deadline == FClock::time_point::max())
		{
			Waiter.Wake.wait(Lock, Changed);
			return true;
		}
		return Waiter.Wake.wait_until(Lock, Deadline, Changed);
	}
}
