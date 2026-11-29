#include "Threading/Task.h"

namespace Durin::Tasks
{
	namespace Detail
	{
		[[noreturn]] auto FailTaskAllocation() -> void
		{
			requiref(false, "Task allocation failed.");
			std::terminate();
		}
	}

	auto AddNested(const Tasks::FTask& Completion) -> void
	{
		Durin::Private::FTaskRuntimeAccess::AddNested(Completion);
	}

	FTaskEvent::FTaskEvent(const char* DebugName)
	{
		SetHandle(Durin::Private::FTaskRuntimeAccess::CreateTaskEvent(DebugName));
	}

	auto FTaskEvent::AddPrerequisites(std::span<const Durin::Tasks::FTask> Prerequisites) -> void
	{
		Durin::Private::FTaskRuntimeAccess::AddTaskEventPrerequisites(*this, Prerequisites);
	}

	auto FTaskEvent::Trigger() -> void
	{
		Durin::Private::FTaskRuntimeAccess::TriggerTaskEvent(*this);
	}

}
