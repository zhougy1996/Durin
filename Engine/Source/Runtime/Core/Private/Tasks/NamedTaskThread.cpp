#include "Tasks/Private/NamedTaskThread.h"

#include "Misc/AssertionMacros.h"
#include "NamedTaskThreadInternal.h"
#include "Profiling/Profiling.h"
#include "Tasks/TaskPrivate.h"
#include "Tasks/TaskScheduler.h"
#include "Templates/AtomicSharedPtr.h"
#include "Templates/GuardValue.h"
#include "Threading/RunnableThread.h"

namespace Durin
{
	namespace
	{
		thread_local bool GExecutingGameTask = false;
	} // namespace

	namespace Private
	{
		static TAtomicSharedPtr<FNamedTaskThread> GGameQueue, GRenderQueue;
		static TAtomicSharedPtr<FNamedTaskThread> GRHIQueue;
		static auto PublishedQueue(Tasks::ETaskThread Target) -> TAtomicSharedPtr<FNamedTaskThread>&
		{
			using enum Tasks::ETaskThread;
			switch (GetNamedThreadMain(Target))
			{
			case GameThread: return GGameQueue;
			case RenderThread: return GRenderQueue;
			case RHIThread: return GRHIQueue;
			default: requiref(false, "No named queue for target {}.", static_cast<uint32>(Target));
			}
		}
		static thread_local FNamedTaskThread* GCurrentNamedThread = nullptr;

		// Queue control for an already accepted wait also works after task admission closes.
		struct FNamedTaskThread::FReturnTask final : FTaskSubsequent
		{
			FReturnTask(std::shared_ptr<FNamedTaskThread> InOwner, Tasks::ETaskThread InQueue)
				: Owner(std::move(InOwner)), Queue(InQueue) {}
			auto Unlock() -> void override;
			std::shared_ptr<FNamedTaskThread> Owner;
			Tasks::ETaskThread Queue;
		};

		struct FNamedTaskThread::FState
		{
			struct FReturnEntry {};
			using FEntry = std::variant<TRefCountPtr<FTaskBase>, TMoveOnlyFunction<void()>, FReturnEntry>;

			// The caller holds the host queue lock while inspecting or modifying priority lanes.
			struct FThreadTaskQueue
			{
				using FPriorityQueues = std::array<std::deque<FEntry>, 2>;
				FPriorityQueues Priorities;
				// State->Mutex protects the borrowed signal through Notify(). Restoring
				// the previous subscription must finish before the signal can be destroyed.
				FEventCount* Waiter = nullptr;
				// Both flags belong to the attached queue consumer.
				bool bProcessing = false;
				bool bReturnRequested = false;

				auto Count() const -> size_t
				{
					size_t Total = 0;
					for (const auto& Lane : Priorities) Total += Lane.size();
					return Total;
				}

				auto Pop(bool bServiceCommands) -> FEntry
				{
					for (auto& Lane : Priorities)
					{
						auto It = Lane.begin();
						// Task waits leave ordered commands in place for the host loop.
						if (!bServiceCommands)
							while (It != Lane.end() && std::holds_alternative<TMoveOnlyFunction<void()>>(*It)) ++It;
						if (It == Lane.end()) continue;
						auto Entry = std::move(*It);
						if (It == Lane.begin()) Lane.pop_front();
						else Lane.erase(It);
						return Entry;
					}
					return {};
				}
			};

			uint32 QueueDepth = 0;
			FThreadTaskQueue Main, Local;
			std::mutex Mutex;
			uint64 UnpublishedTaskCount = 0;
			FEventCount MainLoop;

			auto QueueFor(Tasks::ETaskThread Target) -> FThreadTaskQueue&
			{
				check(IsOwnedQueueTarget(Target));
				return IsLocalQueue(Target) ? Local : Main;
			}
		};

