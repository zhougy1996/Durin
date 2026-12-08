#include "Threading/TaskRuntime.h"
#include "Threading/Task.h"
#include "Threading/TaskPipe.h"
#include "Threading/TaskConcurrencyLimiter.h"
#include "Templates/AtomicSharedPtr.h"
#include "Templates/GuardValue.h"

#include "HAL/PlatformLTS.h"
#include "Profiling/Profiling.h"
#include "Threading/QueuedThreadPool.h"
#include "Threading/Private/QueuedWorkNode.h"
#include "LowLevelScheduler.h"
#include "Threading/Private/NamedTaskThread.h"
#include "Threading/RunnableThread.h"
#include "Threading/ThreadEvent.h"


namespace Durin::LowLevelTasks
{
	Private::FOversubscriptionAllowedScope::FOversubscriptionAllowedScope(bool Value) : Previous(FScheduler::AllowBlocking(Value)) {}
	Private::FOversubscriptionAllowedScope::~FOversubscriptionAllowedScope() { FScheduler::AllowBlocking(Previous); }
	FOversubscriptionScope::FOversubscriptionScope(bool Condition) : Active(Condition && FScheduler::BeginBlocking()) {}
	FOversubscriptionScope::~FOversubscriptionScope() { if (Active) FScheduler::EndBlocking(); }
}

namespace Durin
{
	using ETaskState = ETaskDiagnosticState;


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

			auto SnapshotIds() const -> std::vector<std::pair<uint16, uint16>>
			{
				std::lock_guard Lock(Mutex);
				std::vector<std::pair<uint16, uint16>> Ids;
				Ids.reserve(PairCount);
				for (uint16 CategoryId = 0; CategoryId < PairCount; ++CategoryId)
					Ids.emplace_back(Pairs[CategoryId].OwnerId, CategoryId);
				return Ids;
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
			Count,
		};

		enum class ETaskAggregateGauge : uint8
		{
			Pending,
			Running,
			Nonterminal,
			Count,
		};

		enum class ETaskAggregateHistogram : uint8
		{
			QueueResidency,
			Execution,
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

			auto Increment(ETaskAggregateGauge Gauge) -> void
			{
				Current[AggregateIndex(Gauge)].fetch_add(1, std::memory_order_acq_rel);
			}

			auto Decrement(ETaskAggregateGauge Gauge) -> void
			{
				const uint64 Previous = Current[AggregateIndex(Gauge)].fetch_sub(1, std::memory_order_acq_rel);
				check(Previous > 0);
			}

			auto Counter(ETaskAggregateCounter Value) const -> uint64
			{ return Counters[AggregateIndex(Value)].load(std::memory_order_acquire); }

			auto Gauge(ETaskAggregateGauge Value) const -> uint64
			{ return Current[AggregateIndex(Value)].load(std::memory_order_acquire); }

			auto Snapshot(FTaskOwnerCategoryDiagnostics& Out) const -> void
			{
				Out.AcceptedCount = Counter(ETaskAggregateCounter::Accepted);
				Out.CompletedCount = Counter(ETaskAggregateCounter::Completed);
				Out.CurrentPendingCount = Gauge(ETaskAggregateGauge::Pending);
				Out.CurrentRunningCount = Gauge(ETaskAggregateGauge::Running);
				Out.CurrentNonterminalCount = Gauge(ETaskAggregateGauge::Nonterminal);

			}

			std::array<std::atomic<uint64>, AggregateIndex(ETaskAggregateCounter::Count)> Counters{};
			std::array<std::atomic<uint64>, AggregateIndex(ETaskAggregateGauge::Count)> Current{};
		};

		struct FTaskTimingHistograms
		{
			auto Record(ETaskAggregateHistogram Histogram, uint64 Value) -> void
			{
				Histograms[AggregateIndex(Histogram)][TaskHistogramBucket(Value)].fetch_add(1, std::memory_order::acq_rel);
			}

			auto Snapshot(FTaskOwnerCategoryDiagnostics& Out) const -> void
			{
				for (size_t Bucket = 0; Bucket < 32; ++Bucket)
				{
					Out.QueueResidencyHistogram[Bucket] = Histograms[AggregateIndex(ETaskAggregateHistogram::QueueResidency)][Bucket].load(std::memory_order::acquire);
					Out.ExecutionHistogram[Bucket] = Histograms[AggregateIndex(ETaskAggregateHistogram::Execution)][Bucket].load(std::memory_order::acquire);
				}
			}

