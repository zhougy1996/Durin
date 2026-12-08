#pragma once

#include "Threading/TaskRuntime.h"
#include "Threading/Private/EventCount.h"
#include "Threading/Private/TaskPrerequisites.h"
#include "Threading/Mutex.h"
#include "Containers/InlineAllocator.h"
#include "Threading/Private/TaskRefCount.h"
#include "Threading/Private/LowLevelTask.h"

namespace Durin
{
	enum class ENamedTaskPriority : uint8 { High, Normal };
	class FTaskWaitDeadline;
	struct FNamedThreadWaitTarget;
	namespace Private { class FNamedTaskThread; struct FQueuedWorkNode; }

	// The recipient owns the state needed to consume a prerequisite's completion.
	struct FTaskSubsequent
	{
		virtual auto Unlock() -> void = 0;
	protected:
		~FTaskSubsequent() = default;
	};

	// An outstanding unlock keeps its task from closing. Internal references keep accepted tasks alive;
	// events need a caller before Trigger and hold CompletionLifetime while waiting after it.
	// Inline publishers have no independent owner.
	using FSubsequentRef = std::variant<FTaskBase*, std::shared_ptr<FTaskSubsequent>>;

	// Owns one scheduler task node independently of public handles and pool work items.
	class FTaskBase : public Private::FTaskRefCount, public FTaskSubsequent
	{
		using ETaskState = ETaskDiagnosticState;
	public:
		template<typename R> requires std::ranges::sized_range<const R>
		static auto Launch(std::unique_ptr<FTaskBase> Node, Tasks::FTask& Handle, Tasks::FPipe* Pipe,
			const R& Inputs) -> void
		{
			FTaskBase* Task = Node.get();
			const size_t Count = std::ranges::size(Inputs);
			if (Pipe) Task->SetPipe(*Pipe);
			Task->Admit();
			Task->AddPrerequisites(Inputs, Count);
			Handle.State = TRefCountPtr<FTaskBase>(Node.release(), /*bAddRef=*/false);
			Task->Unlock();
		}

		CORE_API auto InitEvent(const char* Name) -> Tasks::FTask;
		CORE_API FTaskBase();
		CORE_API FTaskBase(const char* Name, const FTaskLaunchOptions& Options);
		auto Wait() -> void;
		auto WaitImpl(const FTaskWaitDeadline& Deadline, FNamedThreadWaitTarget Queue) -> bool;
		CORE_API ~FTaskBase() override;

		auto IsTaskEvent() const -> bool;
		auto NotifyStateChanged() -> void;

		auto AddSubsequent(FSubsequentRef Dependent) -> bool;

		CORE_API auto Unlock() noexcept -> void override;
		// The executing thread invokes and retires the callable outside the node mutex.
		CORE_API virtual auto ExecuteBody() -> void;

		auto EnterPipe() -> bool;
		auto GetPipe() const -> Tasks::FPipe*;

		auto Unlock(bool& bWakeWorker) noexcept -> void;

		auto TryExecuteTask(FTaskScheduler& Host, bool bWorkerExecution) -> bool;

		auto PinOwnerQueue() const -> std::shared_ptr<Private::FNamedTaskThread>;

		auto FinishBody() -> void;

		auto IsCompleted() const -> bool;
		auto IsAwaitable() const -> bool;
		auto GetDiagnosticState() const -> ETaskState;


		auto GetDebugName() const -> const char*;
		auto GetTaskId() const -> uint64;
		auto PinScheduler() const -> std::shared_ptr<FTaskScheduler>;
		auto GetTarget() const -> Tasks::ETaskThread;
		// Publication follows queue insertion and accounting, before a waiter may claim the body.
		auto PublishNamedQueueEntry() -> void { bNamedQueuePublished.store(true, std::memory_order_release); }
		auto GetNamedPriority() const -> ENamedTaskPriority { return NamedPriority; }
		auto GetLaunchPriority() const -> Tasks::ETaskPriority { return LaunchPriority; }
		auto GetAttribution() const -> FTaskAttribution;

	private:
		friend class FTaskScheduler;
		auto TryMarkRunning(bool bCollectTiming) -> bool;
		auto Schedule(FTaskScheduler& Host, bool& bWakeWorker) -> void;
		auto CheckRetractionAllowed(const FTaskBase* Root) const -> void;
		friend class Tasks::FTaskEvent;
		using FPrerequisites = Private::TTaskPrerequisites<FTaskBase>;
		template<typename R>
		auto AddPrerequisites(const R& Inputs, size_t Count) noexcept -> void
		{
			if (Count == 0) return;
			requiref(!Event || !Event->Triggered.load(std::memory_order_relaxed), "Task event prerequisites must be added before Trigger.");
			require(Count < ExecutionFlag);
			const uint32 Previous = NumLocks.fetch_add(static_cast<uint32>(Count), std::memory_order_relaxed);
			require(Previous < ExecutionFlag - Count);

			uint32 Satisfied = 0;
			try
			{
				FPrerequisites::FWriteBatch Batch(Prerequisites);
				for (const Tasks::FTask& Input : Inputs)
					if (!Input.State || !TryAddPrerequisite(Input.State, Batch)) ++Satisfied;
			}
			catch (...)
			{
				requiref(false, "Enumerating prerequisites for task {} threw an exception.", DebugName);
				std::terminate();
			}
			AccountSatisfiedPrerequisites(Satisfied);
		}
		CORE_API auto AccountSatisfiedPrerequisites(uint32 Satisfied) -> void;
		CORE_API auto SetPipe(Tasks::FPipe& InPipe) -> void;
		CORE_API auto Admit() -> void;
		// The launch, body or event trigger lock keeps this node open during registration.
		CORE_API auto TryAddPrerequisite(const TRefCountPtr<FTaskBase>& Prerequisite, FPrerequisites::FWriteBatch& Batch) -> bool;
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

		static auto ExecuteDelivery(void* Context) -> void;
		LowLevelTasks::FTask LowLevelTask{this, ExecuteDelivery, Tasks::ETaskPriority::Normal};
		TRefCountPtr<Private::FQueuedWorkNode> BlockingIOEntry;
		uint64 TaskId = 0;
		std::string DebugName;
		std::weak_ptr<FTaskScheduler> Scheduler;
		Private::FEventCount StateChangeEvent;
		// A named queue can also wake this event. Only task progress warrants retraction.
		std::atomic<uint64> TaskProgress = 0;
		Tasks::FPipe* Pipe = nullptr;
		bool bPipeCounted = false;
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
		ENamedTaskPriority NamedPriority = ENamedTaskPriority::Normal;
		Tasks::ETaskThread Target = Tasks::ETaskThread::Worker;
		bool bInline = false;
		std::weak_ptr<Private::FNamedTaskThread> OwnerQueue;
		FTaskAttribution Attribution;
		std::atomic<uint64> DispatchTimeNanoseconds = 0;
		uint64 StartTimeNanoseconds = 0;
	};

}
