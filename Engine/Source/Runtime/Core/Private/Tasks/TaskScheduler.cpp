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
		check(GetActiveTaskCount() == 0);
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
		if (GetActiveTaskCount() != 0)
		{
			// A worker can wait for either Game lane without retiring its own task.
			FNamedThreadWait Main({Queue.get(), Tasks::ETaskThread::GameThread}, Quiescence);
			FNamedThreadWait Local({Queue.get(), Tasks::ETaskThread::GameThread_Local}, Quiescence);
			const FTaskWaitDeadline Warning(LongWaitThresholdSeconds);
			bool bReported = false;
			for (;;)
			{
				const auto Token = Quiescence.PrepareWait();
				if (GetActiveTaskCount() == 0) break;
				if (!Queue || !Queue->PumpGameQueuesForShutdown())
					Quiescence.WaitFor(Token, bReported ? std::numeric_limits<double>::infinity() : Warning.Remaining());
				if (!bReported && Warning.IsExpired())
				{
					ReportShutdownLongWait();
					bReported = true;
				}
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
		GTaskSchedulerLifetime = ETaskSchedulerLifetime::Stopped;
		DURIN_DEBUG("Task scheduler shut down.");
	}

	auto FTaskScheduler::OnTaskTerminal(Tasks::ETaskThread Target) -> void
	{
		auto& Count = ExecutorTaskCounts[static_cast<size_t>(Target)];
		require(Count > 0);
		if (--Count == 0) Quiescence.Notify();
	}

	auto FTaskScheduler::GetActiveTaskCount() const -> uint64
	{
		// Once admission closes, dispatch of accepted work cannot increase these counts.
		uint64 Count = LimiterItems.load();
		for (const auto& Nodes : ExecutorTaskCounts)
			Count += Nodes.load();
		return Count;
	}

	auto FTaskScheduler::ReportShutdownLongWait() -> void
	{
		if (GetActiveTaskCount() == 0) return;
		const auto Count = [this](Tasks::ETaskThread Target) {
			return ExecutorTaskCounts[static_cast<size_t>(Target)].load();
		};
		using enum Tasks::ETaskThread;
		DURIN_WARN("Task scheduler shutdown is waiting for accepted tasks. Remaining by executor: "
			"Worker={}, limiter items={}, GameThread={}, GameThread_Local={}, RenderThread={}, RenderThread_Local={}, RHIThread={}, RHIThread_Local={}.",
			Count(Worker), LimiterItems.load(), Count(GameThread), Count(GameThread_Local),
			Count(RenderThread), Count(RenderThread_Local), Count(RHIThread), Count(RHIThread_Local));
	}

	auto FTaskScheduler::RecordAdmission(Tasks::ETaskThread Target) -> void
	{
		++ExecutorTaskCounts[static_cast<size_t>(Target)];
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
		if (--LimiterItems == 0) Quiescence.Notify();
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

		auto& Scheduler = FTaskScheduler::Get();
		if (!Scheduler.Start(Config))
		{
			DURIN_ERROR("Task scheduler initialization rejected because the worker configuration is invalid.");
			return false;
		}

		GTaskSchedulerLifetime = ETaskSchedulerLifetime::Running;
		DURIN_DEBUG("Task scheduler initialized: workers={}", LowLevelTasks::FScheduler::Get().GetNumWorkers());
		return true;
	}

	auto InitializeGameThreadTaskExecutor() -> bool
	{
		RequireSchedulerGameThread();
		if (!IsTaskSchedulerRunning()) return false;
		if (GetGameQueue()) return true;
		Private::FNamedTaskThread::Open(Tasks::ETaskThread::GameThread)->AttachToCurrentThread();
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

		requiref(!GRHIThread, "Stop the RHI thread before shutting down the task scheduler.");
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
} // namespace Durin
