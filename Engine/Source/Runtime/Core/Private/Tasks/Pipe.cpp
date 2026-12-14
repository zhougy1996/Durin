#include "Tasks/Pipe.h"

#include "Misc/AssertionMacros.h"
#include "TaskRuntime.h"
#include "Tasks/TaskPrivate.h"
#include "Threading/Private/EventCount.h"

namespace Durin
{
	Tasks::FPipe::FPipe(const char* InDebugName)
		: DebugName(InDebugName ? InDebugName : "Pipe"), EmptyEvent(std::make_shared<Durin::Private::FEventCount>()) {}

	Tasks::FPipe::~FPipe()
	{ requiref(!HasWork(), "A pipe must outlive all of its tasks."); }

	auto Tasks::FPipe::HasWork() const -> bool
	{ return TaskCount.load(std::memory_order_acquire) != 0; }

	auto Tasks::FPipe::IsInContext() const -> bool
	{ return FTaskExecutionScope::CurrentPipe() == this; }

	auto FTaskBase::SetPipe(Tasks::FPipe& InPipe) -> void
	{
		Pipe = &InPipe;
		NumLocks.fetch_add(1, std::memory_order_relaxed);
		Pipe->TaskCount.fetch_add(1, std::memory_order_acq_rel);
	}

	auto Tasks::FPipe::PushIntoPipe(FTaskBase& Task) -> FTaskBase*
	{
		Task.AddRef();
		auto* Previous = LastTask.exchange(&Task, std::memory_order_acq_rel);
		requiref(Previous != &Task, "Task {} cannot depend on itself.", Task.GetTaskId());
		if (!Previous) return nullptr;
		if (Previous->AddSubsequent(&Task)) return Previous;
		Previous->Release();
		return nullptr;
	}

	auto Tasks::FPipe::ClearTask(FTaskBase& Task) -> void
	{
		auto* Expected = &Task;
		if (LastTask.compare_exchange_strong(Expected, nullptr, std::memory_order_acq_rel))
			Task.Release();

		// Once the count reaches zero a draining owner may destroy the pipe.
		const auto Event = EmptyEvent;
		if (TaskCount.fetch_sub(1, std::memory_order_acq_rel) == 1) Event->Notify();
	}

	auto Tasks::FPipe::WaitUntilEmpty(double TimeoutSeconds) -> bool
	{
		if (!HasWork()) return true;
		if (!(TimeoutSeconds > 0)) return false;
		const FTaskWaitDeadline Deadline(TimeoutSeconds);
		do
		{
			const auto Token = EmptyEvent->PrepareWait();
			if (!HasWork()) return true;
			// ParkingLot's thread event requests worker compensation only when it blocks.
			if (!EmptyEvent->WaitFor(Token, Deadline.Remaining())) return false;
		} while (!Deadline.IsExpired());
		return !HasWork();
	}
} // namespace Durin
