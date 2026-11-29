#pragma once

#include "Threading/TaskRuntime.h"
#include "Threading/Private/EventCount.h"
#include "Threading/Private/QueuedWorkNode.h"

namespace Durin
{
	struct FTaskNodeInit;
	struct FTaskSchedulerLifetimeAccounting;
	struct FTaskAccountingSnapshot;
	class FTaskWaitDeadline;
	struct FNamedThreadQueue;
	namespace Private { class FRenderThreadLocalQueue; }

	enum class ETaskDependencyKind : uint8 { Execution, Nested };

	// Execution edges occupy a fixed prefix. Nested completion edges occupy
	// the suffix. Execution IDs survive consumption of their owning references.
	// The owning node's mutex protects every operation on this collection.
	class FTaskDependencyEdges
	{
	public:
		enum class ERelease : uint8 { ExecutionStarted, RetractionAttempt, Closed };
		auto Reserve(size_t Count) -> void;
		auto ReserveAdditional() -> void;
		auto Add(const TRefCountPtr<FTaskBase>& Node, uint64 TaskId, ETaskDependencyKind Kind) -> void;
		auto TakeExecutionPin(size_t Index) -> TRefCountPtr<FTaskBase>;
		auto Release(ERelease Phase) -> std::vector<TRefCountPtr<FTaskBase>>;
		auto HasExecutionEdges() const -> bool { return ExecutionCount != 0; }
		auto GetExecutionTaskIds() const -> std::vector<uint64>;
		auto GetStorageBytes() const -> uint64;
	private:
		struct FEdge
		{
			TRefCountPtr<FTaskBase> Lifetime;
			uint64 TaskId = 0;
		};
		std::vector<FEdge> Edges;
		size_t ExecutionCount = 0;
	};

	// The recipient owns the state needed to consume a prerequisite's completion.
	struct FTaskSubsequent
	{
		virtual auto Unlock() -> void = 0;
	protected:
		~FTaskSubsequent() = default;
	};

	// An outstanding unlock keeps its task from closing. Scheduled tasks live in ActiveTasks;
	// events need a caller before Trigger and hold CompletionLifetime while waiting after it.
	// Inline publishers have no independent owner.
	using FSubsequentRef = std::variant<FTaskBase*, std::shared_ptr<FTaskSubsequent>>;

	// Owns one scheduler task node independently of public handles and pool work items.
	class FTaskBase : public Private::FQueuedWorkNode, public FTaskSubsequent
	{
		using ETaskState = FTaskDiagnostics::EState;
	public:
		CORE_API auto Launch(const char* Name, const FTaskLaunchOptions& Options) -> Tasks::FTask;
		CORE_API auto InitEvent(const char* Name) -> Tasks::FTask;
		CORE_API explicit FTaskBase(size_t NodeBytes = 0, bool bHasResult = false);
		auto Wait() -> bool;
		auto WaitImpl(const FTaskWaitDeadline& Deadline, FNamedThreadQueue Queue) -> bool;
		CORE_API ~FTaskBase() override;

		auto ReserveDependent() -> void;
		auto ReleaseDependentReservation() -> void;

		auto IsRunningBody() const -> bool;
		auto IsTaskEvent() const -> bool;
		auto NotifyStateChanged() -> void;

		auto TryRegisterDependent(FSubsequentRef Dependent) -> bool;
		auto TryRegisterReservedDependent(FSubsequentRef Dependent) -> bool;

		CORE_API auto Unlock() -> void override;
		// The executing thread invokes and retires the callable outside the node mutex.
		CORE_API virtual auto ExecuteBody() -> void;

		auto EnterPipe() -> bool;
		auto EnterConcurrencyLimiter() -> bool;
		auto OnConcurrencyPermit(uint32 Slot) -> void;
		auto GetConcurrencySlot() const -> uint32;
		auto GetConcurrencyLimiter() const -> Tasks::Private::FTaskConcurrencyLimiterState*;
		CORE_API auto CompleteConcurrencyWork() -> std::shared_ptr<Tasks::Private::FTaskConcurrencyLimiterState>;
		auto GetPipe() const -> Tasks::FPipe*;
		auto MarkDispatched() -> void;

		CORE_API auto Execute() -> void override;
		CORE_API auto Discard() -> void override;
		CORE_API auto GetName() const -> const char* override;

		auto TryMarkRunning() -> bool;

		auto PinRenderQueue() const -> std::shared_ptr<Private::FRenderThreadLocalQueue>;

