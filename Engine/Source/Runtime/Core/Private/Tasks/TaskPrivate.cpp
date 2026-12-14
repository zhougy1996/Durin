#include "Tasks/Task.h"

#include "HAL/PlatformLTS.h"
#include "Logging/LogMacros.h"
#include "LowLevelScheduler.h"
#include "Misc/AssertionMacros.h"
#include "NamedTaskThreadInternal.h"
#include "Profiling/Profiling.h"
#include "TaskRuntime.h"
#include "TaskSchedulerInternal.h"
#include "Tasks/Pipe.h"
#include "Tasks/TaskScheduler.h"
#include "Templates/GuardValue.h"
#include "Threading/ThreadEvent.h"

namespace Durin
{
	static thread_local FTaskExecutionContext GExecution;
	static std::atomic<uint64> GNextTaskId = 1;

	// Only entering another pipe changes the innermost pipe on this thread.
	FTaskExecutionScope::FTaskExecutionScope(FTaskBase& Task, Tasks::FPipe* Pipe)
		: Restore(GExecution, {&Task, Pipe ? Pipe : GExecution.Pipe}) {}

	FTaskExecutionScope::FTaskExecutionScope()
		: Restore(GExecution, {nullptr, GExecution.Pipe}) {}

	auto FTaskExecutionScope::CurrentPipe() -> Tasks::FPipe*
	{ return GExecution.Pipe; }

	FTaskBase::FTaskBase() = default;

	FTaskBase::~FTaskBase()
	{
		requiref(!Event || Subsequents.IsClosed(),
			"Task event nodes must be completed before their final reference is released.");
	}

	auto FTaskBase::IsTaskEvent() const -> bool
	{ return Event != nullptr; }

	auto FTaskBase::NotifyStateChanged() -> void
	{
		TaskProgress.fetch_add(1, std::memory_order_relaxed);
		StateChangeEvent.Notify();
	}

	auto FTaskBase::FSubsequents::PushIfNotClosed(FSubsequentRef Dependent) -> bool
	{
		if (IsClosed()) return false;
		std::lock_guard Lock(Mutex);
		if (bClosed.load(std::memory_order_relaxed)) return false;
		Entries.Push(std::move(Dependent));
		return true;
	}

	auto FTaskBase::FSubsequents::Close() -> FEntries
	{
		std::lock_guard Lock(Mutex);
		check(!bClosed.load(std::memory_order_relaxed));
		bClosed.store(true, std::memory_order_release);
		return std::move(Entries);
	}

	auto FTaskBase::AddSubsequent(FSubsequentRef Dependent) -> bool
	{
		return Subsequents.PushIfNotClosed(std::move(Dependent));
	}

	auto FTaskBase::AccountSatisfiedPrerequisites(uint32 Satisfied) -> void
	{
		requiref(!Event || !Event->Triggered.load(std::memory_order_relaxed), "Task event prerequisite registration must finish before Trigger.");
		if (Satisfied)
		{
			const uint32 Previous = NumLocks.fetch_sub(Satisfied, std::memory_order_release);
			check(Previous > Satisfied);
		}
		if (Event) NotifyStateChanged();
	}

	auto FTaskBase::TryAddPrerequisite(const TRefCountPtr<FTaskBase>& Prerequisite,
		FPrerequisites::FWriteBatch& Batch) -> bool
	try
	{
		requiref(Prerequisite.GetReference() != this, "Task {} cannot depend on itself.", GetTaskId());
		if (!Prerequisite->AddSubsequent(this)) return false;
		Batch.Push(Prerequisite);
		return true;
	}
	catch (const std::bad_alloc&) { Tasks::Detail::FailTaskAllocation(); }

	auto FTaskBase::ExecuteBody() -> void
	{
		requiref(false, "Only executable task nodes may run a task body.");
	}

	auto FTaskBase::TryMarkRunning() -> bool
	{
		uint32 Expected = 0;
		if (!NumLocks.compare_exchange_strong(Expected, ExecutionFlag + 1,
			std::memory_order_acq_rel, std::memory_order_relaxed)) return false;
		if (Target == Tasks::ETaskThread::Worker && !bInline)
			AddRef(); // Close may follow the last nested task, after the low-level scheduler retires the delivery.
		ActiveThreadId.store(FPlatformLTS::GetCurrentThreadId(), std::memory_order_relaxed);
		Prerequisites.PopAll();
		return true;
	}

