#include "Tasks/TaskScheduler.h"

#include "CoreGlobals.h"
#include "Logging/LogMacros.h"
#include "LowLevelScheduler.h"
#include "Misc/AssertionMacros.h"
#include "NamedTaskThreadInternal.h"
#include "TaskRuntime.h"
#include "TaskSchedulerInternal.h"
#include "Tasks/TaskPrivate.h"
#include "Threading/QueuedThreadPool.h"
#include "Threading/RunnableThread.h"

namespace Durin
{
	namespace
	{
		enum class ETaskSchedulerLifetime : uint8
		{
			Stopped,
			Running,
			ShuttingDown,
		};

		// Only the GameThread changes lifecycle state. Readers also snapshot non-atomic diagnostics.
		std::mutex GTaskDiagnosticsMutex;
		std::atomic<ETaskSchedulerLifetime> GTaskSchedulerLifetime = ETaskSchedulerLifetime::Stopped;
		std::chrono::steady_clock::time_point GTaskSchedulerStarted;
		constexpr double LongWaitThresholdSeconds = 0.1;

		auto RequireSchedulerGameThread() -> void
		{
			requiref(GIsGameThreadIdInitialized && IsInGameThread(), "Task scheduler lifecycle requires the GameThread.");
		}
	} // namespace

	auto FTaskScheduler::Start(const FTaskSchedulerConfig& Config) -> bool
	{
		uint32 Foreground = Config.NumForegroundWorkers, Background = Config.NumBackgroundWorkers;
		if (!Foreground && !Background)
		{
			const auto Total = std::max(2u, GetDefaultThreadPoolThreadCount());
			Foreground = std::min(2u, Total - 1);
			Background = Total - Foreground;
		}
		if (!LowLevelTasks::FScheduler::Get().StartWorkers(Foreground, Background, Config.OversubscriptionRatio)) return false;

		std::lock_guard Lock(GTaskDiagnosticsMutex);
		GTaskSchedulerStarted = std::chrono::steady_clock::now();
		OversubscriptionRatio = std::max(1.0f, Config.OversubscriptionRatio);
		TaskWarningThreshold = Config.TaskWarningThreshold;
		// Live counts drain to zero. Only history needs resetting between runs.
		check(GetActiveTaskCount() == 0 && ActiveWorkerCount == 0);
		CompletedTaskCount = 0;
		PeakTrackedTaskCount = 0;
		LongWaitCount = 0;
		LastLongWaiterName.clear();
		LastLongWaitTargetName.clear();
		LastLongWaitTargetTaskId = 0;
		LastLongWaitElapsedNanoseconds = 0;
		LastLongWaitTargetState = ETaskDiagnosticState::Invalid;
		for (auto& Storage : ExecutorStorage)
		{
			check(Storage.CurrentNodes == 0 && Storage.CurrentPendingNodes == 0 && Storage.CurrentRunningBodies == 0);
			Storage.OverloadCrossings = 0;
			Storage.PeakRunningBodies = 0;
		}
		return true;
	}

	auto FTaskScheduler::GetForAdmission(const char* TaskName) -> FTaskScheduler&
	{
		requiref(IsTaskSchedulerRunning(), "Cannot launch task '{}': the task scheduler is not running.", TaskName);
		return Get();
	}