		auto GetRetractionRestriction(uint32 ThreadId, const FTaskBase* Root) const -> const char*;

		auto TakeRetractionDependencies(bool AfterBody) -> std::vector<TRefCountPtr<FTaskBase>>;
		auto ReleaseCompletedPrerequisite(size_t Index) -> void;
		auto ReleaseExecutionDependencies() -> void;
		auto FinishBody() -> void;

		auto IsCompleted() const -> bool;
		auto GetDiagnosticState() const -> ETaskState;

		auto GetDiagnostics() const -> FTaskDiagnostics;

		auto GetAccountingSnapshot() const -> FTaskAccountingSnapshot;

		auto GetDebugName() const -> const char*;
		auto GetTaskId() const -> uint64;
		auto PinScheduler() const -> std::shared_ptr<FTaskScheduler>;
		auto GetTarget() const -> Tasks::ETaskThread;
		auto GetPriority() const -> ETaskPriority;
		auto SetPriority(ETaskPriority Value) -> void;
		std::mutex PriorityMutex;
		auto GetAttribution() const -> FTaskAttribution;
		auto GetEstimatedPayloadBytes() const -> uint64;
		auto GetSchedulerStorageBytes() const -> uint64;

	private:
		friend class FTaskScheduler;
		static auto AddCompletionDependency(const TRefCountPtr<FTaskBase>& Parent,
			const TRefCountPtr<FTaskBase>& Child) -> void;
		// Under Mutex, the low bits count launch/prerequisites before execution,
		// then the body and its nested tasks after ExecutionFlag is set.
		static constexpr uint32 ExecutionFlag = 1u << 31;
		uint32 NumLocks = 1;
		bool bExecutingBody = false;
		uint32 ClosingThreadId = 0;
		// Detailed composition failures are absent on the successful path.
		auto CloseWithDepthLimit() -> void;
		auto Close() noexcept -> void;
		friend struct Private::FTaskRuntimeAccess;

		uint64 TaskId = 0;
		uint64 ParentTaskId = 0;
		std::string DebugName;
		std::weak_ptr<FTaskScheduler> Scheduler;
		std::shared_ptr<FTaskSchedulerLifetimeAccounting> LifetimeAccounting;
		mutable std::mutex Mutex;
		Private::FEventCount StateChangeEvent;
		// A named queue can also wake this event. Only task progress warrants retraction.
		std::atomic<uint64> TaskProgress = 0;
		const bool bHasResultStorage;
		auto Initialize(FTaskNodeInit& Init) -> void;
		Tasks::FPipe* Pipe = nullptr;
		std::shared_ptr<Tasks::Private::FTaskConcurrencyLimiterState> ConcurrencyLimiter;
		bool bPipeCounted = false;
		uint32 ConcurrencySlot = std::numeric_limits<uint32>::max();
		struct FEventData
		{
			std::mutex SignalMutex;
			bool Triggered = false;
			// Triggered events retain pending completion independently of a scheduler.
			TRefCountPtr<FTaskBase> CompletionLifetime;
		};
		std::unique_ptr<FEventData> Event;
		FTaskDependencyEdges Dependencies;
		// All operations use the owning node's Mutex, including completion queries.
		class FSubsequents
		{
		public:
			auto IsClosed() const -> bool { return bClosed; }
			auto ReserveAdditional() -> void;
			auto ReserveSlot() -> void;
			auto ReleaseSlot() -> void;
			auto PushIfNotClosed(FSubsequentRef Dependent) -> bool;
			auto Close() -> std::vector<FSubsequentRef>;
		private:
			std::vector<FSubsequentRef> Entries;
			size_t ReservedSlots = 0;
			bool bClosed = false;
		};
		FSubsequents Subsequents;
		auto GetDiagnosticStateLocked() const -> ETaskState;
		Tasks::ETaskThread Target = Tasks::ETaskThread::Worker;
		std::atomic<ETaskPriority> Priority = ETaskPriority::Normal;
		uint64 EstimatedPayloadBytes = 0;
		std::weak_ptr<Private::FRenderThreadLocalQueue> RenderQueue;
		uint64 SchedulerStorageBytes = 0;
		FTaskAttribution Attribution;
		uint64 EnqueueTimeNanoseconds = 0;
		uint64 DispatchTimeNanoseconds = 0;
		uint64 StartTimeNanoseconds = 0;
		uint64 FinishTimeNanoseconds = 0;
		uint32 ExecutingThreadId = 0;
		std::string ExecutingThreadName;
	};

}
