#include "TaskKernelTestSupport.h"
#include <gtest/gtest.h>

#include <barrier>

#include "CoreGlobals.h"
#include "HAL/PlatformLTS.h"
#include "Profiling/Profiling.h"
#include "Threading/QueuedThreadPool.h"
#include "Threading/Private/EventCount.h"
#include "Threading/Private/QueuedWorkNode.h"
#include "Threading/Private/RenderThreadLocalQueue.h"
#include "Threading/Runnable.h"
#include "Threading/RunnableThread.h"
#include "Threading/Task.h"
#include "Threading/ThreadEvent.h"

namespace Durin
{
	static_assert(sizeof(FTaskAttribution) == sizeof(uint16) * 2);
	static_assert(std::is_trivially_copyable_v<FTaskAttribution>);
	static_assert(std::is_standard_layout_v<FTaskAttribution>);
	static_assert(std::equality_comparable<FTaskAttribution>);
	static_assert(noexcept(Profiling::TaskAggregatePlots(2, 2, 0, 0, 0, 0)));

	namespace
	{
		class FWaitTaskRunnable final : public FRunnable
		{
		public:
			FWaitTaskRunnable(Tasks::FTask InTarget, FThreadEvent& InReturnedEvent)
				: Target(std::move(InTarget))
				, ReturnedEvent(InReturnedEvent)
			{
			}

			auto Run() -> uint32 override
			{
				ObservedResult = Target.Wait();
				ReturnedEvent.Trigger();
				return 0;
			}

			Tasks::FTask Target;
			FThreadEvent& ReturnedEvent;
			bool ObservedResult = false;
		};

		class FEngineThreadPoolTestGuard
		{
		public:
			~FEngineThreadPoolTestGuard()
			{
				ShutdownTaskScheduler();
			}
		};

		class FTaskTerminalPublicationTestHookGuard
		{
		public:
			explicit FTaskTerminalPublicationTestHookGuard(std::function<void(uint64)>&& Hook)
			{
				Private::SetTaskTerminalPublicationTestHook(std::move(Hook));
			}

			~FTaskTerminalPublicationTestHookGuard()
			{
				Private::SetTaskTerminalPublicationTestHook({});
			}
		};

		class FTaskSchedulerSnapshotTestHookGuard
		{
		public:
			explicit FTaskSchedulerSnapshotTestHookGuard(std::function<void()>&& Hook)
			{
				Private::SetTaskSchedulerSnapshotTestHook(std::move(Hook));
			}

			~FTaskSchedulerSnapshotTestHookGuard()
			{
				Private::SetTaskSchedulerSnapshotTestHook({});
			}
		};

		auto EnsureGameThreadForTaskTest() -> void
		{
			if (!GIsGameThreadIdInitialized)
			{
				GGameThreadId = FPlatformLTS::GetCurrentThreadId();
				GIsGameThreadIdInitialized = true;
			}
		}
	} // namespace

	TEST(FParallelForTests, InvalidArgumentsAreDiagnosedEvenForEmptyRanges)
	{
		EXPECT_DEATH(Tasks::ParallelFor("Bad batch", 0, 0, [](uint64) {}), "positive minimum batch size");
		EXPECT_DEATH(Tasks::ParallelFor("Bad flags", 0, [](uint64) {}, static_cast<Tasks::EParallelForFlags>(255)),
			"Unknown ParallelFor flags");
		EXPECT_DEATH(Tasks::ParallelFor("Empty body", 0, {}), "function is empty");
	}

	TEST(FParallelForTests, CallbackExceptionsAreFatalInSerialCallerAndWorkerChunks)
	{
		ShutdownTaskScheduler();
		FEngineThreadPoolTestGuard Guard;
		ASSERT_TRUE(InitializeTaskScheduler(1));
		EXPECT_DEATH(Tasks::ParallelFor("Serial", 2, [](uint64) { throw 1; },
			Tasks::EParallelForFlags::ForceSingleThread), "");
		for (uint64 ThrowAt : {0u, 1u})
		{
			EXPECT_DEATH(Tasks::ParallelFor("Parallel", 2, 1, [&](uint64 Index) {
				if (Index == ThrowAt) throw std::runtime_error("iteration failed");
			}), "");
		}
	}

	TEST(FTaskSchedulerTests, InitializesFacadeAndRunsWork)
	{
		ShutdownTaskScheduler();
		FEngineThreadPoolTestGuard Guard;

		EXPECT_GE(GetDefaultThreadPoolThreadCount(), 1u);
		ASSERT_TRUE(InitializeTaskScheduler(2));
		EXPECT_TRUE(IsTaskSchedulerRunning());

		FThreadEvent TaskFinished;
		std::atomic<bool> bObservedWorkerThread = false;
		Tasks::FTask Handle = SubmitKernelTask("EnginePoolTask", [&]() {
			bObservedWorkerThread.store(IsInWorkerThread(), std::memory_order::release);
			TaskFinished.Trigger();
		});
		ASSERT_TRUE(Handle.IsValid());

		ASSERT_TRUE(TaskFinished.WaitFor(1.0));
		EXPECT_TRUE(Handle.Wait());

		ShutdownTaskScheduler();

		EXPECT_FALSE(IsTaskSchedulerRunning());
		EXPECT_TRUE(bObservedWorkerThread.load(std::memory_order::acquire));
	}

	TEST(FTaskSchedulerTests, InitializationIsIdempotentWhileRunning)
	{
		ShutdownTaskScheduler();
		FEngineThreadPoolTestGuard Guard;
		ASSERT_TRUE(InitializeTaskScheduler(1));
		EXPECT_TRUE(InitializeTaskScheduler(4));

		Tasks::FTask Handle = SubmitKernelTask("IdempotentInitialization", []() {});
		ASSERT_TRUE(Handle.IsValid());
		EXPECT_TRUE(Handle.Wait());
	}

	TEST(FTaskSchedulerTests, ConcurrentProducersCompleteBeforeSchedulerClosure)
	{
		ShutdownTaskScheduler();
		FEngineThreadPoolTestGuard Guard;
		ASSERT_TRUE(InitializeTaskScheduler(2));

		constexpr uint32 ProducerCount = 8;
		std::barrier StartBarrier(ProducerCount + 1);
		std::array<Tasks::FTask, ProducerCount> Handles;
		std::vector<std::thread> Producers;
		Producers.reserve(ProducerCount);
		for (uint32 ProducerIndex = 0; ProducerIndex < ProducerCount; ++ProducerIndex)
		{
			Producers.emplace_back([&, ProducerIndex]() {
				StartBarrier.arrive_and_wait();
				Handles[ProducerIndex] = SubmitKernelTask("AdmissionRace", []() {});
			});
		}

		StartBarrier.arrive_and_wait();
		for (std::thread& Producer : Producers)
		{
			Producer.join();
		}

		ShutdownTaskScheduler();
		for (const Tasks::FTask& Handle : Handles)
		{
			ASSERT_TRUE(Handle.IsValid());
			EXPECT_TRUE(Handle.IsCompleted());
		}
		EXPECT_DEATH({ (void)SubmitKernelTask("RejectedAfterClose", []() {}); }, "");
	}




















	TEST(FTaskTests, LaunchTaskReturnsValidHandleAndCompletes)
	{
		ShutdownTaskScheduler();
		FEngineThreadPoolTestGuard Guard;
		ASSERT_TRUE(InitializeTaskScheduler(2));

		std::atomic<bool> bTaskRan = false;
		Tasks::FTask Handle = SubmitKernelTask("HandleCompletion", [&]() {
			bTaskRan.store(true, std::memory_order::release);
		});

		ASSERT_TRUE(Handle.IsValid());
		EXPECT_STREQ("HandleCompletion", Handle.GetDebugName());

		EXPECT_TRUE(Handle.Wait());

		EXPECT_TRUE(Handle.IsCompleted());
		EXPECT_TRUE(bTaskRan.load(std::memory_order::acquire));
	}

	TEST(FTaskTests, WaitAllWaitsForManyTasks)
	{
		ShutdownTaskScheduler();
		FEngineThreadPoolTestGuard Guard;
		ASSERT_TRUE(InitializeTaskScheduler(4));

		constexpr uint32 TaskCount = 32;
		std::atomic<uint32> CompletedTaskCount = 0;
		std::vector<Tasks::FTask> Handles;
		Handles.reserve(TaskCount);

		for (uint32 TaskIndex = 0; TaskIndex < TaskCount; ++TaskIndex)
		{
			Handles.push_back(SubmitKernelTask("WaitAllTask", [&]() {
				CompletedTaskCount.fetch_add(1, std::memory_order::acq_rel);
			}));
			ASSERT_TRUE(Handles.back().IsValid());
		}

		EXPECT_TRUE(Tasks::Wait(Handles));
		EXPECT_EQ(TaskCount, CompletedTaskCount.load(std::memory_order::acquire));
		for (const Tasks::FTask& Handle : Handles)
		{
			EXPECT_TRUE(Handle.IsCompleted());
		}
	}

	TEST(FTaskTests, WaitingOneHandleDoesNotRequirePoolIdle)
	{
		ShutdownTaskScheduler();
		FEngineThreadPoolTestGuard Guard;
		ASSERT_TRUE(InitializeTaskScheduler(1));

		FThreadEvent ReleaseBlockedTask;
		FThreadEvent BlockedTaskStarted;
		std::atomic<bool> bTargetTaskRan = false;

		Tasks::FTask TargetHandle = SubmitKernelTask("TargetTask", [&]() {
			bTargetTaskRan.store(true, std::memory_order::release);
		});
		ASSERT_TRUE(TargetHandle.IsValid());

		Tasks::FTask BlockedHandle = SubmitKernelTask("BlockedTask", [&]() {
			BlockedTaskStarted.Trigger();
			ReleaseBlockedTask.Wait();
		});
		ASSERT_TRUE(BlockedHandle.IsValid());

		EXPECT_TRUE(TargetHandle.Wait());

		EXPECT_TRUE(TargetHandle.IsCompleted());
		EXPECT_TRUE(bTargetTaskRan.load(std::memory_order::acquire));
		ASSERT_TRUE(BlockedTaskStarted.WaitFor(1.0));
		EXPECT_FALSE(BlockedHandle.IsCompleted());

		ReleaseBlockedTask.Trigger();
		EXPECT_TRUE(BlockedHandle.Wait());
	}

	TEST(FTaskTests, WorkerWaitHelpsNestedTaskOnSingleWorkerPool)
	{
		ShutdownTaskScheduler();
		FEngineThreadPoolTestGuard Guard;
		ASSERT_TRUE(InitializeTaskScheduler(1));

		std::atomic<bool> bChildTaskRan = false;
		std::atomic<bool> bChildHandleWasValid = false;
		std::atomic<bool> bParentTaskFinished = false;

		Tasks::FTask ParentHandle = SubmitKernelTask("ParentTask", [&]() {
			Tasks::FTask ChildHandle = SubmitKernelTask("ChildTask", [&]() {
				bChildTaskRan.store(true, std::memory_order::release);
			});

			bChildHandleWasValid.store(ChildHandle.IsValid(), std::memory_order::release);
			EXPECT_TRUE(ChildHandle.Wait());
			bParentTaskFinished.store(true, std::memory_order::release);
		});
		ASSERT_TRUE(ParentHandle.IsValid());

		EXPECT_TRUE(ParentHandle.Wait());

		EXPECT_TRUE(ParentHandle.IsCompleted());
		EXPECT_TRUE(bChildHandleWasValid.load(std::memory_order::acquire));
		EXPECT_TRUE(bChildTaskRan.load(std::memory_order::acquire));
		EXPECT_TRUE(bParentTaskFinished.load(std::memory_order::acquire));
	}