	auto FTaskBase::PinOwnerQueue() const -> std::shared_ptr<Private::FNamedTaskThread>
	{ return OwnerQueue.lock(); }

	auto FTaskBase::TryRetractAndExecute(const FTaskWaitDeadline& Deadline, uint32 Depth) -> void
	{
		if (IsCompleted() || Deadline.IsExpired()) return;
		if (!IsAwaitable())
		{
			requiref(Depth != 0 || this != GExecution.Task, "A task cannot wait for itself.");
			requiref(false, "Task wait would create a dependency cycle.");
		}
		constexpr uint32 MaxRetractionDepth = 200;
		if (Depth == MaxRetractionDepth) return;

		std::shared_ptr<Private::FNamedTaskThread> Owner;
		if (IsOwnedQueueTarget(Target))
		{
			Owner = PinOwnerQueue();
			if (!Owner || Owner.get() != GetCurrentNamedThread()) return;
		}

		auto RetractDependencies = [&](FPrerequisites::FEntries Entries)
		{
			for (auto& Dependency : Entries.View())
			{
				Dependency->TryRetractAndExecute(Deadline, Depth + 1);
				Dependency = nullptr;
			}
		};
		// Check the phase under the list lock so a racing executor keeps its nested tasks.
		RetractDependencies(Prerequisites.PopAllIf([this] {
			const uint32 Locks = NumLocks.load(std::memory_order_relaxed);
			return Locks != 0 && Locks < ExecutionFlag;
		}));

		// Unlock owns event completion and inline execution.
		if (IsTaskEvent() || bInline || Deadline.IsExpired()) return;
		const bool bExecuted = Owner
			? bNamedQueuePublished.load(std::memory_order_acquire) && Owner->TryExecuteTask(*this)
			: TryExecuteTask(false);
		if (bExecuted) RetractDependencies(Prerequisites.PopAll());
	}

	auto FTaskBase::IsCompleted() const -> bool
	{
		return Subsequents.IsClosed();
	}

	auto FTaskBase::IsAwaitable() const -> bool
	{
		return ActiveThreadId.load(std::memory_order_relaxed) != FPlatformLTS::GetCurrentThreadId();
	}

	auto FTaskBase::GetDiagnosticState() const -> ETaskDiagnosticState
	{
		if (Subsequents.IsClosed()) return ETaskDiagnosticState::Completed;
		const uint32 Locks = NumLocks.load(std::memory_order_relaxed);
		if (IsTaskEvent() || Locks >= ExecutionFlag) return ETaskDiagnosticState::Running;
		// Report a task waiting only on its pipe as queued.
		if (Locks > (Pipe ? 1u : 0u)) return ETaskDiagnosticState::Waiting;
		return ETaskDiagnosticState::Queued;
	}

	auto FTaskBase::GetDebugName() const -> const char*
	{ return DebugName.c_str(); }

	auto FTaskBase::GetTaskId() const -> uint64
	{ return TaskId; }

	auto FTaskBase::GetTarget() const -> Tasks::ETaskThread
	{ return Target; }

	auto FTaskBase::Schedule(bool& bWakeWorker) -> void
	{
		if (Target == Tasks::ETaskThread::Worker)
		{
			NotifyStateChanged();
			const bool Launched = LowLevelTasks::TryLaunch(LowLevelTask, bWakeWorker);
			require(Launched);
			bWakeWorker = true;
			return; // The delivery may already have destroyed this node.
		}

		TRefCountPtr<FTaskBase> KeepAlive(this);
		auto Queue = PinOwnerQueue();
		require(Queue);
		Queue->Enqueue(KeepAlive);
		NotifyStateChanged();
	}

	auto FTaskBase::TryExecuteTask(bool bWorkerExecution) -> bool
	{
		if (!TryMarkRunning()) return false;
		auto& Host = FTaskScheduler::Get();
		Host.OnTaskBodyStarted(Target, bWorkerExecution);
		DURIN_PROFILE_CPU_ZONE_NAMED("Task.Execute");

		{
			FTaskExecutionScope Scope(*this, Pipe);
			InvokeTaskBody(GetDebugName(), [&] { ExecuteBody(); });
			Host.OnTaskBodyFinished(Target);
		}
		FinishBody();
		if (bWorkerExecution) Host.OnWorkerFinished();
		return true;
	}

	auto FTaskBase::ExecuteDelivery() -> void
	{
		TryExecuteTask(true);
	}