	auto FTaskScheduler::Shutdown() -> void
	{
		GTaskSchedulerLifetime = ETaskSchedulerLifetime::ShuttingDown;
		auto Queue = GetGameQueue();
		const FTaskWaitDeadline Warning(LongWaitThresholdSeconds);
		bool bReported = false;
		while (GetActiveTaskCount() != 0)
		{
			const auto Token = Quiescence.PrepareWait();
			if (GetActiveTaskCount() == 0) break;
			if (!Queue || !Queue->PumpGameQueuesForShutdown())
			{
				// Game queue arrivals do not signal graph quiescence. Keep servicing both lanes.
				const double Timeout = Queue ? 0.001 : (bReported ? std::numeric_limits<double>::infinity() : Warning.Remaining());
				Quiescence.WaitFor(Token, Timeout);
			}
			if (!bReported && Warning.IsExpired())
			{
				ReportShutdownLongWait();
				bReported = true;
			}
		}

		LowLevelTasks::FScheduler::Get().StopWorkers();
		if (Queue)
		{
			Queue->CloseAdmission();
			Queue->PumpGameQueuesForShutdown(); // Release entries whose bodies were already claimed.
			Queue->DetachFromCurrentThread();
			Queue->Unpublish();
		}
		{
			// Finish any snapshot reading the group configuration before a restart can replace it.
			std::lock_guard Lock(GTaskDiagnosticsMutex);
			GTaskSchedulerLifetime = ETaskSchedulerLifetime::Stopped;
		}
		DURIN_DEBUG("Task scheduler shut down. (completed: {})", CompletedTaskCount.load(std::memory_order_acquire));
	}

	auto FTaskScheduler::OnTaskTerminal(Tasks::ETaskThread Target) -> void
	{
		auto& Storage = ExecutorStorage[static_cast<size_t>(Target)];
		require(Storage.CurrentNodes > 0);
		--Storage.CurrentNodes;
		check(CurrentTrackedTaskCount > 0);
		CompletedTaskCount.fetch_add(1, std::memory_order::acq_rel);
		--CurrentTrackedTaskCount;
		Quiescence.Notify();
	}

	auto FTaskScheduler::GetActiveTaskCount() const -> uint64
	{
		return CurrentTrackedTaskCount.load() + LimiterItems.load();
	}

	auto FTaskScheduler::ReportShutdownLongWait() -> void
	{
		if (GetActiveTaskCount() == 0) return;
		const auto Limited = LimiterItems.load();
		const auto Snapshot = SnapshotExecutorStorage();
		LongWaitCount.fetch_add(1, std::memory_order_acq_rel);
		auto Count = [&](Tasks::ETaskThread Target) { return Snapshot[static_cast<size_t>(Target)].CurrentNodes; };
		using enum Tasks::ETaskThread;
		DURIN_WARN("Task scheduler shutdown is waiting for accepted tasks. Remaining by executor: "
			"Worker={}, limiter items={}, GameThread={}, GameThread_Local={}, RenderThread={}, RenderThread_Local={}, RHIThread={}, RHIThread_Local={}.",
			Count(Worker), Limited, Count(GameThread), Count(GameThread_Local),
			Count(RenderThread), Count(RenderThread_Local), Count(RHIThread), Count(RHIThread_Local));
	}

	auto FTaskScheduler::GetDiagnostics(bool bInRunning) -> FTaskSchedulerDiagnostics
	{
		const auto& Workers = LowLevelTasks::FScheduler::Get();
		FTaskSchedulerDiagnostics Snapshot;
		Snapshot.ForegroundWorkerCount = Workers.GetNumForegroundWorkers();
		Snapshot.BackgroundWorkerCount = Workers.GetNumBackgroundWorkers();
		Snapshot.WorkerCount = Snapshot.ForegroundWorkerCount + Snapshot.BackgroundWorkerCount;
		Snapshot.OversubscriptionRatio = OversubscriptionRatio;
		Snapshot.ExecutorStorage = SnapshotExecutorStorage();
		Snapshot.CurrentTrackedTaskCount = CurrentTrackedTaskCount;
		Snapshot.PeakTrackedTaskCount = PeakTrackedTaskCount;
		Snapshot.LastLongWaiterName = LastLongWaiterName;
		Snapshot.LastLongWaitTargetName = LastLongWaitTargetName;
		Snapshot.LastLongWaitTargetTaskId = LastLongWaitTargetTaskId;
		Snapshot.LastLongWaitTargetState = LastLongWaitTargetState;
		Snapshot.LastLongWaitElapsedNanoseconds = LastLongWaitElapsedNanoseconds;
		Snapshot.TaskWarningThreshold = TaskWarningThreshold;
		Snapshot.QueueDepth = Workers.GetNumQueuedTasks();
		Snapshot.ActiveWorkerCount = ActiveWorkerCount.load(std::memory_order::acquire);
		Snapshot.CompletedTaskCount = CompletedTaskCount.load(std::memory_order::acquire);
		Snapshot.LongWaitCount = LongWaitCount.load(std::memory_order::acquire);
		Snapshot.bRunning = bInRunning;

		return Snapshot;
	}

