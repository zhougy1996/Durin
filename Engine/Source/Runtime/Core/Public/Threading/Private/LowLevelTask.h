#pragma once

#include "Threading/QueuedWorkPriority.h"
#include "Misc/CoreStd.h"

namespace Durin::LowLevelTasks
{
	class FScheduler;

	// The owner keeps this embedded delivery alive until the entry point consumes it.
	class FTask
	{
	public:
		using FEntry = void (*)(void*);
		template<typename T>
		FTask(T* InOwner, FEntry InEntry, EQueuedWorkPriority InPriority)
			: Owner(InOwner), Entry(InEntry), ReleaseOwner([](void* P) { static_cast<T*>(P)->Release(); }),
			  Priority(InPriority) {}

	private:
		friend class FScheduler;
		enum class EState : uint8 { Ready, Scheduled, Running, Completed };
		auto TryPrepareLaunch() -> bool
		{
			auto Expected = EState::Ready;
			return State.compare_exchange_strong(Expected, EState::Scheduled, std::memory_order_release);
		}

		// A queue hands each published delivery to exactly one consumer. A waiter
		// can claim the owner's body independently without retiring this delivery.
		auto ExecuteTask() -> void
		{
			State.store(EState::Running, std::memory_order_relaxed);
			Entry(Owner);
			State.store(EState::Completed, std::memory_order_release);
			ReleaseOwner(Owner);
		}

		void* const Owner;
		const FEntry Entry;
		const FEntry ReleaseOwner;
		const EQueuedWorkPriority Priority;
		std::atomic<EState> State = EState::Ready;
	};
}
