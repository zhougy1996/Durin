#pragma once

#include "Misc/CoreStd.h"
#include "Templates/RefCounting.h"
#include "Misc/CoreTypes.h"
#include "Threading/QueuedWorkPriority.h"

#include "Templates/FunctionWithContext.h"
#include "Templates/MoveOnlyFunction.h"

#include "CoreAPI.h"

#include "HAL/Platform.h"

namespace Durin
{
	namespace Private
	{
		struct FTaskAttributionAccess;
		struct FTaskRuntimeAccess;
	}

	class FTaskAttribution
	{
	public:
		constexpr FTaskAttribution() = default;
		auto operator==(const FTaskAttribution&) const -> bool = default;

	private:
		constexpr FTaskAttribution(uint16 InOwnerId, uint16 InCategoryId)
			: OwnerId(InOwnerId), CategoryId(InCategoryId)
		{
		}

		friend struct Private::FTaskAttributionAccess;
		friend CORE_API auto RegisterTaskAttribution(std::string_view Owner, std::string_view Category) -> FTaskAttribution;

		uint16 OwnerId = 0;
		uint16 CategoryId = 0;
	};

	CORE_API auto RegisterTaskAttribution(std::string_view Owner, std::string_view Category) -> FTaskAttribution;

	using FParallelForFunction = TMoveOnlyFunction<void(uint64)>;

	namespace Tasks
	{
		// Values index the scheduler's per-thread storage diagnostics.
		enum class ETaskThread : uint8
		{
			Worker = 0,
			GameThread = 1, // May execute in a targeted GameThread wait.
			BlockingIO = 2,
			RenderThread_Local = 3, // Serviced by the rendering thread, including during task waits.
			GameThread_Local = 5,
			RenderThread = 6,
			RHIThread = 7,
			RHIThread_Local = 8,
		};

		// Cooperative cancellation; callers own the token lifetime and capture it explicitly.
		class FCancellationToken
		{
		public:
			FCancellationToken() = default;
			FCancellationToken(const FCancellationToken&) = delete;
			auto operator=(const FCancellationToken&) -> FCancellationToken& = delete;
			auto Cancel() -> void { bCanceled.store(true, std::memory_order_relaxed); }
			auto IsCanceled() const -> bool { return bCanceled.load(std::memory_order_relaxed); }
		private:
			std::atomic<bool> bCanceled = false;
		};

		// Borrows a token on this thread. Nested scopes may pass the same token or nullptr.
		class FCancellationTokenScope
		{
		public:
			CORE_API FCancellationTokenScope(FCancellationToken& Token);
			CORE_API FCancellationTokenScope(FCancellationToken* Token);
			CORE_API ~FCancellationTokenScope();
			FCancellationTokenScope(const FCancellationTokenScope&) = delete;
			auto operator=(const FCancellationTokenScope&) -> FCancellationTokenScope& = delete;

			CORE_API static auto GetCurrentCancellationToken() -> FCancellationToken*;
			static auto IsCurrentWorkCanceled() -> bool
			{
				const auto* Token = GetCurrentCancellationToken();
				return Token && Token->IsCanceled();
			}

		private:
			bool bHasActiveScope = false;
		};

		class FPipe;
		enum class ETaskPriority : uint8
		{
			PoolNormal,
			PoolHigh,
			PoolLow,
			GameThreadNormal,
			GameThreadHigh,
			Inline,
			RenderThreadNormal,
			RenderThreadHigh,
			RHIThreadNormal,
			RHIThreadHigh,
			Unknown, // Query result for handles without a public launch priority.
		};
		class FTaskEvent;
		namespace Private { class FTaskHandle; }
		// Public generic completion handle for any task or event.
		using FTask = Private::FTaskHandle;
	}
	class FTaskScheduler;
	class FTaskBase;
	struct FTaskLaunchOptions;

	namespace Private
	{
		// Native-test seam for pausing after Close is claimed, before result publication.
		CORE_API auto SetTaskTerminalPublicationTestHook(std::function<void(uint64)>&& Hook) -> void;
		// Native-test seam for restoring the process-scoped attribution registry after capacity qualification.
		CORE_API auto ResetTaskAttributionRegistryForTests() -> void;
	}

	enum class ETaskDiagnosticState : uint8 { Invalid, Waiting, Queued, Running, Completed };

	struct FTaskOwnerCategoryDiagnostics
	{
		uint16 OwnerId = 0;
		uint16 CategoryId = 0;
		std::string Owner;
		std::string Category;
		uint64 AcceptedCount = 0;
		uint64 CompletedCount = 0;

		uint64 CurrentPendingCount = 0;
		uint64 CurrentRunningCount = 0;
		uint64 CurrentNonterminalCount = 0;
		std::array<uint64, 32> QueueResidencyHistogram{};
		std::array<uint64, 32> ExecutionHistogram{};
	};

