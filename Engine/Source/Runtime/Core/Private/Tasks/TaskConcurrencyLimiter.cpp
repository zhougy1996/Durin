#include "Tasks/TaskConcurrencyLimiter.h"
#include "LowLevelScheduler.h"
#include "Misc/AssertionMacros.h"
#include "TaskRuntime.h"
#include "TaskSchedulerInternal.h"
#include "Tasks/Private/LowLevelTask.h"
#include "Tasks/Private/TaskRefCount.h"
#include "Templates/RefCounting.h"
#include "Threading/Private/EventCount.h"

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
			Durin::Private::FEventCount Progress;
			std::deque<TRefCountPtr<FLimiterTask>> Pending;
			std::vector<uint32> FreeSlots;
			std::vector<TRefCountPtr<FLimiterTask>> Scheduled;

			// A slot stays occupied while a helper has claimed its scheduled task.
			auto IsCompletedLocked() const -> bool { return FreeSlots.size() == Scheduled.size(); }

			auto AssignSlot(uint32 Slot, const TRefCountPtr<FLimiterTask>& Task) -> void
			{
				Task->Slot = Slot;
				// Reserve the delivery reference before either execution path can win.
				// LowLevelTask releases it after direct execution or queue retirement.
				Task->AddRef();
				Scheduled[Slot] = Task;
			}

			auto Push(const TRefCountPtr<FLimiterTask>& Item) -> void
			{
				{
					std::lock_guard Lock(Mutex);
					if (FreeSlots.empty())
					{
						Pending.push_back(Item);
						return;
					}
					AssignSlot(FreeSlots.back(), Item);
					FreeSlots.pop_back();
				}
				Item->Dispatch();
			}

			auto Complete(uint32 Slot) -> void
			{
				TRefCountPtr<FLimiterTask> Next;
				{
					std::lock_guard Lock(Mutex);
					if (Pending.empty())
					{
						Scheduled[Slot] = nullptr;
						FreeSlots.push_back(Slot);
						if (!IsCompletedLocked()) return;
					}
					else
					{
						Next = std::move(Pending.front());
						Pending.pop_front();
						AssignSlot(Slot, Next);
					}
				}
				// Wake helpers for a new handoff as well as the end of the batch.
				Progress.Notify();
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

	auto Tasks::FTaskConcurrencyLimiter::IsCompleted() const -> bool
	{
		std::lock_guard Lock(State->Mutex);
		return State->IsCompletedLocked();
	}

	auto Tasks::FTaskConcurrencyLimiter::Wait(double TimeoutSeconds) -> bool
	{
		if (!(TimeoutSeconds > 0)) return IsCompleted();
		const FTaskWaitDeadline Deadline(TimeoutSeconds);
		const auto Limiter = State;
		for (;;)
		{
			TRefCountPtr<Private::FLimiterTask> Task;
			uint64 Token = 0;
			{
				std::lock_guard Lock(Limiter->Mutex);
				if (Limiter->IsCompletedLocked()) return true;
				auto& Slots = Limiter->Scheduled;
				auto It = std::ranges::find_if(Slots, [](const auto& Item) { return bool(Item); });
				if (Deadline.IsExpired()) return false;
				if (It != Slots.end()) Task = std::move(*It);
				else Token = Limiter->Progress.PrepareWait();
			}

			if (Task)
			{
				if (!Task->LowLevelTask.TryExecute()) Task->LowLevelTask.TryExpedite();
			}
			else if (!Limiter->Progress.WaitFor(Token, Deadline.Remaining()))
			{
				return IsCompleted();
			}
		}
	}

} // namespace Durin
