#pragma once

#include "Misc/CoreStd.h"
#include "Misc/CoreTypes.h"
#include "HAL/Platform.h"
#include "CoreAPI.h"
#include "Tasks/TaskPriority.h"

namespace Durin
{
	// Scheduler-owned tasks by executor.
	struct FTaskExecutorDiagnostics
	{
		uint64 CurrentNodes = 0;
		uint64 OverloadCrossings = 0;
	};

	struct FGameThreadTaskQueueConfig
	{
		uint32 QueuedEntriesWarningThreshold = 1'024;
	};

	struct FGameThreadTaskQueueDiagnostics
	{
		uint32 QueueDepth = 0;
		uint64 OverloadCrossings = 0;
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
	// Effective worker configuration during execution and drain. Empty when stopped.
	CORE_API auto GetTaskSchedulerConfig() -> std::optional<FTaskSchedulerConfig>;
	// Graph tasks from admission through terminal accounting, excluding limiter items.
	CORE_API auto GetTrackedTaskCount() -> uint64;
	// Physical worker queue entries, including deliveries already claimed by waiters.
	CORE_API auto GetWorkerQueueDepth() -> uint32;
	CORE_API auto GetTaskExecutorDiagnostics(Tasks::ETaskThread Target) -> FTaskExecutorDiagnostics;
} // namespace Durin