	// Scheduler-owned tasks by executor.
	struct FTaskExecutorStorageDiagnostics
	{
		uint64 CurrentNodes = 0;
		uint64 OverloadCrossings = 0;
		uint64 CurrentPendingNodes = 0;
		uint64 CurrentRunningBodies = 0;
		uint64 PeakRunningBodies = 0;
	};

	// Aggregate counters for one scheduler lifetime.
	struct FTaskSchedulerDiagnostics
	{
		uint32 WorkerCount = 0;
		std::array<FTaskExecutorStorageDiagnostics, static_cast<size_t>(Tasks::ETaskThread::RHIThread_Local) + 1> ExecutorStorage;
		uint64 TaskWarningThreshold = 0;
		// Registered tasks, including completed nodes still releasing their successors.
		uint64 CurrentTrackedTaskCount = 0;
		uint64 PeakTrackedTaskCount = 0;
		uint32 QueueDepth = 0;
		uint32 BlockingIOWorkerCount = 0;
		uint32 BlockingIOQueueDepth = 0;
		uint32 BlockingIOTrackedTasks = 0;
		uint32 BlockingIOWarningThreshold = 0;
		uint32 ActiveWorkerCount = 0;
		uint64 CompletedTaskCount = 0;

		uint64 LongWaitCount = 0;
		uint64 LastLongWaitTargetTaskId = 0;
		uint64 LastLongWaitElapsedNanoseconds = 0;
		std::string LastLongWaiterName;
		std::string LastLongWaitTargetName;
		ETaskDiagnosticState LastLongWaitTargetState = ETaskDiagnosticState::Invalid;
		bool bRunning = false;
		uint64 AttributionRegistrationOverflowCount = 0;
		std::vector<FTaskOwnerCategoryDiagnostics> OwnerCategoryDiagnostics;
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

	namespace Tasks::Detail
	{
		template<typename T> concept CTaskDependency = std::convertible_to<const std::remove_cvref_t<T>&, FTask>;

		template<typename R> concept CTaskDependencyCollection = std::ranges::input_range<const R>
			&& CTaskDependency<std::ranges::range_reference_t<const R>>;

		template<typename T> concept CTaskPrerequisites = CTaskDependency<T>
			|| (CTaskDependencyCollection<T> && std::ranges::sized_range<const T>);

		struct FTaskAccess;
		CORE_API auto WaitCollection(TFunctionWithContext<void(FTaskEvent&)> Register, double TimeoutSeconds) -> bool;
		CORE_API auto WaitAnyCollection(size_t Count, TFunctionWithContext<FTask(size_t)> At, double TimeoutSeconds) -> int32;
	}
	namespace Tasks::Private
	{
		// Shares the execution node and its result lifetime without typed result access.
		class FTaskHandle
		{
		public:
			CORE_API FTaskHandle();
			CORE_API FTaskHandle(const FTaskHandle&) noexcept;
			CORE_API FTaskHandle(FTaskHandle&&) noexcept;
			CORE_API auto operator=(const FTaskHandle&) noexcept -> FTaskHandle&;
			CORE_API auto operator=(FTaskHandle&&) noexcept -> FTaskHandle&;
			CORE_API ~FTaskHandle();

			template<typename F>
			auto Launch(const char* Name, F&& Function, ETaskPriority Schedule = ETaskPriority::PoolNormal,
				FTaskAttribution Attribution = {}) -> void;
			template<typename F, Detail::CTaskPrerequisites R>
			auto Launch(const char* Name, F&& Function, const R& Inputs, ETaskPriority Schedule = ETaskPriority::PoolNormal,
				FTaskAttribution Attribution = {}) -> void;

			CORE_API auto IsValid() const -> bool;
			CORE_API auto IsCompleted() const -> bool;
			// A valid task is awaitable unless its body is executing on this thread.
			CORE_API auto IsAwaitable() const -> bool;
			CORE_API auto GetDebugName() const -> const char*;
			CORE_API auto GetTaskId() const -> uint64;

			// Returns the original public launch priority, or Unknown.
			CORE_API auto GetPriority() const -> ETaskPriority;
			CORE_API auto GetTarget() const -> Tasks::ETaskThread;
			CORE_API auto Wait() const -> bool;
			CORE_API auto Wait(double TimeoutSeconds) const -> bool;
			// Attempts this task and its dependencies without waiting for other threads.
			// An executed callable can run arbitrarily long; executor restrictions apply.
			CORE_API auto TryRetractAndExecute() const -> bool;

		protected:
			auto SetHandle(FTaskHandle InHandle) -> void { *this = std::move(InHandle); }