		auto FNamedTaskThread::FReturnTask::Unlock() -> void
		{
			auto& Destination = Owner->State->QueueFor(Queue);
			std::lock_guard Lock(Owner->State->Mutex);
			Destination.Priorities[static_cast<size_t>(ENamedTaskPriority::Normal)].emplace_back(FState::FReturnEntry{});
			if (Destination.Waiter) Destination.Waiter->Notify();
		}

		FNamedTaskThread::FNamedTaskThread(Tasks::ETaskThread Main) : MainThread(Main), State(std::make_unique<FState>()) {}
		FNamedTaskThread::~FNamedTaskThread() = default;

		auto FNamedTaskThread::Open(Tasks::ETaskThread Main) -> std::shared_ptr<FNamedTaskThread>
		{
			check(IsOwnedQueueTarget(Main) && !IsLocalQueue(Main));
			auto Queue = std::shared_ptr<FNamedTaskThread>(new FNamedTaskThread(Main));
			require(!PublishedQueue(Main).Exchange(Queue));
			return Queue;
		}

		auto FNamedTaskThread::AttachToCurrentThread() -> void
		{
			check(!GCurrentNamedThread);
			check(MainThread == Tasks::ETaskThread::GameThread ? IsInGameThread() :
				MainThread == Tasks::ETaskThread::RHIThread ? IsInRHIThread() : IsInRenderingThread());
			GCurrentNamedThread = this;
		}

		auto FNamedTaskThread::DetachFromCurrentThread() -> void
		{
			std::lock_guard Lock(State->Mutex);
			require(GCurrentNamedThread == this && !IsAcceptingTasks() && !State->Main.Count() && !State->Local.Count());
			GCurrentNamedThread = nullptr;
		}

		auto FNamedTaskThread::Unpublish() -> void
		{
			require(!IsAcceptingTasks() && PublishedQueue(MainThread).Exchange(nullptr).get() == this);
		}

		auto FNamedTaskThread::Owns(Tasks::ETaskThread Target) const -> bool
		{
			return GetNamedThreadMain(Target) == MainThread;
		}

		auto FNamedTaskThread::Enqueue(const TRefCountPtr<FTaskBase>& Task) -> void
		{
			auto& Queue = State->QueueFor(Task->GetTarget());
			const auto Priority = static_cast<size_t>(Task->GetNamedPriority());
			{
				std::lock_guard Lock(State->Mutex);
				Queue.Priorities[Priority].emplace_back(Task);
				if (MainThread == Tasks::ETaskThread::GameThread) ++State->QueueDepth;
				Task->PublishNamedQueueEntry();
				if (Queue.Waiter) Queue.Waiter->Notify();
			}
			if (MainThread != Tasks::ETaskThread::GameThread) Notify();
		}

		auto FNamedTaskThread::EnqueueCommand(TMoveOnlyFunction<void()>&& Command) -> void
		{
			bool bWakeOwner;
			{
				std::lock_guard Lock(State->Mutex);
				bWakeOwner = State->Main.Count() == 0;
				State->Main.Priorities[static_cast<size_t>(ENamedTaskPriority::Normal)].emplace_back(std::move(Command));
			}
			if (bWakeOwner) Notify();
		}

		auto FNamedTaskThread::MainWorkCount() -> size_t
		{
			std::lock_guard Lock(State->Mutex);
			return State->Main.Count();
		}

		auto FNamedTaskThread::ProcessEntry(Tasks::ETaskThread Queue, bool bServiceCommands) -> bool
		{
			check(GCurrentNamedThread == this && Owns(Queue));
			auto& Selected = State->QueueFor(Queue);
			requiref(!Selected.bProcessing, "Cannot reenter a named task queue processing loop.");
			TGuardValue Processing(Selected.bProcessing, true);
			FState::FEntry Entry;
			FTaskBase* Task = nullptr;
			{
				std::lock_guard Lock(State->Mutex);
				Entry = Selected.Pop(bServiceCommands);
				if (const auto* Node = std::get_if<TRefCountPtr<FTaskBase>>(&Entry))
				{
					Task = Node->GetReference();
					if (!Task) return false;
					if (MainThread == Tasks::ETaskThread::GameThread) --State->QueueDepth;
				}
			}
			if (Task) TryExecuteTask(*Task);
			else if (std::holds_alternative<FState::FReturnEntry>(Entry)) RequestReturn(Queue);
			else
			{
				// Host commands may pump tasks on Main. Only the host loop consumes commands.
				TGuardValue HostCommand(Selected.bProcessing, false);
				std::get<TMoveOnlyFunction<void()>>(Entry)();
			}
			return true;
		}

