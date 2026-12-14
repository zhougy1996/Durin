#pragma once

#include "Tasks/TaskPriority.h"
#include "Misc/AssertionMacros.h"
#include "Misc/CoreStd.h"

namespace Durin::LowLevelTasks
{
	class FScheduler;

	// One owner reference backs either a direct execution or a queued delivery.
	// Callers racing submission or inspecting state must hold their own lifetime pin.
	class FTask
	{
	public:
		static auto ResolvePriority(Tasks::ETaskPriority Priority) -> Tasks::ETaskPriority
		{
			return Priority == Tasks::ETaskPriority::Inherit ? ActivePriority : Priority;
		}
		auto GetPriority() const -> Tasks::ETaskPriority { return Priority; }

		// Init requires exclusive access and a fully retired previous delivery.
		// The caller supplies one reference before publishing the ready task.
		template<auto Method, typename T>
		auto Init(T& InOwner, Tasks::ETaskPriority InPriority) -> void
		{
			requiref(IsCompleted(), "Cannot initialize an outstanding low-level task.");
			Owner = std::addressof(InOwner);
			Entry = [](void* P) { (static_cast<T*>(P)->*Method)(); };
			ReleaseOwner = [](void* P) { static_cast<T*>(P)->Release(); };
			Priority = ResolvePriority(InPriority);
			State.store(EState::Ready, std::memory_order_release);
		}

		auto IsReady() const -> bool { return State.load(std::memory_order_relaxed) == EState::Ready; }
		auto IsCompleted() const -> bool { return State.load(std::memory_order_acquire) == EState::Completed; }

		// UE's WasExpedited also accepts ordinary completion. The queue may still
		// hold this task when the expedited entry has already returned.
		auto WasExpedited() const -> bool
		{
			const auto Current = State.load(std::memory_order_acquire);
			return Current == EState::Expedited || Current == EState::Completed;
		}

		auto TryExecute() -> bool
		{
			auto Expected = EState::Ready;
			if (!State.compare_exchange_strong(Expected, EState::Running, std::memory_order_acq_rel)) return false;
			RunEntry();
			Complete();
			return true;
		}

		auto TryExpedite() -> bool
		{
			if (!TryClaimScheduled()) return false;
			RunEntry();
			FinishExpedition(EState::Expedited);
			return true;
		}

	private:
		friend class FScheduler;
		friend struct FTaskTestHarness;
		enum class EState : uint8 { Ready, Scheduled, Running, Expediting, Expedited, Completed };
		auto TryPrepareLaunch() -> bool
		{
			auto Expected = EState::Ready;
			return State.compare_exchange_strong(Expected, EState::Scheduled, std::memory_order_acq_rel);
		}

		auto TryClaimScheduled() -> bool
		{
			auto Expected = EState::Scheduled;
			return State.compare_exchange_strong(Expected, EState::Running, std::memory_order_acquire);
		}

		// Exactly one queue consumer arrives, even if a helper claimed the entry.
		auto ExecuteTask() -> void
		{
			if (!TryClaimScheduled()) return FinishExpedition(EState::Expediting);
			RunEntry();
			Complete();
		}

		auto RunEntry() -> void
		{
			const auto Previous = std::exchange(ActivePriority, Priority);
			Entry(Owner);
			ActivePriority = Previous;
		}

		// The first arrival publishes its side of the handoff. The second
		// acquires it and alone releases the delivery reference.
		auto FinishExpedition(EState Arrival) -> void
		{
			auto Expected = EState::Running;
			if (State.compare_exchange_strong(Expected, Arrival, std::memory_order_acq_rel)) return;
			assert(Expected == (Arrival == EState::Expedited ? EState::Expediting : EState::Expedited));
			Complete();
		}

		auto Complete() -> void
		{
			const auto Release = ReleaseOwner;
			auto* Context = Owner;
			State.store(EState::Completed, std::memory_order_release);
			Release(Context);
		}

		inline static thread_local Tasks::ETaskPriority ActivePriority = Tasks::ETaskPriority::Normal;
		using FEntry = void (*)(void*);
		void* Owner = nullptr;
		FEntry Entry = nullptr;
		FEntry ReleaseOwner = nullptr;
		Tasks::ETaskPriority Priority = Tasks::ETaskPriority::Normal;
		std::atomic<EState> State = EState::Completed;
	};
}
