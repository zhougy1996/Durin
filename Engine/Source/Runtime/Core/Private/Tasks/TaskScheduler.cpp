#include "Tasks/TaskScheduler.h"

#include "CoreGlobals.h"
#include "Logging/LogMacros.h"
#include "LowLevelScheduler.h"
#include "Misc/AssertionMacros.h"
#include "NamedTaskThreadInternal.h"
#include "TaskRuntime.h"
#include "TaskSchedulerInternal.h"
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

		// Serialize configuration reads with the GameThread replacing worker groups across runs.
		std::mutex GTaskConfigMutex;
		std::atomic<ETaskSchedulerLifetime> GTaskSchedulerLifetime = ETaskSchedulerLifetime::Stopped;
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

		std::lock_guard Lock(GTaskConfigMutex);
		OversubscriptionRatio = std::max(1.0f, Config.OversubscriptionRatio);
		TaskWarningThreshold = Config.TaskWarningThreshold;
		check(GetActiveTaskCount() == 0);
		for (auto& Storage : ExecutorStorage)
		{
			check(Storage.CurrentNodes == 0);
			Storage.OverloadCrossings = 0;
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
			std::lock_guard Lock(GTaskConfigMutex);
			GTaskSchedulerLifetime = ETaskSchedulerLifetime::Stopped;
		}
		DURIN_DEBUG("Task scheduler shut down.");
	}

	auto FTaskScheduler::OnTaskTerminal(Tasks::ETaskThread Target) -> void
	{
		auto& Storage = ExecutorStorage[static_cast<size_t>(Target)];
		require(Storage.CurrentNodes > 0);
		--Storage.CurrentNodes;
		check(CurrentTrackedTaskCount > 0);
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
		auto Count = [this](Tasks::ETaskThread Target) { return ExecutorStorage[static_cast<size_t>(Target)].CurrentNodes.load(); };
		using enum Tasks::ETaskThread;
		DURIN_WARN("Task scheduler shutdown is waiting for accepted tasks. Remaining by executor: "
			"Worker={}, limiter items={}, GameThread={}, GameThread_Local={}, RenderThread={}, RenderThread_Local={}, RHIThread={}, RHIThread_Local={}.",
			Count(Worker), Limited, Count(GameThread), Count(GameThread_Local),
			Count(RenderThread), Count(RenderThread_Local), Count(RHIThread), Count(RHIThread_Local));
	}

	auto FTaskScheduler::GetConfig() const -> FTaskSchedulerConfig
	{
		const auto& Workers = LowLevelTasks::FScheduler::Get();
		return {Workers.GetNumForegroundWorkers(), Workers.GetNumBackgroundWorkers(), OversubscriptionRatio, TaskWarningThreshold};
	}

	auto FTaskScheduler::GetExecutorDiagnostics(Tasks::ETaskThread Target) const -> FTaskExecutorDiagnostics
	{
		const auto Index = static_cast<size_t>(Target);
		require(Index < ExecutorStorage.size());
		const auto& Storage = ExecutorStorage[Index];
		return {Storage.CurrentNodes.load(), Storage.OverloadCrossings.load()};
	}

	auto FTaskScheduler::RecordAdmission(Tasks::ETaskThread Target) -> bool
	{
		++CurrentTrackedTaskCount;
		auto& Storage = ExecutorStorage[static_cast<size_t>(Target)];
		const auto CurrentNodes = ++Storage.CurrentNodes;
		if (CurrentNodes == TaskWarningThreshold + 1)
		{
			const uint64 Crossings = ++Storage.OverloadCrossings;
			return (Crossings & (Crossings - 1)) == 0;
		}
		return false;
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
		if (Config.QueuedEntriesWarningThreshold == 0) return false;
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

	auto GetTaskSchedulerConfig() -> std::optional<FTaskSchedulerConfig>
	{
		std::lock_guard Lock(GTaskConfigMutex);
		if (GTaskSchedulerLifetime == ETaskSchedulerLifetime::Stopped) return std::nullopt;
		return FTaskScheduler::Get().GetConfig();
	}

	auto GetTrackedTaskCount() -> uint64
	{
		return FTaskScheduler::Get().GetTrackedTaskCount();
	}

	auto GetWorkerQueueDepth() -> uint32
	{
		return LowLevelTasks::FScheduler::Get().GetNumQueuedTasks();
	}

	auto GetTaskExecutorDiagnostics(Tasks::ETaskThread Target) -> FTaskExecutorDiagnostics
	{
		if (GTaskSchedulerLifetime == ETaskSchedulerLifetime::Stopped) return {};
		return FTaskScheduler::Get().GetExecutorDiagnostics(Target);
	}
} // namespace Durin