		auto FNamedTaskThread::IsProcessing(Tasks::ETaskThread Queue) const -> bool
		{
			check(GCurrentNamedThread == this && Owns(Queue));
			return State->QueueFor(Queue).bProcessing;
		}

		auto FNamedTaskThread::ProcessOne(Tasks::ETaskThread Queue) -> bool
		{ return ProcessEntry(Queue, false); }
		auto FNamedTaskThread::ProcessMainLoopEntry() -> bool
		{ return ProcessEntry(MainThread, true); }

		auto FNamedTaskThread::ExchangeWaiter(Tasks::ETaskThread Queue, FEventCount* Next) -> FEventCount*
		{
			check(GCurrentNamedThread == this && Owns(Queue));
			std::lock_guard Lock(State->Mutex);
			return std::exchange(State->QueueFor(Queue).Waiter, Next);
		}
		auto FNamedTaskThread::PrepareWait() const -> uint64 { return State->MainLoop.PrepareWait(); }
		auto FNamedTaskThread::Wait(uint64 Observed) const -> void
		{ State->MainLoop.WaitFor(Observed, std::numeric_limits<double>::infinity()); }
		auto FNamedTaskThread::Notify() const -> void { State->MainLoop.Notify(); }
	}

	auto GetCurrentNamedThread() -> Private::FNamedTaskThread*
	{ return Private::GCurrentNamedThread; }

	auto GetGameQueue() -> std::shared_ptr<Private::FNamedTaskThread>
	{ return Private::GGameQueue.Load(); }

	auto ResolveOwnerQueue(Tasks::ETaskThread Target, const char* Name) -> std::shared_ptr<Private::FNamedTaskThread>
	{
		auto Queue = Private::PublishedQueue(Target).Load();
		requiref(Queue, "Task '{}' requires an installed named thread owner (target {}).",
			Name ? Name : "Task", static_cast<uint32>(Target));
		return Queue;
	}

	auto Private::FNamedTaskThread::LockForAdmission(const FTaskBase& Task) -> std::unique_lock<std::mutex>
	{
		std::unique_lock Lock(State->Mutex);
		requiref(PublishedQueue(Task.GetTarget()).Load().get() == this && IsAcceptingTasks(),
			"Named queue closed or changed before admitting task {}.", Task.GetTaskId());
		++State->UnpublishedTaskCount;
		return Lock;
	}

	auto Private::FNamedTaskThread::LockForCompletion() -> std::unique_lock<std::mutex>
	{
		std::unique_lock Lock(State->Mutex);
		check(State->UnpublishedTaskCount > 0);
		--State->UnpublishedTaskCount;
		return Lock;
	}

	auto Private::FNamedTaskThread::TryExecuteTask(FTaskBase& Task) -> bool
	{
		check(GCurrentNamedThread == this && Owns(Task.GetTarget()));
		TGuardValue ExecutingGameTask(GExecutingGameTask, MainThread == Tasks::ETaskThread::GameThread);
		return Task.TryExecuteTask();
	}

	auto Private::FNamedTaskThread::ProcessThreadUntilIdle(Tasks::ETaskThread Queue) -> uint64
	{
		require(GCurrentNamedThread == this && Owns(Queue));
		DURIN_PROFILE_CPU_ZONE_NAMED("Task.ProcessThreadUntilIdle");
		uint64 ProcessedEntries = 0;
		while (ProcessOne(Queue)) ++ProcessedEntries;
		return ProcessedEntries;
	}

