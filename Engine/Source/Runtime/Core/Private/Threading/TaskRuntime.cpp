#include "Threading/TaskRuntime.h"
#include "Threading/Task.h"
#include "Threading/TaskPipe.h"
#include "Threading/TaskConcurrencyLimiter.h"
#include "Templates/AtomicSharedPtr.h"
#include "Templates/GuardValue.h"

#include "HAL/PlatformLTS.h"
#include "Profiling/Profiling.h"
#include "Threading/QueuedThreadPool.h"
#include "Threading/Private/RenderThreadLocalQueue.h"
#include "Threading/RunnableThread.h"
#include "Threading/ThreadEvent.h"


namespace Durin
{
	using ETaskState = ETaskDiagnosticState;

	class FGameThreadDeferredWorkQueue;

	namespace Private
	{
		struct FTaskAttributionAccess
		{
			static constexpr auto Make(uint16 OwnerId, uint16 CategoryId) -> FTaskAttribution
			{
				return FTaskAttribution(OwnerId, CategoryId);
			}

			static constexpr auto GetOwnerId(FTaskAttribution Attribution) -> uint16 { return Attribution.OwnerId; }
			static constexpr auto GetCategoryId(FTaskAttribution Attribution) -> uint16 { return Attribution.CategoryId; }
			static constexpr auto IsDefault(FTaskAttribution Attribution) -> bool
			{
				return Attribution.OwnerId == 0 && Attribution.CategoryId == 0;
			}
		};

	}

	namespace
	{
		template<typename F>
		auto InvokeTaskBody(const char* Name, F&& Body) noexcept -> void
		{
			try
			{
				Body();
			}
			catch (const std::exception& Exception)
			{
				DURIN_FATAL("Unhandled exception in task '{}': {}", Name, Exception.what());
				std::terminate();
			}
			catch (...)
			{
				DURIN_FATAL("Unhandled exception in task '{}'.", Name);
				std::terminate();
			}
		}

	}

	class FTaskWaitDeadline
	{
	public:
		explicit FTaskWaitDeadline(double Seconds) : TimeoutSeconds(Seconds >= 0 ? Seconds : 0) {}
		auto Remaining() const -> double
		{
			return std::max(0.0, TimeoutSeconds - std::chrono::duration<double>(
				std::chrono::steady_clock::now() - Start).count());
		}
		auto IsExpired() const -> bool { return Remaining() == 0; }
	private:
		std::chrono::steady_clock::time_point Start = std::chrono::steady_clock::now();
		double TimeoutSeconds;
	};

	namespace
	{

		constexpr uint16 UnattributedAttributionId = 0;
		constexpr uint16 OverflowAttributionId = 1;
		constexpr uint16 MaxTaskAttributionOwners = 256;
		constexpr uint16 MaxTaskAttributionPairs = 1'024;
		constexpr size_t MaxTaskAttributionLabelBytes = 63;

		struct FTaskAttributionLabel
		{
			std::array<char, MaxTaskAttributionLabelBytes + 1> Bytes{};
			uint8 Length = 0;

			auto View() const -> std::string_view { return {Bytes.data(), Length}; }
		};

		struct FTaskAttributionPair
		{
			uint16 OwnerId = 0;
			FTaskAttributionLabel Category;
		};

		auto IsValidTaskAttributionLabel(std::string_view Label) -> bool
		{
			if (Label.empty() || Label.size() > MaxTaskAttributionLabelBytes || Label.find('\0') != std::string_view::npos)
			{
				return false;
			}
			for (size_t Index = 0; Index < Label.size();)
			{
				const uint8 Lead = static_cast<uint8>(Label[Index]);
				size_t ContinuationCount = 0;
				uint32 CodePoint = 0;
				uint32 MinimumCodePoint = 0;
				if (Lead <= 0x7f)
				{
					++Index;
					continue;
				}
				if ((Lead & 0xe0) == 0xc0) { ContinuationCount = 1; CodePoint = Lead & 0x1f; MinimumCodePoint = 0x80; }
				else if ((Lead & 0xf0) == 0xe0) { ContinuationCount = 2; CodePoint = Lead & 0x0f; MinimumCodePoint = 0x800; }
				else if ((Lead & 0xf8) == 0xf0) { ContinuationCount = 3; CodePoint = Lead & 0x07; MinimumCodePoint = 0x10000; }
				else return false;
				if (Index + ContinuationCount >= Label.size()) return false;
				for (size_t Offset = 1; Offset <= ContinuationCount; ++Offset)
				{
					const uint8 Continuation = static_cast<uint8>(Label[Index + Offset]);
					if ((Continuation & 0xc0) != 0x80) return false;
					CodePoint = (CodePoint << 6) | (Continuation & 0x3f);
				}
				if (CodePoint < MinimumCodePoint || CodePoint > 0x10ffff || (CodePoint >= 0xd800 && CodePoint <= 0xdfff)) return false;
				Index += ContinuationCount + 1;
			}
			return true;
		}

		auto CopyTaskAttributionLabel(std::string_view Label) -> FTaskAttributionLabel
		{
			FTaskAttributionLabel Result;
			Result.Length = static_cast<uint8>(Label.size());
			std::ranges::copy(Label, Result.Bytes.begin());
			return Result;
		}

		class FTaskAttributionRegistry
		{
		public:
			FTaskAttributionRegistry()
			{
				InitializeReservedAttributions();
#if DURIN_WITH_TRACY
				Profiling::RegisterTaskProfilerAttribution(UnattributedAttributionId, UnattributedAttributionId, "Unattributed", "Unattributed");
				Profiling::RegisterTaskProfilerAttribution(OverflowAttributionId, OverflowAttributionId, "Overflow", "Overflow");
#endif
			}

			auto Register(std::string_view Owner, std::string_view Category) -> FTaskAttribution
			{
				if (!IsValidTaskAttributionLabel(Owner) || !IsValidTaskAttributionLabel(Category))
				{
					OverflowCount.fetch_add(1, std::memory_order::acq_rel);
					return Private::FTaskAttributionAccess::Make(OverflowAttributionId, OverflowAttributionId);
				}

				std::lock_guard Lock(Mutex);
				for (uint16 CategoryId = 2; CategoryId < PairCount; ++CategoryId)
				{
					const FTaskAttributionPair& Pair = Pairs[CategoryId];
					if (Owners[Pair.OwnerId].View() == Owner && Pair.Category.View() == Category)
					{
						return Private::FTaskAttributionAccess::Make(Pair.OwnerId, CategoryId);
					}
				}

				uint16 OwnerId = MaxTaskAttributionOwners;
				for (uint16 CandidateId = 2; CandidateId < OwnerCount; ++CandidateId)
				{
					if (Owners[CandidateId].View() == Owner)
					{
						OwnerId = CandidateId;
						break;
					}
				}
				if (PairCount == MaxTaskAttributionPairs || (OwnerId == MaxTaskAttributionOwners && OwnerCount == MaxTaskAttributionOwners))
				{
					OverflowCount.fetch_add(1, std::memory_order::acq_rel);
					return Private::FTaskAttributionAccess::Make(OverflowAttributionId, OverflowAttributionId);
				}
				if (OwnerId == MaxTaskAttributionOwners)
				{
					OwnerId = OwnerCount++;
					Owners[OwnerId] = CopyTaskAttributionLabel(Owner);
				}
				const uint16 CategoryId = PairCount++;
				Pairs[CategoryId] = {OwnerId, CopyTaskAttributionLabel(Category)};
#if DURIN_WITH_TRACY
				Profiling::RegisterTaskProfilerAttribution(OwnerId, CategoryId, Owner, Category);
#endif
				return Private::FTaskAttributionAccess::Make(OwnerId, CategoryId);
			}

			auto Snapshot() const -> std::vector<FTaskOwnerCategoryDiagnostics>
			{
				std::lock_guard Lock(Mutex);
				std::vector<FTaskOwnerCategoryDiagnostics> Result;
				Result.reserve(PairCount);
				for (uint16 CategoryId = 0; CategoryId < PairCount; ++CategoryId)
				{
					const FTaskAttributionPair& Pair = Pairs[CategoryId];
					FTaskOwnerCategoryDiagnostics& Entry = Result.emplace_back();
					Entry.OwnerId = Pair.OwnerId;
					Entry.CategoryId = CategoryId;
					Entry.Owner = Owners[Pair.OwnerId].View();
					Entry.Category = Pair.Category.View();
				}
				return Result;
			}

			auto GetOverflowCount() const -> uint64 { return OverflowCount.load(std::memory_order::acquire); }

			void ResetForTests()
			{
				std::lock_guard Lock(Mutex);
				Owners = {};
				Pairs = {};
				OwnerCount = 2;
				PairCount = 2;
				OverflowCount.store(0, std::memory_order::release);
				InitializeReservedAttributions();
			}

		private:
			void InitializeReservedAttributions()
			{
				Owners[UnattributedAttributionId] = CopyTaskAttributionLabel("Unattributed");
				Owners[OverflowAttributionId] = CopyTaskAttributionLabel("Overflow");
				Pairs[UnattributedAttributionId] = {UnattributedAttributionId, CopyTaskAttributionLabel("Unattributed")};
				Pairs[OverflowAttributionId] = {OverflowAttributionId, CopyTaskAttributionLabel("Overflow")};
			}

			mutable std::mutex Mutex;
			std::array<FTaskAttributionLabel, MaxTaskAttributionOwners> Owners{};
			std::array<FTaskAttributionPair, MaxTaskAttributionPairs> Pairs{};
			uint16 OwnerCount = 2;
			uint16 PairCount = 2;
			std::atomic<uint64> OverflowCount = 0;
		};

		FTaskAttributionRegistry GTaskAttributionRegistry;

		enum class ETaskAggregateCounter : uint8
		{
			Accepted,
			Completed,
			ParallelForOperation,
			Count,
		};

		enum class ETaskAggregateGauge : uint8
		{
			Waiting,
			Queued,
			Running,
			Nonterminal,
			PayloadBytes,
			Count,
		};

		enum class ETaskAggregateHistogram : uint8
		{
			QueueResidency,
			Execution,
			PayloadBytes,
			Count,
		};

		constexpr auto AggregateIndex(auto Value) -> size_t
		{
			return static_cast<size_t>(Value);
		}

		auto TaskHistogramBucket(uint64 Value) -> size_t
		{
			if (Value == 0) return 0;
			return std::min<size_t>(31, 64 - static_cast<size_t>(std::countl_zero(Value)));
		}

		struct FTaskOwnerCategoryAggregate
		{
			auto Increment(ETaskAggregateCounter Counter) -> void
			{
				Counters[AggregateIndex(Counter)].fetch_add(1, std::memory_order::acq_rel);
			}

			auto Add(ETaskAggregateGauge Gauge, uint64 Value) -> void
			{
				if (Value == 0) return;
				const size_t Index = AggregateIndex(Gauge);
				const uint64 CurrentValue = Current[Index].fetch_add(Value, std::memory_order::acq_rel) + Value;
				uint64 PeakValue = Peak[Index].load(std::memory_order::acquire);
				while (PeakValue < CurrentValue && !Peak[Index].compare_exchange_weak(PeakValue, CurrentValue, std::memory_order::acq_rel)) {}
			}

			auto Subtract(ETaskAggregateGauge Gauge, uint64 Value) -> void
			{
				if (Value == 0) return;
				const uint64 PreviousValue = Current[AggregateIndex(Gauge)].fetch_sub(Value, std::memory_order::acq_rel);
				check(PreviousValue >= Value);
			}

			auto Record(ETaskAggregateHistogram Histogram, uint64 Value) -> void
			{
				Histograms[AggregateIndex(Histogram)][TaskHistogramBucket(Value)].fetch_add(1, std::memory_order::acq_rel);
			}

			auto Snapshot(FTaskOwnerCategoryDiagnostics& Out) const -> void
			{
				auto Counter = [this](ETaskAggregateCounter Value) { return Counters[AggregateIndex(Value)].load(std::memory_order::acquire); };
				auto Gauge = [this](ETaskAggregateGauge Value) { return Current[AggregateIndex(Value)].load(std::memory_order::acquire); };
				auto GaugePeak = [this](ETaskAggregateGauge Value) { return Peak[AggregateIndex(Value)].load(std::memory_order::acquire); };
				Out.AcceptedCount = Counter(ETaskAggregateCounter::Accepted);
				Out.CompletedCount = Counter(ETaskAggregateCounter::Completed);
				Out.ParallelForOperationCount = Counter(ETaskAggregateCounter::ParallelForOperation);
				Out.CurrentWaitingCount = Gauge(ETaskAggregateGauge::Waiting);
				Out.CurrentQueuedCount = Gauge(ETaskAggregateGauge::Queued);
				Out.CurrentRunningCount = Gauge(ETaskAggregateGauge::Running);
				Out.CurrentNonterminalCount = Gauge(ETaskAggregateGauge::Nonterminal);
				Out.CurrentPayloadBytes = Gauge(ETaskAggregateGauge::PayloadBytes);
				Out.PeakPayloadBytes = GaugePeak(ETaskAggregateGauge::PayloadBytes);
				for (size_t Bucket = 0; Bucket < 32; ++Bucket)
				{
					Out.QueueResidencyHistogram[Bucket] = Histograms[AggregateIndex(ETaskAggregateHistogram::QueueResidency)][Bucket].load(std::memory_order::acquire);
					Out.ExecutionHistogram[Bucket] = Histograms[AggregateIndex(ETaskAggregateHistogram::Execution)][Bucket].load(std::memory_order::acquire);
					Out.PayloadBytesHistogram[Bucket] = Histograms[AggregateIndex(ETaskAggregateHistogram::PayloadBytes)][Bucket].load(std::memory_order::acquire);
				}
			}

			std::array<std::atomic<uint64>, AggregateIndex(ETaskAggregateCounter::Count)> Counters{};
			std::array<std::atomic<uint64>, AggregateIndex(ETaskAggregateGauge::Count)> Current{};
			std::array<std::atomic<uint64>, AggregateIndex(ETaskAggregateGauge::Count)> Peak{};
			std::array<std::array<std::atomic<uint64>, 32>, AggregateIndex(ETaskAggregateHistogram::Count)> Histograms{};
		};

	}

	struct FTaskAccountingSnapshot
	{
		FTaskAttribution Attribution;
		uint64 PayloadBytes = 0;
		uint64 QueueResidencyNanoseconds = 0;
		uint64 ExecutionNanoseconds = 0;
	};