	namespace
	{
		constexpr uint32 MaxTaskCloseDepth = 128;
		struct FTaskCloseWork
		{
			uint32 Depth = 0;
			// An outstanding unlock keeps an ordinary task alive. The variant owns inline publishers.
			std::vector<FSubsequentRef> Pending;
		};
		thread_local FTaskCloseWork GTaskCloseWork;

		auto UnlockSubsequent(const FSubsequentRef& Entry, bool& bWakeWorker) -> void
		{
			if (const auto* Task = std::get_if<FTaskBase*>(&Entry))
			{
				TRefCountPtr<FTaskBase> Pinned = *Task;
				Pinned->Unlock(bWakeWorker);
			}
			else std::get<std::shared_ptr<FTaskSubsequent>>(Entry)->Unlock();
		}
	}

	auto FTaskBase::FinishBody() -> void
	{
		check(ActiveThreadId.load(std::memory_order_relaxed) == FPlatformLTS::GetCurrentThreadId());
		// A nested task may become the closer as soon as we release the body lock.
		ActiveThreadId.store(0, std::memory_order_relaxed);
		const uint32 Previous = NumLocks.fetch_sub(1, std::memory_order_acq_rel);
		check(Previous > ExecutionFlag);
		if (Previous == ExecutionFlag + 1) Close();
		else NotifyStateChanged();
	}

	auto FTaskBase::Close() noexcept -> void
	{
		check(NumLocks.load(std::memory_order_relaxed) == ExecutionFlag);
		auto& Work = GTaskCloseWork;
		++Work.Depth;
		TRefCountPtr<FTaskBase> Lifetime = Event ? std::move(Event->CompletionLifetime)
			: TRefCountPtr<FTaskBase>(this, /*bAddRef=*/false);
		auto SubsequentNodes = [&] {
			if (!IsOwnedQueueTarget(Target)) return Subsequents.Close();
			auto Owner = PinOwnerQueue();
			require(Owner);
			// A waiter can see Close immediately. Serialize the count change with owner shutdown.
			auto Lock = Owner->LockForCompletion();
			return Subsequents.Close();
		}();
		if (Work.Depth <= MaxTaskCloseDepth)
		{
			bool bWakeWorker = IsTaskEvent();
			for (const auto& Entry : SubsequentNodes.View()) UnlockSubsequent(Entry, bWakeWorker);
		}
		else
		{
			for (auto& Entry : SubsequentNodes.View()) Work.Pending.emplace_back(std::move(Entry));
		}
		if (Pipe) Pipe->ClearTask(*this);
		Prerequisites.PopAll();
		NotifyStateChanged();
		if (!IsTaskEvent()) FTaskScheduler::Get().OnTaskTerminal(Target);
		if (--Work.Depth == 0 && !Work.Pending.empty())
		{
			TGuardValue Draining(Work.Depth, 1u);
			std::vector<FSubsequentRef> Batch;
			while (!Work.Pending.empty())
			{
				Batch.swap(Work.Pending);
				bool bWakeWorker = true;
				for (const auto& Entry : Batch) UnlockSubsequent(Entry, bWakeWorker);
				Batch.clear();
			}
			std::vector<FSubsequentRef>().swap(Work.Pending);
		}
	}

	auto FTaskBase::Unlock() noexcept -> void
	{
		bool bWakeWorker = true;
		Unlock(bWakeWorker);
	}

	auto FTaskBase::Unlock(bool& bWakeWorker) noexcept -> void
	try
	{
		const bool HasPipe = Pipe != nullptr;
		const uint32 Previous = NumLocks.fetch_sub(1, std::memory_order_acq_rel);
		check(Previous != 0 && Previous != ExecutionFlag);
		const uint32 Remaining = Previous - 1;
		if (Remaining == ExecutionFlag) { Close(); return; }
		if (Remaining == 0 && IsTaskEvent())
		{
			NumLocks.store(ExecutionFlag, std::memory_order_relaxed);
			Close();
			return;
		}
		const bool EnteringPipe = Remaining == 1 && HasPipe;
		if (Remaining != 0 && !EnteringPipe) return;
		if (EnteringPipe)
		{
			// The predecessor may dispatch and close this task during registration.
			TRefCountPtr<FTaskBase> Registration(this);
			TRefCountPtr<FTaskBase> Predecessor(Pipe->PushIntoPipe(*this), /*bAddRef=*/false);
			if (Predecessor)
			{
				Prerequisites.Push(std::move(Predecessor));
				NotifyStateChanged();
				return;
			}
			check(NumLocks.load(std::memory_order_relaxed) == 1);
			NumLocks.store(0, std::memory_order_release);
		}
		if (bInline)
			TryExecuteTask(false);
		else Schedule(bWakeWorker);
	}
	catch (const std::bad_alloc&) { Tasks::Detail::FailTaskAllocation(); }

