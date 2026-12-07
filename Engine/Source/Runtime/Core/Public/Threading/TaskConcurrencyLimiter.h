#pragma once

#include "Threading/Task.h"

namespace Durin::Tasks
{
	// Limits callable bodies, excluding capture destruction and nested completion. Work is
	// accepted by the scheduler immediately; no worker blocks on a permit.
	class CORE_API FTaskConcurrencyLimiter final
	{
	public:
		explicit FTaskConcurrencyLimiter(uint32 MaxConcurrency, EQueuedWorkPriority Priority = EQueuedWorkPriority::Normal);
		~FTaskConcurrencyLimiter();
		FTaskConcurrencyLimiter(const FTaskConcurrencyLimiter&) = delete;
		auto operator=(const FTaskConcurrencyLimiter&) -> FTaskConcurrencyLimiter& = delete;

		// Slot is unique among active tasks and lies in [0, MaxConcurrency).
		template<typename F>
		requires std::is_invocable_v<F&, uint32>
		auto Push(const char* Name, F&& Function) -> void
		try
		{
			const FTaskLaunchOptions Options{.ConcurrencyLimiter = State, .Priority = Priority};
			Detail::LaunchTaskImpl(Name, [Function = std::forward<F>(Function)]() mutable {
				const uint32 Slot = GetCurrentSlot();
				std::invoke(Function, Slot);
			}, Options);
		}

		catch (const std::bad_alloc&) { Detail::FailTaskAllocation(); }

		// Stop producers before waiting. The caller helps drain scheduled bodies,
		// even for Wait(0). TimeoutSeconds applies only to the final event wait.
		// The completion event is one-shot. Use a fresh limiter for a new batch.
		// A body must never wait on a limiter whose slot it holds on this stack.
		auto Wait(double TimeoutSeconds = std::numeric_limits<double>::infinity()) -> bool;

	private:
		static auto GetCurrentSlot() -> uint32;
		const EQueuedWorkPriority Priority;
		std::shared_ptr<Private::FTaskConcurrencyLimiterState> State;
	};
}
