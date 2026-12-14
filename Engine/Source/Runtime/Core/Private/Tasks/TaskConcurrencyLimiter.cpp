#include "Tasks/TaskConcurrencyLimiter.h"
#include "LowLevelScheduler.h"
#include "Misc/AssertionMacros.h"
#include "TaskRuntime.h"
#include "TaskSchedulerInternal.h"
#include "Tasks/Private/LowLevelTask.h"
#include "Tasks/Private/TaskRefCount.h"
#include "Templates/RefCounting.h"
#include "Threading/ThreadEvent.h"

namespace Durin
{
	namespace Tasks::Private
	{
		struct FLimiterTask final : Durin::Private::FTaskRefCount
		{
			FLimiterTask(const char* InName, TMoveOnlyFunction<void(uint32)> InBody,
				std::shared_ptr<FTaskConcurrencyLimiterState> InLimiter, ETaskPriority Priority)
				: Name(InName ? InName : "Limiter task"), Body(std::move(InBody)), Limiter(std::move(InLimiter))
			{
				LowLevelTask.Init<&FLimiterTask::Execute>(*this, Priority);
				FTaskScheduler::AdmitLimiterItem(LowLevelTask.GetPriority());
			}

			auto Dispatch() -> void
			{
				// A waiter can win TryExecute between slot publication and submission.
				(void)LowLevelTasks::TryLaunch(LowLevelTask);
			}
			auto Execute() -> void;
			std::string Name;
			TMoveOnlyFunction<void(uint32)> Body;
			std::shared_ptr<FTaskConcurrencyLimiterState> Limiter;
			LowLevelTasks::FTask LowLevelTask;
			uint32 Slot = 0;
		};

		struct FTaskConcurrencyLimiterState
		{
			std::mutex Mutex;
			std::unique_ptr<FThreadEvent> CompletionEvent;
			std::deque<TRefCountPtr<FLimiterTask>> Pending;
			uint64 TaskCount = 0;
			std::vector<uint32> FreeSlots;
			std::vector<TRefCountPtr<FLimiterTask>> Scheduled;

			// Called with Mutex held. Publish the slot before launching the low-level delivery.
			auto AssignSlot(uint32 Slot) -> TRefCountPtr<FLimiterTask>
			{
				auto Task = std::move(Pending.front());
				Pending.pop_front();
				Task->Slot = Slot;
				// Reserve the delivery reference before either execution path can win.
				// LowLevelTask releases it after direct execution or queue retirement.
				Task->AddRef();
				Scheduled[Slot] = Task;
				return Task;
			}

			auto Push(const TRefCountPtr<FLimiterTask>& Item) -> void
			{
				TRefCountPtr<FLimiterTask> Next;
				{
					std::lock_guard Lock(Mutex);
					Pending.push_back(Item);
					++TaskCount;
					if (FreeSlots.empty()) return;
					const uint32 Slot = FreeSlots.back();
					FreeSlots.pop_back();
					Next = AssignSlot(Slot);
				}
				Next->Dispatch();
			}

			auto Complete(uint32 Slot) -> void
			{
				TRefCountPtr<FLimiterTask> Next;
				{
					std::lock_guard Lock(Mutex);
					Scheduled[Slot] = nullptr;
					if (Pending.empty()) FreeSlots.push_back(Slot);
					else Next = AssignSlot(Slot);
					if (--TaskCount == 0 && CompletionEvent) CompletionEvent->Trigger();
				}
				if (Next) Next->Dispatch();
			}
		};

		auto FLimiterTask::Execute() -> void
		{
			FTaskExecutionScope Scope;
			InvokeTaskBody(Name.c_str(), [&] { Body(Slot); });
			Limiter->Complete(Slot);
			Body = nullptr;
			Limiter.reset();
			FTaskScheduler::Get().RetireLimiterItem();
		}
	}

	auto Tasks::FTaskConcurrencyLimiter::PushWork(const char* Name, TMoveOnlyFunction<void(uint32)> Function) -> void
	{
		TRefCountPtr<Private::FLimiterTask> Item = new Private::FLimiterTask(Name, std::move(Function), State, Priority);
		State->Push(Item);
	}

	Tasks::FTaskConcurrencyLimiter::FTaskConcurrencyLimiter(uint32 MaxConcurrency, ETaskPriority InPriority)
	try : Priority(InPriority), State(std::make_shared<Private::FTaskConcurrencyLimiterState>())
	{
		require(MaxConcurrency > 0);
		require(Priority <= ETaskPriority::Inherit);
		State->Scheduled.resize(MaxConcurrency);
		State->FreeSlots.reserve(MaxConcurrency);
		for (uint32 Slot = MaxConcurrency; Slot != 0; --Slot) State->FreeSlots.push_back(Slot - 1);
	}
	catch (const std::bad_alloc&) { Tasks::Detail::FailTaskAllocation(); }
	Tasks::FTaskConcurrencyLimiter::~FTaskConcurrencyLimiter() = default;

	auto Tasks::FTaskConcurrencyLimiter::Wait(double TimeoutSeconds) -> bool
	{
		const auto Limiter = State;
		FThreadEvent* Completion;
		{
			std::lock_guard Lock(Limiter->Mutex);
			if (Limiter->TaskCount == 0) return true;
			if (!Limiter->CompletionEvent) Limiter->CompletionEvent = std::make_unique<FThreadEvent>();
			Completion = Limiter->CompletionEvent.get();
		}

		for (;;)
		{
			for (size_t Slot = 0; Slot < Limiter->Scheduled.size(); ++Slot)
			{
				TRefCountPtr<Private::FLimiterTask> Task;
				{
					std::lock_guard Lock(Limiter->Mutex);
					Task = std::move(Limiter->Scheduled[Slot]);
				}
				if (Task && !Task->LowLevelTask.TryExecute())
					Task->LowLevelTask.TryExpedite();
			}
			std::lock_guard Lock(Limiter->Mutex);
			if (Limiter->TaskCount == 0) break;
		}
		if (TimeoutSeconds == std::numeric_limits<double>::infinity())
		{
			Completion->Wait();
			return true;
		}
		return Completion->WaitFor(std::max(0.0, TimeoutSeconds));
	}

} // namespace Durin