	Tasks::Private::FTaskHandle::~FTaskHandle() = default;
	Tasks::Private::FTaskHandle::FTaskHandle(const FTaskHandle&) noexcept = default;
	Tasks::Private::FTaskHandle::FTaskHandle(FTaskHandle&&) noexcept = default;
	auto Tasks::Private::FTaskHandle::operator=(const FTaskHandle&) noexcept -> FTaskHandle& = default;
	auto Tasks::Private::FTaskHandle::operator=(FTaskHandle&&) noexcept -> FTaskHandle& = default;
	Tasks::Private::FTaskHandle::FTaskHandle() = default;

	Tasks::Private::FTaskHandle::FTaskHandle(TRefCountPtr<FTaskBase> InState)
		: State(std::move(InState))
	{
	}

	auto Tasks::Private::FTaskHandle::IsValid() const -> bool
	{
		return State != nullptr;
	}

	auto Tasks::Private::FTaskHandle::IsCompleted() const -> bool
	{
		return !State || State->IsCompleted();
	}

	auto Tasks::Private::FTaskHandle::IsAwaitable() const -> bool
	{
		return State && State->IsAwaitable();
	}

	auto Tasks::Private::FTaskHandle::GetDebugName() const -> const char*
	{
		return State ? State->GetDebugName() : "";
	}

	auto Tasks::Private::FTaskHandle::GetTaskId() const -> uint64
	{
		return State ? State->GetTaskId() : 0;
	}

	auto FTaskBase::AddCompletionDependency(const TRefCountPtr<FTaskBase>& Parent,
		const TRefCountPtr<FTaskBase>& Child)
		-> void
	{
		require(Parent);
		requiref(Child, "Task {} cannot add an empty nested task.", Parent->GetTaskId());
		checkf(Parent.GetReference() == GExecution.Task,
			"Task {} must be open and running to add a completion dependency.", Parent->GetTaskId());
		const uint32 Previous = Parent->NumLocks.fetch_add(1, std::memory_order_relaxed);
		require(Previous < std::numeric_limits<uint32>::max());
		bool Registered;
		{
			FPrerequisites::FWriteBatch Batch(Parent->Prerequisites);
			Registered = Parent->TryAddPrerequisite(Child, Batch);
		}
		if (Registered) Parent->NotifyStateChanged();
		else Parent->Unlock();
	}

	FTaskBase::FTaskBase(const char* Name, Tasks::ETaskPriority Priority, Tasks::EExtendedTaskPriority ExtendedPriority)
		: FTaskRefCount(/*initial handle and internal reference=*/2)
		, TaskId(GNextTaskId.fetch_add(1, std::memory_order_relaxed))
		, DebugName(Name ? Name : "Task")
		, bInline(ExtendedPriority == Tasks::EExtendedTaskPriority::Inline)
	{
		using enum Tasks::EExtendedTaskPriority;
		requiref(Priority <= Tasks::ETaskPriority::Inherit, "Unsupported task priority {}.", static_cast<uint32>(Priority));
		switch (ExtendedPriority)
		{
		case None: LowLevelTask.Init<&FTaskBase::ExecuteDelivery>(*this, Priority); break;
		case Inline: break;
		case GameThreadNormalPri: Target = Tasks::ETaskThread::GameThread; break;
		case GameThreadHiPri: Target = Tasks::ETaskThread::GameThread; NamedPriority = ENamedTaskPriority::High; break;
		case GameThreadNormalPriLocalQueue: Target = Tasks::ETaskThread::GameThread_Local; break;
		case GameThreadHiPriLocalQueue: Target = Tasks::ETaskThread::GameThread_Local; NamedPriority = ENamedTaskPriority::High; break;
		case RenderThreadNormalPri: Target = Tasks::ETaskThread::RenderThread; break;
		case RenderThreadHiPri: Target = Tasks::ETaskThread::RenderThread; NamedPriority = ENamedTaskPriority::High; break;
		case RenderThreadNormalPriLocalQueue: Target = Tasks::ETaskThread::RenderThread_Local; break;
		case RenderThreadHiPriLocalQueue: Target = Tasks::ETaskThread::RenderThread_Local; NamedPriority = ENamedTaskPriority::High; break;
		case RHIThreadNormalPri: Target = Tasks::ETaskThread::RHIThread; break;
		case RHIThreadHiPri: Target = Tasks::ETaskThread::RHIThread; NamedPriority = ENamedTaskPriority::High; break;
		case RHIThreadNormalPriLocalQueue: Target = Tasks::ETaskThread::RHIThread_Local; break;
		case RHIThreadHiPriLocalQueue: Target = Tasks::ETaskThread::RHIThread_Local; NamedPriority = ENamedTaskPriority::High; break;
		default: requiref(false, "Unsupported task schedule {}.", static_cast<uint32>(ExtendedPriority));
		}
		OwnerQueue = ResolveOwnerQueue(Target, Name);
	}