	TEST(FTaskTests, TimedCollectionWaitDiagnosesDependencyCycle)
	{
		ShutdownTaskScheduler();
		FEngineThreadPoolTestGuard Guard;
		ASSERT_TRUE(InitializeTaskScheduler(1));
		EXPECT_DEATH({
			Tasks::FTaskEvent Gate("Publish parent handle");
			Tasks::FTask Parent;
			Parent = Tasks::LaunchTask("Parent", [&] {
				auto Child = Tasks::LaunchTask("Dependent", [] {}, Parent);
				Tasks::Wait(Tasks::Prerequisites(Child), 2);
			}, Gate);
			Gate.Trigger();
			Parent.Wait();
		}, "Task wait would create a dependency cycle");
	}

	TEST(FTaskTests, UnhandledCallbackExceptionsAreFatal)
	{
		EXPECT_DEATH({
			InitializeTaskScheduler(1);
			Tasks::LaunchTask("StandardFailure", [] { throw std::runtime_error("callback failed"); }).Wait();
		}, "");
		EXPECT_DEATH({
			InitializeTaskScheduler(1);
			Tasks::LaunchTask("UnknownFailure", [] { throw 7; }).Wait();
		}, "");
	}

	TEST(FTaskTests, DrainShutdownCompletesQueuedAndRunningTasks)
	{
		ShutdownTaskScheduler();
		FEngineThreadPoolTestGuard Guard;
		ASSERT_TRUE(InitializeTaskScheduler(1));

		FThreadEvent BlockingTaskStarted;
		FThreadEvent ReleaseBlockingTask;
		Tasks::FTask RunningTask = SubmitKernelTask("RunningDuringDrain", [&]() {
			BlockingTaskStarted.Trigger();
			ReleaseBlockingTask.Wait();
		});
		ASSERT_TRUE(BlockingTaskStarted.WaitFor(1.0));
		Tasks::FTask QueuedTask = SubmitKernelTask("QueuedDuringDrain", []() {});

		std::thread ShutdownThread([]() {
			ShutdownTaskScheduler();
		});
		while (IsTaskSchedulerRunning())
		{
			std::this_thread::yield();
		}
		EXPECT_FALSE(QueuedTask.IsCompleted());

		ReleaseBlockingTask.Trigger();
		ShutdownThread.join();

		EXPECT_TRUE(RunningTask.IsCompleted());
		EXPECT_TRUE(QueuedTask.IsCompleted());
	}

	TEST(FTaskTests, ShutdownRacingCompletionDrainsQueuedWorkExactlyOnce)
	{
		ShutdownTaskScheduler();
		FEngineThreadPoolTestGuard Guard;
		ASSERT_TRUE(InitializeTaskScheduler(1));

		FThreadEvent BlockingTaskStarted;
		FThreadEvent ReleaseBlockingTask;
		Tasks::FTask BlockingTask = SubmitKernelTask("DrainRaceBlocker", [&]() {
			BlockingTaskStarted.Trigger();
			ReleaseBlockingTask.Wait();
		});
		ASSERT_TRUE(BlockingTaskStarted.WaitFor(1.0));
		std::atomic<uint32> ExecutionCount = 0;
		Tasks::FTask RacingTask = SubmitKernelTask("DrainRaceTarget", [&]() {
			ExecutionCount.fetch_add(1, std::memory_order::acq_rel);
		});

		std::barrier RaceBarrier(2);
		std::thread ShutdownThread([&]() {
			RaceBarrier.arrive_and_wait();
			ShutdownTaskScheduler();
		});
		RaceBarrier.arrive_and_wait();
		ReleaseBlockingTask.Trigger();
		ShutdownThread.join();

		EXPECT_TRUE(RacingTask.IsCompleted());
		EXPECT_EQ(ExecutionCount.load(std::memory_order::acquire), 1u);
		EXPECT_TRUE(BlockingTask.IsCompleted());
	}

	TEST(FTaskTests, ImmutableDependenciesReleaseChainsFanInAndFanOutOnce)
	{
		ShutdownTaskScheduler();
		FEngineThreadPoolTestGuard Guard;
		ASSERT_TRUE(InitializeTaskScheduler(2));

		FThreadEvent ReleaseRoot;
		std::atomic<uint32> ExecutionMask = 0;
		std::atomic<bool> bOrderValid = true;
		Tasks::FTask Root = SubmitKernelTask("DependencyRoot", [&]() {
			ReleaseRoot.Wait();
			ExecutionMask.fetch_or(1u, std::memory_order::acq_rel);
		});

		std::array<Tasks::FTask, 1> RootPrerequisite{Root};
		FTaskLaunchOptions RootOptions;
		RootOptions.Prerequisites = RootPrerequisite;
		Tasks::FTask Left = SubmitKernelTask("DependencyLeft", [&]() {
			if ((ExecutionMask.load(std::memory_order::acquire) & 1u) == 0)
			{
				bOrderValid.store(false, std::memory_order::release);
			}
			ExecutionMask.fetch_or(2u, std::memory_order::acq_rel); }, RootOptions);
		Tasks::FTask Right = SubmitKernelTask("DependencyRight", [&]() {
			if ((ExecutionMask.load(std::memory_order::acquire) & 1u) == 0)
			{
				bOrderValid.store(false, std::memory_order::release);
			}
			ExecutionMask.fetch_or(4u, std::memory_order::acq_rel); }, RootOptions);

		std::array<Tasks::FTask, 2> JoinPrerequisites{Left, Right};
		FTaskLaunchOptions JoinOptions;
		JoinOptions.Prerequisites = JoinPrerequisites;
		Tasks::FTask Join = SubmitKernelTask("DependencyJoin", [&]() {
			if ((ExecutionMask.load(std::memory_order::acquire) & 7u) != 7u)
			{
				bOrderValid.store(false, std::memory_order::release);
			}
			ExecutionMask.fetch_or(8u, std::memory_order::acq_rel); }, JoinOptions);

		std::array<Tasks::FTask, 1> JoinPrerequisite{Join};
		FTaskLaunchOptions TailOptions;
		TailOptions.Prerequisites = JoinPrerequisite;
		Tasks::FTask Tail = SubmitKernelTask("DependencyTail", [&]() {
			if ((ExecutionMask.load(std::memory_order::acquire) & 15u) != 15u)
			{
				bOrderValid.store(false, std::memory_order::release);
			}
			ExecutionMask.fetch_or(16u, std::memory_order::acq_rel); }, TailOptions);

		EXPECT_EQ(FTaskDiagnostics::EState::Waiting, Left.GetDiagnostics().State);
		EXPECT_EQ(FTaskDiagnostics::EState::Waiting, Right.GetDiagnostics().State);
		EXPECT_EQ(FTaskDiagnostics::EState::Waiting, Join.GetDiagnostics().State);
		EXPECT_EQ(FTaskDiagnostics::EState::Waiting, Tail.GetDiagnostics().State);
		ReleaseRoot.Trigger();

		EXPECT_TRUE(Tail.Wait());
		EXPECT_TRUE(bOrderValid.load(std::memory_order::acquire));
		EXPECT_EQ(31u, ExecutionMask.load(std::memory_order::acquire));
	}

	TEST(FTaskTests, DependencyRegistrationRacingTerminalPublicationReleasesExactlyOnce)
	{
		ShutdownTaskScheduler();
		FEngineThreadPoolTestGuard Guard;
		ASSERT_TRUE(InitializeTaskScheduler(2));

		Tasks::FTaskEvent AlreadyClosed("ClosedBeforeRegistration");
		AlreadyClosed.Trigger();
		constexpr uint32 IterationCount = 64;
		for (uint32 Iteration = 0; Iteration < IterationCount; ++Iteration)
		{
			std::barrier RaceBarrier(3);
			std::atomic<uint32> DependentExecutionCount = 0;
			auto Prerequisite = Tasks::LaunchTask("RegistrationRacePrerequisite", [&]() {
				RaceBarrier.arrive_and_wait();
				return 42;
			});
			Tasks::FTask Dependent;
			std::thread Submitter([&]() {
				RaceBarrier.arrive_and_wait();
				std::array<Tasks::FTask, 2> Prerequisites{Prerequisite, AlreadyClosed};
				FTaskLaunchOptions Options;
				Options.Prerequisites = Prerequisites;
				Dependent = SubmitKernelTask("RegistrationRaceDependent", [&]() {
					EXPECT_EQ(Prerequisite.GetResult(), 42);
					DependentExecutionCount.fetch_add(1, std::memory_order::acq_rel);
				}, Options);
			});
			RaceBarrier.arrive_and_wait();
			Submitter.join();

			ASSERT_TRUE(Dependent.IsValid());
			EXPECT_TRUE(Dependent.Wait());
			EXPECT_EQ(1u, DependentExecutionCount.load(std::memory_order::acquire));
		}
	}

	TEST(FTaskTests, SimultaneousPrerequisiteCompletionReleasesFanInOnce)
	{
		ShutdownTaskScheduler();
		FEngineThreadPoolTestGuard Guard;
		ASSERT_TRUE(InitializeTaskScheduler(2));

		std::barrier CompletionBarrier(3);
		Tasks::FTask First = SubmitKernelTask("SimultaneousFirst", [&]() {
			CompletionBarrier.arrive_and_wait();
		});
		Tasks::FTask Second = SubmitKernelTask("SimultaneousSecond", [&]() {
			CompletionBarrier.arrive_and_wait();
		});
		std::array<Tasks::FTask, 2> Prerequisites{First, Second};
		FTaskLaunchOptions Options;
		Options.Prerequisites = Prerequisites;
		std::atomic<uint32> ExecutionCount = 0;
		Tasks::FTask Dependent = SubmitKernelTask("SimultaneousFanIn", [&]() { ExecutionCount.fetch_add(1, std::memory_order::acq_rel); }, Options);
		ASSERT_TRUE(Dependent.IsValid());
		EXPECT_EQ(FTaskDiagnostics::EState::Waiting, Dependent.GetDiagnostics().State);

		CompletionBarrier.arrive_and_wait();
		EXPECT_TRUE(Dependent.Wait());
		EXPECT_EQ(1u, ExecutionCount.load(std::memory_order::acquire));
	}

	TEST(FTaskTests, EmptyPrerequisitesAreIgnoredAndForeignLifetimeTasksAreRejected)
	{
		ShutdownTaskScheduler();
		FEngineThreadPoolTestGuard Guard;
		ASSERT_TRUE(InitializeTaskScheduler(1));

		Tasks::FTask InvalidPrerequisite;
		std::array<Tasks::FTask, 1> InvalidPrerequisites{InvalidPrerequisite};
		FTaskLaunchOptions InvalidOptions;
		InvalidOptions.Prerequisites = InvalidPrerequisites;
		auto EmptyDependency = SubmitKernelTask("EmptyPrerequisiteTask", []() {}, InvalidOptions);
		ASSERT_TRUE(EmptyDependency.Wait());
		EXPECT_TRUE(EmptyDependency.GetDiagnostics().PrerequisiteTaskIds.empty());

		Tasks::FTask EarlierLifetimeTask = SubmitKernelTask("EarlierLifetimeTask", []() {});
		ASSERT_TRUE(EarlierLifetimeTask.Wait());
		ShutdownTaskScheduler();
		ASSERT_TRUE(InitializeTaskScheduler(1));

		EXPECT_DEATH(Tasks::LaunchTask("ForeignPrerequisiteTask", [] {}, EarlierLifetimeTask),
			"Prerequisite task .+ belongs to another scheduler");
	}