	auto Private::FNamedTaskThread::GetDiagnostics() const -> FGameThreadTaskQueueDiagnostics
	{
		std::lock_guard Lock(State->Mutex);
		return {
			.QueueDepth = State->QueueDepth,
			.bInstalled = true,
			.bAccepting = IsAcceptingTasks(),
		};
	}

	auto Private::FNamedTaskThread::WaitForTask(const std::shared_ptr<FNamedTaskThread>& Owner, FTaskBase& Task) -> void
	{
		const auto Queue = Owner->GetMainThread();
		auto ReturnTask = std::make_shared<FReturnTask>(Owner, Queue);
		if (!Task.AddSubsequent(ReturnTask)) ReturnTask->Unlock();
		Owner->ProcessThreadUntilRequestReturn(Queue);
	}

	auto Private::FNamedTaskThread::RequestReturn(Tasks::ETaskThread Queue) -> void
	{
		check(GCurrentNamedThread == this && IsProcessing(Queue));
		State->QueueFor(Queue).bReturnRequested = true;
	}

	auto Private::FNamedTaskThread::ProcessThreadUntilRequestReturn(Tasks::ETaskThread Queue) -> void
	{
		check(GCurrentNamedThread == this && Owns(Queue) && !IsProcessing(Queue));
		FEventCount Arrivals;
		FNamedThreadWait Wait({this, Queue}, Arrivals);
		auto& Selected = State->QueueFor(Queue);
		Selected.bReturnRequested = false;
		const FTaskWaitDeadline Never(std::numeric_limits<double>::infinity());
		while (!Selected.bReturnRequested)
		{
			const uint64 Observed = Arrivals.PrepareWait();
			Wait.WaitForProgress(Observed, Never);
		}
	}

	auto IsGameThreadAcceptingTasks() -> bool
	{
		auto Queue = Private::GGameQueue.Load();
		return Queue && Queue->IsAcceptingTasks();
	}

	auto IsProcessingGameThreadTasks() -> bool
	{
		const auto* Owner = Private::GCurrentNamedThread;
		if (!Owner || Owner->GetMainThread() != Tasks::ETaskThread::GameThread) return false;
		return GExecutingGameTask || Owner->IsProcessing(Tasks::ETaskThread::GameThread) ||
			Owner->IsProcessing(Tasks::ETaskThread::GameThread_Local);
	}

	auto ProcessThreadUntilIdle(Tasks::ETaskThread QueueThread) -> uint64
	{
		require(IsOwnedQueueTarget(QueueThread));
		auto Queue = Private::PublishedQueue(QueueThread).Load();
		return Queue ? Queue->ProcessThreadUntilIdle(QueueThread) : 0;
	}

	auto Private::FNamedTaskThread::PumpGameQueuesForShutdown() -> bool
	{
		const auto Main = ProcessThreadUntilIdle(Tasks::ETaskThread::GameThread);
		const auto Local = ProcessThreadUntilIdle(Tasks::ETaskThread::GameThread_Local);
		return Main || Local;
	}

	auto GetGameThreadTaskQueueDiagnostics() -> FGameThreadTaskQueueDiagnostics
	{
		auto Queue = Private::GGameQueue.Load();
		return Queue ? Queue->GetDiagnostics() : FGameThreadTaskQueueDiagnostics{};
	}

	auto Private::FNamedTaskThread::CloseAdmission() -> void
	{
		{
			std::lock_guard Lock(State->Mutex);
			bAcceptingTasks.store(false, std::memory_order_release);
			requiref(State->UnpublishedTaskCount == 0,
				"Named thread shutdown requires completed owner tasks (thread {}, {} unpublished).",
				static_cast<uint32>(MainThread), State->UnpublishedTaskCount);
		}
		Notify();
	}
} // namespace Durin
