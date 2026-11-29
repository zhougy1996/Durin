#include "Threading/ParkingLot.h"
#include "Threading/ThreadEvent.h"

namespace Durin::ParkingLot
{
	namespace
	{
		struct FParkedWaiter;

		struct FParkingBucket
		{
			std::mutex Mutex;
			FParkedWaiter* Head = nullptr;
			FParkedWaiter** TailLink = &Head;
		};

		// Core-private: waits originating in any module use the same table.
		auto GetParkingBucket(const void* Key) -> FParkingBucket&
		{
			static std::array<FParkingBucket, 64> Buckets;
			const auto Address = reinterpret_cast<std::uintptr_t>(Key);
			return Buckets[(Address ^ (Address >> 7) ^ (Address >> 17)) % Buckets.size()];
		}

		struct FParkedWaiter
		{
			auto Enqueue(FParkingBucket& Bucket, const void* Address) -> void
			{
				Event.Reset();
				Key = Address;
				Next = nullptr;
				PreviousLink = Bucket.TailLink;
				*PreviousLink = this;
				Bucket.TailLink = &Next;
			}
			auto Unlink(FParkingBucket& Bucket) -> void
			{
				*PreviousLink = Next;
				if (Next) Next->PreviousLink = PreviousLink;
				else Bucket.TailLink = PreviousLink;
				PreviousLink = nullptr;
			}

			const void* Key = nullptr;
			FParkedWaiter* Next = nullptr;
			FParkedWaiter** PreviousLink = nullptr;
			FThreadEvent Event;
		};

		thread_local bool GWaiterDestroyed = false;
		struct FThreadLocalWaiter : FParkedWaiter
		{
			~FThreadLocalWaiter() { GWaiterDestroyed = true; }
		};

		auto WaitUntilImpl(FParkedWaiter& Self, const void* Address, bool (*CanWait)(const void*), const void* Context,
			std::chrono::steady_clock::time_point Deadline) -> FWaitState
		{
			auto& Bucket = GetParkingBucket(Address);
			{
				std::lock_guard Guard(Bucket.Mutex);
				if (!CanWait(Context)) return {};
				Self.Enqueue(Bucket, Address);
			}

			if (Deadline != std::chrono::steady_clock::time_point::max())
			{
				if (Self.Event.WaitUntil(Deadline)) return {.bDidWait = true, .bDidWake = true};
				std::lock_guard Guard(Bucket.Mutex);
				if (Self.PreviousLink)
				{
					Self.Unlink(Bucket);
					return {.bDidWait = true};
				}
			}
			// Once detached, only the waker may signal this registration. Consume its
			// notification before the thread can reuse or destroy its waiter.
			Self.Event.Wait();
			return {.bDidWait = true, .bDidWake = true};
		}

		// Detached waiters remain alive until signaled. Drain outside the bucket
		// lock, including when a WakeOne callback throws after detaching a waiter.
		struct FWakeList
		{
			auto Add(FParkedWaiter* Waiter) -> void
			{
				Waiter->Next = nullptr;
				*TailLink = Waiter;
				TailLink = &Waiter->Next;
			}
			~FWakeList()
			{
				while (Head)
				{
					auto* Waiter = Head;
					Head = Waiter->Next;
					Waiter->Event.Trigger(); // Last access: the waiter may now exit.
				}
			}
			FParkedWaiter* Head = nullptr;
			FParkedWaiter** TailLink = &Head;
		};
	}

	auto Private::WaitUntil(const void* Address, bool (*CanWait)(const void*), const void* Context,
		std::chrono::steady_clock::time_point Deadline) -> FWaitState
	{
		if (GWaiterDestroyed)
		{
			// Another TLS destructor can still enter ParkingLot after our cache is gone.
			FParkedWaiter Temporary;
			return WaitUntilImpl(Temporary, Address, CanWait, Context, Deadline);
		}
		static thread_local FThreadLocalWaiter Self;
		return WaitUntilImpl(Self, Address, CanWait, Context, Deadline);
	}

	auto Private::WakeOne(const void* Address, void (*OnWake)(const void*, FWakeState), const void* Context) -> void
	{
		FWakeList Waking;
		auto& Bucket = GetParkingBucket(Address);
		std::lock_guard Guard(Bucket.Mutex);
		for (auto* Waiter = Bucket.Head; Waiter; Waiter = Waiter->Next)
		{
			if (Waiter->Key != Address) continue;
			Waiter->Unlink(Bucket);
			Waking.Add(Waiter);
			break;
		}
		if (OnWake) OnWake(Context, {.bDidWake = Waking.Head != nullptr, .bHasWaitingThreads = Bucket.Head != nullptr});
	}

	auto WakeOne(const void* Address) -> FWakeState
	{
		FWakeState Result;
		WakeOne(Address, [&](FWakeState Wake) { Result = Wake; });
		return Result;
	}

	auto WakeAll(const void* Address) -> uint32
	{
		FWakeList Waking;
		auto& Bucket = GetParkingBucket(Address);
		std::lock_guard Guard(Bucket.Mutex);
		uint32 Count = 0;
		for (auto* Waiter = Bucket.Head; Waiter;)
		{
			auto* Next = Waiter->Next;
			if (Waiter->Key == Address)
			{
				Waiter->Unlink(Bucket);
				Waking.Add(Waiter);
				++Count;
			}
			Waiter = Next;
		}
		return Count;
	}
}
