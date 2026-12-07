#include "Threading/Private/TaskQueueLaunch.h"
#include "Threading/ParkingLot.h"
#include "TaskKernelTestSupport.h"
#include <gtest/gtest.h>

#include <barrier>
#if defined(_MSC_VER) && defined(_DEBUG)
#include <crtdbg.h>
#endif

#include "CoreGlobals.h"
#include "HAL/PlatformLTS.h"
#include "Profiling/Profiling.h"
#include "Threading/QueuedThreadPool.h"
#include "Threading/Private/EventCount.h"
#include "Threading/Private/QueuedWorkNode.h"
#include "Threading/Private/NamedTaskThread.h"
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
			Parent = Tasks::Launch("Parent", [&] {
				auto Child = Tasks::Launch("Dependent", [] {}, Parent);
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
			Tasks::Launch("StandardFailure", [] { throw std::runtime_error("callback failed"); }).Wait();
		}, "");
		EXPECT_DEATH({
			InitializeTaskScheduler(1);
			Tasks::Launch("UnknownFailure", [] { throw 7; }).Wait();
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
		Tasks::FTask Left = SubmitKernelTask("DependencyLeft", [&]() {
			if ((ExecutionMask.load(std::memory_order::acquire) & 1u) == 0)
			{
				bOrderValid.store(false, std::memory_order::release);
			}
			ExecutionMask.fetch_or(2u, std::memory_order::acq_rel); }, {}, RootPrerequisite);
		Tasks::FTask Right = SubmitKernelTask("DependencyRight", [&]() {
			if ((ExecutionMask.load(std::memory_order::acquire) & 1u) == 0)
			{
				bOrderValid.store(false, std::memory_order::release);
			}
			ExecutionMask.fetch_or(4u, std::memory_order::acq_rel); }, {}, RootPrerequisite);

		std::array<Tasks::FTask, 2> JoinPrerequisites{Left, Right};
		Tasks::FTask Join = SubmitKernelTask("DependencyJoin", [&]() {
			if ((ExecutionMask.load(std::memory_order::acquire) & 7u) != 7u)
			{
				bOrderValid.store(false, std::memory_order::release);
			}
			ExecutionMask.fetch_or(8u, std::memory_order::acq_rel); }, {}, JoinPrerequisites);

		std::array<Tasks::FTask, 1> JoinPrerequisite{Join};
		Tasks::FTask Tail = SubmitKernelTask("DependencyTail", [&]() {
			if ((ExecutionMask.load(std::memory_order::acquire) & 15u) != 15u)
			{
				bOrderValid.store(false, std::memory_order::release);
			}
			ExecutionMask.fetch_or(16u, std::memory_order::acq_rel); }, {}, JoinPrerequisite);

		EXPECT_FALSE(Left.IsCompleted());
		EXPECT_FALSE(Right.IsCompleted());
		EXPECT_FALSE(Join.IsCompleted());
		EXPECT_FALSE(Tail.IsCompleted());
		ReleaseRoot.Trigger();

		EXPECT_TRUE(Tail.Wait());
		EXPECT_TRUE(bOrderValid.load(std::memory_order::acquire));
		EXPECT_EQ(31u, ExecutionMask.load(std::memory_order::acquire));
	}

	TEST(FTaskTests, RepeatedPrerequisiteRegistrationRacingCloseReleasesExactlyOnce)
	{
		ShutdownTaskScheduler();
		FEngineThreadPoolTestGuard Guard;
		ASSERT_TRUE(InitializeTaskScheduler(2));

		Tasks::FTaskEvent AlreadyClosed("ClosedBeforeRegistration");
		AlreadyClosed.Trigger();
		constexpr uint32 IterationCount = 64;
		for (uint32 Iteration = 0; Iteration < IterationCount; ++Iteration)
		{
			Tasks::FTaskEvent LastGate("Last prerequisite");
			std::barrier RaceBarrier(3);
			std::atomic<uint32> DependentExecutionCount = 0;
			auto Prerequisite = Tasks::Launch("RegistrationRacePrerequisite", [&]() {
				RaceBarrier.arrive_and_wait();
				return 42;
			});
			Tasks::FTask Dependent;
			std::thread Submitter([&]() {
				std::vector<Tasks::FTask> Prerequisites;
				for (int Index = 0; Index < 128; ++Index)
				{
					Prerequisites.emplace_back();
					Prerequisites.push_back(AlreadyClosed);
					Prerequisites.push_back(Prerequisite);
				}
				Prerequisites.push_back(LastGate);
				Prerequisites.push_back(LastGate);
				Prerequisites.emplace_back();
				RaceBarrier.arrive_and_wait();
				Dependent = SubmitKernelTask("RegistrationRaceDependent", [&]() {
					EXPECT_EQ(Prerequisite.GetResult(), 42);
					DependentExecutionCount.fetch_add(1, std::memory_order::acq_rel);
				}, {}, Prerequisites);
			});
			RaceBarrier.arrive_and_wait();
			Submitter.join();

			ASSERT_TRUE(Dependent.IsValid());
			ASSERT_TRUE(Prerequisite.Wait(2));
			EXPECT_FALSE(Dependent.IsCompleted());
			EXPECT_EQ(0u, DependentExecutionCount.load());
			LastGate.Trigger();
			EXPECT_TRUE(Dependent.Wait(2));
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
		std::atomic<uint32> ExecutionCount = 0;
		Tasks::FTask Dependent = SubmitKernelTask("SimultaneousFanIn", [&]() { ExecutionCount.fetch_add(1, std::memory_order::acq_rel); }, {}, Prerequisites);
		ASSERT_TRUE(Dependent.IsValid());
		EXPECT_FALSE(Dependent.IsCompleted());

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
		auto EmptyDependency = SubmitKernelTask("EmptyPrerequisiteTask", []() {}, {}, InvalidPrerequisites);
		ASSERT_TRUE(EmptyDependency.Wait());

		Tasks::FTaskEvent AcrossRestart("Across scheduler lifetimes");
		Tasks::FTask EarlierLifetimeTask = SubmitKernelTask("EarlierLifetimeTask", []() {});
		ASSERT_TRUE(EarlierLifetimeTask.Wait());
		ShutdownTaskScheduler();
		ASSERT_TRUE(InitializeTaskScheduler(1));

		Tasks::FTaskEvent Closed("Already satisfied");
		Closed.Trigger();
		const auto ValidInputs = Tasks::Prerequisites(InvalidPrerequisite, Closed, AcrossRestart, AcrossRestart);
		auto Valid = Tasks::Launch("Event from earlier lifetime", [] {}, ValidInputs);
		EXPECT_FALSE(Valid.IsCompleted());

		const auto Mixed = Tasks::Prerequisites(InvalidPrerequisite, AcrossRestart, Closed, EarlierLifetimeTask);
		EXPECT_DEATH(Tasks::Launch("ForeignPrerequisiteTask", [] {}, Mixed),
			"Prerequisite task .+ belongs to another scheduler");
		AcrossRestart.Trigger();
		EXPECT_TRUE(Valid.Wait(2));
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

	TEST(FTaskTests, EventCountRechecksItsGenerationAfterAnAddressWake)
	{
		Private::FEventCount Event;
		const uint64 Token = Event.PrepareWait();
		bool Changed = true;
		std::thread Waiter([&] { Changed = Event.WaitFor(Token, 0.1); });
		const auto Deadline = std::chrono::steady_clock::now() + std::chrono::seconds(1);
		bool Woken = false;
		while (!(Woken = ParkingLot::WakeOne(&Event).bDidWake) && std::chrono::steady_clock::now() < Deadline)
			std::this_thread::yield();
		Waiter.join();
		EXPECT_TRUE(Woken);
		EXPECT_FALSE(Changed);
		Event.Notify();
		EXPECT_TRUE(Event.WaitFor(Token, 0));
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

	TEST(FTaskTests, GameAdmissionRequiresAnInstalledNamedOwner)
	{
		EnsureGameThreadForTaskTest();
		FEngineThreadPoolTestGuard Guard;
		ASSERT_TRUE(InitializeTaskScheduler(1));
		EXPECT_DEATH(Tasks::Launch("No Game owner", [] {}, Tasks::ETaskPriority::GameThreadNormal),
			"requires an initialized game-thread executor");
	}

	TEST(FTaskTests, ExplicitRetractionDiagnosesSelfWait)
	{
		FEngineThreadPoolTestGuard Guard;
		ASSERT_TRUE(InitializeTaskScheduler(1));
		EXPECT_DEATH({
			Tasks::FTaskEvent Gate("Publish retraction target");
			Tasks::FTask Self;
			Self = Tasks::Launch("Retract current task", [&] { Self.TryRetractAndExecute(); }, Gate);
			Gate.Trigger();
			Self.Wait();
		}, "A task cannot wait for itself");
	}

	TEST(FTaskTests, TimedWaitDiagnosesSelfWait)
	{
		ShutdownTaskScheduler();
		FEngineThreadPoolTestGuard Guard;
		ASSERT_TRUE(InitializeTaskScheduler(1));
		EXPECT_DEATH({
			Tasks::FTaskEvent Gate("Publish self handle");
			Tasks::FTask Self;
			Self = Tasks::Launch("Self wait", [&] { Self.Wait(2); }, Gate);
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
				Outer = Tasks::Private::LaunchOnQueue("Outer", [&] {
					Started.Trigger();
					Bound.Wait();
					auto Inner = Tasks::Private::LaunchOnQueue("Inner", [&] {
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
			auto Run() -> uint32 override
			{
				auto Queue = Private::FNamedTaskThread::Open(Tasks::ETaskThread::RenderThread);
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
					auto Local = Tasks::Private::LaunchOnQueue("Release producer inside queue wait", [&] { InsideWait.Trigger(); },
						Tasks::ETaskThread::RenderThread_Local);
					const uint64 QueuedToken = Queue->PrepareWait();
					EXPECT_TRUE(Private::FTaskRuntimeAccess::WaitWithNamedThreadSupport(Done, 2.0, Tasks::ETaskThread::RenderThread_Local));
					Producer.join();
					EXPECT_TRUE(Local.IsCompleted());
					EXPECT_TRUE(Local.Wait(2.0));
					EXPECT_EQ(Queue->PrepareWait(), QueuedToken);
				}
				Queue->CloseAdmission();
				Queue->DetachFromCurrentThread();
				Queue->Unpublish();
				return 0;
			}
		} Runnable;
		std::unique_ptr<FRunnableThread> Thread(FRunnableThread::Create(&Runnable, "ScopedRenderWait",
			0, EThreadPriority::Normal, EThreadRole::RenderingThread));
		ASSERT_NE(Thread, nullptr);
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
			auto Task = Tasks::Launch("IndependentRenderPreparation", [&, Fail] {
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
		auto Prerequisite = Tasks::Launch("IndependentGraphPrerequisite", [Record] { Record(); return 10; });
		auto Root = Tasks::Launch("IndependentGraphRoot", [&, Record, Prerequisite] {
			Record();
			auto Child = Tasks::Launch("InheritedCPUChild", [Record] {
				Record();
				auto Grandchild = Tasks::Launch("InheritedCPUGrandchild", Record);
				Tasks::AddNested(Grandchild);
				return 32;
			});
			auto Nested = Tasks::Launch("InheritedCPUNested", Record);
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
		auto Ordinary = Tasks::Launch("CompletedOrdinaryCPUInput", [] { return 17; });
		constexpr const char* IoName = DURIN_SOURCE_LOCATION;
		auto Io = Tasks::LaunchBlockingIO(IoName, [] { return 25; });
		EXPECT_STREQ(Io.GetDebugName(), IoName);
		ASSERT_TRUE(Ordinary.Wait());
		ASSERT_TRUE(Io.Wait());
		auto Task = Tasks::Launch("IndependentCompletedInputs", [=] {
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

		ASSERT_TRUE(InitializeGameThreadTaskExecutor());
		auto Deferred = Tasks::Launch("Deferred prerequisite", [] {}, Tasks::ETaskPriority::GameThreadNormal);
		auto QueuedTask = Tasks::Launch("RenderingWaitTarget", [] {}, Deferred);

		FThreadEvent WaitReturned;
		FWaitTaskRunnable Runnable(QueuedTask, WaitReturned);
		std::unique_ptr<FRunnableThread> RenderingThread(FRunnableThread::Create(&Runnable, "TaskWaitRenderingThread", 0, EThreadPriority::Normal, EThreadRole::RenderingThread));
		ASSERT_NE(RenderingThread, nullptr);
		ProcessThreadUntilIdle();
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
		const auto Restarted = GetTaskSchedulerDiagnostics();
		EXPECT_TRUE(Restarted.bRunning);
		EXPECT_EQ(0u, Restarted.CompletedTaskCount);
		EXPECT_EQ(0u, Restarted.PeakTrackedTaskCount);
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
		auto Parent = Tasks::Launch("Worker loop", [&] {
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

	TEST(FParallelForTests, WorkerJoinCanClaimNestedGameWork)
	{
		EnsureGameThreadForTaskTest();
		ShutdownTaskScheduler();
		FEngineThreadPoolTestGuard Guard;
		ASSERT_TRUE(InitializeTaskScheduler(1));
		ASSERT_TRUE(InitializeGameThreadTaskExecutor());
		FThreadEvent Occupied, Release;
		auto Blocker = Tasks::Launch("Force caller to claim the worker chunk", [&] { Occupied.Trigger(); Release.Wait(); });
		Occupied.Wait();
		bool Ran = false;
		Tasks::ParallelFor("Two chunks", 2, 1, [&](uint64 Index) {
			if (Index == 1)
				Tasks::AddNested(Tasks::Launch("Nested Game", [&] { Ran = IsInGameThread(); }, Tasks::ETaskPriority::GameThreadNormal));
		});
		Release.Trigger();
		Blocker.Wait();
		EXPECT_TRUE(Ran);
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

	TEST(FTaskDiagnosticsTests, ReportsLiveCountersAndClearsLifetimeDiagnosticsOnShutdown)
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
		const auto Attribution = RegisterTaskAttribution("CoreTests", "DiagnosticQueued");
		Tasks::FTask Queued = Tasks::Launch("DiagnosticQueued", [] {}, Attribution);

		FTaskSchedulerDiagnostics ActiveDiagnostics = GetTaskSchedulerDiagnostics();
		EXPECT_TRUE(ActiveDiagnostics.bRunning);
		EXPECT_EQ(1u, ActiveDiagnostics.WorkerCount);
		EXPECT_EQ(1u, ActiveDiagnostics.ActiveWorkerCount);
		EXPECT_GE(ActiveDiagnostics.QueueDepth, 1u);
		EXPECT_EQ(2u, ActiveDiagnostics.CurrentTrackedTaskCount);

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
		EXPECT_EQ(ETaskDiagnosticState::Running, LongWaitDiagnostics.LastLongWaitTargetState);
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
		EXPECT_TRUE(Child.IsCompleted());

		Tasks::FTask Prerequisite = SubmitKernelTask("DiagnosticPrerequisite", []() {});
		ASSERT_TRUE(Prerequisite.Wait());
		std::array<Tasks::FTask, 1> Prerequisites{Prerequisite};
		Tasks::FTask Dependent = SubmitKernelTask("DiagnosticDependent", []() {}, {}, Prerequisites);
		ASSERT_TRUE(Dependent.Wait());

		ShutdownTaskScheduler();
		const FTaskSchedulerDiagnostics ShutdownDiagnostics = GetTaskSchedulerDiagnostics();
		EXPECT_FALSE(ShutdownDiagnostics.bRunning);
		EXPECT_EQ(0u, ShutdownDiagnostics.CurrentTrackedTaskCount);
		EXPECT_EQ(0u, ShutdownDiagnostics.ActiveWorkerCount);
		EXPECT_EQ(0u, ShutdownDiagnostics.PeakTrackedTaskCount);
		EXPECT_EQ(0u, ShutdownDiagnostics.CompletedTaskCount);
		EXPECT_EQ(0u, ShutdownDiagnostics.LongWaitCount);
		EXPECT_TRUE(ShutdownDiagnostics.LastLongWaitTargetName.empty());
		const auto& Categories = ShutdownDiagnostics.OwnerCategoryDiagnostics;
		const auto Category = std::ranges::find(Categories, "DiagnosticQueued", &FTaskOwnerCategoryDiagnostics::Category);
		ASSERT_NE(Categories.end(), Category);
		EXPECT_EQ(0u, Category->AcceptedCount);
	}


	TEST(FTaskDiagnosticsTests, PublishedTaskRemainsTrackedWhileClosingItsSubsequent)
	{
		FEngineThreadPoolTestGuard Guard;
		ASSERT_TRUE(InitializeTaskScheduler(1));
		Tasks::FTaskEvent Start("Start tracked task"), Subsequent("Observe published prerequisite");
		auto Task = Tasks::Launch("Tracked through close", [] {}, Start);
		Subsequent.AddPrerequisites(Task);
		Subsequent.Trigger();
		bool Observed = false;
		FTaskTerminalPublicationTestHookGuard Hook([&](uint64 TaskId) {
			if (TaskId == Subsequent.GetTaskId())
			{
				EXPECT_TRUE(Task.IsCompleted());
				EXPECT_EQ(GetTaskSchedulerDiagnostics().CurrentTrackedTaskCount, 1u);
				Observed = true;
			}
		});
		Start.Trigger();
		ShutdownTaskScheduler();
		EXPECT_TRUE(Observed);
		EXPECT_TRUE(Subsequent.IsCompleted());
		EXPECT_EQ(GetTaskSchedulerDiagnostics().CurrentTrackedTaskCount, 0u);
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


#if defined(_MSC_VER) && defined(_DEBUG)
	TEST(FTaskCapacityTests, FailedActiveTaskInsertionDoesNotRaiseAdmissionCounters)
	{
		FEngineThreadPoolTestGuard Guard;
		ASSERT_TRUE(InitializeTaskScheduler(1));
		Tasks::FTaskEvent Gate("Keep an existing registration alive");
		auto Existing = Tasks::Launch("Already registered", [] {}, Gate);
		const auto Before = GetTaskSchedulerDiagnostics();

		// Preconstruct the node and use an inline-sized name so the first allocation
		// on the submitting thread is the registry insertion.
		std::atomic<bool> Ran = false;
		auto Body = [&] { Ran = true; };
		using FNode = Tasks::Detail::TExecutableTaskBase<decltype(Body), void>;
		auto Node = MakeRefCount<FNode>(Body);
		const FTaskLaunchOptions Options{.Target = Tasks::ETaskThread::BlockingIO};
		const std::span<const Tasks::FTask> Inputs;
		static thread_local bool FailAllocation;
		static const auto PreviousHook = _CrtGetAllocHook();
		bool AllocationFailed = false;
		{
			struct FRestoreHook
			{
				_CRT_ALLOC_HOOK Previous;
				~FRestoreHook() { _CrtSetAllocHook(Previous); }
			} Restore{_CrtSetAllocHook([](int Type, void* Data, size_t Size, int Block, long Request,
				const unsigned char* File, int Line) -> int {
				if (Type == _HOOK_ALLOC && std::exchange(FailAllocation, false)) return 0;
				return PreviousHook ? PreviousHook(Type, Data, Size, Block, Request, File, Line) : 1;
			})};
			FailAllocation = true;
			try { Node->Launch("IO", Options, Inputs); }
			catch (const std::bad_alloc&) { AllocationFailed = true; }
			FailAllocation = false;
		}

		const auto After = GetTaskSchedulerDiagnostics();
		EXPECT_TRUE(AllocationFailed);
		EXPECT_EQ(After.CurrentTrackedTaskCount, Before.CurrentTrackedTaskCount);
		EXPECT_EQ(After.PeakTrackedTaskCount, Before.PeakTrackedTaskCount);
		EXPECT_EQ(After.BlockingIOTrackedTasks, Before.BlockingIOTrackedTasks);
		auto Next = Tasks::LaunchBlockingIO("Next admitted task", [] {}, Gate);
		const auto Admitted = GetTaskSchedulerDiagnostics();
		EXPECT_EQ(Admitted.CurrentTrackedTaskCount, 2u);
		EXPECT_EQ(Admitted.PeakTrackedTaskCount, 2u);
		EXPECT_EQ(Admitted.BlockingIOTrackedTasks, 1u);
		Gate.Trigger();
		EXPECT_TRUE(Existing.Wait(2));
		EXPECT_TRUE(Next.Wait(2));
		EXPECT_FALSE(Ran.load());
	}
#endif

	TEST(FTaskCapacityTests, BlockingIOTrackedNodesIncludeParentsWaitingForNestedCompletion)
	{
		FEngineThreadPoolTestGuard Guard;
		ASSERT_TRUE(InitializeTaskScheduler({.NumWorkerThreads = 1, .NumBlockingIOThreads = 1}));
		constexpr auto IO = Tasks::ETaskThread::BlockingIO;
		auto ExpectTracked = [](uint32 Expected) {
			const auto Snapshot = GetTaskSchedulerDiagnostics();
			EXPECT_EQ(Snapshot.BlockingIOTrackedTasks, Expected);
			EXPECT_EQ(Snapshot.ExecutorStorage[static_cast<size_t>(IO)].CurrentNodes, Expected);
		};
		Tasks::FTaskEvent Start("Start I/O"), BodyEnding("I/O body ending"), Nested("Hold I/O parent open");
		auto Worker = Tasks::Launch("Non-I/O task", [] {}, Nested);
		auto Parent = Tasks::LaunchBlockingIO("I/O parent", [&] {
			Tasks::AddNested(Nested);
			BodyEnding.Trigger();
		}, Start);
		ExpectTracked(1);

		// The only I/O thread can run this probe once the parent body has returned.
		auto Probe = Tasks::LaunchBlockingIO("Inspect nested I/O parent", [&] {
			EXPECT_FALSE(Parent.IsCompleted());
			ExpectTracked(2);
			Nested.Trigger();
			EXPECT_TRUE(Parent.IsCompleted());
			ExpectTracked(1);
		}, BodyEnding);
		Start.Trigger();
		EXPECT_TRUE(Probe.Wait(2));
		ShutdownTaskScheduler();
		ExpectTracked(0);
		EXPECT_TRUE(Worker.IsCompleted());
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
		std::vector<Tasks::FTask> DrainTasks;
		for (uint32 Index = 0; Index < 7; ++Index)
		{
			DrainTasks.emplace_back(SubmitKernelTask("CapacityDrainWaiting", []() {}, {}, std::span<const Tasks::FTask>(&DrainRoot, 1)));
		}
		EXPECT_EQ(8u, GetTaskSchedulerDiagnostics().CurrentTrackedTaskCount);
		EXPECT_EQ(8u, GetTaskSchedulerDiagnostics().PeakTrackedTaskCount);
		ReleaseDrain.Trigger();
		ShutdownTaskScheduler();
		EXPECT_TRUE(DrainRoot.IsCompleted());
		for (const auto& Task : DrainTasks) EXPECT_TRUE(Task.IsCompleted());

		ASSERT_TRUE(InitializeTaskScheduler({.NumWorkerThreads = 1, .TaskWarningThreshold = 8}));
		FThreadEvent Started;
		Tasks::FTask Running = SubmitKernelTask("CapacityCancelRunning", [&]() {
			const auto& Token = TestCancellation;
			Started.Trigger();
			while (!Token.IsCanceled()) std::this_thread::yield();
		});
		ASSERT_TRUE(Started.WaitFor(1.0));
		std::vector<Tasks::FTask> Waiting;
		for (uint32 Index = 0; Index < 7; ++Index) Waiting.emplace_back(SubmitKernelTask("CapacityCancelWaiting", []() {}, {}, std::span<const Tasks::FTask>(&Running, 1)));
		EXPECT_EQ(8u, GetTaskSchedulerDiagnostics().CurrentTrackedTaskCount);
		EXPECT_EQ(8u, GetTaskSchedulerDiagnostics().PeakTrackedTaskCount);
		TestCancellation.Cancel();
		ShutdownTaskScheduler();
		EXPECT_TRUE(Running.IsCompleted());
		for (const Tasks::FTask& Task : Waiting)
			EXPECT_TRUE(Task.IsCompleted());
	}



	TEST(FTaskMoveOnlyCallableTests, SuccessorObservesResultAfterNestedCompletion)
	{
		ShutdownTaskScheduler();
		FEngineThreadPoolTestGuard Guard;
		ASSERT_TRUE(InitializeTaskScheduler(1));
		ASSERT_TRUE(InitializeGameThreadTaskExecutor());
		Tasks::FTaskEvent Nested("Hold producer completion");
		auto Producer = Tasks::Launch("Producer", [&] {
			Tasks::AddNested(Nested);
			return 7;
		}, Tasks::ETaskPriority::GameThreadNormal);
		std::atomic<int> Calls = 0, Destroyed = 0;
		auto Delete = [&Destroyed](int* Value) { delete Value; ++Destroyed; };
		auto Successor = Tasks::Launch("Observe published result",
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

		EXPECT_FALSE(Task.IsCompleted());
		ReleaseBody.Trigger();
		EXPECT_TRUE(Destroying.WaitFor(1.0));
		EXPECT_FALSE(Task.IsCompleted());
		EXPECT_EQ(0, Destroyed.load());
		ReleaseDestruction.Trigger();
		EXPECT_TRUE(Task.Wait());
		EXPECT_EQ(1, Destroyed.load());
	}

	TEST(FTaskSchedulerTests, GameNamedPrioritySelectsOwnerAndLaneAfterPrerequisites)
	{
		EnsureGameThreadForTaskTest();
		ShutdownTaskScheduler();
		FEngineThreadPoolTestGuard Guard;
		ASSERT_TRUE(InitializeTaskScheduler(1));
		ASSERT_TRUE(InitializeGameThreadTaskExecutor());
		Tasks::FTaskEvent Gate("Game dispatch gate");
		std::vector<int> Order;
		auto Launch = [&](int Value, Tasks::ETaskPriority Schedule) {
			return Tasks::Launch("Game dispatch", [&, Value] {
				EXPECT_TRUE(IsInGameThread());
				Order.push_back(Value);
			}, Gate, Schedule);
		};
		auto Normal = Launch(1, Tasks::ETaskPriority::GameThreadNormal);
		auto High = Launch(2, Tasks::ETaskPriority::GameThreadHigh);
		EXPECT_EQ(Normal.GetTarget(), Tasks::ETaskThread::GameThread);
		EXPECT_EQ(ProcessThreadUntilIdle(), 0u);
		std::thread Producer([&] { Gate.Trigger(); });
		Producer.join();
		EXPECT_EQ(ProcessThreadUntilIdle(), 2u);
		EXPECT_EQ(Order, (std::vector<int>{2, 1}));
		EXPECT_TRUE(Normal.IsCompleted());
		EXPECT_TRUE(High.IsCompleted());
	}

	TEST(FTaskSchedulerTests, GameLocalWaitServicesOnlyItsQueue)
	{
		EnsureGameThreadForTaskTest();
		ShutdownTaskScheduler();
		FEngineThreadPoolTestGuard Guard;
		ASSERT_TRUE(InitializeTaskScheduler(1));
		ASSERT_TRUE(InitializeGameThreadTaskExecutor());
		Tasks::FTaskEvent Done("Finish local wait");
		std::vector<int> Order;
		auto Main = Tasks::Launch("Main", [&] { Order.push_back(1); }, Tasks::ETaskPriority::GameThreadHigh);
		auto Phase = Tasks::Launch("Host phase", [&] { Order.push_back(2); }, Tasks::ETaskPriority::GameThreadNormal);
		auto Normal = Tasks::Private::LaunchOnQueue("Local normal", [&] { Order.push_back(3); }, Tasks::ETaskThread::GameThread_Local, EQueuedWorkPriority::Normal);
		auto High = Tasks::Private::LaunchOnQueue("Local high", [&] {
			EXPECT_TRUE(IsInGameThread());
			EXPECT_EQ(ProcessThreadUntilIdle(), 0u);
			Order.push_back(4);
			Done.Trigger();
		}, Tasks::ETaskThread::GameThread_Local, EQueuedWorkPriority::High);
		EXPECT_EQ(High.GetTarget(), Tasks::ETaskThread::GameThread_Local);
		EXPECT_TRUE(Private::FTaskRuntimeAccess::WaitWithNamedThreadSupport(Done, 1.0, Tasks::ETaskThread::GameThread_Local));
		EXPECT_EQ(Order, (std::vector<int>{4}));
		EXPECT_TRUE(High.IsCompleted());
		EXPECT_EQ(ProcessThreadUntilIdle(), 2u);
		EXPECT_TRUE(Main.IsCompleted());
		EXPECT_TRUE(Phase.IsCompleted());
		EXPECT_FALSE(Normal.IsCompleted());
		EXPECT_EQ(ProcessThreadUntilIdle(Tasks::ETaskThread::GameThread_Local), 1u);
		EXPECT_EQ(Order, (std::vector<int>{4, 1, 2, 3}));
	}

	TEST(FTaskSchedulerTests, UntimedGameWaitPumpsMainUntilExplicitClaimOfLateLocalTarget)
	{
		EnsureGameThreadForTaskTest();
		ShutdownTaskScheduler();
		FEngineThreadPoolTestGuard Guard;
		ASSERT_TRUE(InitializeTaskScheduler(1));
		ASSERT_TRUE(InitializeGameThreadTaskExecutor());
		Tasks::FTaskEvent Gate("Open from main queue");
		auto Unrelated = Tasks::Private::LaunchOnQueue("Unrelated local", [] {}, Tasks::ETaskThread::GameThread_Local, EQueuedWorkPriority::High);
		auto Main = Tasks::Launch("Release local gate", [&] { Gate.Trigger(); }, Tasks::ETaskPriority::GameThreadNormal);
		auto Target = Tasks::Private::LaunchOnQueue("Gated local", [] { return IsInGameThread(); },
			Gate, Tasks::ETaskThread::GameThread_Local, EQueuedWorkPriority::Normal);
		auto Claim = Tasks::Launch("Claim ready local target explicitly", [&] {
			EXPECT_FALSE(Target.IsCompleted());
			EXPECT_TRUE(Target.TryRetractAndExecute());
		}, Tasks::ETaskPriority::GameThreadNormal);
		EXPECT_TRUE(Target.Wait());
		EXPECT_TRUE(Claim.IsCompleted());
		EXPECT_TRUE(Target.GetResult());
		EXPECT_TRUE(Main.IsCompleted());
		EXPECT_FALSE(Unrelated.IsCompleted());
		EXPECT_TRUE(Unrelated.Wait(1.0));
	}

	TEST(FTaskSchedulerTests, UntimedNamedWaitReturnsAtItsQueuePosition)
	{
		EnsureGameThreadForTaskTest();
		ShutdownTaskScheduler();
		FEngineThreadPoolTestGuard Guard;
		ASSERT_TRUE(InitializeTaskScheduler(1));
		ASSERT_TRUE(InitializeGameThreadTaskExecutor());
		Tasks::FTaskEvent Gate("Release target");
		auto Target = Tasks::Launch("Wait target", [] {}, Gate, Tasks::ETaskPriority::GameThreadHigh);
		Tasks::FTask AfterReturn;
		bool bRanBeforeReturn = false;
		auto Release = Tasks::Launch("Release from main", [&] {
			Gate.Trigger();
			Tasks::Launch("Ahead of return", [&] {
				bRanBeforeReturn = true;
				const auto Snapshot = GetGameThreadTaskQueueDiagnostics();
				EXPECT_EQ(Snapshot.QueueDepth, 0u);
				EXPECT_EQ(Snapshot.PriorityDepths[1], 0u);
				AfterReturn = Tasks::Launch("Behind return", [] {}, Tasks::ETaskPriority::GameThreadNormal);
			}, Tasks::ETaskPriority::GameThreadNormal);
		}, Tasks::ETaskPriority::GameThreadNormal);

		EXPECT_FALSE(Target.Wait(0.005));
		EXPECT_FALSE(Release.IsCompleted());
		EXPECT_TRUE(Target.Wait());
		EXPECT_TRUE(bRanBeforeReturn);
		ASSERT_TRUE(AfterReturn.IsValid());
		EXPECT_FALSE(AfterReturn.IsCompleted());
		EXPECT_EQ(ProcessThreadUntilIdle(), 1u);
	}

	TEST(FTaskSchedulerTests, GameLocalDrainExecutesLateUnlockBeforeOwnerRestart)
	{
		EnsureGameThreadForTaskTest();
		ShutdownTaskScheduler();
		FEngineThreadPoolTestGuard Guard;
		Tasks::FTask Previous;
		for (int Generation = 0; Generation < 2; ++Generation)
		{
			ASSERT_TRUE(InitializeTaskScheduler(1));
			ASSERT_TRUE(InitializeGameThreadTaskExecutor());
			EXPECT_EQ(GetGameThreadTaskQueueDiagnostics().AcceptedCount, 0u);
			Tasks::FTaskEvent Gate("Release after closing admission");
			auto Local = Tasks::Private::LaunchOnQueue("Late local", [Generation] {
				EXPECT_TRUE(IsInGameThread());
				return Generation;
			}, Gate, Tasks::ETaskThread::GameThread_Local, EQueuedWorkPriority::Normal);
			auto Main = Tasks::Launch("Main after local", [] {}, Local, Tasks::ETaskPriority::GameThreadNormal);
			std::thread Producer([&] {
				while (IsTaskSchedulerRunning()) std::this_thread::yield();
				Gate.Trigger();
			});
			ShutdownTaskSystem();
			Producer.join();
			EXPECT_FALSE(GetGameThreadTaskQueueDiagnostics().bInstalled);
			EXPECT_TRUE(Local.IsCompleted());
			EXPECT_EQ(Local.GetResult(), Generation);
			EXPECT_TRUE(Main.IsCompleted());
			if (Generation) EXPECT_TRUE(Previous.IsCompleted());
			Previous = Local;
		}
	}

	TEST(FTaskSchedulerTests, RenderLocalNamedLanesPreserveFifoAndAllowTargetedClaims)
	{
		EnsureGameThreadForTaskTest();
		ShutdownTaskScheduler();
		FEngineThreadPoolTestGuard Guard;
		ASSERT_TRUE(InitializeTaskScheduler(1));
		class FRenderOwner final : public FRunnable
		{
		public:
			auto Run() -> uint32 override
			{
				auto Queue = Private::FNamedTaskThread::Open(Tasks::ETaskThread::RenderThread);
				Queue->AttachToCurrentThread();
				std::vector<int> Order;
				auto Launch = [&](int Value, EQueuedWorkPriority Priority) {
					return Tasks::Private::LaunchOnQueue("Render dispatch", [&, Value] {
						EXPECT_TRUE(IsInRenderingThread());
						Order.push_back(Value);
					}, Tasks::ETaskThread::RenderThread_Local, Priority);
				};
				auto Normal = Launch(1, EQueuedWorkPriority::Normal);
				auto Target = Launch(2, EQueuedWorkPriority::Normal);
				auto HighFirst = Launch(3, EQueuedWorkPriority::High);
				auto HighSecond = Launch(4, EQueuedWorkPriority::High);
				EXPECT_EQ(Normal.GetTarget(), Tasks::ETaskThread::RenderThread_Local);
				EXPECT_TRUE(Target.Wait(1.0));
				while (Queue->ProcessOne(Tasks::ETaskThread::RenderThread_Local)) {}
				EXPECT_EQ(Order, (std::vector<int>{2, 3, 4, 1}));
				EXPECT_TRUE(Normal.IsCompleted() && HighFirst.IsCompleted() && HighSecond.IsCompleted());
				Queue->CloseAdmission();
				Queue->DetachFromCurrentThread();
				Queue->Unpublish();
				return 0;
			}
		} Owner;
		std::unique_ptr<FRunnableThread> Thread(FRunnableThread::Create(&Owner, "RenderDispatch",
			0, EThreadPriority::Normal, EThreadRole::RenderingThread));
		ASSERT_NE(Thread, nullptr);
		Thread->WaitForCompletion();
	}

	TEST(FGameThreadTaskQueueTests, EachQueueProcessesHighThenNormalInFifoOrder)
	{
		EnsureGameThreadForTaskTest();
		ShutdownTaskScheduler();
		FEngineThreadPoolTestGuard Guard;
		ASSERT_TRUE(InitializeTaskScheduler(1));
		ASSERT_TRUE(InitializeGameThreadTaskExecutor());
		Tasks::FTask Root = SubmitKernelTask("DeferredPriorityRoot", []() {});
		ASSERT_TRUE(Root.Wait());

		std::vector<int> Order;
		auto Enqueue = [&](int Value, EQueuedWorkPriority Priority, Tasks::ETaskThread Target) {
			FTaskLaunchOptions Options;
			Options.Target = Target;
			Options.Priority = Priority;
			Options.EstimatedPayloadBytes = 1;
			Options.Attribution = Private::FTaskRuntimeAccess::GetAttribution(Root);
			return SubmitKernelTask("DeferredPriorityEntry", [&, Value]() { Order.push_back(Value); }, Options, std::span(&Root, 1));
		};
		Tasks::FTask Low = Enqueue(1, EQueuedWorkPriority::Low, Tasks::ETaskThread::GameThread);
		Private::FTaskRuntimeAccess::SetPriority(Low, EQueuedWorkPriority::Low);
		Tasks::FTask HighFirst = Enqueue(2, EQueuedWorkPriority::High, Tasks::ETaskThread::GameThread_Local);
		Tasks::FTask Normal = Enqueue(3, EQueuedWorkPriority::Normal, Tasks::ETaskThread::GameThread_Local);
		Tasks::FTask HighSecond = Enqueue(4, EQueuedWorkPriority::High, Tasks::ETaskThread::GameThread);
		Enqueue(5, EQueuedWorkPriority::Low, Tasks::ETaskThread::GameThread_Local);

		EXPECT_EQ(2u, ProcessThreadUntilIdle());
		EXPECT_EQ((std::vector<int>{4, 1}), Order);
		EXPECT_FALSE(HighFirst.IsCompleted());
		EXPECT_FALSE(Normal.IsCompleted());
		EXPECT_TRUE(Low.IsCompleted());

		EXPECT_EQ(0u, ProcessThreadUntilIdle());
		auto PendingMain = Enqueue(6, EQueuedWorkPriority::High, Tasks::ETaskThread::GameThread);
		EXPECT_EQ(3u, ProcessThreadUntilIdle(Tasks::ETaskThread::GameThread_Local));
		EXPECT_EQ((std::vector<int>{4, 1, 2, 3, 5}), Order);
		EXPECT_FALSE(PendingMain.IsCompleted());
		EXPECT_EQ(ProcessThreadUntilIdle(), 1u);
		EXPECT_TRUE(HighFirst.IsCompleted());
		EXPECT_TRUE(HighSecond.IsCompleted());
	}

	TEST(FGameThreadTaskQueueTests, DirectClaimRetiresCaptureBeforeQueueEntryAndNestedCompletion)
	{
		EnsureGameThreadForTaskTest();
		ShutdownTaskScheduler();
		FEngineThreadPoolTestGuard Guard;
		ASSERT_TRUE(InitializeTaskScheduler(1));
		ASSERT_TRUE(InitializeGameThreadTaskExecutor());
		Tasks::FTaskEvent Child("Hold nested completion");
		int Runs = 0;
		auto Capture = std::make_shared<int>(0);
		std::weak_ptr<int> Lifetime = Capture;
		auto Target = Tasks::Launch("Claim named body", [&, Owned = std::move(Capture)] {
			++Runs;
			Tasks::AddNested(Child);
		}, Tasks::ETaskPriority::GameThreadNormal);
		const auto Before = GetGameThreadTaskQueueDiagnostics();
		ASSERT_EQ(Before.QueueDepth, 1u);
		ASSERT_GT(Before.QueuedPayloadBytes, 0u);
		EXPECT_FALSE(Target.Wait(0.005));
		EXPECT_TRUE(Lifetime.expired());
		EXPECT_EQ(Runs, 1);
		const auto Claimed = GetGameThreadTaskQueueDiagnostics();
		EXPECT_EQ(Claimed.QueueDepth, Before.QueueDepth);
		EXPECT_EQ(Claimed.QueuedPayloadBytes, Before.QueuedPayloadBytes);
		auto Tail = Tasks::Launch("Next normal entry", [] {}, Tasks::ETaskPriority::GameThreadNormal);
		const auto Pump = ProcessThreadUntilIdle();
		EXPECT_EQ(Pump, 2u);
		EXPECT_TRUE(Tail.IsCompleted());
		EXPECT_FALSE(Target.IsCompleted());
		Child.Trigger();
		EXPECT_TRUE(Target.Wait());
		EXPECT_EQ(Runs, 1);
		const auto Drained = GetGameThreadTaskQueueDiagnostics();
		EXPECT_EQ(Drained.QueueDepth, 0u);
		EXPECT_EQ(Drained.QueuedPayloadBytes, 0u);
	}

	TEST(FGameThreadTaskQueueTests, MixedBacklogRetiresOnceAcrossMainPumpAndShutdown)
	{
		EnsureGameThreadForTaskTest();
		ShutdownTaskScheduler();
		FEngineThreadPoolTestGuard Guard;
		constexpr uint32 Count = 512;
		constexpr uint32 MainCount = Count / 2;
		constexpr uint32 LocalHighCount = (Count + 2) / 6;
		for (bool RequestCancellation : {false, true})
		{
			ASSERT_TRUE(InitializeTaskScheduler(1));
			ASSERT_TRUE(InitializeGameThreadTaskExecutor());
			Tasks::FCancellationToken Cancellation;
			std::vector<Tasks::FTask> Handles;
			std::vector<uint32> Order, Expected;
			uint32 SkippedWork = 0;
			for (uint32 Index = 0; Index < Count; ++Index)
			{
				FTaskLaunchOptions Options;
				Options.Priority = static_cast<EQueuedWorkPriority>(Index % 3);
				Options.Target = Index % 2 ? Tasks::ETaskThread::GameThread_Local : Tasks::ETaskThread::GameThread;
				Handles.push_back(SubmitKernelTask("Backlog entry", [&, Index] {
					Order.push_back(Index);
					if (Index % 2 && Cancellation.IsCanceled()) ++SkippedWork;
				}, Options));
			}
			if (RequestCancellation) Cancellation.Cancel();
			for (uint32 QueueIndex : {0u, 1u})
			{
				for (uint32 Index = QueueIndex; Index < Count; Index += 2)
					if (Index % 3 == 0) Expected.push_back(Index);
				for (uint32 Index = QueueIndex; Index < Count; Index += 2)
					if (Index % 3 != 0) Expected.push_back(Index);
			}

			const auto Before = GetGameThreadTaskQueueDiagnostics();
			EXPECT_EQ(Before.QueueDepth, Count);
			EXPECT_GT(Before.QueuedPayloadBytes, 0u);
			const auto Pump = ProcessThreadUntilIdle();
			EXPECT_EQ(Pump, MainCount);
			const auto After = GetGameThreadTaskQueueDiagnostics();
			EXPECT_EQ(After.PumpedCallbackCount, MainCount);
			EXPECT_EQ(After.QueueDepth, Count - MainCount);
			EXPECT_EQ(After.QueuedPayloadBytes, Before.QueuedPayloadBytes / Count * (Count - MainCount));
			EXPECT_EQ(After.PriorityDepths[0], LocalHighCount);
			EXPECT_EQ(After.PriorityDepths[1], Count - MainCount - LocalHighCount);
			EXPECT_EQ(Before.PriorityDepths[0] + Before.PriorityDepths[1], Count);

			ShutdownTaskSystem();
			EXPECT_EQ(Order, Expected);
			EXPECT_EQ(SkippedWork, RequestCancellation ? Count / 2 : 0u);
			for (const auto& Handle : Handles) EXPECT_TRUE(Handle.IsCompleted());
		}
	}

	TEST(FGameThreadTaskQueueTests, CountAndByteThresholdsDoNotRejectWork)
	{
		EnsureGameThreadForTaskTest();
		ShutdownTaskScheduler();
		FEngineThreadPoolTestGuard Guard;
		ASSERT_TRUE(InitializeTaskScheduler(1));
		FGameThreadTaskQueueConfig Config;
		Config.QueuedEntriesWarningThreshold = 2;
		Config.QueuedBytesWarningThreshold = 10;
		Config.EntryBytesWarningThreshold = 8;
		ASSERT_TRUE(InitializeGameThreadTaskExecutor(Config));
		Tasks::FTask Root = SubmitKernelTask("DeferredLimitRoot", []() {});
		ASSERT_TRUE(Root.Wait());

		auto Enqueue = [&](uint64 Bytes) {
			FTaskLaunchOptions Options;
			Options.Target = Tasks::ETaskThread::GameThread;
			Options.EstimatedPayloadBytes = Bytes;
			Options.Attribution = Private::FTaskRuntimeAccess::GetAttribution(Root);
			return SubmitKernelTask("DeferredLimitEntry", []() {}, Options, std::span(&Root, 1));
		};
		Tasks::FTask First = Enqueue(5);
		Tasks::FTask Second = Enqueue(5);
		Tasks::FTask CountRejected = Enqueue(1);
		Tasks::FTask EntryRejected = Enqueue(9);
		Tasks::FTask ZeroRejected = Enqueue(0);

		EXPECT_FALSE(First.IsCompleted());
		EXPECT_FALSE(Second.IsCompleted());
		EXPECT_FALSE(CountRejected.IsCompleted());
		EXPECT_TRUE(EntryRejected.IsValid());
		EXPECT_TRUE(ZeroRejected.IsValid());

		Tasks::FTask Replacement = Enqueue(5);
		EXPECT_FALSE(Replacement.IsCompleted());
		const auto Diagnostics = GetGameThreadTaskQueueDiagnostics();
		EXPECT_EQ(6u, Diagnostics.QueueDepth);
		EXPECT_GT(Diagnostics.QueuedPayloadBytes, 10u);
		EXPECT_EQ(0u, Diagnostics.RejectedCount);
		ProcessThreadUntilIdle();
	}

	TEST(FGameThreadTaskQueueTests, UntilIdleProcessesWorkEnqueuedByALongCallback)
	{
		EnsureGameThreadForTaskTest();
		ShutdownTaskScheduler();
		FEngineThreadPoolTestGuard Guard;
		ASSERT_TRUE(InitializeTaskScheduler(1));
		ASSERT_TRUE(InitializeGameThreadTaskExecutor());
		bool RanFollowup = false;
		auto Slow = Tasks::Launch("Slow callback", [&] {
			std::this_thread::sleep_for(std::chrono::milliseconds(3));
			Tasks::Launch("Followup", [&] { RanFollowup = true; }, Tasks::ETaskPriority::GameThreadNormal);
		}, Tasks::ETaskPriority::GameThreadNormal);
		EXPECT_EQ(ProcessThreadUntilIdle(), 2u);
		EXPECT_TRUE(Slow.IsCompleted());
		EXPECT_TRUE(RanFollowup);
		EXPECT_GE(GetGameThreadTaskQueueDiagnostics().LongCallbackCount, 1u);
	}

	TEST(FGameThreadTaskQueueTests, ReentrantPumpAndNestedCompletionRemainObservable)
	{
		EnsureGameThreadForTaskTest();
		ShutdownTaskScheduler();
		FEngineThreadPoolTestGuard Guard;
		ASSERT_TRUE(InitializeTaskScheduler(1));
		ASSERT_TRUE(InitializeGameThreadTaskExecutor());
		Tasks::FTask Root = SubmitKernelTask("DeferredFailureRoot", []() {});
		ASSERT_TRUE(Root.Wait());

		FTaskLaunchOptions Options;
		Options.Target = Tasks::ETaskThread::GameThread;
		Options.EstimatedPayloadBytes = 1;
		Options.Attribution = RegisterTaskAttribution("CoreTests", "DeferredCallbackFailure");
		Tasks::FTaskEvent Child("DeferredFailureNestedGate");
		Tasks::FTask Failed = SubmitKernelTask("DeferredFailure", [&Child]() {
			Tasks::AddNested(Child);
			EXPECT_EQ(0u, ProcessThreadUntilIdle());
			ShutdownTaskSystem();
			EXPECT_TRUE(IsTaskSchedulerRunning());
		}, Options, std::span(&Root, 1));
		EXPECT_EQ(1u, ProcessThreadUntilIdle());
		EXPECT_FALSE(Failed.IsCompleted());
		Child.Trigger();
		EXPECT_TRUE(Failed.Wait());
		const auto Diagnostics = GetGameThreadTaskQueueDiagnostics();
		EXPECT_EQ(1u, Diagnostics.ReentrantPumpCount);
		const auto Categories = GetTaskSchedulerDiagnostics().OwnerCategoryDiagnostics;
		const auto Category = std::ranges::find(Categories, "DeferredCallbackFailure", &FTaskOwnerCategoryDiagnostics::Category);
		ASSERT_NE(Category, Categories.end());
	}

	TEST(FGameThreadTaskQueueTests, CrossExecutorDrainLeavesEveryHandleTerminal)
	{
		EnsureGameThreadForTaskTest();
		ShutdownTaskScheduler();
		FEngineThreadPoolTestGuard Guard;
		ASSERT_TRUE(InitializeTaskScheduler(1));
		ASSERT_TRUE(InitializeGameThreadTaskExecutor());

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
		Options.Attribution = Private::FTaskRuntimeAccess::GetAttribution(DrainRoot);
		Tasks::FTask DrainTail = SubmitKernelTask("CrossDrainTail", [&]() {
			bDrainRan = true;
			EXPECT_DEATH({ (void)SubmitKernelTask("RejectedShutdownRoot", []() {}); }, "");
		}, Options, std::span(&DrainRoot, 1));
		ASSERT_TRUE(DrainRootStarted.WaitFor(1.0));
		std::thread Releaser([&]() { ReleaseDrainRoot.Trigger(); });
		ShutdownTaskSystem();
		Releaser.join();
		EXPECT_TRUE(DrainRoot.IsCompleted());
		EXPECT_TRUE(DrainTail.IsCompleted());
		EXPECT_TRUE(bDrainRan.load());
		const auto Uninstalled = GetGameThreadTaskQueueDiagnostics();
		EXPECT_FALSE(Uninstalled.bInstalled);
		EXPECT_FALSE(Uninstalled.bAccepting);
		EXPECT_EQ(0u, Uninstalled.AcceptedCount);
		EXPECT_EQ(0u, Uninstalled.PumpedCallbackCount);

		ASSERT_TRUE(InitializeTaskScheduler(1));
		ASSERT_TRUE(InitializeGameThreadTaskExecutor());
		const auto Reinstalled = GetGameThreadTaskQueueDiagnostics();
		EXPECT_TRUE(Reinstalled.bInstalled);
		EXPECT_TRUE(Reinstalled.bAccepting);
		EXPECT_EQ(0u, Reinstalled.PeakQueueDepth);
		EXPECT_EQ(0u, Reinstalled.AcceptedCount);
		EXPECT_EQ(0u, Reinstalled.PumpCount);
		Tasks::FTask RestartedRoot = SubmitKernelTask("RestartedRoot", []() {});
		ASSERT_TRUE(RestartedRoot.Wait());
		Options.Attribution = Private::FTaskRuntimeAccess::GetAttribution(RestartedRoot);
		Options.Target = Tasks::ETaskThread::GameThread_Local;
		bool bReinstalledCallbackRan = false;
		Tasks::FTask Tail = SubmitKernelTask("ReinstalledQueueTail", [&] { bReinstalledCallbackRan = true; }, Options, std::span(&RestartedRoot, 1));
		ASSERT_FALSE(Tail.IsCompleted());
		EXPECT_EQ(1u, GetGameThreadTaskQueueDiagnostics().AcceptedCount);

		ShutdownTaskSystem();
		EXPECT_TRUE(Tail.IsCompleted());
		EXPECT_TRUE(bReinstalledCallbackRan);
	}

	TEST(FGameThreadTaskQueueTests, DeferredCallbacksPreserveAccounting)
	{
		EnsureGameThreadForTaskTest();
		ShutdownTaskScheduler();
		FEngineThreadPoolTestGuard Guard;
		ASSERT_TRUE(InitializeTaskScheduler(1));
		FGameThreadTaskQueueConfig Config;
		Config.QueuedEntriesWarningThreshold = 256;
		Config.QueuedBytesWarningThreshold = 256 * 64;
		ASSERT_TRUE(InitializeGameThreadTaskExecutor(Config));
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
			Options.Attribution = Private::FTaskRuntimeAccess::GetAttribution(Root);
			Handles.emplace_back(SubmitKernelTask("DeferredAccountingCallback", [&]() {
				ExecutedCount.fetch_add(1, std::memory_order::acq_rel);
			}, Options, std::span(&Root, 1)));
		}

		const FGameThreadTaskQueueDiagnostics BeforePump = GetGameThreadTaskQueueDiagnostics();
		ASSERT_EQ(CallbackCount, BeforePump.QueueDepth);
		ASSERT_GT(BeforePump.QueuedPayloadBytes, CallbackCount * DeclaredCaptureBytes);
		const uint64 Pump = ProcessThreadUntilIdle();
		ASSERT_EQ(CallbackCount, Pump);
		EXPECT_EQ(CallbackCount, ExecutedCount.load(std::memory_order::acquire));

		uint32 SucceededCount = 0;
		for (const Tasks::FTask& Handle : Handles)
		{
			SucceededCount += Handle.IsCompleted();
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

		auto Producer = Tasks::Launch("PublicationBarrierProducer", [&]() {
			TaskStarted.Trigger();
			AllowTaskReturn.Wait();
			return 42;
		});
		ASSERT_TRUE(TaskStarted.WaitFor(1.0));
		AllowTaskReturn.Trigger();
		EXPECT_TRUE(CloseStarted.WaitFor(1.0));
		EXPECT_EQ(Producer.GetTaskId(), HookTaskId.load(std::memory_order::acquire));
		Tasks::FTask Dependent = Durin::Tasks::FTask(Tasks::Launch("PublicationBarrierDependent", [&, Producer]() {
			EXPECT_TRUE(Producer.IsCompleted());
			const auto& Value = Producer.GetResult();
			EXPECT_EQ(42, Value);
			bDependentRan.store(true, std::memory_order::release);
		}, Producer));

		EXPECT_FALSE(Producer.IsCompleted());
		EXPECT_FALSE(Dependent.IsCompleted());
		EXPECT_FALSE(bDependentRan.load(std::memory_order::acquire));

		const FTaskSchedulerDiagnostics SchedulerDuringPublication = GetTaskSchedulerDiagnostics();
		EXPECT_EQ(2u, SchedulerDuringPublication.CurrentTrackedTaskCount);

		ReleasePublication.Trigger();
		ASSERT_TRUE(Dependent.Wait());
		EXPECT_EQ(42, Producer.GetResult());
		EXPECT_TRUE(bDependentRan.load(std::memory_order::acquire));

		const uint64 ExpectedCompletedCount = SchedulerDuringPublication.CompletedTaskCount + 2;
		while (GetTaskSchedulerDiagnostics().CompletedTaskCount < ExpectedCompletedCount)
		{
			std::this_thread::yield();
		}
		EXPECT_EQ(0u, GetTaskSchedulerDiagnostics().CurrentTrackedTaskCount);
	}

	TEST(FTaskDiagnosticsTests, NodeOwnsResultStorageBeforeExecutionAndAfterCompletion)
	{
		ShutdownTaskScheduler();
		FEngineThreadPoolTestGuard Guard;
		ASSERT_TRUE(InitializeTaskScheduler(1));
		Tasks::FTaskEvent Gate("ResultOwnershipGate");
		EXPECT_EQ(GetTaskSchedulerDiagnostics().CurrentTrackedTaskCount, 0u);
		struct alignas(256) FValue { int Value; };
		auto Typed = Tasks::Launch("OwnedResult", [] { return FValue{42}; }, Gate);
		Tasks::FTask Task = Typed;
		Gate.Trigger();
		auto* Value = std::addressof(Typed.GetResult());
		EXPECT_EQ(0u, reinterpret_cast<uintptr_t>(Value) % alignof(FValue));
		Typed = {};
		EXPECT_EQ(42, Value->Value);
		ShutdownTaskScheduler();
		Task = {};
	}

	TEST(FTaskDiagnosticsTests, ErasedHandlesReleaseResultsAcrossSchedulerLifetimes)
	{
		ShutdownTaskScheduler();
		FEngineThreadPoolTestGuard Guard;
		ASSERT_TRUE(InitializeTaskScheduler(1));
		auto MakeResult = [](std::weak_ptr<int>& Observer) -> Tasks::FTask {
			auto Task = Tasks::Launch("Owned result", [] { return std::make_shared<int>(42); });
			Observer = Task.GetResult();
			return Tasks::FTask(Task);
		};
		std::weak_ptr<int> StoppedResult, RestartedResult;
		auto ReleasedWhileStopped = MakeResult(StoppedResult);
		auto ReleasedAfterRestart = MakeResult(RestartedResult);
		ShutdownTaskScheduler();
		EXPECT_FALSE(StoppedResult.expired());
		ReleasedWhileStopped = {};
		EXPECT_TRUE(StoppedResult.expired());

		ASSERT_TRUE(InitializeTaskScheduler(1));
		EXPECT_FALSE(RestartedResult.expired());
		ReleasedAfterRestart = {};
		EXPECT_TRUE(RestartedResult.expired());
	}

}