			std::array<std::array<std::atomic<uint64>, 32>, AggregateIndex(ETaskAggregateHistogram::Count)> Histograms{};
		};

	}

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
		// The host joins external submitters before unpublishing. Internal submitters
		// are covered by the lifetime of their executing task.
		std::atomic<FTaskScheduler*> GAcceptingScheduler = nullptr;
		ETaskSchedulerLifetime GTaskSchedulerLifetime = ETaskSchedulerLifetime::Stopped;
		uint64 GCompletedTaskSchedulerShutdowns = 0;
		std::mutex GTaskTerminalPublicationTestHookMutex;
		std::function<void(uint64)> GTaskTerminalPublicationTestHook;
		std::atomic<bool> GTaskTerminalPublicationTestHookEnabled = false;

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
		thread_local bool GExecutingGameTask = false;

		constexpr auto IsGameAffinityTarget(Tasks::ETaskThread Target) -> bool
		{
			return Target == Tasks::ETaskThread::GameThread || Target == Tasks::ETaskThread::GameThread_Local;
		}

		constexpr auto IsRenderAffinityTarget(Tasks::ETaskThread Target) -> bool
		{
			return Target == Tasks::ETaskThread::RenderThread || Target == Tasks::ETaskThread::RenderThread_Local;
		}

		constexpr auto IsRHIAffinityTarget(Tasks::ETaskThread Target) -> bool
		{
			using enum Tasks::ETaskThread;
			return Target == RHIThread || Target == RHIThread_Local;
		}

		constexpr auto IsOwnedQueueTarget(Tasks::ETaskThread Target) -> bool
		{
			return IsGameAffinityTarget(Target) || IsRenderAffinityTarget(Target) || IsRHIAffinityTarget(Target);
		}

		constexpr auto ToNamedPriority(EQueuedWorkPriority Priority) -> ENamedTaskPriority
		{
			return Priority == EQueuedWorkPriority::High ? ENamedTaskPriority::High : ENamedTaskPriority::Normal;
		}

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
		static TAtomicSharedPtr<FNamedTaskThread> GGameQueue, GRenderQueue;
		static TAtomicSharedPtr<FNamedTaskThread> GRHIQueue;
		static auto PublishedQueue(Tasks::ETaskThread Target) -> TAtomicSharedPtr<FNamedTaskThread>&
		{
			check(IsOwnedQueueTarget(Target));
			if (IsGameAffinityTarget(Target)) return GGameQueue;
			return IsRHIAffinityTarget(Target) ? GRHIQueue : GRenderQueue;
		}
		static thread_local FNamedTaskThread* GCurrentNamedThread = nullptr;

		// Queue control for an already accepted wait also works after task admission closes.
		struct FNamedTaskThread::FReturnTask final : FTaskSubsequent
		{
			FReturnTask(std::shared_ptr<FNamedTaskThread> InOwner, Tasks::ETaskThread InQueue)
				: Owner(std::move(InOwner)), Queue(InQueue) {}
			auto Unlock() -> void override;
			std::shared_ptr<FNamedTaskThread> Owner;
			Tasks::ETaskThread Queue;
		};


		struct FNamedTaskThread::FState
		{
			using FEntry = std::variant<TRefCountPtr<FTaskBase>, TMoveOnlyFunction<void()>, FReturnTask>;

			// The caller holds the host queue lock while inspecting or modifying priority lanes.
			struct FThreadTaskQueue
			{
				using FPriorityQueues = std::array<std::deque<FEntry>, 2>;
				FPriorityQueues Priorities;
				FNamedQueueNotifications Waiters;
				// Both flags belong to the attached queue consumer.
				bool bProcessing = false;
				bool bReturnRequested = false;

				auto Count() const -> size_t
				{
					size_t Total = 0;
					for (const auto& Lane : Priorities) Total += Lane.size();
					return Total;
				}

				template<typename Predicate>
				auto PopFirst(Predicate&& CanExecute, size_t& LaneIndex) -> FEntry
				{
					for (LaneIndex = 0; LaneIndex < Priorities.size(); ++LaneIndex)
					{
						auto& Lane = Priorities[LaneIndex];
						auto It = std::ranges::find_if(Lane, CanExecute);
						if (It == Lane.end()) continue;
						auto Entry = std::move(*It);
						Lane.erase(It);
						return Entry;
					}
					return {};
				}
			};

			FGameThreadTaskQueueConfig Config;
			FGameThreadTaskQueueDiagnostics Diagnostics;
			FThreadTaskQueue Main, Local;
			std::mutex Mutex;
			uint64 UnpublishedTaskCount = 0;
			FEventCount MainLoop;

			auto QueueFor(Tasks::ETaskThread Target) -> FThreadTaskQueue&
			{
				check(IsOwnedQueueTarget(Target));
				return Target == Tasks::ETaskThread::GameThread || Target == Tasks::ETaskThread::RenderThread || Target == Tasks::ETaskThread::RHIThread ? Main : Local;
			}
		};

		auto FNamedTaskThread::FReturnTask::Unlock() -> void
		{
			auto& Destination = Owner->State->QueueFor(Queue);
			{
				std::lock_guard Lock(Owner->State->Mutex);
				Destination.Priorities[static_cast<size_t>(ENamedTaskPriority::Normal)].emplace_back(*this);
			}
			Destination.Waiters.NotifyArrival();
		}

		FNamedTaskThread::FNamedTaskThread(Tasks::ETaskThread Main) : MainThread(Main), State(std::make_unique<FState>()) {}
		FNamedTaskThread::~FNamedTaskThread() = default;

		auto FNamedTaskThread::Open(Tasks::ETaskThread Main, const FGameThreadTaskQueueConfig* Config) -> std::shared_ptr<FNamedTaskThread>
		{
			check(Main == Tasks::ETaskThread::RenderThread || Main == Tasks::ETaskThread::RHIThread || (Main == Tasks::ETaskThread::GameThread && Config));
			auto Queue = std::shared_ptr<FNamedTaskThread>(new FNamedTaskThread(Main));
			if (Config) Queue->State->Config = *Config;
			require(!PublishedQueue(Main).Exchange(Queue));
			return Queue;
		}

		auto FNamedTaskThread::AttachToCurrentThread() -> void
		{
			check(!GCurrentNamedThread);
			check(IsGameAffinityTarget(MainThread) ? IsInGameThread() : (IsRHIAffinityTarget(MainThread) ? IsInRHIThread() : IsInRenderingThread()));
			GCurrentNamedThread = this;
		}

		auto FNamedTaskThread::DetachFromCurrentThread() -> void
		{
			std::lock_guard Lock(State->Mutex);
			require(GCurrentNamedThread == this && !IsAcceptingTasks() && !State->Main.Count() && !State->Local.Count());
			GCurrentNamedThread = nullptr;
		}

		auto FNamedTaskThread::Unpublish() -> void
		{
			require(!IsAcceptingTasks() && PublishedQueue(MainThread).Exchange(nullptr).get() == this);
		}

		auto FNamedTaskThread::Owns(Tasks::ETaskThread Target) const -> bool
		{
			return IsOwnedQueueTarget(Target) && &PublishedQueue(Target) == &PublishedQueue(MainThread);
		}

		auto FNamedTaskThread::Enqueue(const TRefCountPtr<FTaskBase>& Task) -> void
		{
			auto& Queue = State->QueueFor(Task->GetTarget());
			const auto Priority = static_cast<size_t>(Task->GetNamedPriority());
			bool bReport = false;
			{
				std::lock_guard Lock(State->Mutex);
				Queue.Priorities[Priority].emplace_back(Task);
				if (IsGameAffinityTarget(MainThread))
				{
					auto& Diagnostics = State->Diagnostics;
					const auto& Config = State->Config;
					const bool bCrossedThreshold = Diagnostics.QueueDepth == Config.QueuedEntriesWarningThreshold;
					++Diagnostics.QueueDepth;
					++Diagnostics.PriorityDepths[Priority];
					++Diagnostics.AcceptedCount;
					Diagnostics.PeakQueueDepth = std::max(Diagnostics.PeakQueueDepth, Diagnostics.QueueDepth);
					if (bCrossedThreshold)
					{
						const auto Crossings = ++Diagnostics.OverloadCrossings;
						bReport = (Crossings & (Crossings - 1)) == 0;
					}
				}
				Task->PublishNamedQueueEntry();
			}
			Queue.Waiters.NotifyArrival();
			if (!IsGameAffinityTarget(MainThread)) Notify();
			if (bReport) DURIN_WARN("Game thread task queue depth exceeded the configured entry threshold.");
		}

		auto FNamedTaskThread::EnqueueCommand(TMoveOnlyFunction<void()>&& Command) -> void
		{
			bool bWakeOwner;
			{
				std::lock_guard Lock(State->Mutex);
				bWakeOwner = State->Main.Count() == 0;
				State->Main.Priorities[static_cast<size_t>(ENamedTaskPriority::Normal)].emplace_back(std::move(Command));
			}
			if (bWakeOwner) Notify();
		}

		auto FNamedTaskThread::MainWorkCount() -> size_t
		{
			std::lock_guard Lock(State->Mutex);
			return State->Main.Count();
		}

		auto FNamedTaskThread::ProcessEntry(Tasks::ETaskThread Queue, bool bServiceCommands, uint64* ExecutedCallbacks) -> bool
		{
			check(GCurrentNamedThread == this && Owns(Queue));
			auto& Selected = State->QueueFor(Queue);
			requiref(!Selected.bProcessing, "Cannot reenter a named task queue processing loop.");
			TGuardValue Processing(Selected.bProcessing, true);
			FState::FEntry Entry;
			const TRefCountPtr<FTaskBase>* Task;
			{
				std::lock_guard Lock(State->Mutex);
				size_t LaneIndex;
				Entry = Selected.PopFirst([&](const auto& Candidate) {
					return bServiceCommands || !std::holds_alternative<TMoveOnlyFunction<void()>>(Candidate);
				}, LaneIndex);
				Task = std::get_if<TRefCountPtr<FTaskBase>>(&Entry);
				if (Task && !*Task) return false;
				if (Task && IsGameAffinityTarget(MainThread))
				{
					auto& Diagnostics = State->Diagnostics;
					--Diagnostics.QueueDepth;
					--Diagnostics.PriorityDepths[LaneIndex];
				}
			}
			if (Task)
			{
				const auto Scheduler = (*Task)->PinScheduler();
				check(Scheduler || (*Task)->IsCompleted());
				const bool bExecuted = Scheduler && TryExecuteTask(*Scheduler, *Task);
				if (bExecuted && ExecutedCallbacks) ++*ExecutedCallbacks;
			}
			else if (std::holds_alternative<FReturnTask>(Entry)) RequestReturn(Queue);
			else
			{
				// Host commands may pump tasks on Main. Only the host loop consumes commands.
				TGuardValue HostCommand(Selected.bProcessing, false);
				std::get<TMoveOnlyFunction<void()>>(Entry)();
			}
			return true;
		}

		auto FNamedTaskThread::IsProcessing(Tasks::ETaskThread Queue) const -> bool
		{
			check(GCurrentNamedThread == this && Owns(Queue));
			return State->QueueFor(Queue).bProcessing;
		}

		auto FNamedTaskThread::ProcessOne(Tasks::ETaskThread Queue) -> bool
		{ return ProcessEntry(Queue, false); }
		auto FNamedTaskThread::ProcessMainLoopEntry() -> bool
		{ return ProcessEntry(MainThread, true); }

		auto FNamedTaskThread::ExchangeWaiter(Tasks::ETaskThread Queue, FEventCount* Next) -> FEventCount*
		{
			check(GCurrentNamedThread == this);
			return State->QueueFor(Queue).Waiters.ExchangeWaiter(Next);
		}
		auto FNamedTaskThread::PrepareWait() const -> uint64 { return State->MainLoop.PrepareWait(); }
		auto FNamedTaskThread::Wait(uint64 Observed) const -> void
		{ State->MainLoop.WaitFor(Observed, std::numeric_limits<double>::infinity()); }
		auto FNamedTaskThread::Notify() const -> void { State->MainLoop.Notify(); }
	}

	FTaskBase::FTaskBase() = default;

	FTaskBase::~FTaskBase()
	{
		if (bPipeCounted)
		{
			std::lock_guard Lock(Pipe->Mutex);
			Pipe->RemoveTaskLocked(this);
		}
		requiref(!Event || Subsequents.IsClosed(),
			"Task event nodes must be completed before their final reference is released.");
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

	auto FTaskBase::TryAddPrerequisite(const TRefCountPtr<FTaskBase>& Prerequisite,
		FPrerequisites::FWriteBatch& Batch) -> bool
	try
	{
		requiref(Prerequisite.GetReference() != this, "Task {} cannot depend on itself.", GetTaskId());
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

	auto FTaskBase::GetPipe() const -> Tasks::FPipe*
	{ return Pipe; }

	auto FTaskBase::TryMarkRunning(bool bCollectTiming) -> bool
	{
		uint32 Expected = 0;
		if (!NumLocks.compare_exchange_strong(Expected, ExecutionFlag + 1,
			std::memory_order_acq_rel, std::memory_order_relaxed)) return false;
		if (Target == Tasks::ETaskThread::Worker && !bInline)
			AddRef(); // Close may follow the last nested task, after the low-level scheduler retires the delivery.
		if (bCollectTiming) StartTimeNanoseconds = MonotonicNanoseconds();
		ActiveThreadId.store(FPlatformLTS::GetCurrentThreadId(), std::memory_order_relaxed);
		Prerequisites.PopAll();
		return true;
	}

	auto FTaskBase::PinOwnerQueue() const -> std::shared_ptr<Private::FNamedTaskThread>
	{ return OwnerQueue.lock(); }

	auto FTaskBase::CheckRetractionAllowed(const FTaskBase* Root) const -> void
	{
		if (Subsequents.IsClosed()) return;
		const uint32 Locks = NumLocks.load(std::memory_order_relaxed);
		if (ActiveThreadId.load(std::memory_order_relaxed) == FPlatformLTS::GetCurrentThreadId())
		{
			const bool DirectWait = this == Root && (this == GCurrentTaskState || Locks == ExecutionFlag);
			requiref(!DirectWait, "A task cannot wait for itself.");
			requiref(false, "Task wait would create a dependency cycle.");
		}

	}

	auto FTaskBase::IsCompleted() const -> bool
	{
		return Subsequents.IsClosed();
	}

	auto FTaskBase::IsAwaitable() const -> bool
	{
		// Close also marks its thread for cycle diagnostics after the body lock is released.
		return ActiveThreadId.load(std::memory_order_relaxed) != FPlatformLTS::GetCurrentThreadId()
			|| NumLocks.load(std::memory_order_relaxed) == ExecutionFlag;
	}

	auto FTaskBase::GetDiagnosticState() const -> ETaskState
	{
		if (Subsequents.IsClosed()) return ETaskState::Completed;
		const uint32 Locks = NumLocks.load(std::memory_order_relaxed);
		if (IsTaskEvent() || Locks >= ExecutionFlag) return ETaskState::Running;
		// Report a task waiting only on its pipe as queued.
		if (Locks > (Pipe ? 1u : 0u)) return ETaskState::Waiting;
		return ETaskState::Queued;
	}

	auto FTaskBase::GetDebugName() const -> const char*
	{ return DebugName.c_str(); }

	auto FTaskBase::GetTaskId() const -> uint64
	{ return TaskId; }

	auto FTaskBase::PinScheduler() const -> std::shared_ptr<FTaskScheduler>
	{ return Scheduler.lock(); }

	auto FTaskBase::GetTarget() const -> Tasks::ETaskThread
	{ return Target; }

	auto FTaskBase::GetAttribution() const -> FTaskAttribution
	{ return Attribution; }

	class FTaskScheduler final : public std::enable_shared_from_this<FTaskScheduler>
	{
	public:
		static auto Create(const FTaskSchedulerConfig& Config) -> std::shared_ptr<FTaskScheduler>
		{
			auto Scheduler = std::shared_ptr<FTaskScheduler>(new FTaskScheduler());
			if (Config.bCollectTaskTimingHistograms) Scheduler->TimingHistograms = std::make_unique<FTimingHistogramTable>();
			uint32 Foreground = Config.NumForegroundWorkers, Background = Config.NumBackgroundWorkers;
			if (!Foreground && !Background)
			{
				const auto Total = std::max(2u, GetDefaultThreadPoolThreadCount());
				Foreground = std::min(2u, Total - 1);
				Background = Total - Foreground;
			}
			if (!Scheduler->Workers.StartWorkers(Foreground, Background, Config.OversubscriptionRatio))
			{
				return nullptr;
			}

			if (!Scheduler->BlockingIOPool.Create(Config.NumBlockingIOThreads, "EngineBlockingIO")) return nullptr;
			Scheduler->BlockingIOWarningThreshold = Config.BlockingIOWarningThreshold;
			Scheduler->OversubscriptionRatio = std::max(1.0f, Config.OversubscriptionRatio);
			Scheduler->WorkerCount = Foreground + Background;
			Scheduler->ForegroundWorkerCount = Foreground;
			Scheduler->TaskWarningThreshold = Config.TaskWarningThreshold;
			return Scheduler;
		}

		static auto CategoryIndex(FTaskAttribution Attribution) -> uint16
		{
			const uint16 CategoryId = Private::FTaskAttributionAccess::GetCategoryId(Attribution);
			return CategoryId < MaxTaskAttributionPairs ? CategoryId : OverflowAttributionId;
		}

		auto RecordAcceptedTask(FTaskAttribution Attribution) -> void
		{
			FTaskOwnerCategoryAggregate& Aggregate = OwnerCategoryAggregates[CategoryIndex(Attribution)];
			Aggregate.Increment(ETaskAggregateCounter::Accepted);
			Aggregate.Increment(ETaskAggregateGauge::Nonterminal);
			Aggregate.Increment(ETaskAggregateGauge::Pending);
		}

		auto OnTaskStarted(const FTaskBase& Task) -> void
		{
			const auto Index = CategoryIndex(Task.Attribution);
			FTaskOwnerCategoryAggregate& Aggregate = OwnerCategoryAggregates[Index];
			Aggregate.Decrement(ETaskAggregateGauge::Pending);
			Aggregate.Increment(ETaskAggregateGauge::Running);
			if (TimingHistograms)
			{
				const uint64 Dispatch = Task.DispatchTimeNanoseconds.load(std::memory_order_relaxed);
				const uint64 Residency = Dispatch && Dispatch < Task.StartTimeNanoseconds ? Task.StartTimeNanoseconds - Dispatch : 0;
				(*TimingHistograms)[Index].Record(ETaskAggregateHistogram::QueueResidency, Residency);
			}
		}

		auto GetWorkerCount() const -> uint32 { return WorkerCount; }
		static auto Admit(FTaskBase& Task, const std::shared_ptr<Private::FNamedTaskThread>& OwnerQueue) noexcept -> void
		{
			auto* Owner = GAcceptingScheduler.load(std::memory_order_acquire);
			requiref(Owner, "Cannot launch task '{}': the task scheduler is not running.", Task.GetDebugName());
			if (Task.Target == Tasks::ETaskThread::Worker && !Task.bInline)
				Owner->CheckWorkerPriority(Task.LowLevelTask.GetPriority());
			if (Owner->RecordAdmission(Task, OwnerQueue))
				DURIN_WARN("Task executor {} crossed its storage threshold; valid work remains queued.", static_cast<uint32>(Task.GetTarget()));
		}

		auto SetBlockingIOPriority(const FTaskBase& State, EQueuedWorkPriority Value) -> void
		{
			require(State.BlockingIOEntry && Value <= EQueuedWorkPriority::Low);
			BlockingIOPool.SetPriorityNode(State.BlockingIOEntry, Value);
		}
		static auto AdmitLimiterItem(Tasks::ETaskPriority Priority) -> std::shared_ptr<FTaskScheduler>
		{
			auto* Owner = GAcceptingScheduler.load(std::memory_order_acquire);
			requiref(Owner, "Limiter push requires a running scheduler.");
			Owner->CheckWorkerPriority(Priority);
			++Owner->LimiterItems;
			return Owner->shared_from_this();
		}
		auto RetireLimiterItem() -> void
		{
			check(LimiterItems > 0);
			--LimiterItems;
			Quiescence.Notify();
		}
		auto GetWorkerScheduler() -> LowLevelTasks::FScheduler& { return Workers; }

		auto Shutdown() -> void
		{
			const FTaskWaitDeadline Warning(LongWaitThresholdSeconds);
			bool bReported = false;
			while (GetActiveTaskCount() != 0)
			{
				const auto Token = Quiescence.PrepareWait();
				if (GetActiveTaskCount() == 0) break;
				Quiescence.WaitFor(Token, bReported ? std::numeric_limits<double>::infinity() : Warning.Remaining());
				if (!bReported && Warning.IsExpired())
				{
					ReportShutdownLongWait();
					bReported = true;
				}
			}

			Workers.StopWorkers();
			BlockingIOPool.Destroy(true);
		}

		auto OnTaskTerminal(const TRefCountPtr<FTaskBase>& State, uint64 ExecutionNanoseconds) -> void
		{
			const auto Index = CategoryIndex(State->Attribution);
			FTaskOwnerCategoryAggregate& Aggregate = OwnerCategoryAggregates[Index];
			Aggregate.Decrement(ETaskAggregateGauge::Nonterminal);
			Aggregate.Decrement(ETaskAggregateGauge::Running);
			Aggregate.Increment(ETaskAggregateCounter::Completed);
			if (TimingHistograms) (*TimingHistograms)[Index].Record(ETaskAggregateHistogram::Execution, ExecutionNanoseconds);

			auto& Storage = ExecutorStorage[static_cast<size_t>(State->GetTarget())];
			require(Storage.CurrentNodes > 0);
			--Storage.CurrentNodes;
			check(CurrentTrackedTaskCount > 0);
			--CurrentTrackedTaskCount;
			CompletedTaskCount.fetch_add(1, std::memory_order::acq_rel);
			Quiescence.Notify();
		}

		auto RetractTaskBody(const TRefCountPtr<FTaskBase>& Task) -> bool
		{
			if (Task->bInline) return false;
			if (Task->GetTarget() == Tasks::ETaskThread::Worker) return Task->TryExecuteTask(*this, false);
			if (Task->GetTarget() == Tasks::ETaskThread::BlockingIO && GExecutingBlockingIOPool) return BlockingIOPool.TryExecuteNode(Task->BlockingIOEntry);
			if (IsOwnedQueueTarget(Task->GetTarget()) && Task->bNamedQueuePublished.load(std::memory_order_acquire))
				return Private::GCurrentNamedThread->TryExecuteTask(*this, Task);
			return false;
		}

		static auto RetractTask(const TRefCountPtr<FTaskBase>& Task, const FTaskWaitDeadline& Deadline,
			const FTaskBase* Root, uint32 Depth = 0) -> void
		{
			if (Deadline.IsExpired() || Task->IsCompleted()) return;
			Task->CheckRetractionAllowed(Root);
			const auto Target = Task->GetTarget();
			if (IsOwnedQueueTarget(Target) && (!Private::GCurrentNamedThread ||
				Task->PinOwnerQueue().get() != Private::GCurrentNamedThread)) return;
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

		auto GetCompletedTaskCount() const -> uint64
		{
			return CompletedTaskCount.load(std::memory_order_acquire);
		}

		auto GetActiveTaskCount() const -> uint64
		{
			return CurrentTrackedTaskCount.load() + LimiterItems.load();
		}

		auto WaitForGraphProgress(double TimeoutSeconds) -> void
		{
			const auto Token = Quiescence.PrepareWait();
			if (GetActiveTaskCount()) Quiescence.WaitFor(Token, TimeoutSeconds);
		}

		auto ReportShutdownLongWait() -> void
		{
			if (GetActiveTaskCount() == 0) return;
			const auto Limited = LimiterItems.load();
			const auto Snapshot = SnapshotExecutorStorage();
			LongWaitCount.fetch_add(1, std::memory_order_acq_rel);
			auto Count = [&](Tasks::ETaskThread Target) { return Snapshot[static_cast<size_t>(Target)].CurrentNodes; };
			using enum Tasks::ETaskThread;
			DURIN_WARN("Task scheduler shutdown is waiting for accepted tasks. Remaining by executor: "
				"Worker={}, limiter items={}, BlockingIO={}, GameThread={}, GameThread_Local={}, RenderThread={}, RenderThread_Local={}, RHIThread={}, RHIThread_Local={}.",
				Count(Worker), Limited, Count(BlockingIO), Count(GameThread), Count(GameThread_Local),
				Count(RenderThread), Count(RenderThread_Local), Count(RHIThread), Count(RHIThread_Local));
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
			for (const auto& [OwnerId, CategoryId] : GTaskAttributionRegistry.SnapshotIds())
			{
				const auto& Aggregate = OwnerCategoryAggregates[CategoryId];
				Profiling::TaskAggregatePlots(OwnerId, CategoryId,
					Aggregate.Gauge(ETaskAggregateGauge::Pending),
					Aggregate.Gauge(ETaskAggregateGauge::Running),
					Aggregate.Counter(ETaskAggregateCounter::Completed));
			}
		}

		auto GetDiagnostics(bool bInRunning) -> FTaskSchedulerDiagnostics
		{
			FTaskSchedulerDiagnostics Snapshot;
			Snapshot.WorkerCount = WorkerCount;
			Snapshot.ForegroundWorkerCount = ForegroundWorkerCount;
			Snapshot.OversubscriptionRatio = OversubscriptionRatio;
			Snapshot.BackgroundWorkerCount = WorkerCount - ForegroundWorkerCount;
			{
				std::lock_guard Lock(Mutex);
				Snapshot.ExecutorStorage = SnapshotExecutorStorage();
				Snapshot.CurrentTrackedTaskCount = CurrentTrackedTaskCount;
				Snapshot.PeakTrackedTaskCount = PeakTrackedTaskCount;
				Snapshot.LastLongWaiterName = LastLongWaiterName;
				Snapshot.LastLongWaitTargetName = LastLongWaitTargetName;
				Snapshot.LastLongWaitTargetTaskId = LastLongWaitTargetTaskId;
				Snapshot.LastLongWaitTargetState = LastLongWaitTargetState;
				Snapshot.LastLongWaitElapsedNanoseconds = LastLongWaitElapsedNanoseconds;
			}
			Snapshot.TaskWarningThreshold = TaskWarningThreshold;
			Snapshot.QueueDepth = Workers.GetNumQueuedTasks();
			Snapshot.BlockingIOTrackedTasks = static_cast<uint32>(Snapshot.ExecutorStorage[static_cast<size_t>(Tasks::ETaskThread::BlockingIO)].CurrentNodes);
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
				if (TimingHistograms) (*TimingHistograms)[Entry.CategoryId].Snapshot(Entry);
			}
			Snapshot.bRunning = bInRunning;

			return Snapshot;
		}

	private:
		friend class FTaskBase;
		auto CheckWorkerPriority(Tasks::ETaskPriority Priority) const -> void
		{
			requiref(Priority < Tasks::ETaskPriority::BackgroundHigh || WorkerCount > ForegroundWorkerCount,
				"Background priority requires a background Worker group.");
		}
		auto RecordAdmission(FTaskBase& Task, const std::shared_ptr<Private::FNamedTaskThread>& OwnerQueue) -> bool
		{
			const auto Target = Task.GetTarget();
			std::unique_lock<std::mutex> OwnerLock;
			if (IsOwnedQueueTarget(Target))
			{
				requiref(OwnerQueue, "Named queue disappeared before admitting task {}.", Task.GetTaskId());
				OwnerLock = std::unique_lock(OwnerQueue->State->Mutex);
				requiref(OwnerQueue == Private::PublishedQueue(Target).Load() && OwnerQueue->IsAcceptingTasks(),
					"Named queue closed or changed before admitting task {}.", Task.GetTaskId());
			}

			if (OwnerQueue) ++OwnerQueue->State->UnpublishedTaskCount;
			Task.Scheduler = weak_from_this();
			UpdatePeak(PeakTrackedTaskCount, ++CurrentTrackedTaskCount);
			auto& Storage = ExecutorStorage[static_cast<size_t>(Target)];
			const auto CurrentNodes = ++Storage.CurrentNodes;
			++Storage.CurrentPendingNodes;
			const uint64 Threshold = Target == Tasks::ETaskThread::BlockingIO ? BlockingIOWarningThreshold : TaskWarningThreshold;
			RecordAcceptedTask(Task.GetAttribution());
			if (CurrentNodes == Threshold + 1)
			{
				const uint64 Crossings = ++Storage.OverloadCrossings;
				return (Crossings & (Crossings - 1)) == 0;
			}
			return false;
		}

		LowLevelTasks::FScheduler Workers;
		FQueuedThreadPool BlockingIOPool;
		uint32 BlockingIOWarningThreshold = 0;
		mutable std::mutex Mutex;
		Private::FEventCount Quiescence;
		using FTimingHistogramTable = std::array<FTaskTimingHistograms, MaxTaskAttributionPairs>;
		std::unique_ptr<FTimingHistogramTable> TimingHistograms;
		std::array<FTaskOwnerCategoryAggregate, MaxTaskAttributionPairs> OwnerCategoryAggregates{};
		std::atomic<uint32> ActiveWorkerCount = 0;
		std::atomic<uint64> CompletedTaskCount = 0;
		std::atomic<uint64> CurrentTrackedTaskCount = 0;
		std::atomic<uint64> LimiterItems = 0;
		std::atomic<uint64> PeakTrackedTaskCount = 0;
		std::atomic<uint64> LongWaitCount = 0;
		std::string LastLongWaiterName;
		std::string LastLongWaitTargetName;
		uint64 LastLongWaitTargetTaskId = 0;
		uint64 LastLongWaitElapsedNanoseconds = 0;
		ETaskState LastLongWaitTargetState = ETaskState::Invalid;
		uint32 WorkerCount = 0;
		uint32 ForegroundWorkerCount = 0;
		float OversubscriptionRatio = 0;
		struct FExecutorCounters
		{
			std::atomic<uint64> CurrentNodes{}, OverloadCrossings{}, CurrentPendingNodes{}, CurrentRunningBodies{}, PeakRunningBodies{};
		};
		std::array<FExecutorCounters, std::tuple_size_v<decltype(FTaskSchedulerDiagnostics::ExecutorStorage)>> ExecutorStorage;
		static auto UpdatePeak(std::atomic<uint64>& Peak, uint64 Value) -> void
		{
			auto Old = Peak.load(std::memory_order_relaxed);
			while (Old < Value && !Peak.compare_exchange_weak(Old, Value, std::memory_order_relaxed)) {}
		}
		auto SnapshotExecutorStorage() const -> decltype(FTaskSchedulerDiagnostics::ExecutorStorage)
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
		uint64 TaskWarningThreshold = 0;
	};

	auto FTaskBase::Schedule(FTaskScheduler& Host, bool& bWakeWorker) -> void
	{
		if (Host.TimingHistograms) DispatchTimeNanoseconds.store(MonotonicNanoseconds(), std::memory_order_relaxed);
		if (Target == Tasks::ETaskThread::Worker)
		{
			NotifyStateChanged();
			const bool Launched = Host.Workers.TryLaunch(LowLevelTask, bWakeWorker);
			require(Launched);
			bWakeWorker = true;
			return; // The delivery may already have destroyed this node.
		}

		TRefCountPtr<FTaskBase> KeepAlive(this);
		if (BlockingIOEntry)
		{
			const bool Accepted = Host.BlockingIOPool.EnqueueNode(BlockingIOEntry);
			require(Accepted);
		}
		else
		{
			auto Queue = PinOwnerQueue();
			require(Queue);
			Queue->Enqueue(KeepAlive);
		}
		NotifyStateChanged();
	}

	auto FTaskBase::TryExecuteTask(FTaskScheduler& Host, bool bWorkerExecution) -> bool
	{
		if (!TryMarkRunning(Host.TimingHistograms != nullptr)) return false;
		auto& Storage = Host.ExecutorStorage[static_cast<size_t>(Target)];
		--Storage.CurrentPendingNodes;
		FTaskScheduler::UpdatePeak(Storage.PeakRunningBodies, ++Storage.CurrentRunningBodies);
		Host.OnTaskStarted(*this);
		if (bWorkerExecution) Host.OnWorkerStarted();
		DURIN_PROFILE_CPU_ZONE_NAMED("Task.Execute");

		TGuardValue BlockingIOPoolScope(GExecutingBlockingIOPool,
			GExecutingBlockingIOPool || Target == Tasks::ETaskThread::BlockingIO);
		{
			TGuardValue TaskScope(GCurrentTaskState, this);
			TGuardValue SchedulerScope(GCurrentTaskScheduler, &Host);
			FPipeExecutionScope PipeScope(GetPipe());
			InvokeTaskBody(GetDebugName(), [&] { ExecuteBody(); });
			--Storage.CurrentRunningBodies;
		}
		FinishBody();
		if (bWorkerExecution) Host.OnWorkerFinished();
		return true;
	}

	auto Private::FNamedTaskThread::TryExecuteTask(FTaskScheduler& Scheduler, const TRefCountPtr<FTaskBase>& Task) -> bool
	{
		check(GCurrentNamedThread == this && Owns(Task->GetTarget()));
		const bool bGame = IsGameAffinityTarget(MainThread);
		TGuardValue ExecutingGameTask(GExecutingGameTask, bGame);
		const bool bCollectTiming = bGame && State->Config.bCollectQueueTimings;
		const auto Start = bCollectTiming ? MonotonicNanoseconds() : 0;
		if (!Task->TryExecuteTask(Scheduler, false)) return false;
		if (bCollectTiming)
		{
			const auto Elapsed = MonotonicNanoseconds() - Start;
			if (Elapsed >= static_cast<uint64>(State->Config.LongCallbackSeconds * 1e9))
			{
				std::lock_guard Lock(State->Mutex);
				++State->Diagnostics.LongCallbackCount;
			}
		}
		return true;
	}

	auto FTaskBase::ExecuteDelivery(void* Context) -> void
	{
		auto* Delivery = static_cast<FTaskBase*>(Context);
		auto Owner = Delivery->PinScheduler();
		require(Owner);
		Delivery->TryExecuteTask(*Owner, true);
	}

	namespace Private
	{
		struct FBlockingTaskEntry final : FQueuedWorkNode
		{
			explicit FBlockingTaskEntry(FTaskBase& InTask) : Task(InTask) {}
			auto Execute() -> void override
			{
				auto Owner = Task.PinScheduler();
				require(Owner);
				Task.TryExecuteTask(*Owner, false);
			}
			auto Discard() -> void override { requiref(false, "Accepted BlockingIO work must drain."); }
			auto GetName() const -> const char* override { return Task.GetDebugName(); }
			FTaskBase& Task;
		};
	}

	auto Private::FNamedTaskThread::ProcessThreadUntilIdle(Tasks::ETaskThread Queue) -> uint64
	{
		require(GCurrentNamedThread == this && Owns(Queue));
		const bool bGame = IsGameAffinityTarget(MainThread);
		const bool bCollectTiming = bGame && State->Config.bCollectQueueTimings;
		const uint64 Start = bCollectTiming ? MonotonicNanoseconds() : 0;
		uint64 ProcessedEntries = 0;
		uint64 ExecutedCallbacks = 0;
		while (ProcessEntry(Queue, false, bGame ? &ExecutedCallbacks : nullptr)) ++ProcessedEntries;
		if (bGame)
		{
			const uint64 Elapsed = bCollectTiming ? MonotonicNanoseconds() - Start : 0;
			std::lock_guard Lock(State->Mutex);
			++State->Diagnostics.PumpCount;
			State->Diagnostics.PumpedCallbackCount += ExecutedCallbacks;
			if (bCollectTiming) State->Diagnostics.PumpTimeNanoseconds += Elapsed;
		}
		return ProcessedEntries;
	}

	auto Private::FNamedTaskThread::GetDiagnostics() const -> FGameThreadTaskQueueDiagnostics
	{
		std::lock_guard Lock(State->Mutex);
		auto Result = State->Diagnostics;
		Result.bInstalled = true;
		Result.bAccepting = IsAcceptingTasks();
		return Result;
	}

	auto FTaskLaunchOptions::ForPriority(Tasks::ETaskPriority Schedule, FTaskAttribution Attribution, Tasks::FPipe* Pipe) -> FTaskLaunchOptions
	{
		using enum Tasks::ETaskPriority;
		FTaskLaunchOptions Options{.Pipe = Pipe, .Attribution = Attribution, .LaunchPriority = Schedule};
		switch (Schedule)
		{
		case High: case Normal: case BackgroundHigh: case BackgroundNormal: case BackgroundLow: case Inherit: break;
		case GameThreadNormal:
		case GameThreadHigh:
			Options.Target = Tasks::ETaskThread::GameThread;
			break;
		case RHIThreadNormal:
		case RHIThreadHigh:
			Options.Target = Tasks::ETaskThread::RHIThread;
			break;
		case RenderThreadNormal:
		case RenderThreadHigh:
			Options.Target = Tasks::ETaskThread::RenderThread;
			break;
		case Inline: Options.bInline = true; break;
		default: requiref(false, "Unsupported task schedule {}.", static_cast<uint32>(Schedule));
		}
		return Options;
	}

	static auto ValidateTaskExecution(Tasks::ETaskThread Target, const FTaskLaunchOptions& Options) -> void
	{
		requiref(Options.Priority == EQueuedWorkPriority::High || Options.Priority == EQueuedWorkPriority::Normal || Options.Priority == EQueuedWorkPriority::Low,
			"Unsupported task priority {}.", static_cast<uint32>(Options.Priority));
		requiref(!Options.bInline || Options.Target == Tasks::ETaskThread::Worker, "Inline execution requires an unbound task.");
		requiref(Target == Tasks::ETaskThread::Worker || Target == Tasks::ETaskThread::BlockingIO || IsOwnedQueueTarget(Target),
			"Unsupported task executor {}.", static_cast<uint32>(Target));
		checkf(!Options.Pipe || Target == Tasks::ETaskThread::Worker || Target == Tasks::ETaskThread::GameThread || Target == Tasks::ETaskThread::RenderThread || Target == Tasks::ETaskThread::RHIThread,
			"Unsupported pipe executor.");
	}

	struct FNamedThreadWaitTarget
	{
		// Targeted claims may reenter the queue. A queue already on the processing stack cannot dispatch unrelated work.
		static auto Current(Tasks::ETaskThread Target) -> FNamedThreadWaitTarget
		{
			if (Private::GCurrentNamedThread && Private::GCurrentNamedThread->Owns(Target) && !Private::GCurrentNamedThread->IsProcessing(Target))
				return {.Owner = Private::GCurrentNamedThread, .QueueThread = Target};
			return {};
		}

		auto ProcessOne() const -> bool
		{
			return Owner && Owner->ProcessOne(QueueThread);
		}

		auto ExchangeWaiter(Private::FEventCount* Next) const -> Private::FEventCount*
		{
			return Owner ? Owner->ExchangeWaiter(QueueThread, Next) : nullptr;
		}

		Private::FNamedTaskThread* Owner = nullptr;
		Tasks::ETaskThread QueueThread = Tasks::ETaskThread::GameThread;
	};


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

		auto UnlockSubsequent(const FSubsequentRef& Entry, bool& bWakeWorker) -> void
		{
			if (const auto* Task = std::get_if<FTaskBase*>(&Entry))
			{
				TRefCountPtr<FTaskBase> Pinned = *Task;
				Pinned->Unlock(bWakeWorker);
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
		const uint64 ExecutionNanoseconds = StartTimeNanoseconds ? MonotonicNanoseconds() - StartTimeNanoseconds : 0;
		auto& Work = GTaskCloseWork;
		++Work.Depth;
		InvokeTaskTerminalPublicationTestHook(TaskId);
		TRefCountPtr<FTaskBase> Lifetime = Event ? std::move(Event->CompletionLifetime)
			: TRefCountPtr<FTaskBase>(this, /*bAddRef=*/false);
		ActiveThreadId.store(0, std::memory_order_relaxed);
		auto PublishCompletion = [&] {
			if (!IsOwnedQueueTarget(Target)) return Subsequents.Close();
			auto Owner = PinOwnerQueue();
			require(Owner);
			// A waiter can see Close immediately. Serialize the count change with owner shutdown.
			std::lock_guard Lock(Owner->State->Mutex);
			check(Owner->State->UnpublishedTaskCount > 0);
			--Owner->State->UnpublishedTaskCount;
			return Subsequents.Close();
		};
		auto SubsequentNodes = [&] {
			if (!bPipeCounted) return PublishCompletion();
			// Publish before a drain can observe an empty pipe. Completed tasks may outlive their pipe.
			std::lock_guard Lock(Pipe->Mutex);
			Pipe->RemoveTaskLocked(this);
			bPipeCounted = false;
			return PublishCompletion();
		}();
		// Completion is visible before nested/result destruction, as in UE Close.
		Prerequisites.PopAll();
		NotifyStateChanged();
		if (Work.Depth <= MaxTaskCloseDepth)
		{
			bool bWakeWorker = IsTaskEvent();
			for (const auto& Entry : SubsequentNodes.View()) UnlockSubsequent(Entry, bWakeWorker);
		}
		else
		{
			for (auto& Entry : SubsequentNodes.View()) Work.Pending.emplace_back(std::move(Entry));
		}
		if (auto PinnedScheduler = Scheduler.lock()) PinnedScheduler->OnTaskTerminal(Lifetime, ExecutionNanoseconds);
		if (--Work.Depth == 0 && !Work.Pending.empty())
		{
			TGuardValue Draining(Work.Depth, 1u);
			std::vector<FSubsequentRef> Batch;
			while (!Work.Pending.empty())
			{
				Batch.swap(Work.Pending);
				bool bWakeWorker = true;
				for (const auto& Entry : Batch) UnlockSubsequent(Entry, bWakeWorker);
				Batch.clear();
			}
			std::vector<FSubsequentRef>().swap(Work.Pending);
		}
	}

	namespace Tasks::Private
	{
		struct FLimiterTask final : Durin::Private::FTaskRefCount
		{
			FLimiterTask(const char* InName, TMoveOnlyFunction<void(uint32)> InBody,
				std::shared_ptr<FTaskConcurrencyLimiterState> InLimiter, ETaskPriority Priority)
				: Name(InName ? InName : "Limiter task"), Body(std::move(InBody)), Limiter(std::move(InLimiter)),
				  LowLevelTask(this, ExecuteDelivery, Priority), Scheduler(FTaskScheduler::AdmitLimiterItem(LowLevelTask.GetPriority())) {}

			auto Dispatch() -> void
			{
				if (Claimed.load(std::memory_order_acquire)) return;
				AddRef(); // The published slot may already have been claimed by a waiter.
				const bool Launched = Scheduler->GetWorkerScheduler().TryLaunch(LowLevelTask);
				require(Launched);
			}
			static auto ExecuteDelivery(void* Context) -> void
			{
				static_cast<FLimiterTask*>(Context)->Execute();
			}
			auto Execute() -> void;
			std::string Name;
			TMoveOnlyFunction<void(uint32)> Body;
			std::shared_ptr<FTaskConcurrencyLimiterState> Limiter;
			LowLevelTasks::FTask LowLevelTask;
			std::shared_ptr<FTaskScheduler> Scheduler;
			std::atomic<bool> Claimed = false;
			uint32 Slot = 0;
		};

		struct FTaskConcurrencyLimiterState
		{
			std::mutex Mutex;
			std::unique_ptr<FThreadEvent> CompletionEvent;
			std::deque<TRefCountPtr<FLimiterTask>> Pending;
			uint64 TaskCount = 0;
			std::vector<uint32> FreeSlots;
			std::vector<TRefCountPtr<FLimiterTask>> Scheduled;

			// Called with Mutex held. Publish the slot before launching the low-level delivery.
			auto AssignSlot(uint32 Slot) -> TRefCountPtr<FLimiterTask>
			{
				auto Task = std::move(Pending.front());
				Pending.pop_front();
				Task->Slot = Slot;
				Scheduled[Slot] = Task;
				return Task;
			}

			auto Push(const TRefCountPtr<FLimiterTask>& Item) -> void
			{
				TRefCountPtr<FLimiterTask> Next;
				{
					std::lock_guard Lock(Mutex);
					Pending.push_back(Item);
					++TaskCount;
					if (FreeSlots.empty()) return;
					const uint32 Slot = FreeSlots.back();
					FreeSlots.pop_back();
					Next = AssignSlot(Slot);
				}
				Next->Dispatch();
			}

			auto Complete(uint32 Slot) -> void
			{
				TRefCountPtr<FLimiterTask> Next;
				{
					std::lock_guard Lock(Mutex);
					Scheduled[Slot] = nullptr;
					if (Pending.empty()) FreeSlots.push_back(Slot);
					else Next = AssignSlot(Slot);
					if (--TaskCount == 0 && CompletionEvent) CompletionEvent->Trigger();
				}
				if (Next) Next->Dispatch();
			}
		};

		auto FLimiterTask::Execute() -> void
		{
			if (Claimed.exchange(true, std::memory_order_acq_rel)) return;
			TGuardValue TaskScope(GCurrentTaskState, static_cast<FTaskBase*>(nullptr));
			TGuardValue SchedulerScope(GCurrentTaskScheduler, static_cast<FTaskScheduler*>(nullptr));
			InvokeTaskBody(Name.c_str(), [&] { Body(Slot); });
			Limiter->Complete(Slot);
			Body = nullptr;
			Limiter.reset();
			Scheduler->RetireLimiterItem();
		}
	}

	auto Tasks::FTaskConcurrencyLimiter::PushWork(const char* Name, TMoveOnlyFunction<void(uint32)> Function) -> void
	{
		TRefCountPtr<Private::FLimiterTask> Item = new Private::FLimiterTask(Name, std::move(Function), State, Priority);
		State->Push(Item);
	}

	Tasks::FTaskConcurrencyLimiter::FTaskConcurrencyLimiter(uint32 MaxConcurrency, ETaskPriority InPriority)
	try : Priority(InPriority), State(std::make_shared<Private::FTaskConcurrencyLimiterState>())
	{
		require(MaxConcurrency > 0);
		require(Priority <= ETaskPriority::Inherit);
		State->Scheduled.resize(MaxConcurrency);
		State->FreeSlots.reserve(MaxConcurrency);
		for (uint32 Slot = MaxConcurrency; Slot != 0; --Slot) State->FreeSlots.push_back(Slot - 1);
	}
	catch (const std::bad_alloc&) { Tasks::Detail::FailTaskAllocation(); }
	Tasks::FTaskConcurrencyLimiter::~FTaskConcurrencyLimiter() = default;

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
		LowLevelTasks::FOversubscriptionScope Blocking;
		if (std::isinf(TimeoutSeconds)) { Empty.wait(Lock, [&] { return TaskCount == 0; }); return true; }
		return Empty.wait_for(Lock, std::chrono::duration<double>(TimeoutSeconds), [&] { return TaskCount == 0; });
	}

	auto FTaskBase::Unlock() noexcept -> void
	{
		bool bWakeWorker = true;
		Unlock(bWakeWorker);
	}

	auto FTaskBase::Unlock(bool& bWakeWorker) noexcept -> void
	try
	{
		const bool HasPipe = Pipe != nullptr;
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
		const bool EnteringPipe = Remaining == 1 && HasPipe;
		if (Remaining != 0 && !EnteringPipe) return;
		auto Owner = Scheduler.lock();
		require(Owner);
		if (EnteringPipe)
		{
			// The predecessor may dispatch and close this task during registration.
			TRefCountPtr<FTaskBase> Registration(this);
			if (!EnterPipe()) { NotifyStateChanged(); return; }
			check(NumLocks.load(std::memory_order_relaxed) == 1);
			NumLocks.store(0, std::memory_order_release);
		}
		if (bInline)
			TryExecuteTask(*Owner, false);
		else Schedule(*Owner, bWakeWorker);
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

	auto Tasks::Private::FTaskHandle::IsAwaitable() const -> bool
	{
		return State && State->IsAwaitable();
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
	{ return State ? State->GetLaunchPriority() : ETaskPriority::Unknown; }

	auto Tasks::Private::FTaskHandle::GetTarget() const -> Tasks::ETaskThread
	{ return State ? State->GetTarget() : Tasks::ETaskThread::Worker; }
	auto InitializeTaskScheduler(uint32 InNumThreads) -> bool
	{
		const uint32 Foreground = InNumThreads ? std::min(2u, InNumThreads - 1) : 0;
		return InitializeTaskScheduler(FTaskSchedulerConfig{.NumForegroundWorkers = Foreground, .NumBackgroundWorkers = InNumThreads - Foreground});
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

		GTaskSchedulerLifetime = ETaskSchedulerLifetime::Running;
		GAcceptingScheduler.store(GTaskScheduler.get(), std::memory_order_release);
		DURIN_DEBUG(
			"Task scheduler initialized: workers={} | warning threshold={}",
			GTaskScheduler->GetWorkerCount(),
			Config.TaskWarningThreshold);
		return true;
	}

	auto InitializeGameThreadTaskExecutor(const FGameThreadTaskQueueConfig& Config) -> bool
	{
		CheckGameThread();
		if (Config.QueuedEntriesWarningThreshold == 0 || Config.LongCallbackSeconds <= 0.0)
		{
			return false;
		}
		{
			std::lock_guard Lock(GTaskSchedulerMutex);
			if (GTaskSchedulerLifetime != ETaskSchedulerLifetime::Running) return false;
		}
		if (Private::GGameQueue.Load()) return true;
		Private::FNamedTaskThread::Open(Tasks::ETaskThread::GameThread, &Config)->AttachToCurrentThread();
		return true;
	}

	auto IsGameThreadAcceptingTasks() -> bool
	{
		auto Queue = Private::GGameQueue.Load();
		return Queue && Queue->IsAcceptingTasks();
	}

	auto IsProcessingGameThreadTasks() -> bool
	{
		const auto* Owner = Private::GCurrentNamedThread;
		if (!Owner || Owner->GetMainThread() != Tasks::ETaskThread::GameThread) return false;
		return GExecutingGameTask || Owner->IsProcessing(Tasks::ETaskThread::GameThread) ||
			Owner->IsProcessing(Tasks::ETaskThread::GameThread_Local);
	}

	auto ProcessThreadUntilIdle(Tasks::ETaskThread QueueThread) -> uint64
	{
		require(IsOwnedQueueTarget(QueueThread));
		auto Queue = Private::PublishedQueue(QueueThread).Load();
		return Queue ? Queue->ProcessThreadUntilIdle(QueueThread) : 0;
	}

	auto Private::FNamedTaskThread::PumpGameQueuesForShutdown() -> bool
	{
		const auto Main = ProcessThreadUntilIdle(Tasks::ETaskThread::GameThread);
		const auto Local = ProcessThreadUntilIdle(Tasks::ETaskThread::GameThread_Local);
		return Main || Local;
	}

	auto GetGameThreadTaskQueueDiagnostics() -> FGameThreadTaskQueueDiagnostics
	{
		auto Queue = Private::GGameQueue.Load();
		return Queue ? Queue->GetDiagnostics() : FGameThreadTaskQueueDiagnostics{};
	}

	auto Private::FNamedTaskThread::CloseAdmission() -> void
	{
		{
			std::lock_guard Lock(State->Mutex);
			bAcceptingTasks.store(false, std::memory_order_release);
			requiref(State->UnpublishedTaskCount == 0,
				"Named thread shutdown requires completed owner tasks (thread {}, {} unpublished).",
				static_cast<uint32>(MainThread), State->UnpublishedTaskCount);
		}
		Notify();
	}

	auto ShutdownTaskSystem() -> void
	{
		CheckGameThread();
		if (IsProcessingGameThreadTasks())
		{
			DURIN_WARN("Task-system shutdown request while processing Game thread tasks was rejected.");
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
			GAcceptingScheduler.store(nullptr, std::memory_order_release);
			GTaskSchedulerLifetime = ETaskSchedulerLifetime::ShuttingDown;
			SchedulerToDestroy = GTaskScheduler;
		}

		auto Queue = Private::GGameQueue.Load();

		const auto ShutdownWaitStart = std::chrono::steady_clock::now();
		bool bRecordedLongWait = false;
		while (SchedulerToDestroy->GetActiveTaskCount() > 0)
		{
			if (!Queue || !Queue->PumpGameQueuesForShutdown())
			{
				SchedulerToDestroy->WaitForGraphProgress(0.001);
			}
			if (!bRecordedLongWait && std::chrono::duration<double>(std::chrono::steady_clock::now() - ShutdownWaitStart).count() >= LongWaitThresholdSeconds)
			{
				bRecordedLongWait = true;
				SchedulerToDestroy->ReportShutdownLongWait();
			}
		}
		SchedulerToDestroy->Shutdown();

		if (Queue)
		{
			Queue->CloseAdmission();
			Queue->PumpGameQueuesForShutdown(); // Release entries whose bodies were already claimed.
			Queue->DetachFromCurrentThread();
			Queue->Unpublish();
		}

		{
			std::lock_guard Lock(GTaskSchedulerMutex);
			check(GTaskScheduler == SchedulerToDestroy);
			GTaskScheduler.reset();
			GTaskSchedulerLifetime = ETaskSchedulerLifetime::Stopped;
			++GCompletedTaskSchedulerShutdowns;
		}
		GTaskSchedulerCV.notify_all();
	}

	auto ShutdownTaskScheduler() -> void
	{
		const bool bUseCoordinator = Private::GGameQueue.Load() && IsInGameThread();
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

			GAcceptingScheduler.store(nullptr, std::memory_order_release);
			GTaskSchedulerLifetime = ETaskSchedulerLifetime::ShuttingDown;
			SchedulerToDestroy = GTaskScheduler;
		}

		SchedulerToDestroy->Shutdown();
		{
			std::lock_guard Lock(GTaskSchedulerMutex);
			check(GTaskScheduler == SchedulerToDestroy);
			GTaskScheduler.reset();
			GTaskSchedulerLifetime = ETaskSchedulerLifetime::Stopped;
			++GCompletedTaskSchedulerShutdowns;
		}
		GTaskSchedulerCV.notify_all();
		DURIN_DEBUG("Task scheduler shut down. (completed: {})", SchedulerToDestroy->GetCompletedTaskCount());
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
		bool bRunning = false;
		{
			std::lock_guard Lock(GTaskSchedulerMutex);
			Scheduler = GTaskScheduler;
			bRunning = GTaskSchedulerLifetime == ETaskSchedulerLifetime::Running;
		}
		if (Scheduler)
		{
			return Scheduler->GetDiagnostics(bRunning);
		}
		FTaskSchedulerDiagnostics Snapshot;
		Snapshot.AttributionRegistrationOverflowCount = GTaskAttributionRegistry.GetOverflowCount();
		Snapshot.OwnerCategoryDiagnostics = GTaskAttributionRegistry.Snapshot();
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

	}

	static auto ResolveOwnerQueue(Tasks::ETaskThread& Target, const char* Name) -> std::shared_ptr<Private::FNamedTaskThread>
	{
		using enum Tasks::ETaskThread;
		if (IsRHIAffinityTarget(Target))
		{
			if (auto Queue = Private::GRHIQueue.Load()) return Queue;
			requiref(Target == RHIThread, "RHI local task requires an active RHI owner.");
			Target = RenderThread;
		}
		if (IsRenderAffinityTarget(Target))
		{
			if (auto Queue = Private::GRenderQueue.Load()) return Queue;
			requiref(Target == RenderThread, "Task {} requires an active render queue.", Name ? Name : "Task");
			Target = GameThread;
		}
		if (IsGameAffinityTarget(Target))
		{
			auto Queue = Private::GGameQueue.Load();
			requiref(Queue, "Task requires an initialized game-thread executor.");
			return Queue;
		}
		return {};
	}

	static auto WorkerPriority(const FTaskLaunchOptions& Options) -> Tasks::ETaskPriority
	{
		using enum Tasks::ETaskPriority;
		if (Options.LaunchPriority <= Inherit) return Options.LaunchPriority;
		switch (Options.Priority)
		{
		case EQueuedWorkPriority::High: return High;
		case EQueuedWorkPriority::Low: return BackgroundLow;
		default: return Normal;
		}
	}

	FTaskBase::FTaskBase(const char* Name, const FTaskLaunchOptions& Options)
		: FTaskRefCount(/*initial handle and internal reference=*/2)
		, LowLevelTask(this, ExecuteDelivery, WorkerPriority(Options))
		, TaskId(GNextTaskId.fetch_add(1, std::memory_order_relaxed))
		, DebugName(Name ? Name : "Task")
		, LaunchPriority(Options.LaunchPriority == Tasks::ETaskPriority::Inherit ? LowLevelTask.GetPriority() : Options.LaunchPriority)
		, Target(Options.Target)
		, bInline(Options.bInline)
		, OwnerQueue(ResolveOwnerQueue(Target, Name))
		, Attribution(Options.Attribution)
	{
		ValidateTaskExecution(Target, Options);
		if (IsOwnedQueueTarget(Target))
		{
			using enum Tasks::ETaskPriority;
			const auto Lane = LaunchPriority == Unknown ? ToNamedPriority(Options.Priority)
				: (LaunchPriority == GameThreadHigh || LaunchPriority == RenderThreadHigh || LaunchPriority == RHIThreadHigh)
					? ENamedTaskPriority::High : ENamedTaskPriority::Normal;
			NamedPriority = Lane;
		}
		else if (Target == Tasks::ETaskThread::BlockingIO)
		{
			BlockingIOEntry = new Private::FBlockingTaskEntry(*this);
			BlockingIOEntry->QueuePriority.store(Options.Priority, std::memory_order_relaxed);
		}
		if (Private::FTaskAttributionAccess::IsDefault(Attribution) && GCurrentTaskState && GCurrentTaskScheduler)
			Attribution = GCurrentTaskState->GetAttribution();
	}

	auto FTaskBase::SetPipe(Tasks::FPipe& InPipe) -> void
	{
		Pipe = &InPipe;
		NumLocks.fetch_add(1, std::memory_order_relaxed);
		Pipe->AddTask();
		bPipeCounted = true;
	}

	auto FTaskBase::Admit() -> void
	{
		FTaskScheduler::Admit(*this, PinOwnerQueue());
	}

	auto FTaskBase::InitEvent(const char* Name) -> Tasks::FTask
	{
		TaskId = GNextTaskId.fetch_add(1, std::memory_order_relaxed);
		DebugName = Name ? Name : "Task";
		Event = std::make_unique<FEventData>();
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

		auto FTaskRuntimeAccess::SetBlockingIOPriority(const Tasks::FTask& Task, EQueuedWorkPriority Priority) -> void
		{
			if (Task.State)
				if (auto Owner = Task.State->PinScheduler()) Owner->SetBlockingIOPriority(*Task.State, Priority);
		}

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

		auto RecordWaitDuration(const TRefCountPtr<FTaskBase>& TaskState, std::chrono::steady_clock::time_point Start) -> void
		{
			const auto Elapsed = std::chrono::steady_clock::now() - Start;
			if (Elapsed < std::chrono::duration<double>(LongWaitThresholdSeconds)) return;
			const char* WaiterName = GCurrentTaskState ? GCurrentTaskState->GetDebugName()
				: (GetCurrentThread() ? GetCurrentThread()->GetThreadName() : "ExternalThread");
			if (auto Scheduler = GetWaitDiagnosticsScheduler(TaskState))
				Scheduler->RecordLongWait(WaiterName, *TaskState, TaskState->GetDiagnosticState(), std::chrono::duration_cast<std::chrono::nanoseconds>(Elapsed).count());
		}

		// Waiters on different queues subscribe to arrivals independently.
		struct FNamedThreadWait
		{
			FNamedThreadWait(FNamedThreadWaitTarget InQueue, Private::FEventCount& InSignal)
				: Queue(std::move(InQueue)), Signal(InSignal)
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

			FNamedThreadWaitTarget Queue;
			Private::FEventCount& Signal;
			Private::FEventCount* PreviousWaiter = nullptr;
		};

	}

	auto Private::FNamedTaskThread::RequestReturn(Tasks::ETaskThread Queue) -> void
	{
		check(GCurrentNamedThread == this && IsProcessing(Queue));
		State->QueueFor(Queue).bReturnRequested = true;
	}

	auto Private::FNamedTaskThread::ProcessThreadUntilRequestReturn(Tasks::ETaskThread Queue) -> void
	{
		check(GCurrentNamedThread == this && Owns(Queue) && !IsProcessing(Queue));
		FEventCount Arrivals;
		FNamedThreadWait Wait({this, Queue}, Arrivals);
		auto& Selected = State->QueueFor(Queue);
		Selected.bReturnRequested = false;
		const FTaskWaitDeadline Never(std::numeric_limits<double>::infinity());
		while (!Selected.bReturnRequested)
		{
			const uint64 Observed = Arrivals.PrepareWait();
			Wait.WaitForProgress(Observed, Never);
		}
	}

	auto FTaskBase::Wait() -> void
	{
		if (IsCompleted()) return;
		const FTaskWaitDeadline Never(std::numeric_limits<double>::infinity());
		auto Owner = PinOwnerQueue();
		if (!Owner || Owner.get() != Private::GCurrentNamedThread || Owner->IsProcessing(Owner->GetMainThread()))
		{
			WaitImpl(Never, {});
			return;
		}
		const TRefCountPtr<FTaskBase> Target(this);
		const auto Start = std::chrono::steady_clock::now();
		FTaskScheduler::RetractTask(Target, Never, this);
		if (!IsCompleted())
		{
			const auto Queue = Owner->GetMainThread();
			auto ReturnTask = std::make_shared<Private::FNamedTaskThread::FReturnTask>(Owner, Queue);
			if (!AddSubsequent(ReturnTask)) ReturnTask->Unlock();
			Owner->ProcessThreadUntilRequestReturn(Queue);
			check(IsCompleted());
		}
		RecordWaitDuration(Target, Start);
	}

	auto FTaskBase::WaitImpl(const FTaskWaitDeadline& Deadline, FNamedThreadWaitTarget Queue) -> bool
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

		RecordWaitDuration(TaskState, WaitStartTime);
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
				TRefCountPtr<Private::FLimiterTask> Task;
				{
					std::lock_guard Lock(Limiter->Mutex);
					Task = std::move(Limiter->Scheduled[Slot]);
				}
				if (Task) Task->Execute();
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
		return !Task.State || Task.State->WaitImpl(FTaskWaitDeadline(TimeoutSeconds), FNamedThreadWaitTarget::Current(QueueThread));
	}

	auto Tasks::Private::FTaskHandle::Wait() const -> bool
	{
		if (State) State->Wait();
		return true;
	}

	auto Tasks::Private::FTaskHandle::Wait(double TimeoutSeconds) const -> bool
	{
		return !State || State->WaitImpl(FTaskWaitDeadline(TimeoutSeconds), {});
	}

	auto Tasks::Detail::WaitCollection(TFunctionWithContext<void(FTaskEvent&)> Register, double TimeoutSeconds) -> bool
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

	auto Tasks::Detail::WaitAnyCollection(size_t Count, TFunctionWithContext<FTask(size_t)> At, double TimeoutSeconds) -> int32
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

	static auto RunParallelFor(const char* Name, uint64 Num, uint64 MinBatchSize, FParallelForFunction& Body,
		Tasks::EParallelForFlags Flags, FTaskAttribution Attribution) noexcept -> void
	{
		if (Num == 0) return;
		requiref(MinBatchSize > 0, "ParallelFor requires a positive minimum batch size.");
		using enum Tasks::EParallelForFlags;
		requiref(!EnumHasAnyFlags(Flags, ~(ForceSingleThread | PumpRenderingThread | BackgroundPriority)), "Unknown ParallelFor flags.");
		requiref(Body, "ParallelFor function is empty.");
		const char* DebugName = Name ? Name : "ParallelFor";
		auto Visit = [&](uint64 Begin, uint64 End) {
			for (uint64 Index = Begin; Index < End; ++Index) Body(Index);
		};

		uint64 Participants = 1;
		if (Num > 1 && !EnumHasAnyFlags(Flags, ForceSingleThread))
		{
			const uint64 Workers = GetTaskSchedulerWorkerCount();
			// Round Num / MinBatchSize to the nearest integer without overflowing.
			const uint64 Desired = Num / MinBatchSize + (Num % MinBatchSize > (MinBatchSize - 1) / 2);
			Participants = std::min(Workers, Desired) + !IsInWorkerThread();
		}
		if (Participants <= 1)
		{
			InvokeTaskBody(DebugName, [&] { Visit(0, Num); });
			return;
		}

		// UE balances ordinary loops over several batches per participant.
		const uint64 BatchSize = 1 + (Num - 1) / (Participants * 6);
		const uint64 BatchCount = 1 + (Num - 1) / BatchSize;
		Participants = std::min(Participants, BatchCount);
		std::atomic<uint64> NextBatch{0};
		auto RunBatches = [&] {
			for (;;)
			{
				const uint64 Batch = NextBatch.fetch_add(1, std::memory_order_relaxed);
				if (Batch >= BatchCount) return;
				const uint64 Begin = Batch * BatchSize;
				Visit(Begin, Begin + std::min(BatchSize, Num - Begin));
			}
		};

		const auto Role = GetCurrentThreadRole();
		const bool LatencySensitive = Role == EThreadRole::GameThread || Role == EThreadRole::RenderingThread || Role == EThreadRole::RHIThread;
		const auto Priority = EnumHasAnyFlags(Flags, BackgroundPriority) ? Tasks::ETaskPriority::BackgroundNormal
			: LatencySensitive ? Tasks::ETaskPriority::High : Tasks::ETaskPriority::Inherit;
		std::vector<Tasks::FTask> WorkerTasks;
		WorkerTasks.reserve(Participants - 1);
		for (uint64 Index = 1; Index < Participants; ++Index)
			WorkerTasks.emplace_back(Tasks::Launch(DebugName, [&] { RunBatches(); }, Priority, Attribution));
		InvokeTaskBody(DebugName, RunBatches);

		for (const auto& Task : WorkerTasks)
		{
			if (EnumHasAnyFlags(Flags, PumpRenderingThread))
				Private::FTaskRuntimeAccess::WaitWithNamedThreadSupport(Task, std::numeric_limits<double>::infinity(),
					Tasks::ETaskThread::RenderThread_Local);
			else
				Task.Wait();
		}
	}

	auto Tasks::ParallelFor(const char* Name, uint64 Num, FParallelForFunction Body,
		EParallelForFlags Flags, FTaskAttribution Attribution) -> void
	{
		RunParallelFor(Name, Num, 1, Body, Flags, Attribution);
	}

	auto Tasks::ParallelFor(const char* Name, uint64 Num, uint64 MinBatchSize, FParallelForFunction Body,
		EParallelForFlags Flags, FTaskAttribution Attribution) -> void
	{
		RunParallelFor(Name, Num, MinBatchSize, Body, Flags, Attribution);
	}

} // namespace Durin
