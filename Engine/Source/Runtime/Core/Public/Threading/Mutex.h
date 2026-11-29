#pragma once

#include "CoreAPI.h"
#include "Misc/CoreStd.h"
#include "Misc/CoreTypes.h"

namespace Durin
{
	inline constexpr struct FAcquireLock final { explicit FAcquireLock() = default; } AcquireLock;

	// One-byte, non-recursive mutex. Contending threads may acquire ahead of parked waiters.
	class FMutex final
	{
	public:
		constexpr FMutex() = default;
		constexpr explicit FMutex(FAcquireLock) : State(Locked) {}
		FMutex(const FMutex&) = delete;
		auto operator=(const FMutex&) -> FMutex& = delete;

		[[nodiscard]] auto IsLocked() const -> bool { return (State.load(std::memory_order_relaxed) & Locked) != 0; }
		[[nodiscard]] auto TryLock() -> bool
		{
			uint8 Expected = State.load(std::memory_order_relaxed);
			return !(Expected & Locked) && State.compare_exchange_strong(Expected, Expected | Locked,
				std::memory_order_acquire, std::memory_order_relaxed);
		}
		auto Lock() -> void
		{
			uint8 Expected = 0;
			if (!State.compare_exchange_weak(Expected, Locked, std::memory_order_acquire, std::memory_order_relaxed))
				LockSlow();
		}
		auto Unlock() -> void
		{
			if (State.fetch_sub(Locked, std::memory_order_release) & MayHaveWaiters) WakeWaitingThread();
		}

		auto lock() -> void { Lock(); }
		auto try_lock() -> bool { return TryLock(); }
		auto unlock() -> void { Unlock(); }

	private:
		static constexpr uint8 Locked = 1;
		static constexpr uint8 MayHaveWaiters = 2;
		std::atomic<uint8> State{0};
		CORE_API auto LockSlow() -> void;
		CORE_API auto WakeWaitingThread() -> void;
	};
}
