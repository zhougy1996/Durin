#include "Threading/Task.h"

namespace Durin::Tasks
{
	namespace
	{
		thread_local FCancellationToken* GCurrentCancellationToken = nullptr;
	}

	FCancellationTokenScope::FCancellationTokenScope(FCancellationToken& Token)
		: FCancellationTokenScope(&Token)
	{}

	FCancellationTokenScope::FCancellationTokenScope(FCancellationToken* Token)
	{
		if (!Token || Token == GCurrentCancellationToken) return;
		checkf(!GCurrentCancellationToken, "Cannot bind a different cancellation token inside an active scope.");
		GCurrentCancellationToken = Token;
		bHasActiveScope = true;
	}

	FCancellationTokenScope::~FCancellationTokenScope()
	{
		if (bHasActiveScope) GCurrentCancellationToken = nullptr;
	}

	auto FCancellationTokenScope::GetCurrentCancellationToken() -> FCancellationToken*
	{
		return GCurrentCancellationToken;
	}

	namespace Detail
	{
		[[noreturn]] auto FailTaskAllocation() -> void
		{
			requiref(false, "Task allocation failed.");
			std::terminate();
		}

		auto AnyCollection(size_t Count, TFunctionWithContext<FTask()> Next) -> FTask
		{
			if (Count == 0) return {};
			struct FPublishAny final : FTaskSubsequent
			{
				FTaskEvent Event{"Any task completed"};
				auto Unlock() -> void override { Event.Trigger(); }
			};
			auto Publisher = std::make_shared<FPublishAny>();
			try
			{
				for (size_t Index = 0; Index < Count; ++Index)
				{
					const FTask Input = Next();
					if (!Input.IsValid() || !Durin::Private::FTaskRuntimeAccess::GetNode(Input).AddSubsequent(Publisher))
						Publisher->Unlock();
				}
			}
			catch (...)
			{
				// A throwing range may leave the event with no registered publisher.
				Publisher->Unlock();
				throw;
			}
			return Publisher->Event;
		}
	}

	auto AddNested(const Tasks::FTask& Completion) -> void
	{
		Durin::Private::FTaskRuntimeAccess::AddNested(Completion);
	}

	FTaskEvent::FTaskEvent(const char* DebugName)
		: FTaskHandle(Durin::Private::FTaskRuntimeAccess::CreateTaskEvent(DebugName))
	{
	}

	auto FTaskEvent::Trigger() -> void
	{
		Durin::Private::FTaskRuntimeAccess::TriggerTaskEvent(*this);
	}

}
