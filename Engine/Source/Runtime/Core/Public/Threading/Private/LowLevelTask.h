#pragma once

#include "Threading/TaskPriority.h"
#include "Misc/CoreStd.h"

namespace Durin::LowLevelTasks
{
	class FScheduler;

	// The owner keeps this embedded delivery alive until the entry point consumes it.
	class FTask
	{
	public:
		static auto ResolvePriority(Tasks::ETaskPriority Priority) -> Tasks::ETaskPriority
		{
			return Priority == Tasks::ETaskPriority::Inherit ? ActivePriority : Priority;
		}
		auto GetPriority() const -> Tasks::ETaskPriority { return Priority; }
		using FEntry = void (*)(void*);
		template<typename T>
		FTask(T* InOwner, FEntry InEntry, Tasks::ETaskPriority InPriority)
			: Owner(InOwner), Entry(InEntry), ReleaseOwner([](void* P) { static_cast<T*>(P)->Release(); }),
			  Priority(ResolvePriority(InPriority)) {}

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
			const auto Previous = std::exchange(ActivePriority, Priority);
			Entry(Owner);
			ActivePriority = Previous;
			State.store(EState::Completed, std::memory_order_release);
			ReleaseOwner(Owner);
		}

		inline static thread_local Tasks::ETaskPriority ActivePriority = Tasks::ETaskPriority::Normal;
		void* const Owner;
		const FEntry Entry;
		const FEntry ReleaseOwner;
		const Tasks::ETaskPriority Priority;
		std::atomic<EState> State = EState::Ready;
	};
}
