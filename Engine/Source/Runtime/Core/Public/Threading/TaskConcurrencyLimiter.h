#pragma once

#include "Threading/Task.h"
#include "Templates/MoveOnlyFunction.h"

namespace Durin::Tasks
{
	namespace Private { struct FTaskConcurrencyLimiterState; }

	// Limits low-level callable bodies, excluding capture destruction. Work is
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
			PushWork(Name, std::forward<F>(Function));
		}

		catch (const std::bad_alloc&) { Detail::FailTaskAllocation(); }

		// Stop producers before waiting. The caller helps drain scheduled bodies,
		// even for Wait(0). TimeoutSeconds applies only to the final event wait.
		// The completion event is one-shot. Use a fresh limiter for a new batch.
		// A body must never wait on a limiter whose slot it holds on this stack.
		auto Wait(double TimeoutSeconds = std::numeric_limits<double>::infinity()) -> bool;

	private:
		auto PushWork(const char* Name, TMoveOnlyFunction<void(uint32)> Function) -> void;
		const EQueuedWorkPriority Priority;
		std::shared_ptr<Private::FTaskConcurrencyLimiterState> State;
	};
}
