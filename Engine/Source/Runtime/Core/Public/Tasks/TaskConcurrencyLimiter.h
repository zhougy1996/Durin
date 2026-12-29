#pragma once

#include "Tasks/Task.h"
#include "Templates/MoveOnlyFunction.h"

namespace Durin::Tasks
{
	namespace Private { struct FTaskConcurrencyLimiterState; }

	// Limits concurrent bodies. Accepted work survives the limiter handle.
	// Execution order is unspecified.
	class CORE_API FTaskConcurrencyLimiter final
	{
	public:
		explicit FTaskConcurrencyLimiter(uint32 MaxConcurrency, ETaskPriority Priority = ETaskPriority::Normal);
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

		// Stop producers before joining a batch. Completion covers returned bodies,
		// not capture retirement. This query never executes work.
		auto IsCompleted() const -> bool;

		// Only the owner should join, outside this limiter's bodies and capture destructors.
		// Nonpositive timeouts poll. A helping wait cannot interrupt a body it starts.
		auto Wait(double TimeoutSeconds = std::numeric_limits<double>::infinity()) -> bool;

	private:
		auto PushWork(const char* Name, TMoveOnlyFunction<void(uint32)> Function) -> void;
		const ETaskPriority Priority;
		std::shared_ptr<Private::FTaskConcurrencyLimiterState> State;
	};
}