	TEST(FTaskTests, RunningTaskObservesCancellationAndLateCancellationIsIgnored)
	{
		Tasks::FCancellationToken TestCancellation;
		ShutdownTaskScheduler();
		FEngineThreadPoolTestGuard Guard;
		ASSERT_TRUE(InitializeTaskScheduler(1));

		FThreadEvent Started;
		FThreadEvent Release;
		std::atomic<bool> bTokenObservedCancellation = false;
		Tasks::FTask Task = SubmitKernelTask("ExceptionAfterCancellation", [&]() {
			const auto& Token = TestCancellation;
			Started.Trigger();
			Release.Wait();
			bTokenObservedCancellation.store(Token.IsCanceled(), std::memory_order::release);
			return;
		});
		ASSERT_TRUE(Started.WaitFor(1.0));
		TestCancellation.Cancel();
		Release.Trigger();
		EXPECT_TRUE(Task.Wait());
		EXPECT_TRUE(bTokenObservedCancellation.load(std::memory_order::acquire));
		TestCancellation.Cancel();
		EXPECT_TRUE(Task.IsCompleted());

		Tasks::FTask CompletedTask = SubmitKernelTask("CompletedBeforeCancellation", []() {});
		EXPECT_TRUE(CompletedTask.Wait());
		TestCancellation.Cancel();
		EXPECT_TRUE(CompletedTask.IsCompleted());
	}

	static_assert(sizeof(Private::FEventCount) == sizeof(std::atomic<uint64>));

	TEST(FTaskTests, EventCountPreservesNotificationsAndExpiresOnlyTheWaitingToken)
	{
		Private::FEventCount Event;
		const uint64 Token = Event.PrepareWait();
		EXPECT_FALSE(Event.WaitFor(Token, 0.001));
		Event.Notify();
		EXPECT_TRUE(Event.WaitFor(Token, 0));
		EXPECT_FALSE(Event.WaitFor(Event.PrepareWait(), 0));
	}

	TEST(FTaskTests, EventCountBroadcastsOnlyToWaitersAtItsAddress)
	{
		std::array<Private::FEventCount, 128> Events;
		// More live addresses than buckets exercise shared buckets as well.
		std::array<bool, 128> Results{};
		std::barrier Ready(static_cast<std::ptrdiff_t>(Results.size() + 1));
		std::vector<std::thread> Threads;
		for (size_t Index = 0; Index < Results.size(); ++Index)
		{
			Threads.emplace_back([&, Index] {
				const uint64 Token = Events[Index].PrepareWait();
				Ready.arrive_and_wait();
				Results[Index] = Events[Index].WaitFor(Token, Index % 2 == 0 ? 5.0 : 0.02);
			});
		}
		Ready.arrive_and_wait();
		for (size_t Index = 0; Index < Events.size(); Index += 2) Events[Index].Notify();
		for (auto& Thread : Threads) Thread.join();
		for (size_t Index = 0; Index < Results.size(); ++Index) EXPECT_EQ(Index % 2 == 0, Results[Index]);
	}

	TEST(FTaskTests, MultipleWaitersObserveTheSameOutcome)
	{
		ShutdownTaskScheduler();
		FEngineThreadPoolTestGuard Guard;
		ASSERT_TRUE(InitializeTaskScheduler(1));

		FThreadEvent Started;
		FThreadEvent Release;
		Tasks::FTask Task = SubmitKernelTask("MultipleWaiters", [&]() {
			Started.Trigger();
			Release.Wait();
		});
		ASSERT_TRUE(Started.WaitFor(1.0));
		std::array<bool, 4> Outcomes;
		std::vector<std::thread> Waiters;
		for (bool& Outcome : Outcomes)
		{
			Waiters.emplace_back([&Task, &Outcome]() {
				Outcome = Task.Wait();
			});
		}
		Release.Trigger();
		for (std::thread& Waiter : Waiters)
		{
			Waiter.join();
		}
		for (bool Outcome : Outcomes)
		{
			EXPECT_TRUE(Outcome);
		}
	}

	TEST(FTaskTests, TimedWaitDiagnosesSelfWait)
	{
		ShutdownTaskScheduler();
		FEngineThreadPoolTestGuard Guard;
		ASSERT_TRUE(InitializeTaskScheduler(1));
		EXPECT_DEATH({
			Tasks::FTaskEvent Gate("Publish self handle");
			Tasks::FTask Self;
			Self = Tasks::LaunchTask("Self wait", [&] { Self.Wait(2); }, Gate);
			Gate.Trigger();
			Self.Wait();
		}, "A task cannot wait for itself");
	}

	TEST(FTaskTests, RetractedChildRejectsWaitOnExecutingOuterBody)
	{
		ShutdownTaskScheduler();
		FEngineThreadPoolTestGuard Guard;
		ASSERT_TRUE(InitializeTaskScheduler({.NumWorkerThreads = 1, .NumBlockingIOThreads = 1}));
		for (auto Target : {Tasks::ETaskThread::Worker, Tasks::ETaskThread::BlockingIO})
		{
			EXPECT_DEATH({
				FThreadEvent Started;
				FThreadEvent Bound;
				Tasks::FTask Outer;
				Outer = Tasks::LaunchTask("Outer", [&] {
					Started.Trigger();
					Bound.Wait();
					auto Inner = Tasks::LaunchTask("Inner", [&] {
						Outer.Wait(2);
					}, Target);
					EXPECT_TRUE(Inner.Wait(2.0));
				}, Target);
				EXPECT_TRUE(Started.WaitFor(2.0));
				Bound.Trigger();
				EXPECT_TRUE(Outer.Wait(5.0));
			}, "Task wait would create a dependency cycle");
		}
	}

	TEST(FTaskTests, NamedWaitDetachesBeforeLatePublicationAndWakesOnConcurrentCompletion)
	{
		EnsureGameThreadForTaskTest();
		ShutdownTaskScheduler();
		FEngineThreadPoolTestGuard Guard;
		ASSERT_TRUE(InitializeTaskScheduler(1));
		class FRenderWait final : public FRunnable
		{
		public:
			FThreadEvent Finished, AdmissionClosed;
			auto Run() -> uint32 override
			{
				auto Queue = Private::FRenderThreadLocalQueue::Open();
				Queue->AttachToCurrentThread();
				Tasks::FTaskEvent Late("Publish after timed waits");
				for (int Index = 0; Index < 4; ++Index)
					EXPECT_FALSE(Private::FTaskRuntimeAccess::WaitWithNamedThreadSupport(Late, 0.001, Tasks::ETaskThread::RenderThread_Local));

				const uint64 IdleToken = Queue->PrepareWait();
				Late.Trigger();
				EXPECT_EQ(Queue->PrepareWait(), IdleToken);

				for (int Index = 0; Index < 16; ++Index)
				{
					Tasks::FTaskEvent Done("Race sleep with completion");
					FThreadEvent InsideWait;
					std::thread Producer([&] {
						EXPECT_TRUE(InsideWait.WaitFor(2.0));
						Done.Trigger();
					});
					auto Local = Tasks::LaunchTask("Release producer inside queue wait", [&] { InsideWait.Trigger(); },
						Tasks::ETaskThread::RenderThread_Local);
					const uint64 QueuedToken = Queue->PrepareWait();
					EXPECT_TRUE(Private::FTaskRuntimeAccess::WaitWithNamedThreadSupport(Done, 2.0, Tasks::ETaskThread::RenderThread_Local));
					Producer.join();
					EXPECT_TRUE(Local.IsCompleted());
					EXPECT_TRUE(Local.Wait(2.0));
					EXPECT_EQ(Queue->PrepareWait(), QueuedToken);
				}
				Finished.Trigger();
				AdmissionClosed.Wait();
				Queue->DetachFromCurrentThread();
				return 0;
			}
		} Runnable;
		std::unique_ptr<FRunnableThread> Thread(FRunnableThread::Create(&Runnable, "ScopedRenderWait",
			0, EThreadPriority::Normal, EThreadRole::RenderingThread));
		ASSERT_NE(Thread, nullptr);
		Runnable.Finished.Wait();
		Private::FRenderThreadLocalQueue::CloseAdmissionAndDrain();
		Runnable.AdmissionClosed.Trigger();
		Thread->WaitForCompletion();
	}

	TEST(FTaskTests, RenderingThreadJoinsWorkerTask)
	{
		EnsureGameThreadForTaskTest();
		ShutdownTaskScheduler();
		FEngineThreadPoolTestGuard Guard;
		ASSERT_TRUE(InitializeTaskScheduler(1));
		for (const int Outcome : {0, 1, 2})
		{
			const bool Fail = Outcome == 1;
			FThreadEvent Started, Release, Returned;
			auto Blocker = SubmitKernelTask("IndependentQueueBlocker", [&] { Started.Trigger(); Release.Wait(); });
			ASSERT_TRUE(Started.WaitFor(1.0));
			uint32 ExecutionThreadId = 0;
			auto Task = Tasks::LaunchTask("IndependentRenderPreparation", [&, Fail] {
				ExecutionThreadId = FPlatformLTS::GetCurrentThreadId();
				if (Fail) return -1;
				return 42;
			});

			FWaitTaskRunnable Runnable(Durin::Tasks::FTask(Task), Returned);
			std::unique_ptr<FRunnableThread> Thread(FRunnableThread::Create(&Runnable,
				"IndependentRenderingJoin", 0, EThreadPriority::Normal, EThreadRole::RenderingThread));
			EXPECT_NE(Thread, nullptr);
			if (Thread) EXPECT_TRUE(Returned.WaitFor(2.0));
			Release.Trigger();
			if (Thread)
			{
				EXPECT_TRUE(Returned.WaitFor(2.0));
				Thread->WaitForCompletion();
				if (Outcome != 2) EXPECT_EQ(ExecutionThreadId, Thread->GetThreadId());
				EXPECT_TRUE(Runnable.ObservedResult);
			}
			EXPECT_TRUE(Blocker.Wait());
			EXPECT_EQ(Task.GetResult(), Fail ? -1 : 42);
		}
	}

	TEST(FTaskTests, RenderingThreadJoinsPrerequisitesAndNestedChildren)
	{
		EnsureGameThreadForTaskTest();
		ShutdownTaskScheduler();
		FEngineThreadPoolTestGuard Guard;
		ASSERT_TRUE(InitializeTaskScheduler(1));
		FThreadEvent Started, Release, Returned;
		struct FRelease { FThreadEvent& Event; ~FRelease() { Event.Trigger(); } } Resume{Release};
		auto Blocker = SubmitKernelTask("IndependentGraphOccupiedWorker", [&] { Started.Trigger(); Release.Wait(); });
		ASSERT_TRUE(Started.WaitFor(2));
		std::vector<uint32> ExecutionThreads;
		auto Record = [&] {
			ExecutionThreads.push_back(FPlatformLTS::GetCurrentThreadId());
		};
		auto Prerequisite = Tasks::LaunchTask("IndependentGraphPrerequisite", [Record] { Record(); return 10; });
		auto Root = Tasks::LaunchTask("IndependentGraphRoot", [&, Record, Prerequisite] {
			Record();
			auto Child = Tasks::LaunchTask("InheritedCPUChild", [Record] {
				Record();
				auto Grandchild = Tasks::LaunchTask("InheritedCPUGrandchild", Record);
				Tasks::AddNested(Grandchild);
				return 32;
			});
			auto Nested = Tasks::LaunchTask("InheritedCPUNested", Record);
			Tasks::AddNested(Nested);
			return Prerequisite.GetResult() + Child.GetResult();
		}, Prerequisite);
		FWaitTaskRunnable Runnable(Root, Returned);
		std::unique_ptr<FRunnableThread> Thread(FRunnableThread::Create(&Runnable,
			"IndependentGraphRenderJoin", 0, EThreadPriority::Normal, EThreadRole::RenderingThread));
		EXPECT_NE(Thread, nullptr);
		if (Thread) EXPECT_TRUE(Returned.WaitFor(2));
		Release.Trigger();
		if (Thread)
		{
			Thread->WaitForCompletion();
			EXPECT_TRUE(Runnable.ObservedResult);
			ASSERT_EQ(ExecutionThreads.size(), 5u);
			for (const auto Id : ExecutionThreads) EXPECT_EQ(Id, Thread->GetThreadId());
		}
		EXPECT_TRUE(Blocker.Wait());
		EXPECT_EQ(Root.GetResult(), 42);
	}