	struct FTaskSchedulerLifetimeAccounting
	{
		std::atomic<uint64> RetainedTerminalTaskCount = 0;
		std::atomic<uint64> RetainedTerminalResultCount = 0;
	};

	namespace
	{

		enum class ETaskSchedulerLifetime : uint8
		{
			Stopped,
			Running,
			ShuttingDown,
		};

		std::atomic<uint64> GNextTaskId = 1;
		std::mutex GTaskSchedulerMutex;
		std::condition_variable GTaskSchedulerCV;
		std::shared_ptr<FTaskScheduler> GTaskScheduler;
		ETaskSchedulerLifetime GTaskSchedulerLifetime = ETaskSchedulerLifetime::Stopped;
		uint64 GCompletedTaskSchedulerShutdowns = 0;
		std::shared_ptr<const FTaskSchedulerDiagnostics> GLastTaskSchedulerDiagnostics;
		std::shared_ptr<FTaskSchedulerLifetimeAccounting> GLastTaskSchedulerLifetimeAccounting;
		std::mutex GTaskTerminalPublicationTestHookMutex;
		std::function<void(uint64)> GTaskTerminalPublicationTestHook;
		std::atomic<bool> GTaskTerminalPublicationTestHookEnabled = false;
		std::mutex GTaskSchedulerSnapshotTestHookMutex;
		std::function<void()> GTaskSchedulerSnapshotTestHook;
		std::atomic<bool> GTaskSchedulerSnapshotTestHookEnabled = false;
		std::mutex GGameThreadDeferredQueueMutex;
		std::shared_ptr<FGameThreadDeferredWorkQueue> GGameThreadDeferredQueue;
		FGameThreadDeferredWorkQueueDiagnostics GLastGameThreadDeferredQueueDiagnostics;
		std::atomic<uint64> GNextGameThreadDeferredAdapterGeneration = 1;

		thread_local FTaskBase* GCurrentTaskState = nullptr;
		class FPipeExecutionScope
		{
		public:
			explicit FPipeExecutionScope(Tasks::FPipe* InOwner) : Owner(InOwner), Previous(Top)
			{
				if (Owner) Top = this;
			}
			~FPipeExecutionScope() { if (Owner) Top = Previous; }
			FPipeExecutionScope(const FPipeExecutionScope&) = delete;
			auto operator=(const FPipeExecutionScope&) -> FPipeExecutionScope& = delete;

			static auto Contains(const Tasks::FPipe* Target) -> bool
			{
				for (auto* Frame = Top; Frame; Frame = Frame->Previous)
					if (Frame->Owner == Target) return true;
				return false;
			}

		private:
			Tasks::FPipe* Owner;
			const FPipeExecutionScope* Previous;
			static inline thread_local const FPipeExecutionScope* Top = nullptr;
		};

		thread_local FTaskScheduler* GCurrentTaskScheduler = nullptr;
		thread_local bool GExecutingBlockingIOPool = false;
		thread_local uint32 GParallelForDepth = 0;
		thread_local std::optional<Tasks::ETaskThread> GProcessingNamedQueue;

		constexpr double LongWaitThresholdSeconds = 0.1;

		auto MonotonicNanoseconds() -> uint64
		{
			return static_cast<uint64>(std::chrono::duration_cast<std::chrono::nanoseconds>(
				std::chrono::steady_clock::now().time_since_epoch()
			).count());
		}

		auto InvokeTaskTerminalPublicationTestHook(uint64 TaskId) -> void
		{
			if (!GTaskTerminalPublicationTestHookEnabled.load(std::memory_order::acquire))
			{
				return;
			}
			std::function<void(uint64)> Hook;
			{
				std::lock_guard Lock(GTaskTerminalPublicationTestHookMutex);
				Hook = GTaskTerminalPublicationTestHook;
			}
			if (Hook)
			{
				Hook(TaskId);
			}
		}
	} // namespace

	auto RegisterTaskAttribution(std::string_view Owner, std::string_view Category) -> FTaskAttribution
	{
		return GTaskAttributionRegistry.Register(Owner, Category);
	}

	void Private::ResetTaskAttributionRegistryForTests()
	{
		{
			std::lock_guard Lock(GTaskSchedulerMutex);
			check(GTaskSchedulerLifetime == ETaskSchedulerLifetime::Stopped);
		}
		GTaskAttributionRegistry.ResetForTests();
	}


	enum class ETaskNodeKind : uint8 { Executable, Event };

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
		static TAtomicSharedPtr<FRenderThreadLocalQueue> GRenderLocalQueue;
		static thread_local FRenderThreadLocalQueue* GCurrentRenderQueue = nullptr;

		struct FRenderThreadLocalQueue::FWaitState
		{
			Private::FEventCount MainLoop;
			FNamedQueueNotifications LocalWait;
		};

		FRenderThreadLocalQueue::FRenderThreadLocalQueue() : WaitState(std::make_unique<FWaitState>()) {}
		FRenderThreadLocalQueue::~FRenderThreadLocalQueue() = default;

		auto FRenderThreadLocalQueue::Open() -> std::shared_ptr<FRenderThreadLocalQueue>
		{
			auto Queue = std::shared_ptr<FRenderThreadLocalQueue>(new FRenderThreadLocalQueue);
			require(!GRenderLocalQueue.Exchange(Queue));
			return Queue;
		}

		auto FRenderThreadLocalQueue::AttachToCurrentThread() -> void
		{
			check(IsInRenderingThread() && !GCurrentRenderQueue);
			GCurrentRenderQueue = this;
		}

		auto FRenderThreadLocalQueue::DetachFromCurrentThread() -> void
		{
			std::lock_guard Lock(Mutex);
			require(GCurrentRenderQueue == this && Tasks.empty() && !GRenderLocalQueue.Load());
			GCurrentRenderQueue = nullptr;
		}

		auto FRenderThreadLocalQueue::Enqueue(const TRefCountPtr<FQueuedWorkNode>& Task) -> void
		{
			{
				std::lock_guard Lock(Mutex);
				Tasks.push_back(Task);
			}
			WaitState->LocalWait.NotifyArrival();
			Notify();
		}

		auto FRenderThreadLocalQueue::ProcessOne(const FQueuedWorkNode* Target) -> bool
		{
			check(GCurrentRenderQueue == this);
			TRefCountPtr<FQueuedWorkNode> Task;
			{
				std::lock_guard Lock(Mutex);
				if (Tasks.empty()) return false;
				auto It = Tasks.begin();
				if (Target) It = std::ranges::find(Tasks, Target, &TRefCountPtr<FQueuedWorkNode>::GetReference);
				if (It == Tasks.end()) return false;
				Task = std::move(*It);
				Tasks.erase(It);
			}
			TGuardValue Processing(GProcessingNamedQueue, std::optional{Tasks::ETaskThread::RenderThread_Local});
			Task->Execute();
			return true;
		}

		auto FRenderThreadLocalQueue::ExchangeWaiter(Private::FEventCount* Next) -> Private::FEventCount*
		{
			check(GCurrentRenderQueue == this);
			return WaitState->LocalWait.ExchangeWaiter(Next);
		}

