#pragma once

#include "Misc/CoreStd.h"
#include "Misc/CoreTypes.h"
#include "HAL/Platform.h"
#include "CoreAPI.h"
#include "Tasks/TaskPriority.h"

namespace Durin
{
	enum class ETaskDiagnosticState : uint8 { Invalid, Waiting, Queued, Running, Completed };

	// Scheduler-owned tasks by executor.
	struct FTaskExecutorStorageDiagnostics
	{
		uint64 CurrentNodes = 0;
		uint64 OverloadCrossings = 0;
		uint64 CurrentPendingNodes = 0;
		uint64 CurrentRunningBodies = 0;
		uint64 PeakRunningBodies = 0;
	};

	// Aggregate counters for one run of the process scheduler.
	struct FTaskSchedulerDiagnostics
	{
		uint32 WorkerCount = 0;
		uint32 ForegroundWorkerCount = 0;
		uint32 BackgroundWorkerCount = 0;
		float OversubscriptionRatio = 0;
		std::array<FTaskExecutorStorageDiagnostics, static_cast<size_t>(Tasks::ETaskThread::RHIThread_Local) + 1> ExecutorStorage;
		uint64 TaskWarningThreshold = 0;
		// Registered tasks, including completed nodes still releasing their successors.
		uint64 CurrentTrackedTaskCount = 0;
		uint64 PeakTrackedTaskCount = 0;
		uint32 QueueDepth = 0;
		uint32 ActiveWorkerCount = 0;
		uint64 CompletedTaskCount = 0;

		uint64 LongWaitCount = 0;
		uint64 LastLongWaitTargetTaskId = 0;
		uint64 LastLongWaitElapsedNanoseconds = 0;
		std::string LastLongWaiterName;
		std::string LastLongWaitTargetName;
		ETaskDiagnosticState LastLongWaitTargetState = ETaskDiagnosticState::Invalid;
		bool bRunning = false;
	};

	struct FGameThreadTaskQueueConfig
	{
		uint32 QueuedEntriesWarningThreshold = 1'024;
		double LongCallbackSeconds = 0.002;
		bool bCollectQueueTimings = false;
	};

	struct FGameThreadTaskQueueDiagnostics
	{
		uint32 QueueDepth = 0;
		uint32 PeakQueueDepth = 0;
		std::array<uint32, 2> PriorityDepths{}; // High, Normal
		uint64 AcceptedCount = 0;
		uint64 OverloadCrossings = 0;
		uint64 PumpCount = 0;
		uint64 PumpedCallbackCount = 0;
		uint64 PumpTimeNanoseconds = 0;
		uint64 LongCallbackCount = 0;
		bool bInstalled = false;
		bool bAccepting = false;
	};

	struct FTaskSchedulerConfig
	{
		uint32 NumForegroundWorkers = 0;
		uint32 NumBackgroundWorkers = 0;
		float OversubscriptionRatio = 2.0f;
		uint64 TaskWarningThreshold = 16'384;
	};

	// Only the registered GameThread may start or stop the process scheduler.
	// Invalid configuration is rejected before startup. Failure to create a worker thread is fatal.
	CORE_API auto InitializeTaskScheduler(uint32 InNumThreads = 0) -> bool;
	CORE_API auto InitializeTaskScheduler(const FTaskSchedulerConfig& Config) -> bool;
	// The host joins external submitters, signalers and helping waiters before final shutdown.
	// Same shutdown as ShutdownTaskSystem(), including any installed Game queues.
	CORE_API auto ShutdownTaskScheduler() -> void;
	CORE_API auto InitializeGameThreadTaskExecutor(const FGameThreadTaskQueueConfig& Config = {}) -> bool;
	// Snapshot of the published Game queue admission state.
	CORE_API auto IsGameThreadAcceptingTasks() -> bool;
	// Run ready tasks on the calling named thread's selected main or local queue. Return the number of entries removed, including previously claimed tasks. Ordered commands belong to the host loop.
	CORE_API auto ProcessThreadUntilIdle(Tasks::ETaskThread Queue = Tasks::ETaskThread::GameThread) -> uint64;
	CORE_API auto GetGameThreadTaskQueueDiagnostics() -> FGameThreadTaskQueueDiagnostics;
	// GameThread closes admission, drains accepted work and joins workers before returning.
	CORE_API auto ShutdownTaskSystem() -> void;
	CORE_API auto IsTaskSchedulerRunning() -> bool;
	// Lightweight execution capacity query; zero when the scheduler is closed.
	CORE_API auto GetTaskSchedulerWorkerCount() -> uint32;
	// Returns the live lifetime snapshot, or the final snapshot after shutdown.
	CORE_API auto GetTaskSchedulerDiagnostics() -> FTaskSchedulerDiagnostics;

} // namespace Durin