	auto FTaskBase::Admit() noexcept -> void
	{
		auto& Host = FTaskScheduler::GetForAdmission(GetDebugName());
		bool bWarn;
		{
			std::shared_ptr<Private::FNamedTaskThread> Owner;
			std::unique_lock<std::mutex> OwnerLock;
			if (Target == Tasks::ETaskThread::Worker)
			{
				if (!bInline) LowLevelTasks::FScheduler::Get().CheckWorkerPriority(LowLevelTask.GetPriority());
			}
			else
			{
				Owner = PinOwnerQueue();
				requiref(Owner, "Named queue disappeared before admitting task {}.", GetTaskId());
				OwnerLock = Owner->LockForAdmission(*this);
			}
			bWarn = Host.RecordAdmission(Target);
		}
		if (bWarn)
			DURIN_WARN("Task executor {} crossed its storage threshold; valid work remains queued.", static_cast<uint32>(Target));
	}

	auto FTaskBase::InitEvent(const char* Name) -> Tasks::FTask
	{
		TaskId = GNextTaskId.fetch_add(1, std::memory_order_relaxed);
		DebugName = Name ? Name : "Task";
		Event = std::make_unique<FEventData>();
		return Tasks::FTask(this);
	}

	namespace Private
	{
		auto FTaskRuntimeAccess::CreateTaskEvent(const char* DebugName) -> Tasks::FTask
		{
			return MakeRefCount<FTaskBase>()->InitEvent(DebugName);
		}

		auto FTaskRuntimeAccess::TriggerTaskEvent(const Tasks::FTask& Task) -> void
		{
			auto State = Task.State;
			if (!State) return; // Empty/moved handles are already completed, as in UE.
			require(State->Event);
			if (State->Event->Triggered.exchange(true, std::memory_order_relaxed)) return;
			// The trigger lock publishes this pin to the last prerequisite that closes the event.
			State->Event->CompletionLifetime = State;
			State->Unlock();
		}

		auto FTaskRuntimeAccess::AddNested(const Tasks::FTask& Child) -> void
		{
			requiref(GExecution.Task, "AddNested requires a running task body.");
			FTaskBase::AddCompletionDependency(GExecution.Task, Child.State);
		}

	} // namespace Private

	auto FTaskBase::Wait() -> void
	{
		if (IsCompleted()) return;
		const FTaskWaitDeadline Never(std::numeric_limits<double>::infinity());
		auto Owner = PinOwnerQueue();
		if (!Owner || Owner.get() != GetCurrentNamedThread() || Owner->IsProcessing(Owner->GetMainThread()))
		{
			WaitImpl(Never, {});
			return;
		}
		const TRefCountPtr<FTaskBase> Target(this);
		const auto Start = std::chrono::steady_clock::now();
		TryRetractAndExecute(Never);
		if (!IsCompleted())
		{
			Private::FNamedTaskThread::WaitForTask(Owner, *this);
			check(IsCompleted());
		}
		FTaskScheduler::RecordWaitDuration(Target, GExecution.Task, Start);
	}