	TEST(FTaskTests, WorkerAcceptsCompletedInputsRegardlessOfTheirFormerExecutor)
	{
		EnsureGameThreadForTaskTest();
		ShutdownTaskScheduler();
		FEngineThreadPoolTestGuard Guard;
		ASSERT_TRUE(InitializeTaskScheduler(1));
		Tasks::FTaskEvent Signal("CompletedExternalCPUInput");
		Signal.Trigger();
		auto Ordinary = Tasks::LaunchTask("CompletedOrdinaryCPUInput", [] { return 17; });
		constexpr const char* IoName = DURIN_SOURCE_LOCATION;
		auto Io = Tasks::LaunchTask(IoName, [] { return 25; }, Tasks::ETaskThread::BlockingIO);
		EXPECT_STREQ(Io.GetDebugName(), IoName);
		ASSERT_TRUE(Ordinary.Wait());
		ASSERT_TRUE(Io.Wait());
		auto Task = Tasks::LaunchTask("IndependentCompletedInputs", [=] {
			Tasks::AddNested(Ordinary);
			Tasks::AddNested(Io);
			Tasks::AddNested(Signal);
			EXPECT_TRUE(Tasks::Wait(Tasks::Prerequisites(Ordinary, Io, Signal)));
			return Ordinary.GetResult() + Io.GetResult();
		}, Tasks::Prerequisites(Ordinary, Io, Signal, Tasks::FTask{}));
		EXPECT_EQ(Task.GetResult(), 42);
	}

	TEST(FTaskTests, RenderingThreadCanWaitForGameThreadPublication)
	{
		EnsureGameThreadForTaskTest();
		ShutdownTaskScheduler();
		FEngineThreadPoolTestGuard Guard;
		ASSERT_TRUE(InitializeTaskScheduler(1));

		ASSERT_TRUE(InitializeGameThreadDeferredExecutor());
		auto Deferred = Tasks::LaunchTask("Deferred prerequisite", [] {}, Tasks::ETaskThread::GameThread);
		auto QueuedTask = Tasks::LaunchTask("RenderingWaitTarget", [] {}, Deferred);

		FThreadEvent WaitReturned;
		FWaitTaskRunnable Runnable(QueuedTask, WaitReturned);
		std::unique_ptr<FRunnableThread> RenderingThread(FRunnableThread::Create(&Runnable, "TaskWaitRenderingThread", 0, EThreadPriority::Normal, EThreadRole::RenderingThread));
		ASSERT_NE(RenderingThread, nullptr);
		PumpGameThreadDeferredWork();
		ASSERT_TRUE(WaitReturned.WaitFor(2.0));
		RenderingThread->WaitForCompletion();

		EXPECT_TRUE(Runnable.ObservedResult);
		EXPECT_TRUE(QueuedTask.Wait());
	}

	TEST(FTaskTests, RestartIsRejectedUntilShutdownCompletesAndOldHandleRemainsQueryable)
	{
		ShutdownTaskScheduler();
		FEngineThreadPoolTestGuard Guard;
		ASSERT_TRUE(InitializeTaskScheduler(1));

		FThreadEvent BlockingTaskStarted;
		FThreadEvent ReleaseBlockingTask;
		Tasks::FTask BlockingTask = SubmitKernelTask("ShutdownBlocker", [&]() {
			BlockingTaskStarted.Trigger();
			ReleaseBlockingTask.Wait();
		});
		ASSERT_TRUE(BlockingTaskStarted.WaitFor(1.0));
		Tasks::FTask RetainedTask = SubmitKernelTask("RetainedAcrossRestart", []() {});
		ASSERT_TRUE(RetainedTask.IsValid());

		std::thread ShutdownThread([]() {
			ShutdownTaskScheduler();
		});
		while (IsTaskSchedulerRunning())
		{
			std::this_thread::yield();
		}

		EXPECT_FALSE(InitializeTaskScheduler(1));
		EXPECT_DEATH({ (void)SubmitKernelTask("RejectedDuringShutdown", []() {}); }, "");

		ReleaseBlockingTask.Trigger();
		ShutdownThread.join();
		EXPECT_TRUE(BlockingTask.IsCompleted());
		EXPECT_TRUE(RetainedTask.IsCompleted());

		ASSERT_TRUE(InitializeTaskScheduler(1));
		Tasks::FTask NewTask = SubmitKernelTask("SequentialFixtureRestart", []() {});
		ASSERT_TRUE(NewTask.IsValid());
		EXPECT_TRUE(NewTask.Wait());
		EXPECT_TRUE(RetainedTask.IsCompleted());
	}

	TEST(FParallelForTests, RenderingThreadHonorsForceSingleThread)
	{
		class FRenderLoop final : public FRunnable
		{
		public:
			std::atomic<uint32> FinishedIterations = 0;
			auto Run() -> uint32 override
			{
				Tasks::ParallelFor("RenderLoop", 6, 1, [this](uint64) {
					EXPECT_TRUE(IsInRenderingThread());
					++FinishedIterations;
				}, Tasks::EParallelForFlags::ForceSingleThread);
				const uint32 FinishedAtReturn = FinishedIterations.load();
				EXPECT_EQ(6u, FinishedAtReturn);


				return 0;
			}
		} Loop;
		ShutdownTaskScheduler();
		FEngineThreadPoolTestGuard Guard;
		ASSERT_TRUE(InitializeTaskScheduler(2));
		std::unique_ptr<FRunnableThread> Thread(FRunnableThread::Create(&Loop, "RenderParallelFor",
			0, EThreadPriority::Normal, EThreadRole::RenderingThread));
		ASSERT_NE(Thread, nullptr);
		Thread->WaitForCompletion();
	}

	TEST(FParallelForTests, ParallelForOwnsUniqueCapturesForSerialAndParallelExecution)
	{
		ShutdownTaskScheduler();
		FEngineThreadPoolTestGuard Guard;
		ASSERT_TRUE(InitializeTaskScheduler(2));
		const auto Attribution = RegisterTaskAttribution("CoreTests", "ParallelForUniqueCapture");
		for (const auto Flags : {Tasks::EParallelForFlags::ForceSingleThread, Tasks::EParallelForFlags::None})
		{
			std::atomic<uint64> Sum = 0;
			std::atomic<uint32> Destroyed = 0;
			auto Delete = [&Destroyed](uint64* Value) { delete Value; ++Destroyed; };
			Tasks::ParallelFor("UniqueParallelCapture", 131, 1,
				[Value = std::unique_ptr<uint64, decltype(Delete)>(new uint64(7), Delete), &Sum](uint64 Index) {
					Sum.fetch_add(Index + *Value, std::memory_order_relaxed);
				}, Flags, Attribution);


			EXPECT_EQ(131u * 130u / 2u + 131u * 7u, Sum.load());
			EXPECT_EQ(1u, Destroyed.load());
		}
		const auto Diagnostics = GetTaskSchedulerDiagnostics();
		const auto& Categories = Diagnostics.OwnerCategoryDiagnostics;
		const auto Category = std::ranges::find(Categories, "ParallelForUniqueCapture", &FTaskOwnerCategoryDiagnostics::Category);
		ASSERT_NE(Category, Categories.end());
		EXPECT_EQ(2u, Category->ParallelForOperationCount);
		EXPECT_EQ(2u, Category->AcceptedCount);
	}

	TEST(FParallelForTests, OnlyWorkerCanJoinItsQueuedChunkBeforeReturning)
	{
		ShutdownTaskScheduler();
		FEngineThreadPoolTestGuard Guard;
		ASSERT_TRUE(InitializeTaskScheduler(1));
		FThreadEvent Joined;
		auto Parent = Tasks::LaunchTask("Worker loop", [&] {
			std::array<int, 2> Visits{};
			Tasks::ParallelFor("Two chunks", Visits.size(), 1, [&](uint64 Index) { ++Visits[Index]; });
			EXPECT_EQ(1, Visits[0]);
			EXPECT_EQ(1, Visits[1]);
			Joined.Trigger();
		});
		EXPECT_TRUE(Joined.WaitFor(5));
		EXPECT_TRUE(Parent.Wait());
	}

	TEST(FParallelForTests, VisitsEveryIndexExactlyOnceAcrossBatchBoundaries)
	{
		ShutdownTaskScheduler();
		FEngineThreadPoolTestGuard Guard;
		ASSERT_TRUE(InitializeTaskScheduler(4));

		for (uint64 Num : std::array<uint64, 6>{0, 1, 3, 4, 128, 131})
		{
			std::vector<uint32> Coverage(Num, 0);
			Tasks::ParallelFor("ExactCoverage", Num, 4, [&](uint64 Index) {
				++Coverage[Index];
			});

			for (uint32 ExecutionCount : Coverage)
			{
				EXPECT_EQ(1u, ExecutionCount);
			}
		}
	}

	TEST(FParallelForTests, WorkerJoinDiagnosesNestedWorkRequiringGameThreadPump)
	{
		EnsureGameThreadForTaskTest();
		ShutdownTaskScheduler();
		FEngineThreadPoolTestGuard Guard;
		ASSERT_TRUE(InitializeTaskScheduler(1));
		ASSERT_TRUE(InitializeGameThreadDeferredExecutor());
		EXPECT_DEATH({
			FThreadEvent Occupied;
			FThreadEvent Release;
			auto Blocker = Tasks::LaunchTask("Force caller to claim the worker chunk", [&] { Occupied.Trigger(); Release.Wait(); });
			Occupied.Wait();
			Tasks::ParallelFor("Two chunks", 2, 1, [](uint64 Index) {
				if (Index == 1)
					Tasks::AddNested(Tasks::LaunchTask("Requires host pump", [] {}, Tasks::ETaskThread::GameThreadDeferred));
			});
			Release.Trigger();
			Blocker.Wait();
		}, "Task wait is unsupported on this thread");
	}

	TEST(FParallelForTests, NestedLoopsRunSeriallyWithoutLosingCoverage)
	{
		ShutdownTaskScheduler();
		FEngineThreadPoolTestGuard Guard;
		ASSERT_TRUE(InitializeTaskScheduler(4));

		constexpr uint64 OuterCount = 32;
		constexpr uint64 InnerCount = 7;
		std::vector<uint32> Coverage(OuterCount * InnerCount, 0);
		Tasks::ParallelFor("NestedOuter", OuterCount, 1, [&](uint64 OuterIndex) {
			const auto OuterThread = std::this_thread::get_id();
			Tasks::ParallelFor("NestedInner", InnerCount, 1, [&](uint64 InnerIndex) {
				EXPECT_EQ(OuterThread, std::this_thread::get_id());
				++Coverage[OuterIndex * InnerCount + InnerIndex];
			});
		});
		for (uint32 ExecutionCount : Coverage)
		{
			EXPECT_EQ(1u, ExecutionCount);
		}
	}