		auto FRenderThreadLocalQueue::PrepareWait() const -> uint64 { return WaitState->MainLoop.PrepareWait(); }
		auto FRenderThreadLocalQueue::Wait(uint64 Observed) const -> void
		{ WaitState->MainLoop.WaitFor(Observed, std::numeric_limits<double>::infinity()); }
		auto FRenderThreadLocalQueue::Notify() const -> void { WaitState->MainLoop.Notify(); }
	}

	struct Tasks::Private::FTaskConcurrencyLimiterState
	{
		std::mutex Mutex;
		std::unique_ptr<FThreadEvent> CompletionEvent;
		// ActiveTasks owns pending nodes until they receive a permit and execute.
		std::deque<FTaskBase*> Pending;
		uint64 TaskCount = 0;
		std::vector<uint32> FreeSlots;
		// A waiter takes the slot reference before retracting outside Mutex.
		std::vector<TRefCountPtr<FTaskBase>> Scheduled;
		auto AddTask() -> void { std::lock_guard Lock(Mutex); ++TaskCount; }
		auto RemoveTask(uint32 Slot) -> void;
	};

	struct FTaskNodeInit
	{
		Tasks::FPipe* Pipe = nullptr;
		std::shared_ptr<Tasks::Private::FTaskConcurrencyLimiterState> ConcurrencyLimiter;
		const char* DebugName = "Task";
		std::weak_ptr<FTaskScheduler> Scheduler;
		std::shared_ptr<FTaskSchedulerLifetimeAccounting> LifetimeAccounting;
		size_t PrerequisiteCount = 0;
		Tasks::ETaskThread Target = Tasks::ETaskThread::Worker;
		ETaskPriority Priority = ETaskPriority::Normal;
		uint64 EstimatedPayloadBytes = 0;
		std::shared_ptr<Private::FRenderThreadLocalQueue> RenderQueue;
		FTaskAttribution Attribution;
		ETaskNodeKind Kind = ETaskNodeKind::Executable;
	};

	FTaskBase::FTaskBase(size_t NodeBytes, bool bHasResult)
		: bHasResultStorage(bHasResult), SchedulerStorageBytes(NodeBytes)
	{}

	auto FTaskBase::Initialize(FTaskNodeInit& Init) -> void
	{
		TaskId = GNextTaskId.fetch_add(1, std::memory_order_acq_rel);
		DebugName = Init.DebugName ? Init.DebugName : "Task";
		Scheduler = Init.Scheduler;
		LifetimeAccounting = Init.LifetimeAccounting;
		const uint32 PipeLock = Init.Pipe ? 1u : 0u;
		NumLocks.store(1 + PipeLock, std::memory_order_relaxed);
		Target = Init.Target;
		QueuePriority.store(static_cast<EQueuedWorkPriority>(Init.Priority), std::memory_order_relaxed);
		EstimatedPayloadBytes = Init.EstimatedPayloadBytes;
		RenderQueue = Init.RenderQueue;
		Attribution = Init.Attribution;
		require(Init.Kind == ETaskNodeKind::Event || LifetimeAccounting);
		if (Init.PrerequisiteCount > 1)
			SchedulerStorageBytes += Init.PrerequisiteCount * sizeof(TRefCountPtr<FTaskBase>);

		if (Init.Kind == ETaskNodeKind::Event) Event = std::make_unique<FEventData>();
		// All throwing construction precedes payload transfer. On failure Init
		// still owns captures and is destroyed outside scheduler synchronization.
		Pipe = Init.Pipe;
		if (Pipe) { Pipe->AddTask(); bPipeCounted = true; }
		ConcurrencyLimiter = std::move(Init.ConcurrencyLimiter);
		if (ConcurrencyLimiter) ConcurrencyLimiter->AddTask();
	}

	FTaskBase::~FTaskBase()
	{
		if (bPipeCounted)
		{
			std::lock_guard Lock(Pipe->Mutex);
			Pipe->RemoveTaskLocked(this);
		}
		if (ConcurrencyLimiter) ConcurrencyLimiter->RemoveTask(ConcurrencySlot);
		requiref(!Event || Subsequents.IsClosed(),
			"Task event nodes must be completed before their final reference is released.");
		if (!LifetimeAccounting || !Subsequents.IsClosed())
		{
			return;
		}
		const uint64 PreviousTaskCount = LifetimeAccounting->RetainedTerminalTaskCount.fetch_sub(1, std::memory_order::acq_rel);
		require(PreviousTaskCount > 0);
		if (bHasResultStorage)
		{
			const uint64 PreviousResultCount = LifetimeAccounting->RetainedTerminalResultCount.fetch_sub(1, std::memory_order::acq_rel);
			require(PreviousResultCount > 0);
		}
	}


	auto FTaskBase::IsTaskEvent() const -> bool
	{ return Event != nullptr; }

	auto FTaskBase::NotifyStateChanged() -> void
	{
		TaskProgress.fetch_add(1, std::memory_order_relaxed);
		StateChangeEvent.Notify();
	}

	auto FTaskBase::FSubsequents::PushIfNotClosed(FSubsequentRef Dependent) -> bool
	{
		if (IsClosed()) return false;
		std::lock_guard Lock(Mutex);
		if (bClosed.load(std::memory_order_relaxed)) return false;
		Entries.Push(std::move(Dependent));
		return true;
	}

	auto FTaskBase::FSubsequents::Close() -> FEntries
	{
		std::lock_guard Lock(Mutex);
		check(!bClosed.load(std::memory_order_relaxed));
		bClosed.store(true, std::memory_order_release);
		return std::move(Entries);
	}

	auto FTaskBase::AddSubsequent(FSubsequentRef Dependent) -> bool
	{
		return Subsequents.PushIfNotClosed(std::move(Dependent));
	}

	auto FTaskBase::AccountSatisfiedPrerequisites(uint32 Satisfied) -> void
	{
		requiref(!Event || !Event->Triggered.load(std::memory_order_relaxed), "Task event prerequisite registration must finish before Trigger.");
		if (Satisfied)
		{
			const uint32 Previous = NumLocks.fetch_sub(Satisfied, std::memory_order_release);
			check(Previous > Satisfied);
		}
		if (Event) NotifyStateChanged();
	}

	auto FTaskBase::RegisterPrerequisite(const Tasks::FTask& Input, const FTaskScheduler* Owner,
		FPrerequisites::FWriteBatch& Batch) -> bool
	{
		if (!Input.State) return false;
		requiref(Input.State.GetReference() != this, "Task {} cannot depend on itself.", GetTaskId());
		requiref(Event || Input.State->IsTaskEvent() || Input.State->PinScheduler().get() == Owner,
			"Prerequisite task {} belongs to another scheduler.", Input.GetTaskId());
		return TryAddPrerequisite(Input.State, Batch);
	}

	auto FTaskBase::TryAddPrerequisite(const TRefCountPtr<FTaskBase>& Prerequisite,
		FPrerequisites::FWriteBatch& Batch) -> bool
	try
	{
		if (!Prerequisite->AddSubsequent(this)) return false;
		Batch.Push(Prerequisite);
		return true;
	}
	catch (const std::bad_alloc&) { Tasks::Detail::FailTaskAllocation(); }

	auto FTaskBase::ExecuteBody() -> void
	{
		requiref(false, "Only executable task nodes may run a task body.");
	}

	auto FTaskBase::EnterPipe() -> bool
	{
		TRefCountPtr<FTaskBase> Previous;
		{
			std::lock_guard PipeLock(Pipe->Mutex);
			Previous = std::exchange(Pipe->LastTask, this);
		}
		if (!Previous) return true;
		// The predecessor may release the pipe lock as soon as we register. Its backlink
		// must be visible before the body can consume the execution prerequisites.
		FPrerequisites::FWriteBatch Batch(Prerequisites);
		Batch.Lock();
		return !TryAddPrerequisite(Previous, Batch);
	}

	auto FTaskBase::EnterConcurrencyLimiter() -> bool
	{
		if (!ConcurrencyLimiter) return true;
		std::lock_guard Lock(ConcurrencyLimiter->Mutex);
		if (!ConcurrencyLimiter->FreeSlots.empty())
		{
			ConcurrencySlot = ConcurrencyLimiter->FreeSlots.back();
			ConcurrencyLimiter->FreeSlots.pop_back();
			return true;
		}
		ConcurrencyLimiter->Pending.push_back(this);
		return false;
	}

	auto FTaskBase::GetConcurrencySlot() const -> uint32
	{ return ConcurrencySlot; }

	auto FTaskBase::GetConcurrencyLimiter() const -> Tasks::Private::FTaskConcurrencyLimiterState*
	{ return ConcurrencyLimiter.get(); }

	auto FTaskBase::CompleteConcurrencyWork() -> std::shared_ptr<Tasks::Private::FTaskConcurrencyLimiterState>
	{
		auto Limiter = std::move(ConcurrencyLimiter);
		if (Limiter) Limiter->RemoveTask(ConcurrencySlot);
		return Limiter;
	}

	auto FTaskBase::GetPipe() const -> Tasks::FPipe*
	{ return Pipe; }

	auto FTaskBase::MarkDispatched() -> void
	{ DispatchTimeNanoseconds = MonotonicNanoseconds(); }

	auto FTaskBase::Discard() -> void
	{ requiref(false, "Executor discarded accepted task {}.", GetDebugName()); std::terminate(); }

	auto FTaskBase::GetName() const -> const char*
	{ return GetDebugName(); }

	auto FTaskBase::TryMarkRunning() -> bool
	{
		uint32 Expected = 0;
		if (!NumLocks.compare_exchange_strong(Expected, ExecutionFlag + 1,
			std::memory_order_acq_rel, std::memory_order_relaxed)) return false;
		StartTimeNanoseconds = MonotonicNanoseconds();
		ActiveThreadId.store(FPlatformLTS::GetCurrentThreadId(), std::memory_order_relaxed);
		Prerequisites.PopAll();
		return true;
	}

	auto FTaskBase::PinRenderQueue() const -> std::shared_ptr<Private::FRenderThreadLocalQueue>
	{ return RenderQueue.lock(); }

	auto FTaskBase::GetRetractionRestriction(uint32 ThreadId, const FTaskBase* Root) const -> const char*
	{
		if (Subsequents.IsClosed()) return nullptr;
		const uint32 Locks = NumLocks.load(std::memory_order_relaxed);
		if (ActiveThreadId.load(std::memory_order_relaxed) == ThreadId)
		{
			const bool DirectWait = this == Root && (this == GCurrentTaskState || Locks == ExecutionFlag);
			return DirectWait ? "A task cannot wait for itself." : "Task wait would create a dependency cycle.";
		}
		// Only an unstarted deferred callback still requires a future game-thread pump.
		if (Locks >= ExecutionFlag) return nullptr;
		if (Target == Tasks::ETaskThread::GameThreadDeferred && GIsGameThreadIdInitialized && IsInGameThread())
			return "Task wait is unsupported on this thread.";
		return nullptr;
	}

	auto FTaskBase::IsCompleted() const -> bool
	{
		return Subsequents.IsClosed();
	}

	auto FTaskBase::GetDiagnosticState() const -> ETaskState
	{
		if (Subsequents.IsClosed()) return ETaskState::Completed;
		const uint32 Locks = NumLocks.load(std::memory_order_relaxed);
		if (IsTaskEvent() || Locks >= ExecutionFlag) return ETaskState::Running;
		// Launch and outstanding prerequisites are waiting. A pipe's final lock is queue residency
		// for the state gauge, but executor residency starts only at dispatch.
		if (Locks > (Pipe ? 1u : 0u)) return ETaskState::Waiting;
		return ETaskState::Queued;
	}

	auto FTaskBase::GetAccountingSnapshot() const -> FTaskAccountingSnapshot
	{
		return {
			.Attribution = Attribution,
			.PayloadBytes = EstimatedPayloadBytes,
			.QueueResidencyNanoseconds = DispatchTimeNanoseconds == 0 || StartTimeNanoseconds == 0 ? 0 : StartTimeNanoseconds - DispatchTimeNanoseconds,
			.ExecutionNanoseconds = StartTimeNanoseconds == 0 || FinishTimeNanoseconds == 0 ? 0 : FinishTimeNanoseconds - StartTimeNanoseconds,
		};
	}

	auto FTaskBase::GetDebugName() const -> const char*
	{ return DebugName.c_str(); }

	auto FTaskBase::GetTaskId() const -> uint64
	{ return TaskId; }

	auto FTaskBase::PinScheduler() const -> std::shared_ptr<FTaskScheduler>
	{ return Scheduler.lock(); }

	auto FTaskBase::GetTarget() const -> Tasks::ETaskThread
	{ return Target; }

	auto FTaskBase::GetPriority() const -> ETaskPriority
	{ return static_cast<ETaskPriority>(QueuePriority.load(std::memory_order_relaxed)); }

	auto FTaskBase::GetAttribution() const -> FTaskAttribution
	{ return Attribution; }

	auto FTaskBase::GetSchedulerStorageBytes() const -> uint64
	{ return SchedulerStorageBytes; }

	static auto RetractNamedThreadTask(const TRefCountPtr<FTaskBase>& State) -> bool;
	auto DispatchGameThreadDeferredTask(const TRefCountPtr<FTaskBase>& State) -> bool;
	class FTaskScheduler final : public std::enable_shared_from_this<FTaskScheduler>
	{
	public:
		static auto Create(const FTaskSchedulerConfig& Config) -> std::shared_ptr<FTaskScheduler>
		{
			auto Scheduler = std::shared_ptr<FTaskScheduler>(new FTaskScheduler());
			const uint32 NumThreads = Config.NumWorkerThreads > 0 ? Config.NumWorkerThreads : GetDefaultThreadPoolThreadCount();
			if (!Scheduler->Pool.Create(NumThreads, "EngineWorker"))
			{
				return nullptr;
			}

			if (!Scheduler->BlockingIOPool.Create(Config.NumBlockingIOThreads, "EngineBlockingIO")) return nullptr;
			Scheduler->BlockingIOWarningThreshold = Config.BlockingIOWarningThreshold;
			Scheduler->WorkerCount = NumThreads;
			Scheduler->TaskWarningThreshold = Config.TaskWarningThreshold;
			Scheduler->bAcceptingTasks = true;
			return Scheduler;
		}

		auto BeginSubmission() -> void
		{
			std::lock_guard Lock(Mutex);
			++PendingSubmissions;
		}
		auto EndSubmission() -> void
		{
			std::lock_guard Lock(Mutex);
			require(PendingSubmissions > 0);
			--PendingSubmissions;
			QuiescenceCV.notify_all();
		}
		auto WaitForSubmissions() -> void
		{
			std::unique_lock Lock(Mutex);
			QuiescenceCV.wait(Lock, [this] { return PendingSubmissions == 0; });
		}

		auto GetAggregate(FTaskAttribution Attribution) -> FTaskOwnerCategoryAggregate&
		{
			const uint16 CategoryId = Private::FTaskAttributionAccess::GetCategoryId(Attribution);
			return OwnerCategoryAggregates[CategoryId < MaxTaskAttributionPairs ? CategoryId : OverflowAttributionId];
		}

		auto RecordAcceptedTask(const FTaskAccountingSnapshot& Task) -> void
		{
			FTaskOwnerCategoryAggregate& Aggregate = GetAggregate(Task.Attribution);
			Aggregate.Increment(ETaskAggregateCounter::Accepted);
			Aggregate.Add(ETaskAggregateGauge::Nonterminal, 1);
			Aggregate.Add(ETaskAggregateGauge::Waiting, 1);
			Aggregate.Add(ETaskAggregateGauge::PayloadBytes, Task.PayloadBytes);
			Aggregate.Record(ETaskAggregateHistogram::PayloadBytes, Task.PayloadBytes);
		}

		auto OnTaskQueued(FTaskAttribution Attribution) -> void
		{
			FTaskOwnerCategoryAggregate& Aggregate = GetAggregate(Attribution);
			Aggregate.Subtract(ETaskAggregateGauge::Waiting, 1);
			Aggregate.Add(ETaskAggregateGauge::Queued, 1);
		}

		auto OnTaskStarted(const FTaskAccountingSnapshot& Task) -> void
		{
			FTaskOwnerCategoryAggregate& Aggregate = GetAggregate(Task.Attribution);
			Aggregate.Subtract(ETaskAggregateGauge::Queued, 1);
			Aggregate.Add(ETaskAggregateGauge::Running, 1);
			Aggregate.Record(ETaskAggregateHistogram::QueueResidency, Task.QueueResidencyNanoseconds);
		}

		auto RecordParallelForOperation(FTaskAttribution Attribution) -> void
		{
			GetAggregate(Attribution).Increment(ETaskAggregateCounter::ParallelForOperation);
		}

		auto GetWorkerCount() const -> uint32 { return WorkerCount; }
		auto Submit(const TRefCountPtr<FTaskBase>& State, const char* Name, const FTaskLaunchOptions& Options,
			size_t InputCount, const std::function<void()>& Register) -> void
		{
			FTaskNodeInit Init;
			Init.Pipe = Options.Pipe;
			Init.ConcurrencyLimiter = Options.ConcurrencyLimiter;
			Init.DebugName = Name;
			Init.Scheduler = weak_from_this();
			Init.LifetimeAccounting = LifetimeAccounting;
			const auto Target = Options.Target;
			Init.Target = Target;
			Init.Priority = Options.Priority;
			Init.EstimatedPayloadBytes = Options.EstimatedPayloadBytes;
			if (Target == Tasks::ETaskThread::RenderThread_Local)
			{
				Init.RenderQueue = Private::GRenderLocalQueue.Load();
				requiref(Init.RenderQueue, "Task {} requires an active render-local queue.", Init.DebugName ? Init.DebugName : "Task");
			}
			Init.Attribution = Options.Attribution;
			checkf(!Options.Pipe || !Options.ConcurrencyLimiter, "A task cannot use both a pipe and a concurrency limiter.");
			checkf((!Options.Pipe && !Options.ConcurrencyLimiter) || Target == Tasks::ETaskThread::Worker,
				"Piped and concurrency-limited tasks require the worker executor.");
			Init.PrerequisiteCount = InputCount;
			State->Initialize(Init);
			bool bReportOverload = false;
			{
				std::lock_guard Lock(Mutex);
				requiref(Target != Tasks::ETaskThread::RenderThread_Local || Init.RenderQueue == Private::GRenderLocalQueue.Load(),
					"Render-local queue changed before admitting task {}.", State->GetTaskId());
				requiref(bAcceptingTasks, "The scheduler has stopped accepting tasks (task {}).", State->GetTaskId());

				++CurrentTrackedTaskCount;
				PeakTrackedTaskCount = std::max(PeakTrackedTaskCount, CurrentTrackedTaskCount);

				try
				{
					ActiveTasks.emplace(State->GetTaskId(), State);
					if (Target == Tasks::ETaskThread::BlockingIO) ++BlockingIOTrackedTasks;
				}
				catch (...)
				{
					require(CurrentTrackedTaskCount > 0);
					--CurrentTrackedTaskCount;
					ActiveTasks.erase(State->GetTaskId());
					throw;
				}
				auto& Storage = ExecutorStorage[static_cast<size_t>(Target)];
				++Storage.CurrentNodes;
				++Storage.CurrentPendingNodes;
				Storage.CurrentPendingBytes += State->GetSchedulerStorageBytes();
				Storage.PeakPendingNodes = std::max(Storage.PeakPendingNodes, Storage.CurrentPendingNodes);
				Storage.PeakPendingBytes = std::max(Storage.PeakPendingBytes, Storage.CurrentPendingBytes);
				Storage.CurrentBytes += State->GetSchedulerStorageBytes();
				Storage.PeakNodes = std::max(Storage.PeakNodes, Storage.CurrentNodes);
				Storage.PeakBytes = std::max(Storage.PeakBytes, Storage.CurrentBytes);
				const uint64 Threshold = Target == Tasks::ETaskThread::BlockingIO ? BlockingIOWarningThreshold : TaskWarningThreshold;
				if (Storage.CurrentNodes == Threshold + 1)
				{
					const uint64 Crossings = ++Storage.OverloadCrossings;
					bReportOverload = (Crossings & (Crossings - 1)) == 0;
				}
				RecordAcceptedTask(State->GetAccountingSnapshot());
			}

			// Registry publication commits lifetime tracking before activation.
			try
			{
				if (bReportOverload) DURIN_WARN("Task executor {} crossed its storage threshold; valid work remains queued.", static_cast<uint32>(Target));
				if (InputCount != 0) Register();
			}
			catch (const std::bad_alloc&)
			{
				requiref(false, "Task registration allocation failed.");
				std::terminate();
			}
			catch (...)
			{
				requiref(false, "Enumerating prerequisites for accepted task {} threw an exception.", Name);
			}
			State->Unlock(); // Release the launch lock after every registration is committed.
		}

		auto SetPriority(const TRefCountPtr<FTaskBase>& State, ETaskPriority Value) -> void
		{
			const auto Priority = static_cast<EQueuedWorkPriority>(Value);
			require(Priority <= EQueuedWorkPriority::Low);
			const auto Target = State->GetTarget();
			if (Target == Tasks::ETaskThread::Worker || Target == Tasks::ETaskThread::BlockingIO)
			{
				auto& ExecutionPool = Target == Tasks::ETaskThread::BlockingIO ? BlockingIOPool : Pool;
				ExecutionPool.SetPriorityNode(State, Priority);
			}
			else State->QueuePriority.store(Priority, std::memory_order_relaxed);
		}
		auto DispatchTask(const TRefCountPtr<FTaskBase>& State) -> void
		{
			try
			{
				State->MarkDispatched();
				if (State->GetTarget() == Tasks::ETaskThread::RenderThread_Local)
				{
					auto Queue = State->PinRenderQueue();
					require(Queue);
					Queue->Enqueue(State);
					State->NotifyStateChanged();
					return;
				}
				if (State->GetTarget() == Tasks::ETaskThread::GameThread || State->GetTarget() == Tasks::ETaskThread::GameThreadDeferred)
				{
					require(DispatchGameThreadDeferredTask(State));
					State->NotifyStateChanged();
					return;
				}

				auto& ExecutionPool = State->GetTarget() == Tasks::ETaskThread::BlockingIO ? BlockingIOPool : Pool;
				bool bAccepted;
				{
					std::unique_lock<std::mutex> PublicationLock;
					if (auto* Limiter = State->GetConcurrencyLimiter())
					{
						// Make the slot claimable only once the pool can execute its node.
						PublicationLock = std::unique_lock(Limiter->Mutex);
						Limiter->Scheduled[State->GetConcurrencySlot()] = State;
					}
					bAccepted = ExecutionPool.EnqueueNode(State);
				}
				require(bAccepted);
				State->NotifyStateChanged();
			}
			catch (const std::bad_alloc&)
			{
				requiref(false, "Task dispatch allocation failed.");
				std::terminate();
			}

		}

		auto ExecuteTask(
			const TRefCountPtr<FTaskBase>& State,
			bool bWorkerExecution) -> void
		{
			if (!State->TryMarkRunning())
			{
				return;
			}
			{
				std::lock_guard Lock(Mutex);
				auto& Storage = ExecutorStorage[static_cast<size_t>(State->GetTarget())];
				--Storage.CurrentPendingNodes;
				Storage.CurrentPendingBytes -= State->GetSchedulerStorageBytes();
				++Storage.CurrentRunningBodies;
				Storage.PeakRunningBodies = std::max(Storage.PeakRunningBodies, Storage.CurrentRunningBodies);
			}
			OnTaskStarted(State->GetAccountingSnapshot());
			if (bWorkerExecution) OnWorkerStarted();
			DURIN_PROFILE_CPU_ZONE_NAMED("Task.Execute");

			TGuardValue BlockingIOPoolScope(GExecutingBlockingIOPool,
				GExecutingBlockingIOPool || State->GetTarget() == Tasks::ETaskThread::BlockingIO);
			{
				TGuardValue TaskScope(GCurrentTaskState, State.GetReference());
				TGuardValue SchedulerScope(GCurrentTaskScheduler, this);
				FPipeExecutionScope PipeScope(State->GetPipe());
				InvokeTaskBody(State->GetDebugName(), [&] { State->ExecuteBody(); });
				std::lock_guard Lock(Mutex);
				--ExecutorStorage[static_cast<size_t>(State->GetTarget())].CurrentRunningBodies;
			}
			State->FinishBody();

			if (bWorkerExecution) OnWorkerFinished();
		}

		auto CloseAdmission() -> void
		{
			std::lock_guard Lock(Mutex);
			bAcceptingTasks = false;
		}

		auto Shutdown() -> void
		{
			CloseAdmission();

			{
				std::unique_lock Lock(Mutex);
				if (!QuiescenceCV.wait_for(Lock, std::chrono::duration<double>(LongWaitThresholdSeconds), [this]() {
					return ActiveTasks.empty();
				}))
				{
					std::vector<TRefCountPtr<FTaskBase>> NonterminalTasks;
					NonterminalTasks.reserve(ActiveTasks.size());
					for (const auto& [TaskId, Task] : ActiveTasks)
					{
						NonterminalTasks.emplace_back(Task);
					}
					LongWaitCount.fetch_add(1, std::memory_order::acq_rel);
					Lock.unlock();
					for (const TRefCountPtr<FTaskBase>& Task : NonterminalTasks)
					{
						const auto State = Task->GetDiagnosticState();
						if (State == ETaskState::Completed) continue;
						DURIN_WARN(
							"Task scheduler shutdown is waiting for a nonterminal task. (task: {}, id: {}, state: {})",
							Task->GetDebugName(),
							Task->GetTaskId(),
							static_cast<uint32>(State)
						);
					}
					Lock.lock();
					QuiescenceCV.wait(Lock, [this]() {
						return ActiveTasks.empty();
					});
				}
			}

			Pool.Destroy(true);
			BlockingIOPool.Destroy(true);
		}

		auto OnTaskTerminal(const TRefCountPtr<FTaskBase>& State) -> void
		{
			const FTaskAccountingSnapshot Task = State->GetAccountingSnapshot();
			FTaskOwnerCategoryAggregate& Aggregate = GetAggregate(Task.Attribution);
			Aggregate.Subtract(ETaskAggregateGauge::Nonterminal, 1);
			Aggregate.Subtract(ETaskAggregateGauge::Running, 1);
			Aggregate.Subtract(ETaskAggregateGauge::PayloadBytes, Task.PayloadBytes);
			Aggregate.Increment(ETaskAggregateCounter::Completed);
			Aggregate.Record(ETaskAggregateHistogram::Execution, Task.ExecutionNanoseconds);

			std::lock_guard Lock(Mutex);
			if (State->GetTarget() == Tasks::ETaskThread::BlockingIO) { require(BlockingIOTrackedTasks > 0); --BlockingIOTrackedTasks; }
			auto& Storage = ExecutorStorage[static_cast<size_t>(State->GetTarget())];
			--Storage.CurrentNodes;
			Storage.CurrentBytes -= State->GetSchedulerStorageBytes();
			const size_t RemovedTaskCount = ActiveTasks.erase(State->GetTaskId());
			check(RemovedTaskCount == 1);
			require(CurrentTrackedTaskCount > 0);
			--CurrentTrackedTaskCount;
			CompletedTaskCount.fetch_add(1, std::memory_order::acq_rel);
			QuiescenceCV.notify_all();
		}

		auto RetractTaskBody(const TRefCountPtr<FTaskBase>& Task) -> bool
		{
			if (Task->GetTarget() == Tasks::ETaskThread::Worker) return Pool.TryExecuteNode(Task);
			if (Task->GetTarget() == Tasks::ETaskThread::BlockingIO && GExecutingBlockingIOPool) return BlockingIOPool.TryExecuteNode(Task);
			if (Task->GetTarget() == Tasks::ETaskThread::RenderThread_Local || Task->GetTarget() == Tasks::ETaskThread::GameThread)
				return RetractNamedThreadTask(Task);
			return false;
		}

		static auto RetractTask(const TRefCountPtr<FTaskBase>& Task, const FTaskWaitDeadline& Deadline,
			const FTaskBase* Root, uint32 Depth = 0) -> void
		{
			if (Deadline.IsExpired() || Task->IsCompleted()) return;
			const char* Restriction = Task->GetRetractionRestriction(FPlatformLTS::GetCurrentThreadId(), Root);
			requiref(!Restriction, "{}", Restriction);
			const auto Target = Task->GetTarget();
			if (Target == Tasks::ETaskThread::GameThreadDeferred ||
				(Target == Tasks::ETaskThread::GameThread && (!GIsGameThreadIdInitialized || !IsInGameThread())) ||
				(Target == Tasks::ETaskThread::RenderThread_Local &&
					(!Private::GCurrentRenderQueue || Task->PinRenderQueue().get() != Private::GCurrentRenderQueue))) return;
			constexpr uint32 MaxRetractionDepth = 200;
			if (Depth == MaxRetractionDepth) return;

			// Check the phase while taking the list so a racing executor cannot publish
			// nested work between the check and the transfer.
			auto ExecutionPrerequisites = Task->Prerequisites.PopAllIf([&] {
				const uint32 Locks = Task->NumLocks.load(std::memory_order_relaxed);
				return Locks != 0 && Locks < FTaskBase::ExecutionFlag;
			});
			for (auto& Dependency : ExecutionPrerequisites.View())
			{
				RetractTask(Dependency, Deadline, Root, Depth + 1);
				Dependency = nullptr;
			}
			if (Task->IsTaskEvent() || Deadline.IsExpired()) return;
			auto Scheduler = Task->PinScheduler();
			if (!Scheduler || !Scheduler->RetractTaskBody(Task)) return;
			auto NestedTasks = Task->Prerequisites.PopAll();
			for (auto& Nested : NestedTasks.View())
			{
				RetractTask(Nested, Deadline, Root, Depth + 1);
				Nested = nullptr;
			}
		}

		auto HasRenderLocalTasks() const -> bool
		{
			std::lock_guard Lock(Mutex);
			return ExecutorStorage[static_cast<size_t>(Tasks::ETaskThread::RenderThread_Local)].CurrentNodes != 0;
		}

		auto GetActiveTaskCount() const -> uint64
		{
			std::lock_guard Lock(Mutex);
			return ActiveTasks.size();
		}

		auto WaitForGraphProgress(double TimeoutSeconds) -> void
		{
			std::unique_lock Lock(Mutex);
			QuiescenceCV.wait_for(Lock, std::chrono::duration<double>(TimeoutSeconds));
		}

		auto RecordShutdownLongWait() -> void
		{
			LongWaitCount.fetch_add(1, std::memory_order::acq_rel);
		}

		auto RecordLongWait(const char* WaiterName, const FTaskBase& Target, ETaskState State, uint64 ElapsedNanoseconds) -> void
		{
			std::lock_guard Lock(Mutex);
			LastLongWaiterName = WaiterName ? WaiterName : "Unknown";
			LastLongWaitTargetName = Target.GetDebugName();
			LastLongWaitTargetTaskId = Target.GetTaskId();
			LastLongWaitTargetState = State;
			LastLongWaitElapsedNanoseconds = ElapsedNanoseconds;
			LongWaitCount.fetch_add(1, std::memory_order::acq_rel);
		}

		auto OnWorkerStarted() -> void
		{
			ActiveWorkerCount.fetch_add(1, std::memory_order::acq_rel);
		}

		auto OnWorkerFinished() -> void
		{
			const uint32 PreviousCount = ActiveWorkerCount.fetch_sub(1, std::memory_order::acq_rel);
			check(PreviousCount > 0);
		}

		auto PublishProfilerPlots() -> void
		{
			std::vector<FTaskOwnerCategoryDiagnostics> Entries = GTaskAttributionRegistry.Snapshot();
			for (FTaskOwnerCategoryDiagnostics& Entry : Entries)
			{
				OwnerCategoryAggregates[Entry.CategoryId].Snapshot(Entry);
				Profiling::TaskAggregatePlots(
					Entry.OwnerId,
					Entry.CategoryId,
					Entry.CurrentWaitingCount + Entry.CurrentQueuedCount,
					Entry.CurrentRunningCount,
					Entry.CompletedCount,
					Entry.CurrentPayloadBytes);
			}
		}

		auto GetDiagnostics(bool bInRunning) -> FTaskSchedulerDiagnostics
		{
			FTaskSchedulerDiagnostics Snapshot;
			Snapshot.WorkerCount = WorkerCount;
			{
				std::lock_guard Lock(Mutex);
				Snapshot.ExecutorStorage = ExecutorStorage;
				Snapshot.CurrentTrackedTaskCount = CurrentTrackedTaskCount;
				Snapshot.PeakTrackedTaskCount = PeakTrackedTaskCount;
				Snapshot.BlockingIOTrackedTasks = BlockingIOTrackedTasks;
			}
			Snapshot.TaskWarningThreshold = TaskWarningThreshold;
			Snapshot.QueueDepth = Pool.GetNumQueuedTasks();
			Snapshot.BlockingIOWorkerCount = BlockingIOPool.GetNumThreads();
			Snapshot.BlockingIOQueueDepth = BlockingIOPool.GetNumQueuedTasks();
			Snapshot.BlockingIOWarningThreshold = BlockingIOWarningThreshold;
			Snapshot.ActiveWorkerCount = ActiveWorkerCount.load(std::memory_order::acquire);
			Snapshot.CompletedTaskCount = CompletedTaskCount.load(std::memory_order::acquire);
			Snapshot.LongWaitCount = LongWaitCount.load(std::memory_order::acquire);
			Snapshot.AttributionRegistrationOverflowCount = GTaskAttributionRegistry.GetOverflowCount();
			Snapshot.OwnerCategoryDiagnostics = GTaskAttributionRegistry.Snapshot();
			for (FTaskOwnerCategoryDiagnostics& Entry : Snapshot.OwnerCategoryDiagnostics)
			{
				OwnerCategoryAggregates[Entry.CategoryId].Snapshot(Entry);
			}
			Snapshot.bRunning = bInRunning;

			std::vector<TRefCountPtr<FTaskBase>> ActiveTaskSnapshot;
			{
				std::lock_guard Lock(Mutex);
				Snapshot.LastLongWaiterName = LastLongWaiterName;
				Snapshot.LastLongWaitTargetName = LastLongWaitTargetName;
				Snapshot.LastLongWaitTargetTaskId = LastLongWaitTargetTaskId;
				Snapshot.LastLongWaitTargetState = LastLongWaitTargetState;
				Snapshot.LastLongWaitElapsedNanoseconds = LastLongWaitElapsedNanoseconds;
				ActiveTaskSnapshot.reserve(ActiveTasks.size());
				for (const auto& [TaskId, Task] : ActiveTasks)
				{
					ActiveTaskSnapshot.emplace_back(Task);
				}
			}
			if (GTaskSchedulerSnapshotTestHookEnabled.load(std::memory_order::acquire))
			{
				std::function<void()> Hook;
				{
					std::lock_guard Lock(GTaskSchedulerSnapshotTestHookMutex);
					Hook = GTaskSchedulerSnapshotTestHook;
				}
				if (Hook) Hook();
			}
			Snapshot.NonterminalTaskCount = std::ranges::count_if(ActiveTaskSnapshot, [](const auto& Task) {
				return !Task->IsCompleted();
			});
			Snapshot.RetainedTerminalHandleCount = LifetimeAccounting->RetainedTerminalTaskCount.load(std::memory_order::acquire);
			Snapshot.RetainedTerminalResultCount = LifetimeAccounting->RetainedTerminalResultCount.load(std::memory_order::acquire);
			return Snapshot;
		}

		auto GetLifetimeAccounting() const -> const std::shared_ptr<FTaskSchedulerLifetimeAccounting>& { return LifetimeAccounting; }
	private:
		FQueuedThreadPool Pool;
		FQueuedThreadPool BlockingIOPool;
		uint32 BlockingIOWarningThreshold = 0;
		uint32 BlockingIOTrackedTasks = 0;
		mutable std::mutex Mutex;
		std::condition_variable QuiescenceCV;
		uint64 PendingSubmissions = 0;
		std::unordered_map<uint64, TRefCountPtr<FTaskBase>> ActiveTasks;
		std::shared_ptr<FTaskSchedulerLifetimeAccounting> LifetimeAccounting = std::make_shared<FTaskSchedulerLifetimeAccounting>();
		std::array<FTaskOwnerCategoryAggregate, MaxTaskAttributionPairs> OwnerCategoryAggregates{};
		std::atomic<uint32> ActiveWorkerCount = 0;
		std::atomic<uint64> CompletedTaskCount = 0;
		uint64 CurrentTrackedTaskCount = 0;
		uint64 PeakTrackedTaskCount = 0;
		std::atomic<uint64> LongWaitCount = 0;
		std::string LastLongWaiterName;
		std::string LastLongWaitTargetName;
		uint64 LastLongWaitTargetTaskId = 0;
		uint64 LastLongWaitElapsedNanoseconds = 0;
		ETaskState LastLongWaitTargetState = ETaskState::Invalid;
		uint32 WorkerCount = 0;
		std::array<FTaskExecutorStorageDiagnostics, static_cast<size_t>(Tasks::ETaskThread::GameThreadDeferred) + 1> ExecutorStorage;
		uint64 TaskWarningThreshold = 0;
		bool bAcceptingTasks = false;
	};

	auto FTaskBase::Execute() -> void
	{
		if (auto Owner = PinScheduler()) Owner->ExecuteTask(this, GetTarget() == Tasks::ETaskThread::Worker);
		else Discard();
	}

	class FGameThreadDeferredWorkQueue final : public std::enable_shared_from_this<FGameThreadDeferredWorkQueue>
	{
	public:
		FGameThreadDeferredWorkQueue(FGameThreadDeferredWorkQueueConfig InConfig, uint64 InAdapterGeneration)
			: Config(std::move(InConfig))
			, AdapterGeneration(InAdapterGeneration)
		{
			Diagnostics.AdapterGeneration = InAdapterGeneration;
			Diagnostics.bInstalled = true;
			Diagnostics.bAccepting = true;
		}

		auto ValidateLifetime() -> void
		{
			std::lock_guard Lock(Mutex);
			requiref(bAccepting, "The game-thread executor has stopped accepting tasks.");
		}

		auto Enqueue(const TRefCountPtr<FTaskBase>& State) -> bool
		{
			auto Entry = std::make_shared<FEntry>();
			Entry->State = State;
			Entry->PayloadBytes = sizeof(FEntry) + State->GetSchedulerStorageBytes();
			Entry->Priority = State->GetPriority();
			bool bReportOverload = false;
			{
				std::lock_guard Lock(Mutex);
				const uint64 PayloadBytes = Entry->PayloadBytes;
				if (!bAccepting)
				{
					++Diagnostics.RejectedCount;
					return false;
				}

				const bool bWasOverloaded = ActiveEntryCount > Config.QueuedEntriesWarningThreshold
					|| QueuedPayloadBytes > Config.QueuedBytesWarningThreshold;
				const bool bWillOverload = ActiveEntryCount + 1 > Config.QueuedEntriesWarningThreshold
					|| QueuedPayloadBytes + PayloadBytes > Config.QueuedBytesWarningThreshold;
				if ((!bWasOverloaded && bWillOverload) || PayloadBytes > Config.EntryBytesWarningThreshold)
				{
					const uint64 Crossings = ++Diagnostics.OverloadCrossings;
					bReportOverload = (Crossings & (Crossings - 1)) == 0;
				}
				auto& Queues = State->GetTarget() == Tasks::ETaskThread::GameThread ? AffinityQueues : DeferredQueues;
				Entry->Sequence = NextSequence++;
				Entry->EnqueueTimeNanoseconds = MonotonicNanoseconds();
				Queues[static_cast<size_t>(Entry->Priority)].emplace_back(std::move(Entry));
				++ActiveEntryCount;
				QueuedPayloadBytes += PayloadBytes;
				++Diagnostics.AcceptedCount;
				RefreshDepthDiagnosticsLocked();
				Diagnostics.PeakQueueDepth = std::max(Diagnostics.PeakQueueDepth, ActiveEntryCount);
				Diagnostics.PeakQueuedPayloadBytes = std::max(Diagnostics.PeakQueuedPayloadBytes, QueuedPayloadBytes);
			}

			if (State->GetTarget() == Tasks::ETaskThread::GameThread) WaitNotifications.NotifyArrival();
			if (bReportOverload) DURIN_WARN("Deferred task storage crossed a configured threshold; valid work remains queued.");
			return true;
		}

		FNamedQueueNotifications WaitNotifications;

		auto ProcessAffinityTask(const FTaskBase* Target) -> bool
		{
			CheckGameThread();
			std::shared_ptr<FEntry> Entry;
			bool bShouldExecute = false;
			{
				std::lock_guard Lock(Mutex);
				for (auto& Queue : AffinityQueues)
				{
					auto It = Queue.begin();
					if (Target) It = std::ranges::find_if(Queue, [Target](const auto& Entry) { return Entry->State.GetReference() == Target; });
					if (It == Queue.end()) continue;
					Entry = std::move(*It);
					Queue.erase(It);
					bShouldExecute = RetireEntryLocked(*Entry);
					break;
				}
			}
			if (!Entry) return false;
			if (bShouldExecute) ExecuteEntry(Entry);
			return true;
		}

		auto Pump(const FGameThreadDeferredPumpBudget& Budget) -> FGameThreadDeferredPumpResult
		{
			CheckGameThread();
			const auto PumpStart = std::chrono::steady_clock::now();
			FGameThreadDeferredPumpResult Result;
			{
				std::lock_guard Lock(Mutex);
				if (IsProcessingGameThreadTasks())
				{
					++Diagnostics.ReentrantPumpCount;
					return Result;
				}
			}
			TGuardValue Processing(GProcessingNamedQueue, std::optional{Tasks::ETaskThread::GameThread});

			while (Budget.bUnlimited || Result.ExecutedCallbacks < Budget.MaxCallbacks)
			{
				std::shared_ptr<FEntry> Entry;
				bool bShouldExecute;
				{
					std::lock_guard Lock(Mutex);
					for (size_t Index = 0; Index < AffinityQueues.size(); ++Index)
					{
						auto& Affinity = AffinityQueues[Index];
						auto& Deferred = DeferredQueues[Index];
						if (Affinity.empty() && Deferred.empty()) continue;
						auto& Queue = Deferred.empty() || (!Affinity.empty() && Affinity.front()->Sequence < Deferred.front()->Sequence)
							? Affinity : Deferred;
						Entry = std::move(Queue.front());
						Queue.pop_front();
						break;
					}
					if (!Entry) break;
					bShouldExecute = RetireEntryLocked(*Entry);
				}

				if (bShouldExecute)
				{
					ExecuteEntry(Entry);
					++Result.ExecutedCallbacks;
				}
				else ++Result.TerminalEntriesSkipped;

				if (!Budget.bUnlimited && std::chrono::duration<double>(std::chrono::steady_clock::now() - PumpStart).count() >= Budget.MaxSeconds)
				{
					break;
				}
			}

			Result.ElapsedNanoseconds = static_cast<uint64>(std::chrono::duration_cast<std::chrono::nanoseconds>(
				std::chrono::steady_clock::now() - PumpStart).count());
			{
				std::lock_guard Lock(Mutex);
				++Diagnostics.PumpCount;
				Diagnostics.PumpedCallbackCount += Result.ExecutedCallbacks;
				Diagnostics.PumpTimeNanoseconds += Result.ElapsedNanoseconds;
			}
			return Result;
		}

		auto PumpFrame() -> FGameThreadDeferredPumpResult
		{
			return Pump({
				.MaxCallbacks = Config.FrameMaxCallbacks,
				.MaxSeconds = Config.FrameMaxSeconds,
			});
		}

		auto CloseAdmission() -> void
		{
			std::lock_guard Lock(Mutex);
			bAccepting = false;
			Diagnostics.bAccepting = false;
		}

		auto GetDiagnostics() -> FGameThreadDeferredWorkQueueDiagnostics
		{
			std::lock_guard Lock(Mutex);
			uint64 OldestEnqueue = 0;
			for (const auto* Queues : {&AffinityQueues, &DeferredQueues})
			{
				for (const auto& Queue : *Queues)
				{
					if (!Queue.empty() && (OldestEnqueue == 0 || Queue.front()->EnqueueTimeNanoseconds < OldestEnqueue))
						OldestEnqueue = Queue.front()->EnqueueTimeNanoseconds;
				}
			}
			Diagnostics.OldestEntryAgeNanoseconds = OldestEnqueue == 0 ? 0 : MonotonicNanoseconds() - OldestEnqueue;
			return Diagnostics;
		}

		auto MarkUninstalled() -> FGameThreadDeferredWorkQueueDiagnostics
		{
			std::lock_guard Lock(Mutex);
			check(ActiveEntryCount == 0);
			bAccepting = false;
			Diagnostics.bAccepting = false;
			Diagnostics.bInstalled = false;
			return Diagnostics;
		}

	private:
		struct FEntry
		{
			TRefCountPtr<FTaskBase> State;
			uint64 PayloadBytes = 0;
			uint64 EnqueueTimeNanoseconds = 0;
			uint64 Sequence = 0;
			ETaskPriority Priority = ETaskPriority::Normal;
		};

		auto ExecuteEntry(const std::shared_ptr<FEntry>& Entry) -> void
		{
			TGuardValue Processing(GProcessingNamedQueue, std::optional{Tasks::ETaskThread::GameThread});
			const auto CallbackStart = std::chrono::steady_clock::now();
			if (std::shared_ptr<FTaskScheduler> Scheduler = Entry->State->PinScheduler())
			{
				Scheduler->ExecuteTask(Entry->State, false);
			}
			else
			{
				Entry->State->Discard();
			}
			const uint64 CallbackNanoseconds = static_cast<uint64>(std::chrono::duration_cast<std::chrono::nanoseconds>(
				std::chrono::steady_clock::now() - CallbackStart).count());
			{
				std::lock_guard Lock(Mutex);
				if (CallbackNanoseconds >= static_cast<uint64>(Config.LongCallbackSeconds * 1'000'000'000.0))
				{
					++Diagnostics.LongCallbackCount;
					Diagnostics.LastLongCallbackTaskId = Entry->State->GetTaskId();
					Diagnostics.LastLongCallbackNanoseconds = CallbackNanoseconds;
				}
			}
		}

		// Both the frame pump and targeted claims detach the entry before execution.
		// Cancellation requests are observed by the body and keep their queue reservation until then.
		auto RetireEntryLocked(const FEntry& Entry) -> bool
		{
			check(ActiveEntryCount > 0);
			check(QueuedPayloadBytes >= Entry.PayloadBytes);
			--ActiveEntryCount;
			QueuedPayloadBytes -= Entry.PayloadBytes;
			RefreshDepthDiagnosticsLocked();
			return !Entry.State->IsCompleted();
		}

		auto RefreshDepthDiagnosticsLocked() -> void
		{
			Diagnostics.QueueDepth = ActiveEntryCount;
			Diagnostics.QueuedPayloadBytes = QueuedPayloadBytes;
			for (size_t Index = 0; Index < AffinityQueues.size(); ++Index)
				Diagnostics.PriorityDepths[Index] = static_cast<uint32>(AffinityQueues[Index].size() + DeferredQueues[Index].size());
		}

		FGameThreadDeferredWorkQueueConfig Config;
		uint64 AdapterGeneration = 0;
		std::mutex Mutex;
		using FPriorityQueues = std::array<std::deque<std::shared_ptr<FEntry>>, 3>;
		FPriorityQueues AffinityQueues;
		FPriorityQueues DeferredQueues;
		uint64 NextSequence = 0;
		FGameThreadDeferredWorkQueueDiagnostics Diagnostics;
		uint32 ActiveEntryCount = 0;
		uint64 QueuedPayloadBytes = 0;
		bool bAccepting = true;
	};

	static auto ValidateTaskExecution(Tasks::ETaskThread Target, ETaskPriority Priority) -> void
	{
		requiref(Priority == ETaskPriority::High || Priority == ETaskPriority::Normal || Priority == ETaskPriority::Low,
			"Unsupported task priority {}.", static_cast<uint32>(Priority));
		if (Target == Tasks::ETaskThread::Worker || Target == Tasks::ETaskThread::BlockingIO || Target == Tasks::ETaskThread::RenderThread_Local) return;
		requiref(Target == Tasks::ETaskThread::GameThread || Target == Tasks::ETaskThread::GameThreadDeferred,
			"Unsupported task executor {}.", static_cast<uint32>(Target));
		std::shared_ptr<FGameThreadDeferredWorkQueue> Queue;
		{
			std::lock_guard Lock(GGameThreadDeferredQueueMutex);
			Queue = GGameThreadDeferredQueue;
		}
		requiref(Queue, "Task requires an initialized game-thread executor.");
		Queue->ValidateLifetime();
	}

	struct FNamedThreadQueue
	{
		// Targeted claims may reenter the queue. Only the outer driver may take unrelated work.
		static auto Current(Tasks::ETaskThread Target) -> FNamedThreadQueue
		{
			if (Target == Tasks::ETaskThread::RenderThread_Local && Private::GCurrentRenderQueue)
				return {.Render = Private::GCurrentRenderQueue};
			if (Target == Tasks::ETaskThread::GameThread && GIsGameThreadIdInitialized && IsInGameThread())
			{
				std::lock_guard Lock(GGameThreadDeferredQueueMutex);
				return {.Game = GGameThreadDeferredQueue};
			}
			return {};
		}

		auto ProcessOne(const FTaskBase* Target = nullptr) const -> bool
		{
			if (Render) return Render->ProcessOne(Target);
			return Game && Game->ProcessAffinityTask(Target);
		}

		auto ExchangeWaiter(Private::FEventCount* Next) const -> Private::FEventCount*
		{
			if (Render) return Render->ExchangeWaiter(Next);
			return Game ? Game->WaitNotifications.ExchangeWaiter(Next) : nullptr;
		}

		Private::FRenderThreadLocalQueue* Render = nullptr;
		std::shared_ptr<FGameThreadDeferredWorkQueue> Game;
	};

	static auto RetractNamedThreadTask(const TRefCountPtr<FTaskBase>& State) -> bool
	{
		return FNamedThreadQueue::Current(State->GetTarget()).ProcessOne(State.GetReference());
	}

	auto DispatchGameThreadDeferredTask(
		const TRefCountPtr<FTaskBase>& State) -> bool
	{
		std::shared_ptr<FGameThreadDeferredWorkQueue> Queue;
		{
			std::lock_guard Lock(GGameThreadDeferredQueueMutex);
			Queue = GGameThreadDeferredQueue;
		}
		return Queue && Queue->Enqueue(State);
	}

	namespace
	{
		constexpr uint32 MaxTaskCloseDepth = 128;
		struct FTaskCloseWork
		{
			uint32 Depth = 0;
			// An outstanding unlock keeps an ordinary task alive. The variant owns inline publishers.
			std::vector<FSubsequentRef> Pending;
		};
		thread_local FTaskCloseWork GTaskCloseWork;

		auto UnlockSubsequent(const FSubsequentRef& Entry) -> void
		{
			if (const auto* Task = std::get_if<FTaskBase*>(&Entry))
			{
				TRefCountPtr<FTaskBase> Pinned = *Task;
				Pinned->Unlock();
			}
			else std::get<std::shared_ptr<FTaskSubsequent>>(Entry)->Unlock();
		}
	}

	auto FTaskBase::FinishBody() -> void
	{
		check(ActiveThreadId.load(std::memory_order_relaxed) == FPlatformLTS::GetCurrentThreadId());
		// A nested task may become the closer as soon as we release the body lock.
		ActiveThreadId.store(0, std::memory_order_relaxed);
		const uint32 Previous = NumLocks.fetch_sub(1, std::memory_order_acq_rel);
		check(Previous > ExecutionFlag);
		if (Previous == ExecutionFlag + 1) Close();
		else NotifyStateChanged();
	}

	auto FTaskBase::Close() noexcept -> void
	{
		check(NumLocks.load(std::memory_order_relaxed) == ExecutionFlag);
		ActiveThreadId.store(FPlatformLTS::GetCurrentThreadId(), std::memory_order_relaxed);
		FinishTimeNanoseconds = MonotonicNanoseconds();
		auto& Work = GTaskCloseWork;
		++Work.Depth;
		InvokeTaskTerminalPublicationTestHook(TaskId);
		if (LifetimeAccounting)
		{
			LifetimeAccounting->RetainedTerminalTaskCount.fetch_add(1, std::memory_order_acq_rel);
			if (bHasResultStorage)
				LifetimeAccounting->RetainedTerminalResultCount.fetch_add(1, std::memory_order_acq_rel);
		}
		TRefCountPtr<FTaskBase> EventLifetime;
		if (Event) EventLifetime = std::move(Event->CompletionLifetime);
		ActiveThreadId.store(0, std::memory_order_relaxed);
		auto SubsequentNodes = [&] {
			if (!bPipeCounted) return Subsequents.Close();
			// Publish before a drain can observe an empty pipe. Completed tasks may outlive their pipe.
			std::lock_guard Lock(Pipe->Mutex);
			Pipe->RemoveTaskLocked(this);
			bPipeCounted = false;
			return Subsequents.Close();
		}();
		if (auto Limiter = std::move(ConcurrencyLimiter)) Limiter->RemoveTask(ConcurrencySlot);
		// Completion is visible before nested/result destruction, as in UE Close.
		Prerequisites.PopAll();
		NotifyStateChanged();
		if (Work.Depth <= MaxTaskCloseDepth)
		{
			for (const auto& Entry : SubsequentNodes.View()) UnlockSubsequent(Entry);
		}
		else
		{
			for (auto& Entry : SubsequentNodes.View()) Work.Pending.emplace_back(std::move(Entry));
		}
		if (auto PinnedScheduler = Scheduler.lock()) PinnedScheduler->OnTaskTerminal(this);
		if (--Work.Depth == 0 && !Work.Pending.empty())
		{
			TGuardValue Draining(Work.Depth, 1u);
			std::vector<FSubsequentRef> Batch;
			while (!Work.Pending.empty())
			{
				Batch.swap(Work.Pending);
				for (const auto& Entry : Batch) UnlockSubsequent(Entry);
				Batch.clear();
			}
			std::vector<FSubsequentRef>().swap(Work.Pending);
		}
	}

	auto FTaskBase::SetPriority(ETaskPriority Value) -> void
	{ if (auto Owner = Scheduler.lock()) Owner->SetPriority(this, Value); }

	auto FTaskBase::OnConcurrencyPermit(uint32 Slot) -> void
	{
		ConcurrencySlot = Slot;
		auto Owner = Scheduler.lock();
		require(Owner);
		Owner->DispatchTask(this);
	}

	auto Tasks::Private::FTaskConcurrencyLimiterState::RemoveTask(uint32 Slot) -> void
	{
		FTaskBase* Next = nullptr;
		FThreadEvent* Completed = nullptr;
		{
			std::lock_guard Lock(Mutex);
			require(TaskCount > 0);
			if (--TaskCount == 0) Completed = CompletionEvent.get();
			if (Slot != std::numeric_limits<uint32>::max())
			{
				Scheduled[Slot] = nullptr;
				if (!Pending.empty())
				{
					Next = Pending.front();
					Pending.pop_front();
				}
				else FreeSlots.push_back(Slot);
			}
		}
		if (Completed) Completed->Trigger();
		if (Next) Next->OnConcurrencyPermit(Slot);
	}

	Tasks::FTaskConcurrencyLimiter::FTaskConcurrencyLimiter(uint32 MaxConcurrency, ETaskPriority InPriority)
	try : Priority(InPriority), State(std::make_shared<Private::FTaskConcurrencyLimiterState>())
	{
		require(MaxConcurrency > 0);
		require(Priority == ETaskPriority::High || Priority == ETaskPriority::Normal || Priority == ETaskPriority::Low);
		State->Scheduled.resize(MaxConcurrency);
		State->FreeSlots.reserve(MaxConcurrency);
		for (uint32 Slot = MaxConcurrency; Slot != 0; --Slot) State->FreeSlots.push_back(Slot - 1);
	}
	catch (const std::bad_alloc&) { Tasks::Detail::FailTaskAllocation(); }
	Tasks::FTaskConcurrencyLimiter::~FTaskConcurrencyLimiter() = default;

	auto Tasks::FTaskConcurrencyLimiter::GetCurrentSlot() -> uint32
	{ return GCurrentTaskState->GetConcurrencySlot(); }

	auto Tasks::FPipe::AddTask() -> void
	{ std::lock_guard Lock(Mutex); ++TaskCount; }
	auto Tasks::FPipe::RemoveTaskLocked(const FTaskBase* Task) -> void
	{
		check(TaskCount > 0);
		if (LastTask.GetReference() == Task) LastTask = nullptr;
		if (--TaskCount == 0) Empty.notify_all();
	}
	Tasks::FPipe::~FPipe()
	{ requiref(!HasWork(), "A pipe must outlive all of its tasks."); }
	auto Tasks::FPipe::HasWork() const -> bool
	{ std::lock_guard Lock(Mutex); return TaskCount != 0; }
	auto Tasks::FPipe::IsInContext() const -> bool
	{ return GCurrentTaskState && GCurrentTaskState->GetPipe() == this; }
	auto Tasks::FPipe::WaitUntilEmpty(double TimeoutSeconds) -> bool
	{
		std::unique_lock Lock(Mutex);
		if (TaskCount == 0) return true;
		if (!(TimeoutSeconds > 0)) return false;
		requiref(!FPipeExecutionScope::Contains(this),
			"Cannot wait for pipe '{}' while the current execution stack holds it.", GetDebugName());
		if (std::isinf(TimeoutSeconds)) { Empty.wait(Lock, [&] { return TaskCount == 0; }); return true; }
		return Empty.wait_for(Lock, std::chrono::duration<double>(TimeoutSeconds), [&] { return TaskCount == 0; });
	}

	auto FTaskBase::Unlock() -> void
	try
	{
		const uint32 Previous = NumLocks.fetch_sub(1, std::memory_order_acq_rel);
		check(Previous != 0 && Previous != ExecutionFlag);
		const uint32 Remaining = Previous - 1;
		if (Remaining == ExecutionFlag) { Close(); return; }
		if (Remaining == 0 && IsTaskEvent())
		{
			NumLocks.store(ExecutionFlag, std::memory_order_relaxed);
			Close();
			return;
		}
		const bool EnteringPipe = Remaining == 1 && Pipe;
		if (Remaining != 0 && !EnteringPipe) return;
		auto Owner = Scheduler.lock();
		require(Owner);
		if (EnteringPipe || !Pipe) Owner->OnTaskQueued(Attribution);
		if (EnteringPipe)
		{
			// The predecessor owns the final unlock once registration succeeds.
			if (!EnterPipe()) { NotifyStateChanged(); return; }
			check(NumLocks.load(std::memory_order_relaxed) == 1);
			NumLocks.store(0, std::memory_order_release);
		}
		if (EnterConcurrencyLimiter()) Owner->DispatchTask(this);
		else NotifyStateChanged();
	}
	catch (const std::bad_alloc&) { Tasks::Detail::FailTaskAllocation(); }

	Tasks::FPipe::FPipe(const char* InDebugName) : DebugName(InDebugName ? InDebugName : "Pipe") {}

	Tasks::Private::FTaskHandle::~FTaskHandle() = default;
	Tasks::Private::FTaskHandle::FTaskHandle(const FTaskHandle&) noexcept = default;
	Tasks::Private::FTaskHandle::FTaskHandle(FTaskHandle&&) noexcept = default;
	auto Tasks::Private::FTaskHandle::operator=(const FTaskHandle&) noexcept -> FTaskHandle& = default;
	auto Tasks::Private::FTaskHandle::operator=(FTaskHandle&&) noexcept -> FTaskHandle& = default;
	Tasks::Private::FTaskHandle::FTaskHandle() = default;

	Tasks::Private::FTaskHandle::FTaskHandle(TRefCountPtr<FTaskBase> InState)
		: State(std::move(InState))
	{
	}

	auto Tasks::Private::FTaskHandle::IsValid() const -> bool
	{
		return State != nullptr;
	}

	auto Tasks::Private::FTaskHandle::IsCompleted() const -> bool
	{
		return !State || State->IsCompleted();
	}

	auto Tasks::Private::FTaskHandle::GetDebugName() const -> const char*
	{
		return State ? State->GetDebugName() : "";
	}

	auto Tasks::Private::FTaskHandle::GetTaskId() const -> uint64
	{
		return State ? State->GetTaskId() : 0;
	}

	auto Tasks::Private::FTaskHandle::GetPriority() const -> ETaskPriority
	{ return State ? State->GetPriority() : ETaskPriority::Normal; }

	auto Tasks::Private::FTaskHandle::GetTarget() const -> Tasks::ETaskThread
	{ return State ? State->GetTarget() : Tasks::ETaskThread::Worker; }
	auto InitializeTaskScheduler(uint32 InNumThreads) -> bool
	{
		return InitializeTaskScheduler(FTaskSchedulerConfig{.NumWorkerThreads = InNumThreads});
	}


	auto InitializeTaskScheduler(const FTaskSchedulerConfig& Config) -> bool
	{
		std::lock_guard Lock(GTaskSchedulerMutex);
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
		if (Config.TaskWarningThreshold == 0 || Config.NumBlockingIOThreads == 0 || Config.BlockingIOWarningThreshold == 0)
		{
			DURIN_ERROR("Task scheduler initialization rejected because thread count and warning thresholds must be positive.");
			return false;
		}

		GTaskScheduler = FTaskScheduler::Create(Config);
		if (!GTaskScheduler)
		{
			DURIN_ERROR("Task scheduler initialization failed.");
			return false;
		}

		GLastTaskSchedulerDiagnostics = {};
		GLastTaskSchedulerLifetimeAccounting.reset();
		GTaskSchedulerLifetime = ETaskSchedulerLifetime::Running;
		DURIN_DEBUG(
			"Task scheduler initialized: workers={} | warning threshold={}",
			Config.NumWorkerThreads > 0 ? Config.NumWorkerThreads : GetDefaultThreadPoolThreadCount(),
			Config.TaskWarningThreshold);
		return true;
	}

	auto InitializeGameThreadDeferredExecutor(const FGameThreadDeferredWorkQueueConfig& Config) -> bool
	{
		CheckGameThread();
		if (Config.QueuedEntriesWarningThreshold == 0 || Config.QueuedBytesWarningThreshold == 0
			|| Config.EntryBytesWarningThreshold == 0 || Config.FrameMaxCallbacks == 0
			|| Config.FrameMaxSeconds <= 0.0 || Config.LongCallbackSeconds <= 0.0)
		{
			return false;
		}
		{
			std::lock_guard Lock(GTaskSchedulerMutex);
			if (GTaskSchedulerLifetime != ETaskSchedulerLifetime::Running) return false;
		}
		std::lock_guard Lock(GGameThreadDeferredQueueMutex);
		if (GGameThreadDeferredQueue) return true;
		const uint64 AdapterGeneration = GNextGameThreadDeferredAdapterGeneration.fetch_add(1, std::memory_order::acq_rel);
		GGameThreadDeferredQueue = std::make_shared<FGameThreadDeferredWorkQueue>(Config, AdapterGeneration);
		GLastGameThreadDeferredQueueDiagnostics = {};
		return true;
	}

	auto IsProcessingGameThreadTasks() -> bool { return GProcessingNamedQueue == Tasks::ETaskThread::GameThread; }

	auto PumpGameThreadDeferredWork() -> FGameThreadDeferredPumpResult
	{
		std::shared_ptr<FGameThreadDeferredWorkQueue> Queue;
		{
			std::lock_guard Lock(GGameThreadDeferredQueueMutex);
			Queue = GGameThreadDeferredQueue;
		}
		return Queue ? Queue->PumpFrame() : FGameThreadDeferredPumpResult{};
	}

	auto PumpGameThreadDeferredWork(const FGameThreadDeferredPumpBudget& Budget) -> FGameThreadDeferredPumpResult
	{
		std::shared_ptr<FGameThreadDeferredWorkQueue> Queue;
		{
			std::lock_guard Lock(GGameThreadDeferredQueueMutex);
			Queue = GGameThreadDeferredQueue;
		}
		return Queue ? Queue->Pump(Budget) : FGameThreadDeferredPumpResult{};
	}

	auto GetGameThreadDeferredWorkQueueDiagnostics() -> FGameThreadDeferredWorkQueueDiagnostics
	{
		std::shared_ptr<FGameThreadDeferredWorkQueue> Queue;
		{
			std::lock_guard Lock(GGameThreadDeferredQueueMutex);
			Queue = GGameThreadDeferredQueue;
			if (!Queue) return GLastGameThreadDeferredQueueDiagnostics;
		}
		return Queue->GetDiagnostics();
	}

	auto Private::FRenderThreadLocalQueue::CloseAdmissionAndDrain() -> void
	{
		check(IsInGameThread());
		const auto Queue = GRenderLocalQueue.Exchange(nullptr);
		require(Queue);
		std::shared_ptr<FTaskScheduler> Scheduler;
		{ std::lock_guard Lock(GTaskSchedulerMutex); Scheduler = GTaskScheduler; }
		while (Scheduler && Scheduler->HasRenderLocalTasks())
		{
			// A local body can depend on deferred GameThread work.
			if (!PumpGameThreadDeferredWork({.bUnlimited = true}).ExecutedCallbacks)
				Scheduler->WaitForGraphProgress(0.001);
		}
	}

	auto ShutdownTaskSystem() -> void
	{
		CheckGameThread();
		if (IsProcessingGameThreadTasks())
		{
			DURIN_WARN("Task-system shutdown request from a deferred callback was rejected.");
			return;
		}
		std::shared_ptr<FTaskScheduler> SchedulerToDestroy;
		{
			std::lock_guard Lock(GTaskSchedulerMutex);
			if (GTaskSchedulerLifetime == ETaskSchedulerLifetime::Stopped) return;
			if (GTaskSchedulerLifetime == ETaskSchedulerLifetime::ShuttingDown)
			{
				DURIN_WARN("Recursive task-system shutdown request was rejected.");
				return;
			}
			GTaskSchedulerLifetime = ETaskSchedulerLifetime::ShuttingDown;
			SchedulerToDestroy = GTaskScheduler;
			SchedulerToDestroy->CloseAdmission();
		}
		SchedulerToDestroy->WaitForSubmissions();

		std::shared_ptr<FGameThreadDeferredWorkQueue> Queue;
		{
			std::lock_guard Lock(GGameThreadDeferredQueueMutex);
			Queue = GGameThreadDeferredQueue;
		}

		const FGameThreadDeferredPumpBudget ShutdownBudget{.bUnlimited = true};
		const auto ShutdownWaitStart = std::chrono::steady_clock::now();
		bool bRecordedLongWait = false;
		while (SchedulerToDestroy->GetActiveTaskCount() > 0)
		{
			const FGameThreadDeferredPumpResult PumpResult = Queue
				? Queue->Pump(ShutdownBudget)
				: FGameThreadDeferredPumpResult{};
			if (PumpResult.ExecutedCallbacks == 0 && PumpResult.TerminalEntriesSkipped == 0)
			{
				SchedulerToDestroy->WaitForGraphProgress(0.001);
			}
			if (!bRecordedLongWait && std::chrono::duration<double>(std::chrono::steady_clock::now() - ShutdownWaitStart).count() >= LongWaitThresholdSeconds)
			{
				bRecordedLongWait = true;
				SchedulerToDestroy->RecordShutdownLongWait();
				DURIN_WARN("Task-system shutdown is waiting for accepted cross-executor work.");
			}
		}
		SchedulerToDestroy->Shutdown();

		if (Queue)
		{
			Queue->CloseAdmission();
			std::lock_guard Lock(GGameThreadDeferredQueueMutex);
			if (GGameThreadDeferredQueue == Queue)
			{
				GLastGameThreadDeferredQueueDiagnostics = Queue->MarkUninstalled();
				GGameThreadDeferredQueue.reset();
			}
		}

		FTaskSchedulerDiagnostics ShutdownDiagnostics = SchedulerToDestroy->GetDiagnostics(false);
		{
			std::lock_guard Lock(GTaskSchedulerMutex);
			check(GTaskScheduler == SchedulerToDestroy);
			GLastTaskSchedulerDiagnostics = std::make_shared<FTaskSchedulerDiagnostics>(ShutdownDiagnostics);
			GLastTaskSchedulerLifetimeAccounting = SchedulerToDestroy->GetLifetimeAccounting();
			GTaskScheduler.reset();
			GTaskSchedulerLifetime = ETaskSchedulerLifetime::Stopped;
			++GCompletedTaskSchedulerShutdowns;
		}
		GTaskSchedulerCV.notify_all();
	}

	auto ShutdownTaskScheduler() -> void
	{
		bool bUseCoordinator = false;
		{
			std::lock_guard Lock(GGameThreadDeferredQueueMutex);
			bUseCoordinator = GGameThreadDeferredQueue && IsInGameThread();
		}
		if (bUseCoordinator)
		{
			ShutdownTaskSystem();
			return;
		}

		std::shared_ptr<FTaskScheduler> SchedulerToDestroy;
		{
			std::unique_lock Lock(GTaskSchedulerMutex);
			if (GTaskSchedulerLifetime == ETaskSchedulerLifetime::ShuttingDown)
			{
				const uint64 ObservedCompletedShutdowns = GCompletedTaskSchedulerShutdowns;
				GTaskSchedulerCV.wait(Lock, [ObservedCompletedShutdowns]() {
					return GCompletedTaskSchedulerShutdowns > ObservedCompletedShutdowns;
				});
				return;
			}
			if (GTaskSchedulerLifetime == ETaskSchedulerLifetime::Stopped)
			{
				return;
			}

			GTaskSchedulerLifetime = ETaskSchedulerLifetime::ShuttingDown;
			SchedulerToDestroy = GTaskScheduler;
			SchedulerToDestroy->CloseAdmission();
		}
		SchedulerToDestroy->WaitForSubmissions();

		SchedulerToDestroy->Shutdown();
		FTaskSchedulerDiagnostics ShutdownDiagnostics = SchedulerToDestroy->GetDiagnostics(false);
		{
			std::lock_guard Lock(GTaskSchedulerMutex);
			check(GTaskScheduler == SchedulerToDestroy);
			GLastTaskSchedulerDiagnostics = std::make_shared<FTaskSchedulerDiagnostics>(ShutdownDiagnostics);
			GLastTaskSchedulerLifetimeAccounting = SchedulerToDestroy->GetLifetimeAccounting();
			GTaskScheduler.reset();
			GTaskSchedulerLifetime = ETaskSchedulerLifetime::Stopped;
			++GCompletedTaskSchedulerShutdowns;
		}
		GTaskSchedulerCV.notify_all();
		DURIN_DEBUG(
			"Task scheduler shut down. (completed: {}, retained terminal handles: {})",
			ShutdownDiagnostics.CompletedTaskCount,
			ShutdownDiagnostics.RetainedTerminalHandleCount
		);
	}

	auto IsTaskSchedulerRunning() -> bool
	{
		std::lock_guard Lock(GTaskSchedulerMutex);
		return GTaskSchedulerLifetime == ETaskSchedulerLifetime::Running;
	}

	auto GetTaskSchedulerWorkerCount() -> uint32
	{
		std::lock_guard Lock(GTaskSchedulerMutex);
		return GTaskSchedulerLifetime == ETaskSchedulerLifetime::Running && GTaskScheduler
			? GTaskScheduler->GetWorkerCount() : 0;
	}

	auto GetTaskSchedulerDiagnostics() -> FTaskSchedulerDiagnostics
	{
		std::shared_ptr<FTaskScheduler> Scheduler;
		std::shared_ptr<const FTaskSchedulerDiagnostics> LastDiagnostics;
		std::shared_ptr<FTaskSchedulerLifetimeAccounting> LifetimeAccounting;
		bool bRunning = false;
		{
			std::lock_guard Lock(GTaskSchedulerMutex);
			Scheduler = GTaskScheduler;
			bRunning = GTaskSchedulerLifetime == ETaskSchedulerLifetime::Running;
			LastDiagnostics = GLastTaskSchedulerDiagnostics;
			LifetimeAccounting = GLastTaskSchedulerLifetimeAccounting;
		}
		if (Scheduler)
		{
			return Scheduler->GetDiagnostics(bRunning);
		}
		FTaskSchedulerDiagnostics Snapshot = LastDiagnostics ? *LastDiagnostics : FTaskSchedulerDiagnostics{};
		if (LifetimeAccounting)
		{
			Snapshot.RetainedTerminalHandleCount = LifetimeAccounting->RetainedTerminalTaskCount.load(std::memory_order::acquire);
			Snapshot.RetainedTerminalResultCount = LifetimeAccounting->RetainedTerminalResultCount.load(std::memory_order::acquire);
		}
		Snapshot.AttributionRegistrationOverflowCount = GTaskAttributionRegistry.GetOverflowCount();
		std::vector<FTaskOwnerCategoryDiagnostics> RegisteredPairs = GTaskAttributionRegistry.Snapshot();
		for (const FTaskOwnerCategoryDiagnostics& Existing : Snapshot.OwnerCategoryDiagnostics)
		{
			if (Existing.CategoryId < RegisteredPairs.size()
				&& RegisteredPairs[Existing.CategoryId].OwnerId == Existing.OwnerId)
			{
				RegisteredPairs[Existing.CategoryId] = Existing;
			}
		}
		Snapshot.OwnerCategoryDiagnostics = std::move(RegisteredPairs);
		return Snapshot;
	}

	auto PublishTaskSchedulerProfilerPlots() -> void
	{
		if (!Profiling::GetConnectionState().bConnected) return;
		std::shared_ptr<FTaskScheduler> Scheduler;
		{
			std::lock_guard Lock(GTaskSchedulerMutex);
			// Bound snapshot collection itself, not just publication of the plots.
			static auto NextSampleTime = std::chrono::steady_clock::time_point{};
			const auto Now = std::chrono::steady_clock::now();
			if (Now < NextSampleTime) return;
			NextSampleTime = Now + std::chrono::milliseconds(100);
			Scheduler = GTaskScheduler;
		}
		if (Scheduler) Scheduler->PublishProfilerPlots();
	}

	auto FTaskBase::AddCompletionDependency(const TRefCountPtr<FTaskBase>& Parent,
		const TRefCountPtr<FTaskBase>& Child)
		-> void
	{
		require(Parent);
		requiref(Child, "Task {} cannot add an empty nested task.", Parent->GetTaskId());
		requiref(Parent != Child, "Task {} cannot depend on itself.", Parent->GetTaskId());
		requiref(Child->IsTaskEvent() || Parent->PinScheduler() == Child->PinScheduler(),
			"Task {} cannot depend on task {} from another scheduler.", Parent->GetTaskId(), Child->GetTaskId());
		checkf(Parent.GetReference() == GCurrentTaskState,
			"Task {} must be open and running to add a completion dependency.", Parent->GetTaskId());
		const uint32 Previous = Parent->NumLocks.fetch_add(1, std::memory_order_relaxed);
		require(Previous < std::numeric_limits<uint32>::max());
		bool Registered;
		{
			FPrerequisites::FWriteBatch Batch(Parent->Prerequisites);
			Registered = Parent->TryAddPrerequisite(Child, Batch);
		}
		if (Registered) Parent->NotifyStateChanged();
		else Parent->Unlock();
	}

	namespace Private
	{
		auto SetTaskTerminalPublicationTestHook(std::function<void(uint64)>&& Hook) -> void
		{
			std::lock_guard Lock(GTaskTerminalPublicationTestHookMutex);
			GTaskTerminalPublicationTestHook = std::move(Hook);
			GTaskTerminalPublicationTestHookEnabled.store(static_cast<bool>(GTaskTerminalPublicationTestHook), std::memory_order::release);
		}

		auto SetTaskSchedulerSnapshotTestHook(std::function<void()>&& Hook) -> void
		{
			std::lock_guard Lock(GTaskSchedulerSnapshotTestHookMutex);
			GTaskSchedulerSnapshotTestHook = std::move(Hook);
			GTaskSchedulerSnapshotTestHookEnabled.store(static_cast<bool>(GTaskSchedulerSnapshotTestHook), std::memory_order::release);
		}

		// Covers preparation, publication, and rejected callable destruction during shutdown.
		struct FSubmissionGuard
		{
			std::shared_ptr<FTaskScheduler> Scheduler;
			~FSubmissionGuard() { if (Scheduler) Scheduler->EndSubmission(); }
		};

	}

	auto FTaskBase::LaunchImpl(const char* Name, const FTaskLaunchOptions& Options, size_t InputCount,
		const std::function<void()>& Register) -> Tasks::FTask
	{
		ValidateTaskExecution(Options.Target, Options.Priority);
		FTaskLaunchOptions ResolvedOptions = Options;
		if (Private::FTaskAttributionAccess::IsDefault(ResolvedOptions.Attribution) && GCurrentTaskState && GCurrentTaskScheduler)
			ResolvedOptions.Attribution = GCurrentTaskState->GetAttribution();

		Private::FSubmissionGuard Submission;
		{
			std::lock_guard Lock(GTaskSchedulerMutex);
			requiref(GTaskSchedulerLifetime == ETaskSchedulerLifetime::Running,
				"Cannot launch task '{}': the task scheduler is not running.", Name ? Name : "");
			Submission.Scheduler = GTaskScheduler;
			Submission.Scheduler->BeginSubmission();
		}
		TRefCountPtr<FTaskBase> State(this);
		Submission.Scheduler->Submit(State, Name, ResolvedOptions, InputCount, Register);
		return Tasks::FTask(std::move(State));
	}

	auto FTaskBase::InitEvent(const char* Name) -> Tasks::FTask
	{
		FTaskNodeInit Init;
		Init.DebugName = Name;
		Init.Kind = ETaskNodeKind::Event;
		Initialize(Init);
		return Tasks::FTask(this);
	}

	namespace Private
	{
		auto FTaskRuntimeAccess::GetAttribution(const Tasks::FTask& Task) -> FTaskAttribution { return Task.State ? Task.State->GetAttribution() : FTaskAttribution{}; }

		auto FTaskRuntimeAccess::GetCurrentTaskId() -> uint64 { return GCurrentTaskState ? GCurrentTaskState->GetTaskId() : 0; }


		auto FTaskRuntimeAccess::CreateTaskEvent(const char* DebugName) -> Tasks::FTask
		{
			return MakeRefCount<FTaskBase>()->InitEvent(DebugName);
		}

		auto FTaskRuntimeAccess::TriggerTaskEvent(const Tasks::FTask& Task) -> void
		{
			auto State = Task.State;
			if (!State) return; // Empty/moved handles are already completed, as in UE.
			require(State->Event);
			if (State->Event->Triggered.exchange(true, std::memory_order_relaxed)) return;
			// The trigger lock publishes this pin to the last prerequisite that closes the event.
			State->Event->CompletionLifetime = State;
			State->Unlock();
		}

		auto FTaskRuntimeAccess::AddNested(const Tasks::FTask& Child) -> void
		{
			requiref(GCurrentTaskState, "AddNested requires a running task body.");
			FTaskBase::AddCompletionDependency(GCurrentTaskState, Child.State);
		}

		auto FTaskRuntimeAccess::SetPriority(const Tasks::FTask& Task, ETaskPriority Priority) -> void
		{ if (Task.State) Task.State->SetPriority(Priority); }

	} // namespace Private

	namespace
	{
		auto GetWaitDiagnosticsScheduler(const TRefCountPtr<FTaskBase>& TaskState) -> std::shared_ptr<FTaskScheduler>
		{
			if (auto Scheduler = TaskState->PinScheduler()) return Scheduler;
			if (!TaskState->IsTaskEvent()) return {};
			if (GCurrentTaskScheduler) return GCurrentTaskScheduler->shared_from_this();
			std::lock_guard Lock(GTaskSchedulerMutex);
			return GTaskScheduler;
		}

		// Only an outer named-thread wait listens to queue arrivals. Ordinary
		// waits subscribe to state changes on the target.
		struct FNamedThreadWait
		{
			FNamedThreadWait(FNamedThreadQueue InQueue, Private::FEventCount& InSignal)
				: Queue(GProcessingNamedQueue ? FNamedThreadQueue{} : std::move(InQueue)), Signal(InSignal)
			{
				PreviousWaiter = Queue.ExchangeWaiter(&Signal);
			}

			FNamedThreadWait(const FNamedThreadWait&) = delete;
			auto operator=(const FNamedThreadWait&) -> FNamedThreadWait& = delete;
			~FNamedThreadWait()
			{
				Queue.ExchangeWaiter(PreviousWaiter);
			}

			auto WaitForProgress(uint64 Observed, const FTaskWaitDeadline& Deadline) -> void
			{
				if (Deadline.IsExpired() || Queue.ProcessOne()) return;
				Signal.WaitFor(Observed, Deadline.Remaining());
			}

			FNamedThreadQueue Queue;
			Private::FEventCount& Signal;
			Private::FEventCount* PreviousWaiter = nullptr;
		};

	}

	auto FTaskBase::Wait() -> bool
	{
		return WaitImpl(FTaskWaitDeadline(std::numeric_limits<double>::infinity()), FNamedThreadQueue::Current(GetTarget()));
	}

	auto FTaskBase::WaitImpl(const FTaskWaitDeadline& Deadline, FNamedThreadQueue Queue) -> bool
	{
		if (IsCompleted()) return true;
		// Polling never executes user code or requires authority to block.
		if (Deadline.IsExpired()) return false;

		// Helping may replace the caller's handle before terminal publication.
		const TRefCountPtr<FTaskBase> TaskState(this);
		FNamedThreadWait Wait(std::move(Queue), StateChangeEvent);
		const auto WaitStartTime = std::chrono::steady_clock::now();
		std::optional<uint64> LastTaskProgress;
		bool bCompleted;
		for (;;)
		{
			// Prepare before inspecting/retracting so a concurrent enqueue, binding
			// or publication between inspection and sleep cannot be lost.
			const uint64 Observed = StateChangeEvent.PrepareWait();
			const uint64 Progress = TaskProgress.load(std::memory_order_relaxed);
			// Queue-only arrivals can be serviced until the target completes.
			// Retry targeted execution when the target itself changes.
			if (LastTaskProgress != Progress)
			{
				LastTaskProgress = Progress;
				FTaskScheduler::RetractTask(TaskState, Deadline, this);
			}
			bCompleted = IsCompleted();
			if (bCompleted || Deadline.IsExpired()) break;
			Wait.WaitForProgress(Observed, Deadline);
		}

		const auto Elapsed = std::chrono::steady_clock::now() - WaitStartTime;
		if (Elapsed >= std::chrono::duration<double>(LongWaitThresholdSeconds))
		{
			const char* WaiterName = GCurrentTaskState ? GCurrentTaskState->GetDebugName()
				: (GetCurrentThread() ? GetCurrentThread()->GetThreadName() : "ExternalThread");
			if (auto Scheduler = GetWaitDiagnosticsScheduler(TaskState))
				Scheduler->RecordLongWait(WaiterName, *this, GetDiagnosticState(), std::chrono::duration_cast<std::chrono::nanoseconds>(Elapsed).count());
		}
		return bCompleted;
	}

	auto Tasks::FTaskConcurrencyLimiter::Wait(double TimeoutSeconds) -> bool
	{
		const auto Limiter = State;
		FThreadEvent* Completion;
		{
			std::lock_guard Lock(Limiter->Mutex);
			if (Limiter->TaskCount == 0) return true;
			if (!Limiter->CompletionEvent) Limiter->CompletionEvent = std::make_unique<FThreadEvent>();
			Completion = Limiter->CompletionEvent.get();
		}

		for (;;)
		{
			for (size_t Slot = 0; Slot < Limiter->Scheduled.size(); ++Slot)
			{
				TRefCountPtr<FTaskBase> Task;
				{
					std::lock_guard Lock(Limiter->Mutex);
					Task = std::move(Limiter->Scheduled[Slot]);
				}
				if (!Task) continue;
				if (auto Scheduler = Task->PinScheduler()) Scheduler->RetractTaskBody(Task);
			}
			std::lock_guard Lock(Limiter->Mutex);
			if (Limiter->TaskCount == 0) break;
		}
		if (TimeoutSeconds == std::numeric_limits<double>::infinity())
		{
			Completion->Wait();
			return true;
		}
		return Completion->WaitFor(std::max(0.0, TimeoutSeconds));
	}

	auto Tasks::Private::FTaskHandle::TryRetractAndExecute() const -> bool
	{
		const auto Target = State;
		if (!Target || Target->IsCompleted()) return true;
		FTaskScheduler::RetractTask(Target, FTaskWaitDeadline(std::numeric_limits<double>::infinity()), Target.GetReference());
		return Target->IsCompleted();
	}

	auto Private::FTaskRuntimeAccess::WaitWithNamedThreadSupport(const Tasks::FTask& Task, double TimeoutSeconds,
		Tasks::ETaskThread QueueThread) -> bool
	{
		return !Task.State || Task.State->WaitImpl(FTaskWaitDeadline(TimeoutSeconds), FNamedThreadQueue::Current(QueueThread));
	}

	auto Tasks::Private::FTaskHandle::Wait() const -> bool
	{
		return !State || State->Wait();
	}

	auto Tasks::Private::FTaskHandle::Wait(double TimeoutSeconds) const -> bool
	{
		return !State || State->WaitImpl(FTaskWaitDeadline(TimeoutSeconds), {});
	}

	auto Tasks::Detail::WaitCollection(const std::function<void(FTaskEvent&)>& Register, double TimeoutSeconds) -> bool
	{
		const FTaskWaitDeadline Deadline(TimeoutSeconds);
		if (Deadline.IsExpired()) return false;
		FTaskEvent Join("Wait for task collection");
		try { Register(Join); }
		catch (...)
		{
			// Already-registered edges can still unlock this join after traversal fails.
			Join.Trigger();
			throw;
		}
		Join.Trigger();
		return Join.State->WaitImpl(Deadline, {});
	}

	auto Tasks::Detail::WaitAnyCollection(size_t Count, const std::function<FTask(size_t)>& At, double TimeoutSeconds) -> int32
	{
		require(Count <= static_cast<size_t>(std::numeric_limits<int32>::max()));
		for (size_t Index = 0; Index < Count; ++Index)
			if (At(Index).IsCompleted()) return static_cast<int32>(Index);
		const FTaskWaitDeadline Deadline(TimeoutSeconds);
		if (Count == 0 || Deadline.IsExpired()) return INDEX_NONE;
		struct FSharedData
		{
			FThreadEvent Event;
			std::atomic<int32> CompletedIndex = INDEX_NONE;
		};
		struct FPublishIndex final : FTaskSubsequent
		{
			FPublishIndex(std::shared_ptr<FSharedData> InWait, int32 InIndex)
				: Wait(std::move(InWait)), Index(InIndex) {}
			auto Unlock() noexcept -> void override
			{
				Wait->CompletedIndex.store(Index, std::memory_order_release);
				Wait->Event.Trigger();
			}
			std::shared_ptr<FSharedData> Wait;
			int32 Index;
		};
		auto Wait = std::make_shared<FSharedData>();
		for (size_t Index = 0; Index < Count; ++Index)
		{
			if (Deadline.IsExpired()) return Wait->CompletedIndex.load(std::memory_order_acquire);
			const auto Task = At(Index);
			auto Publisher = std::make_shared<FPublishIndex>(Wait, static_cast<int32>(Index));
			if (!Task.State || !Task.State->AddSubsequent(Publisher)) Publisher->Unlock();
		}

		const double Remaining = Deadline.Remaining();
		if (std::isinf(Remaining)) Wait->Event.Wait();
		else if (!Wait->Event.WaitFor(Remaining)) return INDEX_NONE;
		return Wait->CompletedIndex.load(std::memory_order_acquire);
	}

	static auto RunParallelFor(const char* Name, uint64 Num, std::optional<uint64> MinBatchSize,
		FParallelForFunction& Body, Tasks::EParallelForFlags Flags, FTaskAttribution Attribution) noexcept -> void
	{
		requiref(MinBatchSize != 0, "ParallelFor requires a positive minimum batch size.");
		requiref(Flags == Tasks::EParallelForFlags::None || Flags == Tasks::EParallelForFlags::ForceSingleThread,
			"Unknown ParallelFor flags.");
		requiref(Body, "ParallelFor function is empty.");
		if (Num == 0) return;
		const char* DebugName = Name ? Name : "ParallelFor";
		FTaskAttribution SelectedAttribution = Attribution;
		if (Private::FTaskAttributionAccess::IsDefault(SelectedAttribution) && GCurrentTaskState && GCurrentTaskScheduler)
		{
			SelectedAttribution = GCurrentTaskState->GetAttribution();
		}
		uint32 SchedulerWorkerCount = 0;
		bool bSchedulerRunning = false;
		{
			std::lock_guard Lock(GTaskSchedulerMutex);
			if (GTaskSchedulerLifetime == ETaskSchedulerLifetime::Running && GTaskScheduler)
			{
				bSchedulerRunning = true;
				SchedulerWorkerCount = GTaskScheduler->GetWorkerCount();
				GTaskScheduler->RecordParallelForOperation(SelectedAttribution);
			}
		}

		struct FParallelForDepthScope
		{
			FParallelForDepthScope() { ++GParallelForDepth; }
			~FParallelForDepthScope()
			{
				check(GParallelForDepth > 0);
				--GParallelForDepth;
			}
		};

		const bool bNested = GParallelForDepth > 0;
		FParallelForDepthScope CallerDepthScope;
		const uint64 BatchSize = MinBatchSize.value_or(Num >= 16'384 ? 2048 : Num);
		const uint64 BatchLimitedChunks = 1 + (Num - 1) / BatchSize;
		const uint64 WorkerLimitedChunks = bSchedulerRunning ? static_cast<uint64>(SchedulerWorkerCount) + 1 : 1;
		const uint32 ChunkCount = static_cast<uint32>(std::min<uint64>(Num, std::min(BatchLimitedChunks, WorkerLimitedChunks)));
		const uint32 EffectiveChunkCount = (bNested || Flags == Tasks::EParallelForFlags::ForceSingleThread)
			? 1 : std::max<uint32>(1, ChunkCount);
		auto ExecuteChunk = [&Body](uint64 Start, uint64 End) {
			FParallelForDepthScope ChunkDepthScope;
			for (uint64 Index = Start; Index < End; ++Index) Body(Index);
		};
		if (EffectiveChunkCount == 1)
		{
			InvokeTaskBody(DebugName, [&] { ExecuteChunk(0, Num); });
			return;
		}

		auto GetChunkRange = [Num, EffectiveChunkCount](uint32 ChunkIndex) {
			const uint64 BaseChunkSize = Num / EffectiveChunkCount;
			const uint64 LargerChunkCount = Num % EffectiveChunkCount;
			const uint64 ChunkStart = static_cast<uint64>(ChunkIndex) * BaseChunkSize + std::min<uint64>(ChunkIndex, LargerChunkCount);
			const uint64 ChunkSize = BaseChunkSize + (ChunkIndex < LargerChunkCount ? 1 : 0);
			return std::pair<uint64, uint64>{ChunkStart, ChunkStart + ChunkSize};
		};

		std::vector<Tasks::FTask> WorkerTasks;
		WorkerTasks.reserve(EffectiveChunkCount - 1);
		for (uint32 ChunkIndex = 1; ChunkIndex < EffectiveChunkCount; ++ChunkIndex)
		{
			const auto [ChunkStart, ChunkEnd] = GetChunkRange(ChunkIndex);
			auto Task = Tasks::LaunchTask(
				DebugName,
				[ExecuteChunk, ChunkStart, ChunkEnd]() {
					ExecuteChunk(ChunkStart, ChunkEnd);
				}, SelectedAttribution
			);
			WorkerTasks.emplace_back(std::move(Task));
		}

		const auto [CallerChunkStart, CallerChunkEnd] = GetChunkRange(0);
		InvokeTaskBody(DebugName, [&] { ExecuteChunk(CallerChunkStart, CallerChunkEnd); });

		for (const auto& Task : WorkerTasks)
			Private::FTaskRuntimeAccess::WaitWithNamedThreadSupport(Task, std::numeric_limits<double>::infinity(),
				Tasks::ETaskThread::RenderThread_Local);

	}

	auto Tasks::ParallelFor(const char* Name, uint64 Num, FParallelForFunction Body,
		EParallelForFlags Flags, FTaskAttribution Attribution) -> void
	{
		RunParallelFor(Name, Num, std::nullopt, Body, Flags, Attribution);
	}

	auto Tasks::ParallelFor(const char* Name, uint64 Num, uint64 MinBatchSize, FParallelForFunction Body,
		EParallelForFlags Flags, FTaskAttribution Attribution) -> void
	{
		RunParallelFor(Name, Num, MinBatchSize, Body, Flags, Attribution);
	}

} // namespace Durin