	auto FTaskScheduler::RecordLongWait(const char* WaiterName, const FTaskBase& Target, ETaskDiagnosticState State, uint64 ElapsedNanoseconds) -> void
	{
		LastLongWaiterName = WaiterName ? WaiterName : "Unknown";
		LastLongWaitTargetName = Target.GetDebugName();
		LastLongWaitTargetTaskId = Target.GetTaskId();
		LastLongWaitTargetState = State;
		LastLongWaitElapsedNanoseconds = ElapsedNanoseconds;
		LongWaitCount.fetch_add(1, std::memory_order::acq_rel);
	}

	auto FTaskScheduler::RecordAdmission(Tasks::ETaskThread Target) -> bool
	{
		UpdatePeak(PeakTrackedTaskCount, ++CurrentTrackedTaskCount);
		auto& Storage = ExecutorStorage[static_cast<size_t>(Target)];
		const auto CurrentNodes = ++Storage.CurrentNodes;
		++Storage.CurrentPendingNodes;
		if (CurrentNodes == TaskWarningThreshold + 1)
		{
			const uint64 Crossings = ++Storage.OverloadCrossings;
			return (Crossings & (Crossings - 1)) == 0;
		}
		return false;
	}

	auto FTaskScheduler::SnapshotExecutorStorage() const -> decltype(FTaskSchedulerDiagnostics::ExecutorStorage)
	{
		decltype(FTaskSchedulerDiagnostics::ExecutorStorage) Result;
		for (size_t Index = 0; Index < Result.size(); ++Index)
		{
			const auto& S = ExecutorStorage[Index];
			Result[Index] = {S.CurrentNodes.load(), S.OverloadCrossings.load(), S.CurrentPendingNodes.load(),
				S.CurrentRunningBodies.load(), S.PeakRunningBodies.load()};
		}
		return Result;
	}

	auto FTaskScheduler::RecordWaitDuration(const TRefCountPtr<FTaskBase>& TaskState, const FTaskBase* Waiter,
		std::chrono::steady_clock::time_point Start) -> void
	{
		const auto Elapsed = std::chrono::steady_clock::now() - Start;
		if (Elapsed < std::chrono::duration<double>(LongWaitThresholdSeconds)) return;
		const char* WaiterName = Waiter ? Waiter->GetDebugName()
			: (GetCurrentThread() ? GetCurrentThread()->GetThreadName() : "ExternalThread");
		std::lock_guard Lock(GTaskDiagnosticsMutex);
		// A delayed waiter from an earlier run must not populate a fresh snapshot.
		if (GTaskSchedulerLifetime == ETaskSchedulerLifetime::Stopped || Start < GTaskSchedulerStarted) return;
		Get().RecordLongWait(WaiterName, *TaskState, TaskState->GetDiagnosticState(),
			std::chrono::duration_cast<std::chrono::nanoseconds>(Elapsed).count());
	}

	auto FTaskScheduler::AdmitLimiterItem(Tasks::ETaskPriority Priority) -> void
	{
		auto& Scheduler = FTaskScheduler::GetForAdmission("Limiter task");
		LowLevelTasks::FScheduler::Get().CheckWorkerPriority(Priority);
		++Scheduler.LimiterItems;
	}