	TEST(FTaskDiagnosticsTests, ReportsRelationshipsTimingCountersLongWaitsAndRetainedHandles)
	{
		ShutdownTaskScheduler();
		FEngineThreadPoolTestGuard Guard;
		ASSERT_TRUE(InitializeTaskScheduler(1));

		FThreadEvent BlockerStarted;
		FThreadEvent ReleaseBlocker;
		Tasks::FTask Blocker = SubmitKernelTask("DiagnosticBlocker", [&]() {
			BlockerStarted.Trigger();
			ReleaseBlocker.Wait();
		});
		ASSERT_TRUE(BlockerStarted.WaitFor(1.0));
		Tasks::FTask Queued = SubmitKernelTask("DiagnosticQueued", []() {});

		FTaskSchedulerDiagnostics ActiveDiagnostics = GetTaskSchedulerDiagnostics();
		EXPECT_TRUE(ActiveDiagnostics.bRunning);
		EXPECT_EQ(1u, ActiveDiagnostics.WorkerCount);
		EXPECT_EQ(1u, ActiveDiagnostics.ActiveWorkerCount);
		EXPECT_GE(ActiveDiagnostics.QueueDepth, 1u);
		EXPECT_EQ(2u, ActiveDiagnostics.NonterminalTaskCount);
		ASSERT_EQ(2u, ActiveDiagnostics.NonterminalTasks.size());

		std::thread Waiter([&]() {
			EXPECT_FALSE(Blocker.Wait(0.25));
		});
		Waiter.join();
		const FTaskSchedulerDiagnostics LongWaitDiagnostics = GetTaskSchedulerDiagnostics();
		ReleaseBlocker.Trigger();
		EXPECT_EQ(LongWaitDiagnostics.LongWaitCount, 1u);
		EXPECT_EQ("ExternalThread", LongWaitDiagnostics.LastLongWaiterName);
		EXPECT_EQ(Blocker.GetTaskId(), LongWaitDiagnostics.LastLongWaitTargetTaskId);
		EXPECT_EQ("DiagnosticBlocker", LongWaitDiagnostics.LastLongWaitTargetName);
		EXPECT_EQ(FTaskDiagnostics::EState::Running, LongWaitDiagnostics.LastLongWaitTargetState);
		EXPECT_GE(LongWaitDiagnostics.LastLongWaitElapsedNanoseconds, 200'000'000u);
		EXPECT_TRUE(Blocker.Wait());
		EXPECT_TRUE(Queued.Wait());

		FThreadEvent AllowParentWork;
		Tasks::FTask Child;
		Tasks::FTask Parent = SubmitKernelTask("DiagnosticParent", [&]() {
			AllowParentWork.Wait();
			Child = SubmitKernelTask("DiagnosticChild", []() {});
			EXPECT_TRUE(Child.Wait());
		});
		AllowParentWork.Trigger();
		ASSERT_TRUE(Parent.Wait());
		ASSERT_TRUE(Child.IsValid());
		const FTaskDiagnostics ParentDiagnostics = Parent.GetDiagnostics();
		const FTaskDiagnostics ChildDiagnostics = Child.GetDiagnostics();
		EXPECT_EQ(Parent.GetTaskId(), ChildDiagnostics.ParentTaskId);
		EXPECT_EQ(FTaskDiagnostics::EState::Completed, ChildDiagnostics.State);
		EXPECT_GT(ChildDiagnostics.EnqueueTimeNanoseconds, 0u);
		EXPECT_GE(ChildDiagnostics.StartTimeNanoseconds, ChildDiagnostics.EnqueueTimeNanoseconds);
		EXPECT_GE(ChildDiagnostics.FinishTimeNanoseconds, ChildDiagnostics.StartTimeNanoseconds);
		EXPECT_FALSE(ChildDiagnostics.ExecutingThreadName.empty());
		EXPECT_EQ(0u, ParentDiagnostics.ParentTaskId);

		Tasks::FTask Prerequisite = SubmitKernelTask("DiagnosticPrerequisite", []() {});
		ASSERT_TRUE(Prerequisite.Wait());
		std::array<Tasks::FTask, 1> Prerequisites{Prerequisite};
		FTaskLaunchOptions DependentOptions;
		DependentOptions.Prerequisites = Prerequisites;
		Tasks::FTask Dependent = SubmitKernelTask("DiagnosticDependent", []() {}, DependentOptions);
		ASSERT_TRUE(Dependent.Wait());
		ASSERT_EQ(1u, Dependent.GetDiagnostics().PrerequisiteTaskIds.size());
		EXPECT_EQ(Prerequisite.GetTaskId(), Dependent.GetDiagnostics().PrerequisiteTaskIds[0]);

		const FTaskSchedulerDiagnostics TerminalDiagnostics = GetTaskSchedulerDiagnostics();
		EXPECT_GE(TerminalDiagnostics.CompletedTaskCount, 6u);
		EXPECT_EQ(0u, TerminalDiagnostics.NonterminalTaskCount);

		ShutdownTaskScheduler();
		const FTaskSchedulerDiagnostics ShutdownDiagnostics = GetTaskSchedulerDiagnostics();
		EXPECT_FALSE(ShutdownDiagnostics.bRunning);
		EXPECT_EQ(0u, ShutdownDiagnostics.NonterminalTaskCount);
		EXPECT_EQ(0u, ShutdownDiagnostics.ActiveWorkerCount);
		EXPECT_GE(ShutdownDiagnostics.RetainedTerminalHandleCount, 6u);
	}


	TEST(FTaskDiagnosticsTests, DeepSnapshotDoesNotBlockAdmissionTerminalPublicationOrShutdown)
	{
		ShutdownTaskScheduler();
		FEngineThreadPoolTestGuard Guard;
		ASSERT_TRUE(InitializeTaskScheduler(2));

		FThreadEvent TaskStarted;
		FThreadEvent AllowTaskReturn;
		FThreadEvent SnapshotPinned;
		FThreadEvent ReleaseSnapshot;
		FThreadEvent CloseStarted;
		FThreadEvent ReleasePublication;
		FThreadEvent ShutdownFinished;
		FTaskSchedulerDiagnostics Snapshot;

		Tasks::FTask Running = SubmitKernelTask("SnapshotContentionRunning", [&]() {
			TaskStarted.Trigger();
			AllowTaskReturn.Wait();
		});
		ASSERT_TRUE(TaskStarted.WaitFor(1.0));
		Tasks::FTask Waiting = SubmitKernelTask("SnapshotContentionWaiting", []() {}, {.Prerequisites = std::span(&Running, 1), .Attribution = Private::FTaskRuntimeAccess::GetAttribution(Running)});
		ASSERT_TRUE(Waiting.IsValid());

		FTaskSchedulerSnapshotTestHookGuard SnapshotHook([&]() {
			Private::SetTaskSchedulerSnapshotTestHook({});
			SnapshotPinned.Trigger();
			ReleaseSnapshot.Wait();
		});
		FTaskTerminalPublicationTestHookGuard TerminalHook([&](uint64 TaskId) {
			if (TaskId != Running.GetTaskId()) return;
			Private::SetTaskTerminalPublicationTestHook({});
			CloseStarted.Trigger();
			ReleasePublication.Wait();
		});

		std::thread SnapshotThread([&]() { Snapshot = GetTaskSchedulerDiagnostics(); });
		EXPECT_TRUE(SnapshotPinned.WaitFor(1.0));
		Tasks::FTask Root = SubmitKernelTask("SnapshotContentionRoot", []() {});
		Tasks::FTask LateContinuation = SubmitKernelTask("SnapshotContentionLateContinuation", []() {}, {.Prerequisites = std::span(&Running, 1), .Attribution = Private::FTaskRuntimeAccess::GetAttribution(Running)});
		EXPECT_TRUE(Root.IsValid());
		EXPECT_TRUE(LateContinuation.IsValid());

		AllowTaskReturn.Trigger();
		EXPECT_TRUE(CloseStarted.WaitFor(1.0));
		std::thread ShutdownThread([&]() {
			ShutdownTaskScheduler();
			ShutdownFinished.Trigger();
		});
		ReleasePublication.Trigger();
		const bool bShutdownFinishedWithoutSnapshot = ShutdownFinished.WaitFor(2.0);
		ReleaseSnapshot.Trigger();
		ShutdownThread.join();
		SnapshotThread.join();

		EXPECT_TRUE(bShutdownFinishedWithoutSnapshot);
		EXPECT_TRUE(Snapshot.bRunning);
		EXPECT_EQ(0u, Snapshot.NonterminalTaskCount);
		EXPECT_TRUE(Snapshot.NonterminalTasks.empty());
		EXPECT_FALSE(IsTaskSchedulerRunning());
	}


