#pragma once

#include "CoreAPI.h"
#include "Misc/CoreStd.h"
#include "Misc/CoreTypes.h"
#include "Templates/FunctionWithContext.h"

namespace Durin::ParkingLot
{
	struct FWaitState
	{
		bool bDidWait = false;
		bool bDidWake = false;
	};

	struct FWakeState
	{
		bool bDidWake = false;
		// A nonempty bucket may contain waiters for other addresses.
		bool bHasWaitingThreads = false;
	};

	namespace Private
	{
		CORE_API auto WaitUntil(const void* Address, bool (*CanWait)(const void*), const void* Context,
			std::chrono::steady_clock::time_point Deadline) -> FWaitState;
		CORE_API auto WakeOne(const void* Address, void (*OnWake)(const void*, FWakeState), const void* Context) -> void;
	}

	// CanWait runs under the address bucket lock. Returning false skips registration.
	// Timeout cancels only a still-queued registration. If a wake already removed it,
	// the wait returns after that notification is delivered, even past the deadline.
	inline auto WaitUntil(const void* Address, TFunctionWithContext<bool()> CanWait,
		std::chrono::steady_clock::time_point Deadline) -> FWaitState
	{
		if (!CanWait) throw std::bad_function_call();
		return Private::WaitUntil(Address, CanWait.GetFunction(), CanWait.GetContext(), Deadline);
	}

	inline auto Wait(const void* Address, TFunctionWithContext<bool()> CanWait) -> FWaitState
	{
		return WaitUntil(Address, CanWait, std::chrono::steady_clock::time_point::max());
	}

	// OnWake receives the post-dequeue state under the bucket lock, including on an empty search.
	// Neither callback may reenter ParkingLot. Keep the key alive throughout the operation.
	inline auto WakeOne(const void* Address, TFunctionWithContext<void(FWakeState)> OnWake) -> void
	{
		Private::WakeOne(Address, OnWake.GetFunction(), OnWake.GetContext());
	}

	CORE_API auto WakeOne(const void* Address) -> FWakeState;
	CORE_API auto WakeAll(const void* Address) -> uint32;
}