	auto FTaskScheduler::RetireLimiterItem() -> void
	{
		check(LimiterItems > 0);
		--LimiterItems;
		Quiescence.Notify();
	}

	auto InitializeTaskScheduler(uint32 InNumThreads) -> bool
	{
		const uint32 Foreground = InNumThreads ? std::min(2u, InNumThreads - 1) : 0;
		return InitializeTaskScheduler(FTaskSchedulerConfig{.NumForegroundWorkers = Foreground, .NumBackgroundWorkers = InNumThreads - Foreground});
	}

	auto InitializeTaskScheduler(const FTaskSchedulerConfig& Config) -> bool
	{
		RequireSchedulerGameThread();
		if (GTaskSchedulerLifetime == ETaskSchedulerLifetime::Running)
		{
			DURIN_WARN("Task scheduler initialization ignored because it is already running.");
			return true;
		}
		if (GTaskSchedulerLifetime == ETaskSchedulerLifetime::ShuttingDown)
		{
			DURIN_ERROR("Task scheduler initialization rejected while shutdown is in progress.");
			return false;
		}
		if (Config.TaskWarningThreshold == 0)
		{
			DURIN_ERROR("Task scheduler initialization rejected because the task warning threshold must be positive.");
			return false;
		}

		auto& Scheduler = FTaskScheduler::Get();
		if (!Scheduler.Start(Config))
		{
			DURIN_ERROR("Task scheduler initialization rejected because the worker configuration is invalid.");
			return false;
		}

		GTaskSchedulerLifetime = ETaskSchedulerLifetime::Running;
		DURIN_DEBUG(
			"Task scheduler initialized: workers={} | warning threshold={}",
			LowLevelTasks::FScheduler::Get().GetNumWorkers(),
			Config.TaskWarningThreshold);
		return true;
	}

	auto InitializeGameThreadTaskExecutor(const FGameThreadTaskQueueConfig& Config) -> bool
	{
		RequireSchedulerGameThread();
		if (Config.QueuedEntriesWarningThreshold == 0 || Config.LongCallbackSeconds <= 0.0)
		{
			return false;
		}
		if (!IsTaskSchedulerRunning()) return false;
		if (GetGameQueue()) return true;
		Private::FNamedTaskThread::Open(Tasks::ETaskThread::GameThread, &Config)->AttachToCurrentThread();
		return true;
	}

	auto ShutdownTaskSystem() -> void
	{
		RequireSchedulerGameThread();
		if (IsProcessingGameThreadTasks())
		{
			DURIN_WARN("Task-system shutdown request while processing Game thread tasks was rejected.");
			return;
		}
		if (GTaskSchedulerLifetime == ETaskSchedulerLifetime::Stopped) return;
		if (GTaskSchedulerLifetime == ETaskSchedulerLifetime::ShuttingDown)
		{
			DURIN_WARN("Recursive task-system shutdown request was rejected.");
			return;
		}

		FTaskScheduler::Get().Shutdown();
	}

	auto ShutdownTaskScheduler() -> void
	{
		ShutdownTaskSystem();
	}

	auto IsTaskSchedulerRunning() -> bool
	{
		return GTaskSchedulerLifetime.load(std::memory_order_acquire) == ETaskSchedulerLifetime::Running;
	}

	auto GetTaskSchedulerWorkerCount() -> uint32
	{
		return IsTaskSchedulerRunning() ? LowLevelTasks::FScheduler::Get().GetNumWorkers() : 0;
	}

	auto GetTaskSchedulerDiagnostics() -> FTaskSchedulerDiagnostics
	{
		std::lock_guard Lock(GTaskDiagnosticsMutex);
		const auto State = GTaskSchedulerLifetime.load(std::memory_order_acquire);
		if (State == ETaskSchedulerLifetime::Stopped) return {};
		return FTaskScheduler::Get().GetDiagnostics(State == ETaskSchedulerLifetime::Running);
	}
} // namespace Durin