	TEST(FTaskCapacityTests, ConfigurationValidatesThresholdsWithoutChangingRunningScheduler)
	{
		ShutdownTaskScheduler();
		FEngineThreadPoolTestGuard Guard;
		EXPECT_FALSE(InitializeTaskScheduler({.NumWorkerThreads = 1, .TaskWarningThreshold = 0}));
		EXPECT_FALSE(InitializeTaskScheduler({.NumWorkerThreads = 1, .NumBlockingIOThreads = 0}));
		ASSERT_TRUE(InitializeTaskScheduler(1));
		EXPECT_EQ(16'384u, GetTaskSchedulerDiagnostics().TaskWarningThreshold);
		ASSERT_TRUE(InitializeTaskScheduler({.NumWorkerThreads = 7, .TaskWarningThreshold = 8}));
		const FTaskSchedulerDiagnostics Unchanged = GetTaskSchedulerDiagnostics();
		EXPECT_EQ(1u, Unchanged.WorkerCount);
		EXPECT_EQ(16'384u, Unchanged.TaskWarningThreshold);
	}


	TEST(FTaskCapacityTests, ConcurrentProducersQueueBeyondWarningThreshold)
	{
		ShutdownTaskScheduler();
		FEngineThreadPoolTestGuard Guard;
		ASSERT_TRUE(InitializeTaskScheduler({.NumWorkerThreads = 1, .TaskWarningThreshold = 8}));
		FThreadEvent BlockerStarted;
		FThreadEvent ReleaseBlocker;
		Tasks::FTask Blocker = SubmitKernelTask("CapacityConcurrentBlocker", [&]() {
			BlockerStarted.Trigger();
			ReleaseBlocker.Wait();
		});
		ASSERT_TRUE(BlockerStarted.WaitFor(1.0));

		std::mutex AcceptedMutex;
		std::vector<Tasks::FTask> Accepted;
		std::vector<std::thread> Producers;
		for (uint32 Index = 0; Index < 32; ++Index)
		{
			Producers.emplace_back([&]() {
				Tasks::FTask Task = SubmitKernelTask("CapacityConcurrentProducer", []() {});
				if (Task.IsValid())
				{
					std::lock_guard Lock(AcceptedMutex);
					Accepted.emplace_back(std::move(Task));
				}
			});
		}
		for (std::thread& Producer : Producers) Producer.join();
		const FTaskSchedulerDiagnostics Saturated = GetTaskSchedulerDiagnostics();
		EXPECT_EQ(33u, Saturated.CurrentTrackedTaskCount);
		EXPECT_EQ(33u, Saturated.PeakTrackedTaskCount);
		EXPECT_EQ(32u, Accepted.size());

		ReleaseBlocker.Trigger();
		EXPECT_TRUE(Blocker.Wait());
		for (const Tasks::FTask& Task : Accepted) EXPECT_TRUE(Task.Wait());
		const auto ReservationReleaseDeadline =
			std::chrono::steady_clock::now() + std::chrono::seconds(1);
		while (GetTaskSchedulerDiagnostics().CurrentTrackedTaskCount != 0
			&& std::chrono::steady_clock::now() < ReservationReleaseDeadline)
		{
			std::this_thread::yield();
		}
		EXPECT_EQ(0u, GetTaskSchedulerDiagnostics().CurrentTrackedTaskCount);
	}

	TEST(FTaskCapacityTests, DrainAndExplicitCancellationReleaseEveryReservation)
	{
		Tasks::FCancellationToken TestCancellation;
		ShutdownTaskScheduler();
		ASSERT_TRUE(InitializeTaskScheduler({.NumWorkerThreads = 1, .TaskWarningThreshold = 8}));
		FThreadEvent DrainStarted;
		FThreadEvent ReleaseDrain;
		Tasks::FTask DrainRoot = SubmitKernelTask("CapacityDrainRoot", [&]() {
			DrainStarted.Trigger();
			ReleaseDrain.Wait();
		});
		ASSERT_TRUE(DrainStarted.WaitFor(1.0));
		FTaskLaunchOptions DrainWaitingOptions;
		DrainWaitingOptions.Prerequisites = std::span<const Tasks::FTask>(&DrainRoot, 1);
		std::vector<Tasks::FTask> DrainTasks;
		for (uint32 Index = 0; Index < 7; ++Index)
		{
			DrainTasks.emplace_back(SubmitKernelTask("CapacityDrainWaiting", []() {}, DrainWaitingOptions));
		}
		EXPECT_EQ(8u, GetTaskSchedulerDiagnostics().CurrentTrackedTaskCount);
		ReleaseDrain.Trigger();
		ShutdownTaskScheduler();
		EXPECT_EQ(0u, GetTaskSchedulerDiagnostics().CurrentTrackedTaskCount);
		EXPECT_EQ(8u, GetTaskSchedulerDiagnostics().PeakTrackedTaskCount);

		ASSERT_TRUE(InitializeTaskScheduler({.NumWorkerThreads = 1, .TaskWarningThreshold = 8}));
		FThreadEvent Started;
		Tasks::FTask Running = SubmitKernelTask("CapacityCancelRunning", [&]() {
			const auto& Token = TestCancellation;
			Started.Trigger();
			while (!Token.IsCanceled()) std::this_thread::yield();
		});
		ASSERT_TRUE(Started.WaitFor(1.0));
		FTaskLaunchOptions WaitingOptions;
		WaitingOptions.Prerequisites = std::span<const Tasks::FTask>(&Running, 1);
		std::vector<Tasks::FTask> Waiting;
		for (uint32 Index = 0; Index < 7; ++Index) Waiting.emplace_back(SubmitKernelTask("CapacityCancelWaiting", []() {}, WaitingOptions));
		EXPECT_EQ(8u, GetTaskSchedulerDiagnostics().CurrentTrackedTaskCount);
		TestCancellation.Cancel();
		ShutdownTaskScheduler();
		EXPECT_EQ(0u, GetTaskSchedulerDiagnostics().CurrentTrackedTaskCount);
		EXPECT_EQ(8u, GetTaskSchedulerDiagnostics().PeakTrackedTaskCount);
		EXPECT_TRUE(Running.IsCompleted());
		for (const Tasks::FTask& Task : Waiting)
			EXPECT_TRUE(Task.IsCompleted());
	}



	TEST(FTaskMoveOnlyCallableTests, SuccessorObservesResultAfterNestedCompletion)
	{
		ShutdownTaskScheduler();
		FEngineThreadPoolTestGuard Guard;
		ASSERT_TRUE(InitializeTaskScheduler(1));
		ASSERT_TRUE(InitializeGameThreadDeferredExecutor());
		Tasks::FTaskEvent Nested("Hold producer completion");
		auto Producer = Tasks::LaunchTask("Producer", [&] {
			Tasks::AddNested(Nested);
			return 7;
		}, Tasks::ETaskThread::GameThread);
		std::atomic<int> Calls = 0, Destroyed = 0;
		auto Delete = [&Destroyed](int* Value) { delete Value; ++Destroyed; };
		auto Successor = Tasks::LaunchTask("Observe published result",
			[Producer, Capture = std::unique_ptr<int, decltype(Delete)>(new int(7), Delete), &Calls] {
				EXPECT_TRUE(Producer.IsCompleted());
				EXPECT_EQ(*Capture, Producer.GetResult());
				++Calls;
			}, Producer);
		EXPECT_FALSE(Producer.TryRetractAndExecute());
		EXPECT_FALSE(Successor.Wait(0));
		EXPECT_EQ(Calls.load(), 0);
		EXPECT_EQ(Destroyed.load(), 0);
		Nested.Trigger();
		EXPECT_TRUE(Successor.Wait(2));
		EXPECT_EQ(Calls.load(), 1);
		EXPECT_EQ(Destroyed.load(), 1);
	}

	TEST(FTaskMoveOnlyCallableTests, PortableCallbackPreservesEmptyAndMoveOnlySemantics)
	{
		using FCallback = TMoveOnlyFunction<int()>;
		static_assert(!std::is_copy_constructible_v<FCallback>);
		static_assert(!std::is_copy_assignable_v<FCallback>);
		static_assert(std::is_nothrow_move_constructible_v<FCallback>);
		// The native standard-library implementation may declare move
		// assignment potentially throwing (including MSVC 14.44).
		static_assert(std::is_move_assignable_v<FCallback>);

		int (*NullFunction)() = nullptr;
		FCallback Empty(NullFunction);
		EXPECT_FALSE(Empty);
		FCallback Null(nullptr);
		EXPECT_FALSE(Null);

		struct FReceiver { int Value = 9; };
		int FReceiver::* NullMember = nullptr;
		TMoveOnlyFunction<int&(FReceiver&)> EmptyMember(NullMember);
		EXPECT_FALSE(EmptyMember);
		TMoveOnlyFunction<int&(FReceiver&)> Member(&FReceiver::Value);
		FReceiver Receiver;
		Member(Receiver) = 12;
		EXPECT_EQ(12, Receiver.Value);

		auto Owner = std::make_shared<int>(7);
		std::weak_ptr<int> WeakOwner = Owner;
		FCallback Callback([Value = std::move(Owner)] { return *Value; });
		Empty = std::move(Callback);
		EXPECT_EQ(7, Empty());
		Empty = nullptr;
		EXPECT_TRUE(WeakOwner.expired());

		Empty = [Value = std::make_unique<int>(11)] { return *Value; };
		EXPECT_EQ(11, Empty());
	}

	TEST(FTaskMoveOnlyCallableTests, ErasureTransfersOwnershipAndDestroysExactlyOnce)
	{
		struct FTrackedCallable
		{
			std::shared_ptr<std::atomic<uint32>> DestructionCount;
			std::array<std::byte, 128> LargeCapture{};

			FTrackedCallable(std::shared_ptr<std::atomic<uint32>> InDestructionCount)
				: DestructionCount(std::move(InDestructionCount))
			{
			}
			FTrackedCallable(FTrackedCallable&&) noexcept = default;
			FTrackedCallable(const FTrackedCallable&) = delete;
			~FTrackedCallable()
			{
				if (DestructionCount) DestructionCount->fetch_add(1, std::memory_order::acq_rel);
			}
			auto operator()() -> void {}
		};

		using FMoveOnlyVoidFunction = TMoveOnlyFunction<void()>;
		FMoveOnlyVoidFunction Empty;
		EXPECT_FALSE(static_cast<bool>(Empty));

		auto ValueOwner = std::make_unique<int>(7);
		int* ValueAddress = ValueOwner.get();
		FMoveOnlyVoidFunction Small([Value = std::move(ValueOwner), &ValueAddress]() {
			EXPECT_EQ(ValueAddress, Value.get());
		});
		FMoveOnlyVoidFunction MovedSmall(std::move(Small));
		ASSERT_TRUE(static_cast<bool>(MovedSmall));
		MovedSmall();

		auto DestructionCount = std::make_shared<std::atomic<uint32>>(0);
		{
			FMoveOnlyVoidFunction Large{FTrackedCallable(DestructionCount)};
			FMoveOnlyVoidFunction MovedLarge(std::move(Large));
			MovedLarge();
		}
		EXPECT_EQ(1u, DestructionCount->load(std::memory_order::acquire));

		FMoveOnlyVoidFunction Throwing([]() { throw std::runtime_error("move-only failure"); });
		EXPECT_THROW(Throwing(), std::runtime_error);
	}


	TEST(FTaskMoveOnlyCallableTests, RunningTaskHidesCompletionUntilCaptureDestructionFinishes)
	{
		ShutdownTaskScheduler();
		FEngineThreadPoolTestGuard Guard;
		ASSERT_TRUE(InitializeTaskScheduler(1));
		FThreadEvent Started, ReleaseBody, Destroying, ReleaseDestruction;
		std::atomic<int> Destroyed = 0;
		auto Capture = std::shared_ptr<int>(new int(1), [&](int* Value) {
			Destroying.Trigger();
			EXPECT_TRUE(ReleaseDestruction.WaitFor(5.0));
			delete Value; ++Destroyed;
		});
		auto Task = SubmitKernelTask("RunningCaptureRelease", [Capture = std::move(Capture), &Started, &ReleaseBody] {
			Started.Trigger(); EXPECT_TRUE(ReleaseBody.WaitFor(5.0));
		});
		EXPECT_TRUE(Started.WaitFor(1.0));

		EXPECT_EQ(FTaskDiagnostics::EState::Running, Task.GetDiagnostics().State);
		ReleaseBody.Trigger();
		EXPECT_TRUE(Destroying.WaitFor(1.0));
		EXPECT_EQ(FTaskDiagnostics::EState::Running, Task.GetDiagnostics().State);
		EXPECT_EQ(0, Destroyed.load());
		ReleaseDestruction.Trigger();
		EXPECT_TRUE(Task.Wait());
		EXPECT_EQ(1, Destroyed.load());
	}

	TEST(FGameThreadDeferredTaskTests, PriorityFifoAndItemBudgetAreDeterministic)
	{
		EnsureGameThreadForTaskTest();
		ShutdownTaskScheduler();
		FEngineThreadPoolTestGuard Guard;
		ASSERT_TRUE(InitializeTaskScheduler(1));
		ASSERT_TRUE(InitializeGameThreadDeferredExecutor());
		Tasks::FTask Root = SubmitKernelTask("DeferredPriorityRoot", []() {});
		ASSERT_TRUE(Root.Wait());

		std::vector<int> Order;
		auto Enqueue = [&](int Value, ETaskPriority Priority, Tasks::ETaskThread Target) {
			FTaskLaunchOptions Options;
			Options.Target = Target;
			Options.Priority = Priority;
			Options.EstimatedPayloadBytes = 1;
			Options.Prerequisites = std::span(&Root, 1);
			Options.Attribution = Private::FTaskRuntimeAccess::GetAttribution(Root);
			return SubmitKernelTask("DeferredPriorityEntry", [&, Value]() { Order.push_back(Value); }, Options);
		};
		Tasks::FTask Low = Enqueue(1, ETaskPriority::Low, Tasks::ETaskThread::GameThread);
		Tasks::FTask HighFirst = Enqueue(2, ETaskPriority::High, Tasks::ETaskThread::GameThreadDeferred);
		Tasks::FTask Normal = Enqueue(3, ETaskPriority::Normal, Tasks::ETaskThread::GameThreadDeferred);
		Tasks::FTask HighSecond = Enqueue(4, ETaskPriority::High, Tasks::ETaskThread::GameThread);
		Enqueue(5, ETaskPriority::Low, Tasks::ETaskThread::GameThreadDeferred);

		FGameThreadDeferredPumpBudget TwoItems;
		TwoItems.MaxCallbacks = 2;
		TwoItems.MaxSeconds = 1.0;
		EXPECT_EQ(2u, PumpGameThreadDeferredWork(TwoItems).ExecutedCallbacks);
		EXPECT_EQ((std::vector<int>{2, 4}), Order);
		EXPECT_EQ(FTaskDiagnostics::EState::Queued, Normal.GetDiagnostics().State);
		EXPECT_EQ(FTaskDiagnostics::EState::Queued, Low.GetDiagnostics().State);

		FGameThreadDeferredPumpBudget Unlimited{.bUnlimited = true};
		EXPECT_EQ(3u, PumpGameThreadDeferredWork(Unlimited).ExecutedCallbacks);
		EXPECT_EQ((std::vector<int>{2, 4, 3, 1, 5}), Order);
		EXPECT_TRUE(HighFirst.IsCompleted());
		EXPECT_TRUE(HighSecond.IsCompleted());
	}

	TEST(FGameThreadDeferredTaskTests, MixedBacklogRetiresOnceAcrossBudgetAndShutdown)
	{
		EnsureGameThreadForTaskTest();
		ShutdownTaskScheduler();
		FEngineThreadPoolTestGuard Guard;
		constexpr uint32 Count = 512;
		constexpr uint32 Budget = 17;
		for (bool RequestCancellation : {false, true})
		{
			ASSERT_TRUE(InitializeTaskScheduler(1));
			ASSERT_TRUE(InitializeGameThreadDeferredExecutor());
			Tasks::FCancellationToken Cancellation;
			std::vector<Tasks::FTask> Handles;
			std::vector<uint32> Order, Expected;
			uint32 SkippedWork = 0;
			for (uint32 Index = 0; Index < Count; ++Index)
			{
				FTaskLaunchOptions Options;
				Options.Priority = static_cast<ETaskPriority>(Index % 3);
				Options.Target = Index % 2 ? Tasks::ETaskThread::GameThreadDeferred : Tasks::ETaskThread::GameThread;
				Handles.push_back(SubmitKernelTask("Backlog entry", [&, Index] {
					Order.push_back(Index);
					if (Index % 2 && Cancellation.IsCanceled()) ++SkippedWork;
				}, Options));
			}
			if (RequestCancellation) Cancellation.Cancel();
			for (uint32 Priority = 0; Priority < 3; ++Priority)
				for (uint32 Index = Priority; Index < Count; Index += 3) Expected.push_back(Index);

			const auto Before = GetGameThreadDeferredWorkQueueDiagnostics();
			EXPECT_EQ(Before.QueueDepth, Count);
			EXPECT_GT(Before.QueuedPayloadBytes, 0u);
			const auto Pump = PumpGameThreadDeferredWork({.MaxCallbacks = Budget, .MaxSeconds = 10.0});
			EXPECT_EQ(Pump.ExecutedCallbacks, Budget);
			EXPECT_EQ(Pump.TerminalEntriesSkipped, 0u);
			const auto After = GetGameThreadDeferredWorkQueueDiagnostics();
			EXPECT_EQ(After.QueueDepth, Count - Budget);
			EXPECT_EQ(After.QueuedPayloadBytes, Before.QueuedPayloadBytes / Count * (Count - Budget));
			EXPECT_EQ(After.PriorityDepths[0], Before.PriorityDepths[0] - Budget);
			EXPECT_EQ(After.PriorityDepths[1], Before.PriorityDepths[1]);
			EXPECT_EQ(After.PriorityDepths[2], Before.PriorityDepths[2]);

			ShutdownTaskSystem();
			EXPECT_EQ(Order, Expected);
			const auto Final = GetGameThreadDeferredWorkQueueDiagnostics();
			EXPECT_EQ(Final.QueueDepth, 0u);
			EXPECT_EQ(Final.QueuedPayloadBytes, 0u);
			EXPECT_EQ(Final.PumpedCallbackCount, Count);
			EXPECT_EQ(SkippedWork, RequestCancellation ? Count / 2 : 0u);
			for (const auto& Handle : Handles) EXPECT_TRUE(Handle.IsCompleted());
		}
	}

	TEST(FGameThreadDeferredTaskTests, CountAndByteThresholdsDoNotRejectWork)
	{
		EnsureGameThreadForTaskTest();
		ShutdownTaskScheduler();
		FEngineThreadPoolTestGuard Guard;
		ASSERT_TRUE(InitializeTaskScheduler(1));
		FGameThreadDeferredWorkQueueConfig Config;
		Config.QueuedEntriesWarningThreshold = 2;
		Config.QueuedBytesWarningThreshold = 10;
		Config.EntryBytesWarningThreshold = 8;
		ASSERT_TRUE(InitializeGameThreadDeferredExecutor(Config));
		Tasks::FTask Root = SubmitKernelTask("DeferredLimitRoot", []() {});
		ASSERT_TRUE(Root.Wait());

		auto Enqueue = [&](uint64 Bytes) {
			FTaskLaunchOptions Options;
			Options.Target = Tasks::ETaskThread::GameThread;
			Options.EstimatedPayloadBytes = Bytes;
			Options.Prerequisites = std::span(&Root, 1);
			Options.Attribution = Private::FTaskRuntimeAccess::GetAttribution(Root);
			return SubmitKernelTask("DeferredLimitEntry", []() {}, Options);
		};
		Tasks::FTask First = Enqueue(5);
		Tasks::FTask Second = Enqueue(5);
		Tasks::FTask CountRejected = Enqueue(1);
		Tasks::FTask EntryRejected = Enqueue(9);
		Tasks::FTask ZeroRejected = Enqueue(0);

		EXPECT_EQ(FTaskDiagnostics::EState::Queued, First.GetDiagnostics().State);
		EXPECT_EQ(FTaskDiagnostics::EState::Queued, Second.GetDiagnostics().State);
		EXPECT_EQ(FTaskDiagnostics::EState::Queued, CountRejected.GetDiagnostics().State);
		EXPECT_TRUE(EntryRejected.IsValid());
		EXPECT_TRUE(ZeroRejected.IsValid());

		Tasks::FTask Replacement = Enqueue(5);
		EXPECT_EQ(FTaskDiagnostics::EState::Queued, Replacement.GetDiagnostics().State);
		const auto Diagnostics = GetGameThreadDeferredWorkQueueDiagnostics();
		EXPECT_EQ(6u, Diagnostics.QueueDepth);
		EXPECT_GT(Diagnostics.QueuedPayloadBytes, 10u);
		EXPECT_EQ(0u, Diagnostics.RejectedCount);
		PumpGameThreadDeferredWork({.bUnlimited = true});
	}

	TEST(FGameThreadDeferredTaskTests, TimeBudgetStopsAfterAnOverBudgetCallback)
	{
		EnsureGameThreadForTaskTest();
		ShutdownTaskScheduler();
		FEngineThreadPoolTestGuard Guard;
		ASSERT_TRUE(InitializeTaskScheduler(1));
		ASSERT_TRUE(InitializeGameThreadDeferredExecutor());
		Tasks::FTask Root = SubmitKernelTask("DeferredTimeBudgetRoot", []() {});
		ASSERT_TRUE(Root.Wait());

		FTaskLaunchOptions Options;
		Options.Target = Tasks::ETaskThread::GameThread;
		Options.EstimatedPayloadBytes = 1;
		Options.Prerequisites = std::span(&Root, 1);
		Options.Attribution = Private::FTaskRuntimeAccess::GetAttribution(Root);
		Tasks::FTask Slow = SubmitKernelTask("DeferredSlowCallback", []() {
			std::this_thread::sleep_for(std::chrono::milliseconds(2));
		}, Options);
		Options.Prerequisites = std::span(&Root, 1);
		Options.Attribution = Private::FTaskRuntimeAccess::GetAttribution(Root);
		Tasks::FTask Later = SubmitKernelTask("DeferredLaterCallback", []() {}, Options);
		FGameThreadDeferredPumpBudget Budget;
		Budget.MaxCallbacks = 64;
		Budget.MaxSeconds = 0.0001;
		EXPECT_EQ(1u, PumpGameThreadDeferredWork(Budget).ExecutedCallbacks);
		EXPECT_TRUE(Slow.IsCompleted());
		EXPECT_EQ(FTaskDiagnostics::EState::Queued, Later.GetDiagnostics().State);
		EXPECT_GE(GetGameThreadDeferredWorkQueueDiagnostics().LongCallbackCount, 1u);
		PumpGameThreadDeferredWork({.bUnlimited = true});
	}

	TEST(FGameThreadDeferredTaskTests, ReentrantPumpAndNestedCompletionRemainObservable)
	{
		EnsureGameThreadForTaskTest();
		ShutdownTaskScheduler();
		FEngineThreadPoolTestGuard Guard;
		ASSERT_TRUE(InitializeTaskScheduler(1));
		ASSERT_TRUE(InitializeGameThreadDeferredExecutor());
		Tasks::FTask Root = SubmitKernelTask("DeferredFailureRoot", []() {});
		ASSERT_TRUE(Root.Wait());

		FTaskLaunchOptions Options;
		Options.Target = Tasks::ETaskThread::GameThread;
		Options.EstimatedPayloadBytes = 1;
		Options.Prerequisites = std::span(&Root, 1);
		Options.Attribution = RegisterTaskAttribution("CoreTests", "DeferredCallbackFailure");
		Tasks::FTaskEvent Child("DeferredFailureNestedGate");
		Tasks::FTask Failed = SubmitKernelTask("DeferredFailure", [&Child]() {
			Tasks::AddNested(Child);
			EXPECT_EQ(0u, PumpGameThreadDeferredWork().ExecutedCallbacks);
			ShutdownTaskSystem();
			EXPECT_TRUE(IsTaskSchedulerRunning());
		}, Options);
		EXPECT_EQ(1u, PumpGameThreadDeferredWork().ExecutedCallbacks);
		EXPECT_FALSE(Failed.IsCompleted());
		Child.Trigger();
		EXPECT_TRUE(Failed.Wait());
		const auto Diagnostics = GetGameThreadDeferredWorkQueueDiagnostics();
		EXPECT_EQ(1u, Diagnostics.ReentrantPumpCount);
		const auto Categories = GetTaskSchedulerDiagnostics().OwnerCategoryDiagnostics;
		const auto Category = std::ranges::find(Categories, "DeferredCallbackFailure", &FTaskOwnerCategoryDiagnostics::Category);
		ASSERT_NE(Category, Categories.end());
	}

	TEST(FGameThreadDeferredTaskTests, CrossExecutorDrainLeavesEveryHandleTerminal)
	{
		EnsureGameThreadForTaskTest();
		ShutdownTaskScheduler();
		FEngineThreadPoolTestGuard Guard;
		ASSERT_TRUE(InitializeTaskScheduler(1));
		ASSERT_TRUE(InitializeGameThreadDeferredExecutor());
		const uint64 DrainAdapterGeneration = GetGameThreadDeferredWorkQueueDiagnostics().AdapterGeneration;

		FThreadEvent DrainRootStarted;
		FThreadEvent ReleaseDrainRoot;
		Tasks::FTask DrainRoot = SubmitKernelTask("CrossDrainRoot", [&]() {
			DrainRootStarted.Trigger();
			ReleaseDrainRoot.Wait();
		});
		FTaskLaunchOptions Options;
		Options.Target = Tasks::ETaskThread::GameThread;
		Options.EstimatedPayloadBytes = 1;
		std::atomic<bool> bDrainRan = false;
		Options.Prerequisites = std::span(&DrainRoot, 1);
		Options.Attribution = Private::FTaskRuntimeAccess::GetAttribution(DrainRoot);
		Tasks::FTask DrainTail = SubmitKernelTask("CrossDrainTail", [&]() {
			bDrainRan = true;
			EXPECT_DEATH({ (void)SubmitKernelTask("RejectedShutdownRoot", []() {}); }, "");
		}, Options);
		ASSERT_TRUE(DrainRootStarted.WaitFor(1.0));
		std::thread Releaser([&]() { ReleaseDrainRoot.Trigger(); });
		ShutdownTaskSystem();
		Releaser.join();
		EXPECT_TRUE(DrainRoot.IsCompleted());
		EXPECT_TRUE(DrainTail.IsCompleted());
		EXPECT_TRUE(bDrainRan.load());
		EXPECT_FALSE(GetGameThreadDeferredWorkQueueDiagnostics().bInstalled);

		ASSERT_TRUE(InitializeTaskScheduler(1));
		ASSERT_TRUE(InitializeGameThreadDeferredExecutor());
		EXPECT_GT(GetGameThreadDeferredWorkQueueDiagnostics().AdapterGeneration, DrainAdapterGeneration);
		Tasks::FTask CancelRoot = SubmitKernelTask("CrossCancelRoot", []() {});
		ASSERT_TRUE(CancelRoot.Wait());
		Options.Prerequisites = std::span(&CancelRoot, 1);
		Options.Attribution = Private::FTaskRuntimeAccess::GetAttribution(CancelRoot);
		Tasks::FTask CancelTail = SubmitKernelTask("CrossCancelTail", []() {}, Options);
		ASSERT_EQ(FTaskDiagnostics::EState::Queued, CancelTail.GetDiagnostics().State);

		ShutdownTaskSystem();
		EXPECT_TRUE(CancelTail.IsCompleted());
	}

	TEST(FGameThreadDeferredTaskTests, DeferredCallbacksPreserveAccounting)
	{
		EnsureGameThreadForTaskTest();
		ShutdownTaskScheduler();
		FEngineThreadPoolTestGuard Guard;
		ASSERT_TRUE(InitializeTaskScheduler(1));
		FGameThreadDeferredWorkQueueConfig Config;
		Config.QueuedEntriesWarningThreshold = 256;
		Config.QueuedBytesWarningThreshold = 256 * 64;
		ASSERT_TRUE(InitializeGameThreadDeferredExecutor(Config));
		Tasks::FTask Root = SubmitKernelTask("DeferredAccountingRoot", []() {});
		ASSERT_TRUE(Root.Wait());

		constexpr uint32 CallbackCount = 16;
		constexpr uint64 DeclaredCaptureBytes = 64;
		std::atomic<uint32> ExecutedCount = 0;
		std::vector<Tasks::FTask> Handles;
		Handles.reserve(CallbackCount);
		for (uint32 Index = 0; Index < CallbackCount; ++Index)
		{
			FTaskLaunchOptions Options;
			Options.Target = Tasks::ETaskThread::GameThread;
			Options.EstimatedPayloadBytes = DeclaredCaptureBytes;
			Options.Prerequisites = std::span(&Root, 1);
			Options.Attribution = Private::FTaskRuntimeAccess::GetAttribution(Root);
			Handles.emplace_back(SubmitKernelTask("DeferredAccountingCallback", [&]() {
				ExecutedCount.fetch_add(1, std::memory_order::acq_rel);
			}, Options));
		}

		const FGameThreadDeferredWorkQueueDiagnostics BeforePump = GetGameThreadDeferredWorkQueueDiagnostics();
		ASSERT_EQ(CallbackCount, BeforePump.QueueDepth);
		ASSERT_GT(BeforePump.QueuedPayloadBytes, CallbackCount * DeclaredCaptureBytes);
		const FGameThreadDeferredPumpResult Pump = PumpGameThreadDeferredWork({.bUnlimited = true});
		ASSERT_EQ(CallbackCount, Pump.ExecutedCallbacks);
		EXPECT_EQ(CallbackCount, ExecutedCount.load(std::memory_order::acquire));

		uint32 SucceededCount = 0;
		for (const Tasks::FTask& Handle : Handles)
		{
			const FTaskDiagnostics Diagnostics = Handle.GetDiagnostics();
			SucceededCount += Diagnostics.State == FTaskDiagnostics::EState::Completed;
		}
		EXPECT_EQ(CallbackCount, SucceededCount);
	}

	TEST(FTaskTests, InvalidHandlesAreNoOp)
	{
		Tasks::FTask InvalidHandle;

		EXPECT_FALSE(InvalidHandle.IsValid());
		EXPECT_TRUE(InvalidHandle.IsCompleted());
		EXPECT_STREQ("", InvalidHandle.GetDebugName());

		EXPECT_TRUE(InvalidHandle.Wait());
		EXPECT_TRUE(Tasks::Wait(std::span(&InvalidHandle, 1)));
	}

	TEST(FTaskTests, LaunchTaskFailsConstructionWhenSchedulerIsStopped)
	{
		ShutdownTaskScheduler();
		FEngineThreadPoolTestGuard Guard;

		EXPECT_DEATH({ (void)SubmitKernelTask("RejectedTask", []() {}); }, "");
	}
	TEST(FTaskDiagnosticsTests, ClosingPublishesResultDiagnosticsAndDependentsTogether)
	{
		ShutdownTaskScheduler();
		FEngineThreadPoolTestGuard Guard;
		ASSERT_TRUE(InitializeTaskScheduler(2));

		FThreadEvent TaskStarted;
		FThreadEvent AllowTaskReturn;
		FThreadEvent CloseStarted;
		FThreadEvent ReleasePublication;
		std::atomic<uint64> HookTaskId = 0;
		std::atomic<bool> bDependentRan = false;
		FTaskTerminalPublicationTestHookGuard HookGuard([&](uint64 TaskId) {
			Private::SetTaskTerminalPublicationTestHook({});
			HookTaskId.store(TaskId, std::memory_order::release);
			CloseStarted.Trigger();
			ReleasePublication.Wait();
		});

		auto Producer = Tasks::LaunchTask("PublicationBarrierProducer", [&]() {
			TaskStarted.Trigger();
			AllowTaskReturn.Wait();
			return 42;
		});
		ASSERT_TRUE(TaskStarted.WaitFor(1.0));
		AllowTaskReturn.Trigger();
		EXPECT_TRUE(CloseStarted.WaitFor(1.0));
		EXPECT_EQ(Producer.GetTaskId(), HookTaskId.load(std::memory_order::acquire));
		Tasks::FTask Dependent = Durin::Tasks::FTask(Tasks::LaunchTask("PublicationBarrierDependent", [&, Producer]() {
			EXPECT_TRUE(Producer.IsCompleted());
			const auto& Value = Producer.GetResult();
			EXPECT_EQ(42, Value);
			bDependentRan.store(true, std::memory_order::release);
		}, Producer));

		const FTaskDiagnostics DuringPublication = Producer.GetDiagnostics();
		EXPECT_EQ(FTaskDiagnostics::EState::Running, Producer.GetDiagnostics().State);
		EXPECT_EQ(FTaskDiagnostics::EState::Running, DuringPublication.State);
		EXPECT_EQ(0u, DuringPublication.FinishTimeNanoseconds);
		EXPECT_FALSE(Producer.IsCompleted());
		EXPECT_EQ(FTaskDiagnostics::EState::Waiting, Dependent.GetDiagnostics().State);
		EXPECT_FALSE(bDependentRan.load(std::memory_order::acquire));

		const FTaskSchedulerDiagnostics SchedulerDuringPublication = GetTaskSchedulerDiagnostics();
		EXPECT_EQ(2u, SchedulerDuringPublication.NonterminalTaskCount);
		EXPECT_EQ(0u, SchedulerDuringPublication.RetainedTerminalHandleCount);
		EXPECT_EQ(0u, SchedulerDuringPublication.RetainedTerminalResultCount);

		ReleasePublication.Trigger();
		ASSERT_TRUE(Dependent.Wait());
		EXPECT_EQ(42, Producer.GetResult());
		EXPECT_TRUE(bDependentRan.load(std::memory_order::acquire));
		const FTaskDiagnostics Published = Producer.GetDiagnostics();
		EXPECT_EQ(FTaskDiagnostics::EState::Completed, Published.State);
		EXPECT_GT(Published.FinishTimeNanoseconds, 0u);
		EXPECT_TRUE(Published.bHasResultStorage);

		const uint64 ExpectedCompletedCount = SchedulerDuringPublication.CompletedTaskCount + 2;
		while (GetTaskSchedulerDiagnostics().CompletedTaskCount < ExpectedCompletedCount)
		{
			std::this_thread::yield();
		}
		FTaskSchedulerDiagnostics Retained = GetTaskSchedulerDiagnostics();
		EXPECT_EQ(0u, Retained.NonterminalTaskCount);
		EXPECT_EQ(2u, Retained.RetainedTerminalHandleCount);
		EXPECT_EQ(1u, Retained.RetainedTerminalResultCount);

		Producer = {};
		Dependent = {};
		const auto RetentionDeadline =
			std::chrono::steady_clock::now() + std::chrono::seconds(1);
		do
		{
			Retained = GetTaskSchedulerDiagnostics();
			if (Retained.RetainedTerminalHandleCount == 0
				&& Retained.RetainedTerminalResultCount == 0)
			{
				break;
			}
			std::this_thread::yield();
		}
		while (std::chrono::steady_clock::now() < RetentionDeadline);
		EXPECT_EQ(0u, Retained.RetainedTerminalHandleCount);
		EXPECT_EQ(0u, Retained.RetainedTerminalResultCount);
	}

	TEST(FTaskDiagnosticsTests, NodeOwnsResultStorageBeforeExecutionAndAfterCompletion)
	{
		ShutdownTaskScheduler();
		FEngineThreadPoolTestGuard Guard;
		ASSERT_TRUE(InitializeTaskScheduler(1));
		Tasks::FTaskEvent Gate("ResultOwnershipGate");
		EXPECT_EQ(Gate.GetDiagnostics().EstimatedStorageBytes, 0u);
		struct alignas(256) FValue { int Value; };
		auto Typed = Tasks::LaunchTask("OwnedResult", [] { return FValue{42}; }, Gate);
		Tasks::FTask Task = Typed;
		EXPECT_TRUE(Task.GetDiagnostics().bHasResultStorage);
		Gate.Trigger();
		auto* Value = std::addressof(Typed.GetResult());
		EXPECT_EQ(0u, reinterpret_cast<uintptr_t>(Value) % alignof(FValue));
		Typed = {};
		EXPECT_EQ(42, Value->Value);
		EXPECT_TRUE(Task.GetDiagnostics().bHasResultStorage);
		EXPECT_EQ(1u, GetTaskSchedulerDiagnostics().RetainedTerminalResultCount);
		ShutdownTaskScheduler();
		Task = {};
		EXPECT_EQ(0u, GetTaskSchedulerDiagnostics().RetainedTerminalResultCount);
	}

	TEST(FTaskDiagnosticsTests, LifetimeCountersRemainIsolatedAcrossStoppedAndRestartedSchedulers)
	{
		ShutdownTaskScheduler();
		FEngineThreadPoolTestGuard Guard;
		ASSERT_TRUE(InitializeTaskScheduler(1));

		Tasks::FTaskEvent Independent("Independent event");
		Independent.Trigger();
		EXPECT_EQ(0u, GetTaskSchedulerDiagnostics().RetainedTerminalHandleCount);
		auto PreviousLifetime = Tasks::LaunchTask("PreviousLifetime", []() { return 7; });
		auto ReleasedWhileStopped = Tasks::LaunchTask("ReleasedWhileStopped", []() { return 8; });
		ASSERT_TRUE(PreviousLifetime.Wait());
		ASSERT_TRUE(ReleasedWhileStopped.Wait());
		while (GetTaskSchedulerDiagnostics().CompletedTaskCount < 2)
		{
			std::this_thread::yield();
		}
		ShutdownTaskScheduler();
		EXPECT_EQ(2u, GetTaskSchedulerDiagnostics().RetainedTerminalHandleCount);
		EXPECT_EQ(2u, GetTaskSchedulerDiagnostics().RetainedTerminalResultCount);
		ReleasedWhileStopped = {};
		EXPECT_EQ(1u, GetTaskSchedulerDiagnostics().RetainedTerminalHandleCount);
		EXPECT_EQ(1u, GetTaskSchedulerDiagnostics().RetainedTerminalResultCount);

		ASSERT_TRUE(InitializeTaskScheduler(1));
		EXPECT_EQ(0u, GetTaskSchedulerDiagnostics().RetainedTerminalHandleCount);
		EXPECT_EQ(0u, GetTaskSchedulerDiagnostics().RetainedTerminalResultCount);
		PreviousLifetime = {};
		EXPECT_EQ(0u, GetTaskSchedulerDiagnostics().RetainedTerminalHandleCount);
		EXPECT_EQ(0u, GetTaskSchedulerDiagnostics().RetainedTerminalResultCount);
	}

}
