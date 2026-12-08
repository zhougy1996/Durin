#pragma once

#include "Threading/Task.h"

namespace Durin::Tasks
{
	// Prerequisites resolve before entering the pipe. Ready tasks execute FIFO,
	// each after its predecessor completes (including nested work).
	class CORE_API FPipe final
	{
	public:
		explicit FPipe(const char* InDebugName = "Pipe");
		~FPipe();
		FPipe(const FPipe&) = delete;
		auto operator=(const FPipe&) -> FPipe& = delete;
		FPipe(FPipe&&) = delete;
		auto operator=(FPipe&&) -> FPipe& = delete;

		auto GetDebugName() const -> const char* { return DebugName; }
		auto HasWork() const -> bool;
		auto IsInContext() const -> bool;
		// Stop producers first and ensure prerequisites can progress independently.
		// Drains on any thread without helping or pumping. A task in this pipe
		// cannot drain itself. Use task Wait for dependency helping.
		auto WaitUntilEmpty(double TimeoutSeconds = std::numeric_limits<double>::infinity()) -> bool;

		template<typename F>
		auto Launch(const char* Name, F&& Function,
			ETaskPriority Priority = ETaskPriority::Default, EExtendedTaskPriority ExtendedPriority = EExtendedTaskPriority::None)
		{
			return Detail::LaunchAfter(Name, std::forward<F>(Function), std::span<const FTask>{}, Priority, ExtendedPriority, this);
		}

		template<typename F, Detail::CTaskPrerequisites R>
		auto Launch(const char* Name, F&& Function, const R& Inputs,
			ETaskPriority Priority = ETaskPriority::Default, EExtendedTaskPriority ExtendedPriority = EExtendedTaskPriority::None)
		{
			return Detail::LaunchAfter(Name, std::forward<F>(Function), Inputs, Priority, ExtendedPriority, this);
		}

	private:
		friend class Durin::FTaskBase;
		auto AddTask() -> void;
		auto RemoveTaskLocked(const FTaskBase* Task) -> void;
		const char* DebugName;
		mutable std::mutex Mutex;
		std::condition_variable Empty;
		uint64 TaskCount = 0;
		// Protected by Mutex. Close releases the tail before reporting an empty pipe.
		TRefCountPtr<FTaskBase> LastTask;
	};
}