	auto FTaskBase::WaitImpl(const FTaskWaitDeadline& Deadline, FNamedThreadWaitTarget Queue) -> bool
	{
		if (IsCompleted()) return true;
		// Polling never executes user code or requires authority to block.
		if (Deadline.IsExpired()) return false;

		// Helping may replace the caller's handle before terminal publication.
		const TRefCountPtr<FTaskBase> TaskState(this);
		FNamedThreadWait Wait(std::move(Queue), StateChangeEvent);
		const auto WaitStartTime = std::chrono::steady_clock::now();
		std::optional<uint64> LastTaskProgress;
		bool bCompleted;
		for (;;)
		{
			// Prepare before inspecting/retracting so a concurrent enqueue, binding
			// or publication between inspection and sleep cannot be lost.
			const uint64 Observed = StateChangeEvent.PrepareWait();
			const uint64 Progress = TaskProgress.load(std::memory_order_relaxed);
			// Queue-only arrivals can be serviced until the target completes.
			// Retry targeted execution when the target itself changes.
			if (LastTaskProgress != Progress)
			{
				LastTaskProgress = Progress;
				TryRetractAndExecute(Deadline);
			}
			bCompleted = IsCompleted();
			if (bCompleted || Deadline.IsExpired()) break;
			Wait.WaitForProgress(Observed, Deadline);
		}

		FTaskScheduler::RecordWaitDuration(TaskState, GExecution.Task, WaitStartTime);
		return bCompleted;
	}

	auto Tasks::Private::FTaskHandle::TryRetractAndExecute() const -> bool
	{
		const auto Target = State;
		if (!Target) return true;
		Target->TryRetractAndExecute(FTaskWaitDeadline(std::numeric_limits<double>::infinity()));
		return Target->IsCompleted();
	}

	auto Private::FTaskRuntimeAccess::WaitWithNamedThreadSupport(const Tasks::FTask& Task, double TimeoutSeconds,
		Tasks::ETaskThread QueueThread) -> bool
	{
		return !Task.State || Task.State->WaitImpl(FTaskWaitDeadline(TimeoutSeconds), FNamedThreadWaitTarget::Current(QueueThread));
	}

	auto Tasks::Private::FTaskHandle::Wait() const -> bool
	{
		if (State) State->Wait();
		return true;
	}

	auto Tasks::Private::FTaskHandle::Wait(double TimeoutSeconds) const -> bool
	{
		return !State || State->WaitImpl(FTaskWaitDeadline(TimeoutSeconds), {});
	}

	auto Tasks::Detail::WaitCollection(TFunctionWithContext<void(FTaskEvent&)> Register, double TimeoutSeconds) -> bool
	{
		const FTaskWaitDeadline Deadline(TimeoutSeconds);
		if (Deadline.IsExpired()) return false;
		FTaskEvent Join("Wait for task collection");
		try { Register(Join); }
		catch (...)
		{
			// Already-registered edges can still unlock this join after traversal fails.
			Join.Trigger();
			throw;
		}
		Join.Trigger();
		return Join.State->WaitImpl(Deadline, {});
	}

	auto Tasks::Detail::WaitAnyCollection(size_t Count, TFunctionWithContext<FTask(size_t)> At, double TimeoutSeconds) -> int32
	{
		require(Count <= static_cast<size_t>(std::numeric_limits<int32>::max()));
		for (size_t Index = 0; Index < Count; ++Index)
			if (At(Index).IsCompleted()) return static_cast<int32>(Index);
		const FTaskWaitDeadline Deadline(TimeoutSeconds);
		if (Count == 0 || Deadline.IsExpired()) return INDEX_NONE;
		struct FSharedData
		{
			FThreadEvent Event;
			std::atomic<int32> CompletedIndex = INDEX_NONE;
		};
		struct FPublishIndex final : FTaskSubsequent
		{
			FPublishIndex(std::shared_ptr<FSharedData> InWait, int32 InIndex)
				: Wait(std::move(InWait)), Index(InIndex) {}
			auto Unlock() noexcept -> void override
			{
				Wait->CompletedIndex.store(Index, std::memory_order_release);
				Wait->Event.Trigger();
			}
			std::shared_ptr<FSharedData> Wait;
			int32 Index;
		};
		auto Wait = std::make_shared<FSharedData>();
		for (size_t Index = 0; Index < Count; ++Index)
		{
			if (Deadline.IsExpired()) return Wait->CompletedIndex.load(std::memory_order_acquire);
			const auto Task = At(Index);
			auto Publisher = std::make_shared<FPublishIndex>(Wait, static_cast<int32>(Index));
			if (!Task.State || !Task.State->AddSubsequent(Publisher)) Publisher->Unlock();
		}

		const double Remaining = Deadline.Remaining();
		if (std::isinf(Remaining)) Wait->Event.Wait();
		else if (!Wait->Event.WaitFor(Remaining)) return INDEX_NONE;
		return Wait->CompletedIndex.load(std::memory_order_acquire);
	}

} // namespace Durin
