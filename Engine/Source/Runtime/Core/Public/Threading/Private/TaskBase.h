#pragma once

#include "Threading/TaskRuntime.h"
#include "Threading/Private/EventCount.h"
#include "Threading/Private/TaskPrerequisites.h"
#include "Threading/Mutex.h"
#include "Containers/InlineAllocator.h"
#include "Threading/Private/QueuedWorkNode.h"

namespace Durin
{
	enum class ENamedTaskPriority : uint8 { High, Normal };
	struct FTaskNodeInit;
	struct FTaskAccountingSnapshot;
	class FTaskWaitDeadline;
	struct FNamedThreadWaitTarget;
	namespace Private { class FNamedTaskThread; }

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
		using ETaskState = ETaskDiagnosticState;
	public:
		template<typename R> requires std::ranges::sized_range<const R>
		auto Launch(const char* Name, const FTaskLaunchOptions& Options, const R& Inputs) -> Tasks::FTask
		{
			const size_t Count = std::ranges::size(Inputs);
			return LaunchImpl(Name, Options, Count, [&] {
				AddPrerequisites(Inputs, Count);
			});
		}

		CORE_API auto InitEvent(const char* Name) -> Tasks::FTask;
		CORE_API explicit FTaskBase(size_t NodeBytes = 0);
		auto Wait() -> void;
		auto WaitImpl(const FTaskWaitDeadline& Deadline, FNamedThreadWaitTarget Queue) -> bool;
		CORE_API ~FTaskBase() override;

		auto IsTaskEvent() const -> bool;
		auto NotifyStateChanged() -> void;

		auto AddSubsequent(FSubsequentRef Dependent) -> bool;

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

		auto PinOwnerQueue() const -> std::shared_ptr<Private::FNamedTaskThread>;

		auto FinishBody() -> void;

		auto IsCompleted() const -> bool;
		auto GetDiagnosticState() const -> ETaskState;


		auto GetDebugName() const -> const char*;
		auto GetTaskId() const -> uint64;
		auto PinScheduler() const -> std::shared_ptr<FTaskScheduler>;
		auto GetTarget() const -> Tasks::ETaskThread;
		// Publication follows queue insertion and accounting, before a waiter may claim the body.
		auto PublishNamedQueueEntry() -> void { bNamedQueuePublished.store(true, std::memory_order_release); }
		auto GetNamedPriority() const -> ENamedTaskPriority { return NamedPriority.load(std::memory_order_relaxed); }
		auto GetLaunchPriority() const -> Tasks::ETaskPriority { return LaunchPriority; }
		auto SetPriority(EQueuedWorkPriority Value) -> void;
		auto GetAttribution() const -> FTaskAttribution;
		auto GetSchedulerStorageBytes() const -> uint64;

	private:
		friend class FTaskScheduler;
		auto CheckRetractionAllowed(const FTaskBase* Root) const -> void;
		// Sampled at admission, after the execution claim, and by the final closer.
		auto GetAccountingSnapshot() const -> FTaskAccountingSnapshot;
		friend class Tasks::FTaskEvent;
		using FPrerequisites = Private::TTaskPrerequisites<FTaskBase>;
		template<typename R>
		auto AddPrerequisites(const R& Inputs, size_t Count) -> void
		{
			if (Count == 0) return;
			requiref(!Event || !Event->Triggered.load(std::memory_order_relaxed), "Task event prerequisites must be added before Trigger.");
			require(Count < ExecutionFlag);
			const uint32 Previous = NumLocks.fetch_add(static_cast<uint32>(Count), std::memory_order_relaxed);
			require(Previous < ExecutionFlag - Count);

			const auto Owner = Scheduler.lock();
			uint32 Satisfied = 0;
			try
			{
				FPrerequisites::FWriteBatch Batch(Prerequisites);
				for (const auto& Input : Inputs)
					if (!RegisterPrerequisite(Input, Owner.get(), Batch)) ++Satisfied;
			}
			catch (...)
			{
				requiref(false, "Enumerating prerequisites for task {} threw an exception.", DebugName);
				std::terminate();
			}
			AccountSatisfiedPrerequisites(Satisfied);
		}
		CORE_API auto AccountSatisfiedPrerequisites(uint32 Satisfied) -> void;
		CORE_API auto RegisterPrerequisite(const Tasks::FTask& Input, const FTaskScheduler* Owner,
			FPrerequisites::FWriteBatch& Batch) -> bool;
		CORE_API auto LaunchImpl(const char* Name, const FTaskLaunchOptions& Options, size_t InputCount,
			TFunctionWithContext<void()> Register) -> Tasks::FTask;
		// The launch, body or event trigger lock keeps this node open during registration.
		auto TryAddPrerequisite(const TRefCountPtr<FTaskBase>& Prerequisite, FPrerequisites::FWriteBatch& Batch) -> bool;
		static auto AddCompletionDependency(const TRefCountPtr<FTaskBase>& Parent,
			const TRefCountPtr<FTaskBase>& Child) -> void;
		// The low bits count launch/prerequisites before execution,
		// then the body and its nested tasks after ExecutionFlag is set.
		static constexpr uint32 ExecutionFlag = 1u << 31;
		std::atomic<uint32> NumLocks = 1;
		// Holds the thread running the body or publishing completion; zero while waiting on children.
		std::atomic<uint32> ActiveThreadId = 0;
		auto Close() noexcept -> void;
		friend struct Private::FTaskRuntimeAccess;

		uint64 TaskId = 0;
		std::string DebugName;
		std::weak_ptr<FTaskScheduler> Scheduler;
		Private::FEventCount StateChangeEvent;
		// A named queue can also wake this event. Only task progress warrants retraction.
		std::atomic<uint64> TaskProgress = 0;
		auto Initialize(FTaskNodeInit& Init) -> void;
		Tasks::FPipe* Pipe = nullptr;
		std::shared_ptr<Tasks::Private::FTaskConcurrencyLimiterState> ConcurrencyLimiter;
		bool bPipeCounted = false;
		uint32 ConcurrencySlot = std::numeric_limits<uint32>::max();
		struct FEventData
		{
			std::atomic<bool> Triggered = false;
			// Triggered events retain pending completion independently of a scheduler.
			TRefCountPtr<FTaskBase> CompletionLifetime;
		};
		std::unique_ptr<FEventData> Event;
		FPrerequisites Prerequisites;
		class FSubsequents
		{
		public:
			auto IsClosed() const -> bool { return bClosed.load(std::memory_order_acquire); }
			auto PushIfNotClosed(FSubsequentRef Dependent) -> bool;
			using FEntries = TInlineArray<FSubsequentRef, 1>;
			auto Close() -> FEntries;
		private:
			FEntries Entries;
			FMutex Mutex;
			std::atomic<bool> bClosed = false;
		};
		FSubsequents Subsequents;
		Tasks::ETaskPriority LaunchPriority = Tasks::ETaskPriority::Unknown;
		std::atomic<bool> bNamedQueuePublished{false};
		std::atomic<ENamedTaskPriority> NamedPriority = ENamedTaskPriority::Normal;
		Tasks::ETaskThread Target = Tasks::ETaskThread::Worker;
		bool bInline = false;
		uint64 EstimatedPayloadBytes = 0;
		std::weak_ptr<Private::FNamedTaskThread> OwnerQueue;
		uint64 SchedulerStorageBytes = 0;
		FTaskAttribution Attribution;
		uint64 DispatchTimeNanoseconds = 0;
		uint64 StartTimeNanoseconds = 0;
		uint64 FinishTimeNanoseconds = 0;
	};

}