		private:
			explicit FTaskHandle(TRefCountPtr<FTaskBase> InState);
			friend class Durin::FTaskScheduler;
			friend class Durin::FTaskBase;
			friend class Durin::Tasks::FTaskEvent;
			friend struct Durin::Private::FTaskRuntimeAccess;
			friend struct Durin::Tasks::Detail::FTaskAccess;
			friend CORE_API auto Durin::Tasks::Detail::WaitCollection(TFunctionWithContext<void(FTaskEvent&)> Register, double TimeoutSeconds) -> bool;
			friend CORE_API auto Durin::Tasks::Detail::WaitAnyCollection(size_t Count, TFunctionWithContext<FTaskHandle(size_t)> At, double TimeoutSeconds) -> int32;

			TRefCountPtr<FTaskBase> State;
		};
	}

	namespace Private
	{
		struct FTaskRuntimeAccess
		{
			CORE_API static auto CreateTaskEvent(const char* DebugName) -> Tasks::FTask;
			CORE_API static auto TriggerTaskEvent(const Tasks::FTask& Event) -> void;
			CORE_API static auto SetBlockingIOPriority(const Tasks::FTask& Task, EQueuedWorkPriority Priority) -> void;
			// Checked waits report timeout to the caller and diagnose illegal blocking relationships in Core.
			CORE_API static auto WaitWithNamedThreadSupport(const Tasks::FTask& Task, double TimeoutSeconds, Tasks::ETaskThread QueueThread) -> bool;
			static auto GetNode(const Tasks::FTask& Task) -> FTaskBase& { return *Task.State.GetReference(); }
			CORE_API static auto GetCurrentTaskId() -> uint64;
			CORE_API static auto GetAttribution(const Tasks::FTask& Task) -> FTaskAttribution;
			CORE_API static auto AddNested(const Tasks::FTask& Child) -> void;
		};
	}

	// Immutable launch-time relationships.
	struct FTaskLaunchOptions
	{
		CORE_API static auto ForPriority(Tasks::ETaskPriority Schedule, FTaskAttribution Attribution = {}, Tasks::FPipe* Pipe = nullptr) -> FTaskLaunchOptions;

		// Internal ready-time serialization; owned by the caller until completion.
		Tasks::FPipe* Pipe = nullptr;
		FTaskAttribution Attribution;
		Tasks::ETaskThread Target = Tasks::ETaskThread::Worker;
		EQueuedWorkPriority Priority = EQueuedWorkPriority::Normal;
		Tasks::ETaskPriority LaunchPriority = Tasks::ETaskPriority::Unknown;
		bool bInline = false;
	};

	struct FTaskSchedulerConfig
	{
		uint32 NumWorkerThreads = 0;
		uint64 TaskWarningThreshold = 16'384;
		uint32 NumBlockingIOThreads = 2;
		uint32 BlockingIOWarningThreshold = 128;
		bool bCollectTaskTimingHistograms = false;
	};

	// Starts the process-owned CPU scheduler. Engine lifecycle starts it once during PreInit.
	CORE_API auto InitializeTaskScheduler(uint32 InNumThreads = 0) -> bool;
	CORE_API auto InitializeTaskScheduler(const FTaskSchedulerConfig& Config) -> bool;
	// The host joins external submitters, signalers and helping waiters before final shutdown.
	// Closes admission and drains accepted work before returning.
	CORE_API auto ShutdownTaskScheduler() -> void;
	CORE_API auto InitializeGameThreadTaskExecutor(const FGameThreadTaskQueueConfig& Config = {}) -> bool;
	// Snapshot of the published Game queue admission state.
	CORE_API auto IsGameThreadAcceptingTasks() -> bool;
	CORE_API auto IsProcessingGameThreadTasks() -> bool;
	// Run ready tasks on the calling named thread's selected main or local queue. Return the number of entries removed, including previously claimed tasks. Ordered commands belong to the host loop.
	CORE_API auto ProcessThreadUntilIdle(Tasks::ETaskThread Queue = Tasks::ETaskThread::GameThread) -> uint64;
	CORE_API auto GetGameThreadTaskQueueDiagnostics() -> FGameThreadTaskQueueDiagnostics;
	// Game-thread shutdown has the same producer retirement requirement as ShutdownTaskScheduler.
	CORE_API auto ShutdownTaskSystem() -> void;
	CORE_API auto IsTaskSchedulerRunning() -> bool;
	// Lightweight execution capacity query; zero when the scheduler is closed.
	CORE_API auto GetTaskSchedulerWorkerCount() -> uint32;
	// Returns the live lifetime snapshot, or the final snapshot after shutdown.
	CORE_API auto GetTaskSchedulerDiagnostics() -> FTaskSchedulerDiagnostics;
	// Publishes fixed task aggregates at the engine profiling/frame boundary.
	CORE_API auto PublishTaskSchedulerProfilerPlots() -> void;

} // namespace Durin
