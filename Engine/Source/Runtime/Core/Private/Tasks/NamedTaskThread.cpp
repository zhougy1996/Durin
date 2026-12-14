#include "Tasks/Private/NamedTaskThread.h"

#include "Logging/LogMacros.h"
#include "Misc/AssertionMacros.h"
#include "NamedTaskThreadInternal.h"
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

		auto MonotonicNanoseconds() -> uint64
		{
			return static_cast<uint64>(std::chrono::duration_cast<std::chrono::nanoseconds>(
				std::chrono::steady_clock::now().time_since_epoch()
			).count());
		}
	} // namespace

	// Only the queue owner installs waiters. Nested synchronous waits restore
	// the suspended owner's subscription before it can resume queue processing.
	class FNamedQueueNotifications
	{
	public:
		auto ExchangeWaiter(Private::FEventCount* Next) -> Private::FEventCount*
		{
			std::lock_guard Lock(Mutex);
			return std::exchange(Waiter, Next);
		}

		auto NotifyArrival() -> void
		{
			std::lock_guard Lock(Mutex);
			if (Waiter) Waiter->Notify();
		}

	private:
		std::mutex Mutex;
		Private::FEventCount* Waiter = nullptr;
	};

	namespace Private
	{
		static TAtomicSharedPtr<FNamedTaskThread> GGameQueue, GRenderQueue;
		static TAtomicSharedPtr<FNamedTaskThread> GRHIQueue;
		static auto PublishedQueue(Tasks::ETaskThread Target) -> TAtomicSharedPtr<FNamedTaskThread>&
		{
			check(IsOwnedQueueTarget(Target));
			if (IsGameAffinityTarget(Target)) return GGameQueue;
			return IsRHIAffinityTarget(Target) ? GRHIQueue : GRenderQueue;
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
			using FEntry = std::variant<TRefCountPtr<FTaskBase>, TMoveOnlyFunction<void()>, FReturnTask>;

			// The caller holds the host queue lock while inspecting or modifying priority lanes.
			struct FThreadTaskQueue
			{
				using FPriorityQueues = std::array<std::deque<FEntry>, 2>;
				FPriorityQueues Priorities;
				FNamedQueueNotifications Waiters;
				// Both flags belong to the attached queue consumer.
				bool bProcessing = false;
				bool bReturnRequested = false;

				auto Count() const -> size_t
				{
					size_t Total = 0;
					for (const auto& Lane : Priorities) Total += Lane.size();
					return Total;
				}

				template<typename Predicate>
				auto PopFirst(Predicate&& CanExecute, size_t& LaneIndex) -> FEntry
				{
					for (LaneIndex = 0; LaneIndex < Priorities.size(); ++LaneIndex)
					{
						auto& Lane = Priorities[LaneIndex];
						auto It = std::ranges::find_if(Lane, CanExecute);
						if (It == Lane.end()) continue;
						auto Entry = std::move(*It);
						Lane.erase(It);
						return Entry;
					}
					return {};
				}
			};

			FGameThreadTaskQueueConfig Config;
			FGameThreadTaskQueueDiagnostics Diagnostics;
			FThreadTaskQueue Main, Local;
			std::mutex Mutex;
			uint64 UnpublishedTaskCount = 0;
			FEventCount MainLoop;

			auto QueueFor(Tasks::ETaskThread Target) -> FThreadTaskQueue&
			{
				check(IsOwnedQueueTarget(Target));
				return Target == Tasks::ETaskThread::GameThread || Target == Tasks::ETaskThread::RenderThread || Target == Tasks::ETaskThread::RHIThread ? Main : Local;
			}
		};

		auto FNamedTaskThread::FReturnTask::Unlock() -> void
		{
			auto& Destination = Owner->State->QueueFor(Queue);
			{
				std::lock_guard Lock(Owner->State->Mutex);
				Destination.Priorities[static_cast<size_t>(ENamedTaskPriority::Normal)].emplace_back(*this);
			}
			Destination.Waiters.NotifyArrival();
		}

		FNamedTaskThread::FNamedTaskThread(Tasks::ETaskThread Main) : MainThread(Main), State(std::make_unique<FState>()) {}
		FNamedTaskThread::~FNamedTaskThread() = default;

		auto FNamedTaskThread::Open(Tasks::ETaskThread Main, const FGameThreadTaskQueueConfig* Config) -> std::shared_ptr<FNamedTaskThread>
		{
			check(Main == Tasks::ETaskThread::RenderThread || Main == Tasks::ETaskThread::RHIThread || (Main == Tasks::ETaskThread::GameThread && Config));
			auto Queue = std::shared_ptr<FNamedTaskThread>(new FNamedTaskThread(Main));
			if (Config) Queue->State->Config = *Config;
			require(!PublishedQueue(Main).Exchange(Queue));
			return Queue;
		}

		auto FNamedTaskThread::AttachToCurrentThread() -> void
		{
			check(!GCurrentNamedThread);
			check(IsGameAffinityTarget(MainThread) ? IsInGameThread() : (IsRHIAffinityTarget(MainThread) ? IsInRHIThread() : IsInRenderingThread()));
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
			return IsOwnedQueueTarget(Target) && &PublishedQueue(Target) == &PublishedQueue(MainThread);
		}

		auto FNamedTaskThread::Enqueue(const TRefCountPtr<FTaskBase>& Task) -> void
		{
			auto& Queue = State->QueueFor(Task->GetTarget());
			const auto Priority = static_cast<size_t>(Task->GetNamedPriority());
			bool bReport = false;
			{
				std::lock_guard Lock(State->Mutex);
				Queue.Priorities[Priority].emplace_back(Task);
				if (IsGameAffinityTarget(MainThread))
				{
					auto& Diagnostics = State->Diagnostics;
					const auto& Config = State->Config;
					const bool bCrossedThreshold = Diagnostics.QueueDepth == Config.QueuedEntriesWarningThreshold;
					++Diagnostics.QueueDepth;
					++Diagnostics.PriorityDepths[Priority];
					++Diagnostics.AcceptedCount;
					Diagnostics.PeakQueueDepth = std::max(Diagnostics.PeakQueueDepth, Diagnostics.QueueDepth);
					if (bCrossedThreshold)
					{
						const auto Crossings = ++Diagnostics.OverloadCrossings;
						bReport = (Crossings & (Crossings - 1)) == 0;
					}
				}
				Task->PublishNamedQueueEntry();
			}
			Queue.Waiters.NotifyArrival();
			if (!IsGameAffinityTarget(MainThread)) Notify();
			if (bReport) DURIN_WARN("Game thread task queue depth exceeded the configured entry threshold.");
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

		auto FNamedTaskThread::ProcessEntry(Tasks::ETaskThread Queue, bool bServiceCommands, uint64* ExecutedCallbacks) -> bool
		{
			check(GCurrentNamedThread == this && Owns(Queue));
			auto& Selected = State->QueueFor(Queue);
			requiref(!Selected.bProcessing, "Cannot reenter a named task queue processing loop.");
			TGuardValue Processing(Selected.bProcessing, true);
			FState::FEntry Entry;
			FTaskBase* Task = nullptr;
			{
				std::lock_guard Lock(State->Mutex);
				size_t LaneIndex;
				Entry = Selected.PopFirst([&](const auto& Candidate) {
					return bServiceCommands || !std::holds_alternative<TMoveOnlyFunction<void()>>(Candidate);
				}, LaneIndex);
				if (const auto* Node = std::get_if<TRefCountPtr<FTaskBase>>(&Entry))
				{
					Task = Node->GetReference();
					if (!Task) return false;
				}
				if (Task && IsGameAffinityTarget(MainThread))
				{
					auto& Diagnostics = State->Diagnostics;
					--Diagnostics.QueueDepth;
					--Diagnostics.PriorityDepths[LaneIndex];
				}
			}
			if (Task)
			{
				const bool bExecuted = TryExecuteTask(*Task);
				if (bExecuted && ExecutedCallbacks) ++*ExecutedCallbacks;
			}
			else if (std::holds_alternative<FReturnTask>(Entry)) RequestReturn(Queue);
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
			check(GCurrentNamedThread == this);
			return State->QueueFor(Queue).Waiters.ExchangeWaiter(Next);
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

	auto ResolveOwnerQueue(Tasks::ETaskThread& Target, const char* Name) -> std::shared_ptr<Private::FNamedTaskThread>
	{
		using enum Tasks::ETaskThread;
		if (IsRHIAffinityTarget(Target))
		{
			if (auto Queue = Private::GRHIQueue.Load()) return Queue;
			requiref(Target == RHIThread, "RHI local task requires an active RHI owner.");
			Target = RenderThread;
		}
		if (IsRenderAffinityTarget(Target))
		{
			if (auto Queue = Private::GRenderQueue.Load()) return Queue;
			requiref(Target == RenderThread, "Task {} requires an active render queue.", Name ? Name : "Task");
			Target = GameThread;
		}
		if (IsGameAffinityTarget(Target))
		{
			auto Queue = Private::GGameQueue.Load();
			requiref(Queue, "Task requires an initialized game-thread executor.");
			return Queue;
		}
		return {};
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
		const bool bGame = IsGameAffinityTarget(MainThread);
		TGuardValue ExecutingGameTask(GExecutingGameTask, bGame);
		const bool bCollectTiming = bGame && State->Config.bCollectQueueTimings;
		const auto Start = bCollectTiming ? MonotonicNanoseconds() : 0;
		if (!Task.TryExecuteTask(false)) return false;
		if (bCollectTiming)
		{
			const auto Elapsed = MonotonicNanoseconds() - Start;
			if (Elapsed >= static_cast<uint64>(State->Config.LongCallbackSeconds * 1e9))
			{
				std::lock_guard Lock(State->Mutex);
				++State->Diagnostics.LongCallbackCount;
			}
		}
		return true;
	}

	auto Private::FNamedTaskThread::ProcessThreadUntilIdle(Tasks::ETaskThread Queue) -> uint64
	{
		require(GCurrentNamedThread == this && Owns(Queue));
		const bool bGame = IsGameAffinityTarget(MainThread);
		const bool bCollectTiming = bGame && State->Config.bCollectQueueTimings;
		const uint64 Start = bCollectTiming ? MonotonicNanoseconds() : 0;
		uint64 ProcessedEntries = 0;
		uint64 ExecutedCallbacks = 0;
		while (ProcessEntry(Queue, false, bGame ? &ExecutedCallbacks : nullptr)) ++ProcessedEntries;
		if (bGame)
		{
			const uint64 Elapsed = bCollectTiming ? MonotonicNanoseconds() - Start : 0;
			std::lock_guard Lock(State->Mutex);
			++State->Diagnostics.PumpCount;
			State->Diagnostics.PumpedCallbackCount += ExecutedCallbacks;
			if (bCollectTiming) State->Diagnostics.PumpTimeNanoseconds += Elapsed;
		}
		return ProcessedEntries;
	}

	auto Private::FNamedTaskThread::GetDiagnostics() const -> FGameThreadTaskQueueDiagnostics
	{
		std::lock_guard Lock(State->Mutex);
		auto Result = State->Diagnostics;
		Result.bInstalled = true;
		Result.bAccepting = IsAcceptingTasks();
		return Result;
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
