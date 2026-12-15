#include "TaskLifecycleTestSupport.h"
#include "Threading/ParkingLot.h"
#include <gtest/gtest.h>

#include <barrier>

#include "HAL/PlatformLTS.h"
#include "Threading/QueuedThreadPool.h"
#include "Threading/Private/EventCount.h"
#include "Threading/Private/QueuedWorkNode.h"
#include "Tasks/Private/LowLevelTask.h"
#include "Tasks/Private/NamedTaskThread.h"
#include "Tasks/NamedTaskThreadInternal.h"
#include "Tasks/TaskScheduler.h"
#include "Threading/Runnable.h"
#include "Threading/RunnableThread.h"
#include "Tasks/Task.h"
#include "Threading/ThreadEvent.h"

namespace Durin
{
	namespace LowLevelTasks
	{
		// Split queue submission from consumption to control both handoff orders.
		struct FTaskTestHarness
		{
			FTaskTestHarness() { Task.Init<&FTaskTestHarness::Execute>(*this, Tasks::ETaskPriority::High); }
			FTask Task;
			std::atomic<int> Runs = 0, Releases = 0;
			bool Pause = false;
			FThreadEvent Started, Resume;

			auto Schedule() -> bool { return Task.TryPrepareLaunch(); }
			auto Consume() -> void { Task.ExecuteTask(); }
			auto Release() -> void
			{
				EXPECT_TRUE(Task.IsCompleted());
				++Releases;
			}
			auto Execute() -> void
			{
				++Runs;
				EXPECT_EQ(FTask::ResolvePriority(Tasks::ETaskPriority::Inherit), Tasks::ETaskPriority::High);
				EXPECT_FALSE(Task.IsCompleted());
				if (Pause)
				{
					Started.Trigger();
					EXPECT_TRUE(Resume.WaitFor(5));
				}
			}
		};
	}

	TEST(FLowLevelTaskTests, DefaultStorageCanRebindOwnerAndMethodAfterCompletion)
	{
		struct FOwner
		{
			int Value = 0, Releases = 0;
			void First() { Value = 1; }
			void Second() { Value = 2; }
			void Release() { ++Releases; }
		};
		FOwner A, B;
		LowLevelTasks::FTask Task;
		EXPECT_TRUE(Task.IsCompleted());
		EXPECT_FALSE(Task.IsReady());
		EXPECT_FALSE(Task.TryExecute());
		EXPECT_FALSE(Task.TryExpedite());
		Task.Init<&FOwner::First>(A, Tasks::ETaskPriority::High);
		EXPECT_DEATH(Task.Init<&FOwner::Second>(B, Tasks::ETaskPriority::Normal), "outstanding low-level task");
		ASSERT_TRUE(Task.TryExecute());
		Task.Init<&FOwner::Second>(B, Tasks::ETaskPriority::BackgroundLow);
		EXPECT_EQ(Task.GetPriority(), Tasks::ETaskPriority::BackgroundLow);
		ASSERT_TRUE(Task.TryExecute());
		EXPECT_EQ(A.Value, 1);
		EXPECT_EQ(B.Value, 2);
		EXPECT_EQ(A.Releases, 1);
		EXPECT_EQ(B.Releases, 1);
	}

	TEST(FLowLevelTaskTests, ReuseRequiresQueueRetirementAfterExpedition)
	{
		LowLevelTasks::FTaskTestHarness Owner;
		ASSERT_TRUE(Owner.Schedule());
		ASSERT_TRUE(Owner.Task.TryExpedite());
		auto Rebind = [&] {
			Owner.Task.Init<&LowLevelTasks::FTaskTestHarness::Execute>(Owner, Tasks::ETaskPriority::High);
		};
		EXPECT_DEATH(Rebind(), "outstanding low-level task");
		Owner.Consume();
		Rebind();
		ASSERT_TRUE(Owner.Schedule());
		Owner.Consume();
		EXPECT_TRUE(Owner.Task.IsCompleted());
		EXPECT_EQ(Owner.Runs.load(), 2);
		EXPECT_EQ(Owner.Releases.load(), 2);
	}

	TEST(FLowLevelTaskTests, DirectExecutionAndSubmissionAreMutuallyExclusive)
	{
		LowLevelTasks::FTaskTestHarness Direct;
		EXPECT_TRUE(Direct.Task.IsReady());
		EXPECT_FALSE(Direct.Task.TryExpedite());
		EXPECT_TRUE(Direct.Task.TryExecute());
		EXPECT_FALSE(Direct.Schedule());
		EXPECT_FALSE(Direct.Task.TryExecute());
		EXPECT_TRUE(Direct.Task.WasExpedited());
		EXPECT_EQ(Direct.Runs.load(), 1);
		EXPECT_EQ(Direct.Releases.load(), 1);

		LowLevelTasks::FTaskTestHarness Queued;
		ASSERT_TRUE(Queued.Schedule());
		EXPECT_FALSE(Queued.Task.IsReady());
		EXPECT_FALSE(Queued.Schedule());
		EXPECT_FALSE(Queued.Task.TryExecute());
		Queued.Consume();
		EXPECT_TRUE(Queued.Task.IsCompleted());
		EXPECT_FALSE(Queued.Task.TryExpedite());
		EXPECT_EQ(Queued.Runs.load(), 1);
		EXPECT_EQ(Queued.Releases.load(), 1);
	}

	TEST(FLowLevelTaskTests, ExpeditedEntryRetainsDeliveryUntilDequeued)
	{
		LowLevelTasks::FTaskTestHarness Owner;
		ASSERT_TRUE(Owner.Schedule());
		const auto Previous = LowLevelTasks::FTask::ResolvePriority(Tasks::ETaskPriority::Inherit);
		ASSERT_TRUE(Owner.Task.TryExpedite());
		EXPECT_EQ(LowLevelTasks::FTask::ResolvePriority(Tasks::ETaskPriority::Inherit), Previous);
		EXPECT_TRUE(Owner.Task.WasExpedited());
		EXPECT_FALSE(Owner.Task.IsCompleted());
		EXPECT_FALSE(Owner.Task.TryExpedite());
		EXPECT_EQ(Owner.Releases.load(), 0);
		Owner.Consume();
		EXPECT_TRUE(Owner.Task.IsCompleted());
		EXPECT_EQ(Owner.Runs.load(), 1);
		EXPECT_EQ(Owner.Releases.load(), 1);
	}

	TEST(FLowLevelTaskTests, DequeueDuringExpeditionLeavesReleaseToHelper)
	{
		LowLevelTasks::FTaskTestHarness Owner;
		Owner.Pause = true;
		ASSERT_TRUE(Owner.Schedule());
		std::thread Helper([&] { EXPECT_TRUE(Owner.Task.TryExpedite()); });
		EXPECT_TRUE(Owner.Started.WaitFor(5));
		Owner.Consume();
		EXPECT_FALSE(Owner.Task.WasExpedited());
		EXPECT_FALSE(Owner.Task.IsCompleted());
		EXPECT_EQ(Owner.Releases.load(), 0);
		Owner.Resume.Trigger();
		Helper.join();
		EXPECT_TRUE(Owner.Task.IsCompleted());
		EXPECT_EQ(Owner.Runs.load(), 1);
		EXPECT_EQ(Owner.Releases.load(), 1);
	}

	TEST(FLowLevelTaskTests, QueueAndHelpersRaceForOneEntryAndRelease)
	{
		std::array<LowLevelTasks::FTaskTestHarness, 256> Owners;
		std::barrier Start(3);
		auto Help = [&] {
			for (auto& Owner : Owners)
			{
				Start.arrive_and_wait();
				Owner.Task.TryExpedite();
			}
		};
		std::thread First(Help), Second(Help);
		for (auto& Owner : Owners)
		{
			EXPECT_TRUE(Owner.Schedule());
			Start.arrive_and_wait();
			Owner.Consume();
		}
		First.join();
		Second.join();
		for (auto& Owner : Owners)
		{
			EXPECT_TRUE(Owner.Task.IsCompleted());
			EXPECT_EQ(Owner.Runs.load(), 1);
			EXPECT_EQ(Owner.Releases.load(), 1);
		}
	}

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
	} // namespace

	TEST(FParallelForTests, InvalidArgumentsAreDiagnosedForNonemptyRanges)
	{
		EXPECT_DEATH(Tasks::ParallelFor("Bad batch", 1, 0, [](uint64) {}), "positive minimum batch size");
		EXPECT_DEATH(Tasks::ParallelFor("Bad flags", 1, [](uint64) {}, static_cast<Tasks::EParallelForFlags>(255)),
			"Unknown ParallelFor flags");
		EXPECT_DEATH(Tasks::ParallelFor("Empty body", 1, {}), "function is empty");
	}

	TEST(FParallelForTests, CallbackExceptionsAreFatalInSerialCallerAndWorkerChunks)
	{
		FTaskSchedulerTestScope Guard;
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

	TEST(FTaskSchedulerTests, MemberLaunchPublishesHandleBeforeInlineBody)
	{
		FTaskSchedulerTestScope Guard;
		ASSERT_TRUE(InitializeTaskScheduler(1));
		Tasks::FTask Self;
		uint64 ObservedId = 0;
		auto ObserveSelf = [&] {
			EXPECT_TRUE(Self.IsValid());
			EXPECT_FALSE(Self.IsAwaitable());
			ObservedId = Self.GetTaskId();
		};
		Self.Launch("Inline self", ObserveSelf, Tasks::ETaskPriority::Default, Tasks::EExtendedTaskPriority::Inline);
		EXPECT_TRUE(Self.IsCompleted());
		EXPECT_NE(0u, ObservedId);

		Self = {};
		ObservedId = 0;
		Tasks::FTaskEvent Gate("Release inline task");
		Self.Launch("Gated inline self", ObserveSelf, Tasks::Prerequisites(Gate), Tasks::ETaskPriority::Default, Tasks::EExtendedTaskPriority::Inline);
		EXPECT_TRUE(Self.IsValid());
		EXPECT_FALSE(Self.IsCompleted());
		EXPECT_EQ(0u, ObservedId);
		Gate.Trigger();
		EXPECT_TRUE(Self.IsCompleted());
		EXPECT_EQ(Self.GetTaskId(), ObservedId);
	}

	TEST(FTaskSchedulerTests, MemberLaunchRegistersAliasedInputBeforeWritingHandle)
	{
		FTaskSchedulerTestScope Guard;
		ASSERT_TRUE(InitializeTaskScheduler(1));
		Tasks::FTask Self;
		bool Ran = false;
		Self.Launch("Empty prerequisite", [&] { Ran = Self.IsValid(); }, Self, Tasks::ETaskPriority::Default, Tasks::EExtendedTaskPriority::Inline);
		EXPECT_TRUE(Ran);
		EXPECT_DEATH(Self.Launch("Already valid", [] {}), "empty task handle");
	}

	TEST(FTaskSchedulerTests, InitializesFacadeAndRunsWork)
	{
		FTaskSchedulerTestScope Guard;

		EXPECT_GE(GetDefaultThreadPoolThreadCount(), 1u);
		ASSERT_TRUE(InitializeTaskScheduler(2));
		EXPECT_TRUE(IsTaskSchedulerRunning());

		FThreadEvent TaskFinished;
		std::atomic<bool> bObservedWorkerThread = false;
		Tasks::FTask Handle = Tasks::Launch("EnginePoolTask", [&]() {
			bObservedWorkerThread.store(IsInWorkerThread(), std::memory_order::release);
			TaskFinished.Trigger();
		});
		ASSERT_TRUE(Handle.IsValid());

		EXPECT_STREQ("EnginePoolTask", Handle.GetDebugName());
		ASSERT_TRUE(TaskFinished.WaitFor(1.0));
		EXPECT_TRUE(Handle.Wait());
		EXPECT_TRUE(Handle.IsCompleted());

		ShutdownTaskScheduler();

		EXPECT_FALSE(IsTaskSchedulerRunning());
		EXPECT_TRUE(bObservedWorkerThread.load(std::memory_order::acquire));
	}

	TEST(FTaskSchedulerTests, ConcurrentProducersCompleteBeforeSchedulerClosure)
	{
		FTaskSchedulerTestScope Guard;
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
				Handles[ProducerIndex] = Tasks::Launch("AdmissionRace", []() {});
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
		EXPECT_DEATH({ (void)Tasks::Launch("RejectedAfterClose", []() {}); }, "");
	}

	TEST(FTaskTests, WaitAllWaitsForManyTasks)
	{
		FTaskSchedulerTestScope Guard;
		ASSERT_TRUE(InitializeTaskScheduler(4));

		constexpr uint32 TaskCount = 32;
		std::atomic<uint32> CompletedTaskCount = 0;
		std::vector<Tasks::FTask> Handles;
		Handles.reserve(TaskCount);

		for (uint32 TaskIndex = 0; TaskIndex < TaskCount; ++TaskIndex)
		{
			Handles.push_back(Tasks::Launch("WaitAllTask", [&]() {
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
		FTaskSchedulerTestScope Guard;
		ASSERT_TRUE(InitializeTaskScheduler(1));

		FThreadEvent ReleaseBlockedTask;
		FThreadEvent BlockedTaskStarted;
		std::atomic<bool> bTargetTaskRan = false;

		Tasks::FTask TargetHandle = Tasks::Launch("TargetTask", [&]() {
			bTargetTaskRan.store(true, std::memory_order::release);
		});
		ASSERT_TRUE(TargetHandle.IsValid());

		Tasks::FTask BlockedHandle = Tasks::Launch("BlockedTask", [&]() {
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

	TEST(FTaskTests, TimedCollectionWaitDiagnosesDependencyCycle)
	{
		FTaskSchedulerTestScope Guard;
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

	TEST(FTaskSchedulerTests, OnlyGameThreadCanStartOrStopWorkers)
	{
		FTaskSchedulerTestScope Guard;
		EXPECT_DEATH(std::thread([] { InitializeTaskScheduler(1); }).join(), "requires the GameThread");
		ASSERT_TRUE(InitializeTaskScheduler(1));
		EXPECT_DEATH(std::thread([] { ShutdownTaskScheduler(); }).join(), "requires the GameThread");
	}

	TEST(FTaskTests, ImmutableDependenciesReleaseChainsFanInAndFanOutOnce)
	{
		FTaskSchedulerTestScope Guard;
		ASSERT_TRUE(InitializeTaskScheduler(2));

		FThreadEvent ReleaseRoot;
		std::atomic<uint32> ExecutionMask = 0;
		std::atomic<bool> bOrderValid = true;
		Tasks::FTask Root = Tasks::Launch("DependencyRoot", [&]() {
			ReleaseRoot.Wait();
			ExecutionMask.fetch_or(1u, std::memory_order::acq_rel);
		});

		std::array<Tasks::FTask, 1> RootPrerequisite{Root};
		Tasks::FTask Left = Tasks::Launch("DependencyLeft", [&]() {
			if ((ExecutionMask.load(std::memory_order::acquire) & 1u) == 0)
			{
				bOrderValid.store(false, std::memory_order::release);
			}
			ExecutionMask.fetch_or(2u, std::memory_order::acq_rel); }, RootPrerequisite);
		Tasks::FTask Right = Tasks::Launch("DependencyRight", [&]() {
			if ((ExecutionMask.load(std::memory_order::acquire) & 1u) == 0)
			{
				bOrderValid.store(false, std::memory_order::release);
			}
			ExecutionMask.fetch_or(4u, std::memory_order::acq_rel); }, RootPrerequisite);

		std::array<Tasks::FTask, 2> JoinPrerequisites{Left, Right};
		Tasks::FTask Join = Tasks::Launch("DependencyJoin", [&]() {
			if ((ExecutionMask.load(std::memory_order::acquire) & 7u) != 7u)
			{
				bOrderValid.store(false, std::memory_order::release);
			}
			ExecutionMask.fetch_or(8u, std::memory_order::acq_rel); }, JoinPrerequisites);

		std::array<Tasks::FTask, 1> JoinPrerequisite{Join};
		Tasks::FTask Tail = Tasks::Launch("DependencyTail", [&]() {
			if ((ExecutionMask.load(std::memory_order::acquire) & 15u) != 15u)
			{
				bOrderValid.store(false, std::memory_order::release);
			}
			ExecutionMask.fetch_or(16u, std::memory_order::acq_rel); }, JoinPrerequisite);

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
		FTaskSchedulerTestScope Guard;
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
				Dependent = Tasks::Launch("RegistrationRaceDependent", [&]() {
					EXPECT_EQ(Prerequisite.GetResult(), 42);
					DependentExecutionCount.fetch_add(1, std::memory_order::acq_rel);
				}, Prerequisites);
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
		FTaskSchedulerTestScope Guard;
		ASSERT_TRUE(InitializeTaskScheduler(2));

		std::barrier CompletionBarrier(3);
		Tasks::FTask First = Tasks::Launch("SimultaneousFirst", [&]() {
			CompletionBarrier.arrive_and_wait();
		});
		Tasks::FTask Second = Tasks::Launch("SimultaneousSecond", [&]() {
			CompletionBarrier.arrive_and_wait();
		});
		std::array<Tasks::FTask, 2> Prerequisites{First, Second};
		std::atomic<uint32> ExecutionCount = 0;
		Tasks::FTask Dependent = Tasks::Launch("SimultaneousFanIn", [&]() { ExecutionCount.fetch_add(1, std::memory_order::acq_rel); }, Prerequisites);
		ASSERT_TRUE(Dependent.IsValid());
		EXPECT_FALSE(Dependent.IsCompleted());

		CompletionBarrier.arrive_and_wait();
		EXPECT_TRUE(Dependent.Wait());
		EXPECT_EQ(1u, ExecutionCount.load(std::memory_order::acquire));
	}

	TEST(FTaskTests, OnlyOpenPrerequisitesDelayExecution)
	{
		FTaskSchedulerTestScope Guard;
		ASSERT_TRUE(InitializeTaskScheduler(1));

		auto Completed = Tasks::Launch("Completed input", [] { return 7; }, Tasks::ETaskPriority::Default, Tasks::EExtendedTaskPriority::Inline);
		Tasks::FTaskEvent Gate("Open input");
		const auto Inputs = Tasks::Prerequisites(Tasks::FTask{}, Completed, Gate, Gate);
		auto Dependent = Tasks::Launch("Mixed inputs", [&] { return Completed.GetResult(); }, Inputs, Tasks::ETaskPriority::Default, Tasks::EExtendedTaskPriority::Inline);
		EXPECT_FALSE(Dependent.IsCompleted());
		Gate.Trigger();
		ASSERT_TRUE(Dependent.IsCompleted());
		EXPECT_EQ(7, Dependent.GetResult());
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
		FTaskSchedulerTestScope Guard;
		ASSERT_TRUE(InitializeTaskScheduler(1));

		FThreadEvent Started;
		FThreadEvent Release;
		Tasks::FTask Task = Tasks::Launch("MultipleWaiters", [&]() {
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

	TEST(FTaskTests, NamedScheduleEncodingKeepsTargetAndPriorityIndependent)
	{
		using enum Tasks::ETaskThread;
		using enum Tasks::EExtendedTaskPriority;
		constexpr auto Matches = [](Tasks::ETaskThread Target, Tasks::ETaskThread Main, bool Local,
			Tasks::EExtendedTaskPriority Normal, Tasks::EExtendedTaskPriority High) {
			return GetNamedThreadMain(Target) == Main && IsLocalQueue(Target) == Local
				&& static_cast<uint8>(Normal) == static_cast<uint8>(Target)
				&& static_cast<uint8>(High) == (static_cast<uint8>(Target) | Tasks::Detail::HighPriorityBit);
		};
		static_assert(Matches(GameThread, GameThread, false, GameThreadNormalPri, GameThreadHiPri));
		static_assert(Matches(RenderThread, RenderThread, false, RenderThreadNormalPri, RenderThreadHiPri));
		static_assert(Matches(RHIThread, RHIThread, false, RHIThreadNormalPri, RHIThreadHiPri));
		static_assert(Matches(GameThread_Local, GameThread, true, GameThreadNormalPriLocalQueue, GameThreadHiPriLocalQueue));
		static_assert(Matches(RenderThread_Local, RenderThread, true, RenderThreadNormalPriLocalQueue, RenderThreadHiPriLocalQueue));
		static_assert(Matches(RHIThread_Local, RHIThread, true, RHIThreadNormalPriLocalQueue, RHIThreadHiPriLocalQueue));

		for (int Value = 0; Value <= 255; ++Value)
		{
			const auto Target = static_cast<Tasks::ETaskThread>(Value);
			const bool Named = Target == GameThread || Target == RenderThread || Target == RHIThread
				|| Target == GameThread_Local || Target == RenderThread_Local || Target == RHIThread_Local;
			EXPECT_EQ(Named, IsOwnedQueueTarget(Target)) << Value;
		}
	}

	TEST(FTaskTests, ReservedScheduleBitsCannotAliasNamedQueues)
	{
		FTaskSchedulerTestScope Guard;
		ASSERT_TRUE(InitializeTaskScheduler(1));
		ASSERT_TRUE(InitializeGameThreadTaskExecutor());
		using E = Tasks::EExtendedTaskPriority;
		for (auto Schedule : {E::TaskEvent, E::Count, static_cast<E>(0x04), static_cast<E>(0x08),
			static_cast<E>(0x0c), static_cast<E>(0x11), static_cast<E>(0x81)})
		{
			EXPECT_DEATH(Tasks::Launch("Invalid schedule", [] {}, Tasks::ETaskPriority::Default, Schedule),
				"Unsupported task schedule");
		}
		EXPECT_DEATH((void)GetTrackedTaskCount(static_cast<Tasks::ETaskThread>(0x04)), "IsOwnedQueueTarget");
	}

	TEST(FTaskTests, MainAndLocalQueuesRequireTheirOwnNamedThread)
	{
		using enum Tasks::EExtendedTaskPriority;
		FTaskSchedulerTestScope Guard;
		ASSERT_TRUE(InitializeTaskScheduler(1));
		for (auto Schedule : {GameThreadNormalPri, GameThreadHiPriLocalQueue})
			EXPECT_DEATH(Tasks::Launch("Missing Game", [] {}, Tasks::ETaskPriority::Default, Schedule),
				"Missing Game.*requires an installed named thread owner");

		ASSERT_TRUE(InitializeGameThreadTaskExecutor());
		for (auto Schedule : {RenderThreadNormalPri, RenderThreadNormalPriLocalQueue, RHIThreadHiPri, RHIThreadHiPriLocalQueue})
			EXPECT_DEATH(Tasks::Launch("Missing owner", [] {}, Tasks::ETaskPriority::Default, Schedule),
				"Missing owner.*requires an installed named thread owner");
	}

	TEST(FTaskTests, IsAwaitableFollowsTheCallingThreadsExecutionStack)
	{
		FTaskSchedulerTestScope Guard;
		ASSERT_TRUE(InitializeTaskScheduler(1));
		EXPECT_FALSE(Tasks::FTask{}.IsAwaitable());
		EXPECT_FALSE(Tasks::TTask<int>{}.IsAwaitable());
		Tasks::FTaskEvent Start("Bind handles"), Nested("Hold parent completion");
		FThreadEvent Entered, Release;
		Tasks::TTask<int> Outer;
		Tasks::FTask Erased;
		Outer = Tasks::Launch("Outer", [&] {
			EXPECT_FALSE(Outer.IsAwaitable());
			Tasks::AddNested(Nested);
			Tasks::Launch("Inline child", [&] {
				EXPECT_FALSE(Erased.IsAwaitable());
				Entered.Trigger();
				EXPECT_TRUE(Release.WaitFor(5));
			}, Tasks::ETaskPriority::Default, Tasks::EExtendedTaskPriority::Inline);
			return 42;
		}, Start);
		Erased = Outer;
		EXPECT_TRUE(Start.IsAwaitable());
		EXPECT_TRUE(Outer.IsAwaitable());
		Start.Trigger();
		EXPECT_TRUE(Entered.WaitFor(5));
		EXPECT_TRUE(Outer.IsAwaitable());
		Release.Trigger();
		// The only worker runs this marker after the outer body has returned.
		FThreadEvent BodyReturned;
		auto Marker = Tasks::Launch("Observe pending parent", [&] {
			EXPECT_FALSE(Outer.IsCompleted());
			EXPECT_TRUE(Erased.IsAwaitable());
			BodyReturned.Trigger();
		});
		EXPECT_TRUE(BodyReturned.WaitFor(5));
		Nested.Trigger();
		EXPECT_TRUE(Marker.Wait());
		EXPECT_EQ(Outer.GetResult(), 42);
		EXPECT_TRUE(Outer.IsAwaitable());
		EXPECT_TRUE(Nested.IsAwaitable());
	}

	TEST(FTaskTests, ExplicitRetractionDiagnosesSelfWait)
	{
		FTaskSchedulerTestScope Guard;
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
		FTaskSchedulerTestScope Guard;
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
		FTaskSchedulerTestScope Guard;
		ASSERT_TRUE(InitializeTaskScheduler({.NumBackgroundWorkers = 1}));
		EXPECT_DEATH({
			FThreadEvent Started;
			FThreadEvent Bound;
			Tasks::FTask Outer;
			Outer = Tasks::Launch("Outer", [&] {
				Started.Trigger();
				Bound.Wait();
				auto Inner = Tasks::Launch("Inner", [&] {
					Outer.Wait(2);
				});
				EXPECT_TRUE(Inner.Wait(2.0));
			});
			EXPECT_TRUE(Started.WaitFor(2.0));
			Bound.Trigger();
			EXPECT_TRUE(Outer.Wait(5.0));
		}, "Task wait would create a dependency cycle");
	}

	TEST(FTaskTests, NestedQueueWaitRestoresOuterSignalAcrossConcurrentEnqueue)
	{
		FTaskSchedulerTestScope Guard;
		ASSERT_TRUE(InitializeTaskScheduler(1));
		auto Owner = Private::FNamedTaskThread::Open(Tasks::ETaskThread::GameThread);
		Owner->AttachToCurrentThread();
		const FNamedThreadWaitTarget Target{Owner.get(), Tasks::ETaskThread::GameThread};
		Private::FEventCount Outer;
		FNamedThreadWait OuterWait(Target, Outer);
		constexpr int Rounds = 64;
		std::barrier Sync(2);
		auto Enqueue = [] {
			Tasks::Launch("Wake named waiter", [] {}, Tasks::ETaskPriority::Default,
				Tasks::EExtendedTaskPriority::GameThreadNormalPri);
		};
		std::jthread Producer([&] {
			for (int Index = 0; Index < Rounds; ++Index)
			{
				Sync.arrive_and_wait();
				Enqueue();
				Sync.arrive_and_wait();
			}
		});
		for (int Index = 0; Index < Rounds; ++Index)
		{
			const auto Before = Outer.PrepareWait();
			{
				Private::FEventCount Inner;
				FNamedThreadWait InnerWait(Target, Inner);
				const auto Token = Inner.PrepareWait();
				Enqueue();
				EXPECT_TRUE(Inner.WaitFor(Token, 0));
				EXPECT_FALSE(Outer.WaitFor(Before, 0));
				// Race a producer with unsubscribing and destroying the stack signal.
				Inner.PrepareWait();
				Sync.arrive_and_wait();
			}
			Sync.arrive_and_wait();
			const auto Restored = Outer.PrepareWait();
			Enqueue();
			EXPECT_TRUE(Outer.WaitFor(Restored, 0));
			EXPECT_EQ(3u, ProcessThreadUntilIdle());
		}
	}

	TEST(FTaskTests, NamedWaitDetachesBeforeLatePublicationAndWakesOnConcurrentCompletion)
	{
		FTaskSchedulerTestScope Guard;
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
					auto Local = Tasks::Launch("Release producer inside queue wait", [&] { InsideWait.Trigger(); },
						Tasks::ETaskPriority::Default, Tasks::EExtendedTaskPriority::RenderThreadNormalPriLocalQueue);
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
		FTaskSchedulerTestScope Guard;
		ASSERT_TRUE(InitializeTaskScheduler({.NumBackgroundWorkers = 1, .OversubscriptionRatio = 1.0f}));
		for (const int Outcome : {0, 1, 2})
		{
			const bool Fail = Outcome == 1;
			FThreadEvent Started, Release, Returned;
			auto Blocker = Tasks::Launch("IndependentQueueBlocker", [&] { Started.Trigger(); Release.Wait(); });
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
		FTaskSchedulerTestScope Guard;
		ASSERT_TRUE(InitializeTaskScheduler({.NumBackgroundWorkers = 1, .OversubscriptionRatio = 1.0f}));
		FThreadEvent Started, Release, Returned;
		struct FRelease { FThreadEvent& Event; ~FRelease() { Event.Trigger(); } } Resume{Release};
		auto Blocker = Tasks::Launch("IndependentGraphOccupiedWorker", [&] { Started.Trigger(); Release.Wait(); });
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
		FTaskSchedulerTestScope Guard;
		ASSERT_TRUE(InitializeTaskScheduler(1));
		Tasks::FTaskEvent Signal("CompletedExternalCPUInput");
		Signal.Trigger();
		auto Ordinary = Tasks::Launch("CompletedOrdinaryCPUInput", [] { return 17; });
		constexpr const char* SourceName = DURIN_SOURCE_LOCATION;
		auto Other = Tasks::Launch(SourceName, [] { return 25; });
		EXPECT_STREQ(Other.GetDebugName(), SourceName);
		ASSERT_TRUE(Ordinary.Wait());
		ASSERT_TRUE(Other.Wait());
		auto Task = Tasks::Launch("IndependentCompletedInputs", [=] {
			Tasks::AddNested(Ordinary);
			Tasks::AddNested(Other);
			Tasks::AddNested(Signal);
			EXPECT_TRUE(Tasks::Wait(Tasks::Prerequisites(Ordinary, Other, Signal)));
			return Ordinary.GetResult() + Other.GetResult();
		}, Tasks::Prerequisites(Ordinary, Other, Signal, Tasks::FTask{}));
		EXPECT_EQ(Task.GetResult(), 42);
	}

	TEST(FTaskTests, RenderingThreadCanWaitForGameThreadPublication)
	{
		FTaskSchedulerTestScope Guard;
		ASSERT_TRUE(InitializeTaskScheduler(1));

		ASSERT_TRUE(InitializeGameThreadTaskExecutor());
		auto Deferred = Tasks::Launch("Deferred prerequisite", [] {}, Tasks::ETaskPriority::Default, Tasks::EExtendedTaskPriority::GameThreadNormalPri);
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

	TEST(FTaskTests, ShutdownDrainsQueuedWorkOnceAndOldHandlesSurviveRestart)
	{
		FTaskSchedulerTestScope Guard;
		ASSERT_TRUE(InitializeTaskScheduler({.NumBackgroundWorkers = 1, .OversubscriptionRatio = 1.0f}));

		FThreadEvent BlockingTaskStarted;
		Tasks::FTask BlockingTask = Tasks::Launch("ShutdownBlocker", [&]() {
			BlockingTaskStarted.Trigger();
			while (IsTaskSchedulerRunning()) std::this_thread::yield();
		});
		ASSERT_TRUE(BlockingTaskStarted.WaitFor(1.0));
		std::atomic<uint32> Runs = 0;
		auto RetainedTask = Tasks::Launch("RetainedAcrossRestart", [&] {
			EXPECT_FALSE(IsTaskSchedulerRunning());
			EXPECT_EQ(0u, GetTaskSchedulerWorkerCount());
			const auto Draining = GetTaskSchedulerConfig();
			ASSERT_TRUE(Draining);
			EXPECT_EQ(0u, Draining->NumForegroundWorkers);
			EXPECT_EQ(1u, Draining->NumBackgroundWorkers);
			++Runs;
		});
		EXPECT_FALSE(RetainedTask.IsCompleted());
		ShutdownTaskScheduler();
		EXPECT_EQ(Runs.load(), 1u);
		EXPECT_TRUE(BlockingTask.IsCompleted());
		EXPECT_TRUE(RetainedTask.IsCompleted());

		ASSERT_TRUE(InitializeTaskScheduler({.NumForegroundWorkers = 2, .NumBackgroundWorkers = 1}));
		const auto Restarted = GetTaskSchedulerConfig();
		ASSERT_TRUE(Restarted);
		EXPECT_TRUE(IsTaskSchedulerRunning());
		EXPECT_EQ(3u, GetTaskSchedulerWorkerCount());
		EXPECT_EQ(2u, Restarted->NumForegroundWorkers);
		EXPECT_EQ(1u, Restarted->NumBackgroundWorkers);
		EXPECT_EQ(0u, GetTrackedTaskCount());
		auto NewTask = Tasks::Launch("Use retained completion", [&] { Tasks::AddNested(RetainedTask); }, RetainedTask);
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
				}, Tasks::EParallelForFlags::ForceSingleThread | Tasks::EParallelForFlags::PumpRenderingThread);
				const uint32 FinishedAtReturn = FinishedIterations.load();
				EXPECT_EQ(6u, FinishedAtReturn);

				return 0;
			}
		} Loop;
		FTaskSchedulerTestScope Guard;
		ASSERT_TRUE(InitializeTaskScheduler(2));
		std::unique_ptr<FRunnableThread> Thread(FRunnableThread::Create(&Loop, "RenderParallelFor",
			0, EThreadPriority::Normal, EThreadRole::RenderingThread));
		ASSERT_NE(Thread, nullptr);
		Thread->WaitForCompletion();
	}

	TEST(FParallelForTests, ParallelForOwnsUniqueCapturesForSerialAndParallelExecution)
	{
		FTaskSchedulerTestScope Guard;
		ASSERT_TRUE(InitializeTaskScheduler(2));
		for (const auto Flags : {Tasks::EParallelForFlags::ForceSingleThread, Tasks::EParallelForFlags::None})
		{
			std::atomic<uint64> Sum = 0;
			std::atomic<uint32> Destroyed = 0;
			auto Delete = [&Destroyed](uint64* Value) { delete Value; ++Destroyed; };
			Tasks::ParallelFor("UniqueParallelCapture", 131, 1,
				[Value = std::unique_ptr<uint64, decltype(Delete)>(new uint64(7), Delete), &Sum](uint64 Index) {
					Sum.fetch_add(Index + *Value, std::memory_order_relaxed);
				}, Flags);

			EXPECT_EQ(131u * 130u / 2u + 131u * 7u, Sum.load());
			EXPECT_EQ(1u, Destroyed.load());
		}
	}

	TEST(FParallelForTests, ExpeditedDeliveriesOutliveLoopWithoutGraphNodesOrCaptures)
	{
		FTaskSchedulerTestScope Guard;
		ASSERT_TRUE(InitializeTaskScheduler({.NumBackgroundWorkers = 1, .OversubscriptionRatio = 1.0f}));
		FThreadEvent Started, Release;
		auto Blocker = Tasks::Launch("Occupy worker", [&] {
			Started.Trigger();
			EXPECT_TRUE(Release.WaitFor(5));
		});
		EXPECT_TRUE(Started.WaitFor(2));
		const auto Before = GetTrackedTaskCount();
		std::atomic<int> Visits = 0;
		auto Capture = std::make_shared<int>(1);
		std::weak_ptr<int> Weak = Capture;
		Tasks::ParallelFor("Expedite", 64, [Value = std::move(Capture), &Visits](uint64) {
			Visits += *Value;
		}, Tasks::EParallelForFlags::BackgroundPriority);
		EXPECT_EQ(GetWorkerQueueDepth(), 1u);
		EXPECT_EQ(GetTrackedTaskCount(), Before);
		EXPECT_TRUE(Weak.expired());
		EXPECT_EQ(Visits.load(), 64);
		Release.Trigger();
		ShutdownTaskScheduler();
		EXPECT_TRUE(Blocker.IsCompleted());
		EXPECT_EQ(Visits.load(), 64);
	}

	TEST(FParallelForTests, LoopOnOnlyWorkerFinishesBeforeReturning)
	{
		FTaskSchedulerTestScope Guard;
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
		FTaskSchedulerTestScope Guard;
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

	TEST(FParallelForTests, InnerLoopCanUseWorkersInsideForcedSerialOuterLoop)
	{
		FTaskSchedulerTestScope Guard;
		ASSERT_TRUE(InitializeTaskScheduler(1));
		FThreadEvent WorkerEntered, CallerEntered;
		Tasks::ParallelFor("Serial outer", 1, [&](uint64) {
			Tasks::ParallelFor("Parallel inner", 2, [&](uint64) {
				if (IsInWorkerThread())
				{
					WorkerEntered.Trigger();
					EXPECT_TRUE(CallerEntered.WaitFor(2));
				}
				else
				{
					CallerEntered.Trigger();
					EXPECT_TRUE(WorkerEntered.WaitFor(2));
				}
			});
		}, Tasks::EParallelForFlags::ForceSingleThread);
	}

	TEST(FParallelForTests, NestedLoopsVisitEveryIndexExactlyOnce)
	{
		FTaskSchedulerTestScope Guard;
		ASSERT_TRUE(InitializeTaskScheduler(4));

		constexpr uint64 OuterCount = 32;
		constexpr uint64 InnerCount = 7;
		std::vector<uint32> Coverage(OuterCount * InnerCount, 0);
		Tasks::ParallelFor("NestedOuter", OuterCount, 1, [&](uint64 OuterIndex) {
			Tasks::ParallelFor("NestedInner", InnerCount, 1, [&](uint64 InnerIndex) {
				++Coverage[OuterIndex * InnerCount + InnerIndex];
			});
		});
		for (uint32 ExecutionCount : Coverage)
		{
			EXPECT_EQ(1u, ExecutionCount);
		}
	}

	TEST(FTaskDiagnosticsTests, TrackedCountIncludesDeferredWorkerAndBothGameQueues)
	{
		FTaskSchedulerTestScope Guard;
		ASSERT_TRUE(InitializeTaskScheduler(1));
		ASSERT_TRUE(InitializeGameThreadTaskExecutor());
		Tasks::FTaskEvent Gate("Deferred worker");
		auto Worker = Tasks::Launch("Worker", [] {}, Gate);
		auto Main = Tasks::Launch("Main", [] {}, Tasks::ETaskPriority::Default,
			Tasks::EExtendedTaskPriority::GameThreadNormalPri);
		auto Local = Tasks::Launch("Local", [] {}, Tasks::ETaskPriority::Default,
			Tasks::EExtendedTaskPriority::GameThreadNormalPriLocalQueue);
		EXPECT_EQ(3u, GetTrackedTaskCount());
		EXPECT_EQ(1u, GetTrackedTaskCount(Tasks::ETaskThread::Worker));
		EXPECT_EQ(1u, GetTrackedTaskCount(Tasks::ETaskThread::GameThread));
		EXPECT_EQ(1u, GetTrackedTaskCount(Tasks::ETaskThread::GameThread_Local));
		ProcessThreadUntilIdle(Tasks::ETaskThread::GameThread);
		EXPECT_EQ(0u, GetTrackedTaskCount(Tasks::ETaskThread::GameThread));
		EXPECT_TRUE(Main.IsCompleted());
		EXPECT_EQ(2u, GetTrackedTaskCount());
		ProcessThreadUntilIdle(Tasks::ETaskThread::GameThread_Local);
		EXPECT_TRUE(Local.IsCompleted());
		EXPECT_EQ(1u, GetTrackedTaskCount());
		Gate.Trigger();
		ShutdownTaskSystem();
		EXPECT_TRUE(Worker.IsCompleted());
		EXPECT_EQ(0u, GetTrackedTaskCount());
	}

	TEST(FTaskDiagnosticsTests, ReportsLiveCountersAcrossShutdownAndRestart)
	{
		FTaskSchedulerTestScope Guard;
		ASSERT_TRUE(InitializeTaskScheduler({.NumBackgroundWorkers = 1, .OversubscriptionRatio = 1.0f}));

		FThreadEvent BlockerStarted;
		FThreadEvent ReleaseBlocker;
		Tasks::FTask Blocker = Tasks::Launch("DiagnosticBlocker", [&]() {
			BlockerStarted.Trigger();
			ReleaseBlocker.Wait();
		});
		ASSERT_TRUE(BlockerStarted.WaitFor(1.0));
		Tasks::FTask Queued = Tasks::Launch("DiagnosticQueued", [] {});

		EXPECT_TRUE(IsTaskSchedulerRunning());
		EXPECT_EQ(1u, GetTaskSchedulerWorkerCount());
		EXPECT_GE(GetWorkerQueueDepth(), 1u);
		EXPECT_EQ(2u, GetTrackedTaskCount());

		ReleaseBlocker.Trigger();
		EXPECT_TRUE(Blocker.Wait());
		EXPECT_TRUE(Queued.Wait());

		ShutdownTaskScheduler();
		EXPECT_FALSE(IsTaskSchedulerRunning());
		EXPECT_FALSE(GetTaskSchedulerConfig());
		EXPECT_EQ(0u, GetTrackedTaskCount());
		EXPECT_EQ(0u, GetWorkerQueueDepth());

		ASSERT_TRUE(InitializeTaskScheduler({.NumForegroundWorkers = 1}));
		const auto Restarted = GetTaskSchedulerConfig();
		ASSERT_TRUE(Restarted);
		EXPECT_EQ(1u, Restarted->NumForegroundWorkers);
		EXPECT_EQ(0u, Restarted->NumBackgroundWorkers);
		FThreadEvent Ran;
		auto Probe = Tasks::Launch("Restarted worker", [&] { Ran.Trigger(); });
		EXPECT_TRUE(Ran.WaitFor(2));
		EXPECT_TRUE(Probe.Wait());
	}

	TEST(FTaskSchedulerTests, NamedOwnerClosesAfterWaitWhileTaskIsStillTracked)
	{
		FTaskSchedulerTestScope Guard;
		ASSERT_TRUE(InitializeTaskScheduler(1));
		auto Owner = Private::FNamedTaskThread::Open(Tasks::ETaskThread::GameThread);
		Owner->AttachToCurrentThread();
		Tasks::FTaskEvent Child("Last nested task");
		auto Parent = Tasks::Launch("Local parent", [&] { Tasks::AddNested(Child); },
			Tasks::ETaskPriority::Default, Tasks::EExtendedTaskPriority::GameThreadNormalPriLocalQueue);
		Owner->ProcessThreadUntilIdle(Tasks::ETaskThread::GameThread_Local);
		FThreadEvent Published, Release;
		auto Subsequent = Tasks::Launch("Hold parent in Close", [&] {
			Published.Trigger();
			EXPECT_TRUE(Release.WaitFor(5));
		}, Parent, Tasks::ETaskPriority::Default, Tasks::EExtendedTaskPriority::Inline);
		std::thread Closer([&] { Child.Trigger(); });
		EXPECT_TRUE(Published.WaitFor(2));
		EXPECT_TRUE(Parent.Wait(0));
		Owner->CloseAdmission();
		EXPECT_EQ(2u, GetTrackedTaskCount());
		Owner->DetachFromCurrentThread();
		Owner->Unpublish();
		Release.Trigger();
		Closer.join();
		EXPECT_TRUE(Subsequent.IsCompleted());
	}

	TEST(FTaskCapacityTests, ValidatesConfigurationBeforeStartupAndIgnoresRepeatedInitialization)
	{
		FTaskSchedulerTestScope Guard;
		EXPECT_FALSE(InitializeTaskScheduler({.NumForegroundWorkers = 1, .NumBackgroundWorkers = 2,
			.OversubscriptionRatio = std::numeric_limits<float>::max()}));
		EXPECT_FALSE(InitializeTaskScheduler({.NumForegroundWorkers = 2, .NumBackgroundWorkers = std::numeric_limits<uint32>::max() - 1,
			.OversubscriptionRatio = 1.0f}));
		EXPECT_FALSE(IsTaskSchedulerRunning());
		ASSERT_TRUE(InitializeTaskScheduler(1));
		const auto Initial = GetTaskSchedulerConfig();
		ASSERT_TRUE(Initial);
		ASSERT_TRUE(InitializeTaskScheduler({.NumForegroundWorkers = 2, .NumBackgroundWorkers = 5, .OversubscriptionRatio = 1.0f}));
		const auto Unchanged = GetTaskSchedulerConfig();
		ASSERT_TRUE(Unchanged);
		EXPECT_EQ(1u, GetTaskSchedulerWorkerCount());
		EXPECT_EQ(Initial->OversubscriptionRatio, Unchanged->OversubscriptionRatio);
		EXPECT_TRUE(Tasks::Launch("Idempotent initialization", [] {}).Wait());
	}

	TEST(FTaskCapacityTests, FailedNodeInitializationDestroysCaptureWithoutAdmission)
	{
		FTaskSchedulerTestScope Guard;
		ASSERT_TRUE(InitializeTaskScheduler(1));
		Tasks::FTaskEvent Gate("Keep an existing registration alive");
		auto Existing = Tasks::Launch("Already registered", [] {}, Gate);
		const auto Before = GetTrackedTaskCount();

		struct FFailingBody
		{
			explicit FFailingBody(std::shared_ptr<int> InCapture) : Capture(std::move(InCapture)) {}
			FFailingBody(FFailingBody&& Other) : Capture(std::move(Other.Capture)) { throw std::bad_alloc(); }
			auto operator()() const -> void { ADD_FAILURE() << "Failed node executed"; }
			std::shared_ptr<int> Capture;
		};
		FFailingBody Body(std::make_shared<int>(42));
		std::weak_ptr<int> Lifetime = Body.Capture;

		const std::span<const Tasks::FTask> Inputs;
		Tasks::FTask Handle;
		using FNode = Tasks::Detail::TExecutableTaskBase<FFailingBody, void>;
		EXPECT_THROW(FTaskBase::Launch(std::make_unique<FNode>("Failed initialization", Tasks::ETaskPriority::Default, Tasks::EExtendedTaskPriority::None, std::move(Body)),
			Handle, nullptr, Inputs), std::bad_alloc);

		EXPECT_TRUE(Lifetime.expired());
		EXPECT_FALSE(Handle.IsValid());
		EXPECT_EQ(GetTrackedTaskCount(), Before);
		auto Next = Tasks::Launch("Next admitted task", [] {}, Gate);
		EXPECT_EQ(GetTrackedTaskCount(), 2u);
		Gate.Trigger();
		EXPECT_TRUE(Existing.Wait(2));
		EXPECT_TRUE(Next.Wait(2));
	}

	TEST(FTaskCapacityTests, ConcurrentSubmissionsTrackAllDeferredWorkers)
	{
		FTaskSchedulerTestScope Guard;
		ASSERT_TRUE(InitializeTaskScheduler({.NumBackgroundWorkers = 1, .OversubscriptionRatio = 1.0f}));
		Tasks::FTaskEvent Gate("Release concurrent submissions");
		std::array<Tasks::FTask, 32> Accepted;
		std::vector<std::jthread> Producers;
		for (auto& Task : Accepted)
			Producers.emplace_back([&Task, &Gate] { Task = Tasks::Launch("Concurrent producer", [] {}, Gate); });
		Producers.clear();
		EXPECT_EQ(Accepted.size(), GetTrackedTaskCount());
		EXPECT_EQ(Accepted.size(), GetTrackedTaskCount(Tasks::ETaskThread::Worker));

		Gate.Trigger();
		EXPECT_TRUE(Tasks::Wait(Accepted));
		const auto ReservationReleaseDeadline =
			std::chrono::steady_clock::now() + std::chrono::seconds(1);
		while (GetTrackedTaskCount() != 0
			&& std::chrono::steady_clock::now() < ReservationReleaseDeadline)
		{
			std::this_thread::yield();
		}
		EXPECT_EQ(0u, GetTrackedTaskCount());
	}

	TEST(FTaskMoveOnlyCallableTests, SuccessorObservesResultAfterNestedCompletion)
	{
		FTaskSchedulerTestScope Guard;
		ASSERT_TRUE(InitializeTaskScheduler(1));
		ASSERT_TRUE(InitializeGameThreadTaskExecutor());
		Tasks::FTaskEvent Nested("Hold producer completion");
		auto Producer = Tasks::Launch("Producer", [&] {
			Tasks::AddNested(Nested);
			return 7;
		}, Tasks::ETaskPriority::Default, Tasks::EExtendedTaskPriority::GameThreadNormalPri);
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
		FTaskSchedulerTestScope Guard;
		ASSERT_TRUE(InitializeTaskScheduler(1));
		FThreadEvent Started, ReleaseBody, Destroying, ReleaseDestruction;
		std::atomic<int> Destroyed = 0;
		auto Capture = std::shared_ptr<int>(new int(1), [&](int* Value) {
			Destroying.Trigger();
			EXPECT_TRUE(ReleaseDestruction.WaitFor(5.0));
			delete Value; ++Destroyed;
		});
		auto Task = Tasks::Launch("RunningCaptureRelease", [Capture = std::move(Capture), &Started, &ReleaseBody] {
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
		FTaskSchedulerTestScope Guard;
		ASSERT_TRUE(InitializeTaskScheduler(1));
		ASSERT_TRUE(InitializeGameThreadTaskExecutor());
		Tasks::FTaskEvent Gate("Game dispatch gate");
		std::vector<int> Order;
		auto Launch = [&](int Value, Tasks::EExtendedTaskPriority Schedule) {
			return Tasks::Launch("Game dispatch", [&, Value] {
				EXPECT_TRUE(IsInGameThread());
				Order.push_back(Value);
			}, Gate, Tasks::ETaskPriority::Default, Schedule);
		};
		auto Normal = Launch(1, Tasks::EExtendedTaskPriority::GameThreadNormalPri);
		auto High = Launch(2, Tasks::EExtendedTaskPriority::GameThreadHiPri);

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
		FTaskSchedulerTestScope Guard;
		ASSERT_TRUE(InitializeTaskScheduler(1));
		ASSERT_TRUE(InitializeGameThreadTaskExecutor());
		Tasks::FTaskEvent Done("Finish local wait");
		std::vector<int> Order;
		auto Main = Tasks::Launch("Main", [&] { Order.push_back(1); }, Tasks::ETaskPriority::Default, Tasks::EExtendedTaskPriority::GameThreadHiPri);
		auto Phase = Tasks::Launch("Host phase", [&] { Order.push_back(2); }, Tasks::ETaskPriority::Default, Tasks::EExtendedTaskPriority::GameThreadNormalPri);
		auto Normal = Tasks::Launch("Local normal", [&] { Order.push_back(3); }, Tasks::ETaskPriority::Default, Tasks::EExtendedTaskPriority::GameThreadNormalPriLocalQueue);
		auto High = Tasks::Launch("Local high", [&] {
			EXPECT_TRUE(IsInGameThread());
			Order.push_back(4);
			Done.Trigger();
		}, Tasks::ETaskPriority::Default, Tasks::EExtendedTaskPriority::GameThreadHiPriLocalQueue);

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

	TEST(FTaskSchedulerTests, MainCanWaitOnLocalButLocalCannotReenterAnActiveQueue)
	{
		FTaskSchedulerTestScope Guard;
		ASSERT_TRUE(InitializeTaskScheduler(1));
		ASSERT_TRUE(InitializeGameThreadTaskExecutor());
		const auto Local = Tasks::ETaskThread::GameThread_Local;
		Tasks::FTaskEvent Done("Local completion");
		auto Main = Tasks::Launch("Wait on local", [&] {
			EXPECT_TRUE(Private::FTaskRuntimeAccess::WaitWithNamedThreadSupport(Done, 1.0, Local));
		}, Tasks::ETaskPriority::Default, Tasks::EExtendedTaskPriority::GameThreadNormalPri);
		auto Signal = Tasks::Launch("Signal", [&] { Done.Trigger(); }, Tasks::ETaskPriority::Default, Tasks::EExtendedTaskPriority::GameThreadNormalPriLocalQueue);
		EXPECT_EQ(ProcessThreadUntilIdle(), 1u);
		EXPECT_TRUE(Main.IsCompleted() && Signal.IsCompleted());
		if (!Done.IsCompleted()) Done.Trigger();

		EXPECT_DEATH({
			Tasks::Launch("Pump local", [&] { ProcessThreadUntilIdle(Local); }, Tasks::ETaskPriority::Default, Tasks::EExtendedTaskPriority::GameThreadNormalPri);
			Tasks::Launch("Reenter main", [] { ProcessThreadUntilIdle(); }, Tasks::ETaskPriority::Default, Tasks::EExtendedTaskPriority::GameThreadNormalPriLocalQueue);
			ProcessThreadUntilIdle();
		}, "Cannot reenter a named task queue");
	}

	TEST(FTaskSchedulerTests, DirectClaimOutsideQueueProcessingCanPumpMain)
	{
		FTaskSchedulerTestScope Guard;
		ASSERT_TRUE(InitializeTaskScheduler(1));
		ASSERT_TRUE(InitializeGameThreadTaskExecutor());
		auto Pending = Tasks::Launch("Queued main task", [] {}, Tasks::ETaskPriority::Default, Tasks::EExtendedTaskPriority::GameThreadNormalPri);
		auto Target = Tasks::Launch("Pump during direct claim", [&] {
			ProcessThreadUntilIdle();
			EXPECT_TRUE(Pending.IsCompleted());
		}, Tasks::ETaskPriority::Default, Tasks::EExtendedTaskPriority::GameThreadNormalPri);
		EXPECT_TRUE(Target.Wait(1.0));
	}

	TEST(FTaskSchedulerTests, UntimedGameWaitPumpsMainUntilExplicitClaimOfLateLocalTarget)
	{
		FTaskSchedulerTestScope Guard;
		ASSERT_TRUE(InitializeTaskScheduler(1));
		ASSERT_TRUE(InitializeGameThreadTaskExecutor());
		Tasks::FTaskEvent Gate("Open from main queue");
		auto Unrelated = Tasks::Launch("Unrelated local", [] {}, Tasks::ETaskPriority::Default, Tasks::EExtendedTaskPriority::GameThreadHiPriLocalQueue);
		auto Main = Tasks::Launch("Release local gate", [&] { Gate.Trigger(); }, Tasks::ETaskPriority::Default, Tasks::EExtendedTaskPriority::GameThreadNormalPri);
		auto Target = Tasks::Launch("Gated local", [] { return IsInGameThread(); },
			Gate, Tasks::ETaskPriority::Default, Tasks::EExtendedTaskPriority::GameThreadNormalPriLocalQueue);
		auto Claim = Tasks::Launch("Claim ready local target explicitly", [&] {
			EXPECT_FALSE(Target.IsCompleted());
			EXPECT_TRUE(Target.TryRetractAndExecute());
		}, Tasks::ETaskPriority::Default, Tasks::EExtendedTaskPriority::GameThreadNormalPri);
		EXPECT_TRUE(Target.Wait());
		EXPECT_TRUE(Claim.IsCompleted());
		EXPECT_TRUE(Target.GetResult());
		EXPECT_TRUE(Main.IsCompleted());
		EXPECT_FALSE(Unrelated.IsCompleted());
		EXPECT_TRUE(Unrelated.Wait(1.0));
	}

	TEST(FTaskSchedulerTests, UntimedNamedWaitReturnsAtItsQueuePosition)
	{
		FTaskSchedulerTestScope Guard;
		ASSERT_TRUE(InitializeTaskScheduler(1));
		ASSERT_TRUE(InitializeGameThreadTaskExecutor());
		Tasks::FTaskEvent Gate("Release target");
		auto Target = Tasks::Launch("Wait target", [] {}, Gate, Tasks::ETaskPriority::Default, Tasks::EExtendedTaskPriority::GameThreadHiPri);
		Tasks::FTask AfterReturn;
		bool bRanBeforeReturn = false;
		auto Release = Tasks::Launch("Release from main", [&] {
			Gate.Trigger();
			Tasks::Launch("Ahead of return", [&] {
				bRanBeforeReturn = true;
				EXPECT_EQ(GetGameThreadTaskQueueDiagnostics().QueueDepth, 0u);
				AfterReturn = Tasks::Launch("Behind return", [] {}, Tasks::ETaskPriority::Default, Tasks::EExtendedTaskPriority::GameThreadNormalPri);
			}, Tasks::ETaskPriority::Default, Tasks::EExtendedTaskPriority::GameThreadNormalPri);
		}, Tasks::ETaskPriority::Default, Tasks::EExtendedTaskPriority::GameThreadNormalPri);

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
		FTaskSchedulerTestScope Guard;
		Tasks::FTask Previous;
		for (int Generation = 0; Generation < 2; ++Generation)
		{
			ASSERT_TRUE(InitializeTaskScheduler(1));
			ASSERT_TRUE(InitializeGameThreadTaskExecutor());
			EXPECT_EQ(GetGameThreadTaskQueueDiagnostics().QueueDepth, 0u);
			Tasks::FTaskEvent Gate("Release after closing admission");
			auto Local = Tasks::Launch("Late local", [Generation] {
				EXPECT_TRUE(IsInGameThread());
				return Generation;
			}, Gate, Tasks::ETaskPriority::Default, Tasks::EExtendedTaskPriority::GameThreadNormalPriLocalQueue);
			auto Main = Tasks::Launch("Main after local", [] {}, Local, Tasks::ETaskPriority::Default, Tasks::EExtendedTaskPriority::GameThreadNormalPri);
			auto Worker = Tasks::Launch("Worker after main", [Generation] {
				EXPECT_FALSE(IsTaskSchedulerRunning());
				return Generation;
			}, Main);
			auto Producer = Tasks::Launch("Signal accepted local work", [&] {
				while (IsTaskSchedulerRunning()) std::this_thread::yield();
				Gate.Trigger();
			});
			ShutdownTaskSystem();
			EXPECT_TRUE(Producer.IsCompleted());
			EXPECT_FALSE(GetGameThreadTaskQueueDiagnostics().bInstalled);
			EXPECT_TRUE(Local.IsCompleted());
			EXPECT_EQ(Local.GetResult(), Generation);
			EXPECT_TRUE(Main.IsCompleted());
			EXPECT_TRUE(Worker.IsCompleted());
			EXPECT_EQ(Worker.GetResult(), Generation);
			if (Generation) EXPECT_TRUE(Previous.IsCompleted());
			Previous = Local;
		}
	}

	TEST(FTaskSchedulerTests, RenderAndRHILocalNamedLanesPreserveFifoAndAllowTargetedClaims)
	{
		FTaskSchedulerTestScope Guard;
		ASSERT_TRUE(InitializeTaskScheduler(1));
		class FQueueOwner final : public FRunnable
		{
		public:
			auto Run() -> uint32 override
			{
				using Tasks::EExtendedTaskPriority;
				const bool bRHI = IsInRHIThread();
				const auto Main = bRHI ? Tasks::ETaskThread::RHIThread : Tasks::ETaskThread::RenderThread;
				const auto Local = bRHI ? Tasks::ETaskThread::RHIThread_Local : Tasks::ETaskThread::RenderThread_Local;
				const auto NormalLane = bRHI ? EExtendedTaskPriority::RHIThreadNormalPriLocalQueue : EExtendedTaskPriority::RenderThreadNormalPriLocalQueue;
				const auto HighLane = bRHI ? EExtendedTaskPriority::RHIThreadHiPriLocalQueue : EExtendedTaskPriority::RenderThreadHiPriLocalQueue;
				auto Queue = Private::FNamedTaskThread::Open(Main);
				Queue->AttachToCurrentThread();
				std::vector<int> Order;
				auto Launch = [&](int Value, Tasks::EExtendedTaskPriority Priority) {
					return Tasks::Launch("Local dispatch", [&, Value] {
						EXPECT_TRUE(bRHI ? IsInRHIThread() : IsInRenderingThread());
						Order.push_back(Value);
					}, Tasks::ETaskPriority::Default, Priority);
				};
				auto Normal = Launch(1, NormalLane);
				auto Target = Launch(2, NormalLane);
				auto HighFirst = Launch(3, HighLane);
				auto HighSecond = Launch(4, HighLane);

				EXPECT_EQ(ProcessThreadUntilIdle(Main), 0u);
				EXPECT_TRUE(Target.Wait(1.0));
				while (Queue->ProcessOne(Local)) {}
				EXPECT_EQ(Order, (std::vector<int>{2, 3, 4, 1}));
				EXPECT_TRUE(Normal.IsCompleted() && HighFirst.IsCompleted() && HighSecond.IsCompleted());
				Queue->CloseAdmission();
				Queue->DetachFromCurrentThread();
				Queue->Unpublish();
				return 0;
			}
		} Owner;
		for (auto Role : {EThreadRole::RenderingThread, EThreadRole::RHIThread})
		{
			std::unique_ptr<FRunnableThread> Thread(FRunnableThread::Create(&Owner, "LocalDispatch",
				0, EThreadPriority::Normal, Role));
			ASSERT_NE(Thread, nullptr);
			Thread->WaitForCompletion();
		}
	}

	TEST(FGameThreadTaskQueueTests, EachQueueProcessesHighThenNormalInFifoOrder)
	{
		FTaskSchedulerTestScope Guard;
		ASSERT_TRUE(InitializeTaskScheduler(1));
		ASSERT_TRUE(InitializeGameThreadTaskExecutor());
		Tasks::FTask Root = Tasks::Launch("DeferredPriorityRoot", []() {});
		ASSERT_TRUE(Root.Wait());

		std::vector<int> Order;
		using enum Tasks::EExtendedTaskPriority;
		auto Enqueue = [&](int Value, Tasks::EExtendedTaskPriority Priority) {
			return Tasks::Launch("DeferredPriorityEntry", [&, Value] { Order.push_back(Value); }, Root, Tasks::ETaskPriority::Default, Priority);
		};
		auto Main = Enqueue(1, GameThreadNormalPri);
		auto HighFirst = Enqueue(2, GameThreadHiPriLocalQueue);
		auto Normal = Enqueue(3, GameThreadNormalPriLocalQueue);
		auto HighSecond = Enqueue(4, GameThreadHiPri);
		Enqueue(5, GameThreadNormalPriLocalQueue);

		EXPECT_EQ(2u, ProcessThreadUntilIdle());
		EXPECT_EQ((std::vector<int>{4, 1}), Order);
		EXPECT_FALSE(HighFirst.IsCompleted());
		EXPECT_FALSE(Normal.IsCompleted());
		EXPECT_TRUE(Main.IsCompleted());

		EXPECT_EQ(0u, ProcessThreadUntilIdle());
		auto PendingMain = Enqueue(6, GameThreadHiPri);
		EXPECT_EQ(3u, ProcessThreadUntilIdle(Tasks::ETaskThread::GameThread_Local));
		EXPECT_EQ((std::vector<int>{4, 1, 2, 3, 5}), Order);
		EXPECT_FALSE(PendingMain.IsCompleted());
		EXPECT_EQ(ProcessThreadUntilIdle(), 1u);
		EXPECT_TRUE(HighFirst.IsCompleted());
		EXPECT_TRUE(HighSecond.IsCompleted());
	}

	TEST(FGameThreadTaskQueueTests, DirectClaimRetiresCaptureBeforeQueueEntryAndNestedCompletion)
	{
		FTaskSchedulerTestScope Guard;
		ASSERT_TRUE(InitializeTaskScheduler(1));
		ASSERT_TRUE(InitializeGameThreadTaskExecutor());
		Tasks::FTaskEvent Child("Hold nested completion");
		int Runs = 0;
		auto Capture = std::make_shared<int>(0);
		std::weak_ptr<int> Lifetime = Capture;
		auto Target = Tasks::Launch("Claim named body", [&, Owned = std::move(Capture)] {
			++Runs;
			Tasks::AddNested(Child);
		}, Tasks::ETaskPriority::Default, Tasks::EExtendedTaskPriority::GameThreadNormalPri);
		const auto Before = GetGameThreadTaskQueueDiagnostics();
		ASSERT_EQ(Before.QueueDepth, 1u);
		EXPECT_FALSE(Target.Wait(0.005));
		EXPECT_TRUE(Lifetime.expired());
		EXPECT_EQ(Runs, 1);
		const auto Claimed = GetGameThreadTaskQueueDiagnostics();
		EXPECT_EQ(Claimed.QueueDepth, Before.QueueDepth);
		auto Tail = Tasks::Launch("Next normal entry", [] {}, Tasks::ETaskPriority::Default, Tasks::EExtendedTaskPriority::GameThreadNormalPri);
		const auto Pump = ProcessThreadUntilIdle();
		EXPECT_EQ(Pump, 2u);
		EXPECT_TRUE(Tail.IsCompleted());
		EXPECT_FALSE(Target.IsCompleted());
		Child.Trigger();
		EXPECT_TRUE(Target.Wait());
		EXPECT_EQ(Runs, 1);
		const auto Drained = GetGameThreadTaskQueueDiagnostics();
		EXPECT_EQ(Drained.QueueDepth, 0u);
	}

	TEST(FGameThreadTaskQueueTests, MixedBacklogRetiresOnceAcrossMainPumpAndShutdown)
	{
		FTaskSchedulerTestScope Guard;
		constexpr uint32 Count = 512;
		constexpr uint32 MainCount = Count / 2;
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
				using enum Tasks::EExtendedTaskPriority;
				constexpr std::array Priorities{GameThreadHiPri, GameThreadNormalPriLocalQueue, GameThreadNormalPri,
					GameThreadHiPriLocalQueue, GameThreadNormalPri, GameThreadNormalPriLocalQueue};
				Handles.push_back(Tasks::Launch("Backlog entry", [&, Index] {
					Order.push_back(Index);
					if (Index % 2 && Cancellation.IsCanceled()) ++SkippedWork;
				}, Tasks::ETaskPriority::Default, Priorities[Index % Priorities.size()]));
			}
			if (RequestCancellation) Cancellation.Cancel();
			for (uint32 QueueIndex : {0u, 1u})
			{
				for (uint32 Index = QueueIndex; Index < Count; Index += 2)
					if (Index % 3 == 0) Expected.push_back(Index);
				for (uint32 Index = QueueIndex; Index < Count; Index += 2)
					if (Index % 3 != 0) Expected.push_back(Index);
			}

			EXPECT_EQ(GetGameThreadTaskQueueDiagnostics().QueueDepth, Count);
			EXPECT_EQ(ProcessThreadUntilIdle(), MainCount);
			EXPECT_EQ(Order.size(), MainCount);
			EXPECT_EQ(GetGameThreadTaskQueueDiagnostics().QueueDepth, Count - MainCount);

			ShutdownTaskSystem();
			EXPECT_EQ(Order, Expected);
			EXPECT_EQ(SkippedWork, RequestCancellation ? Count / 2 : 0u);
			for (const auto& Handle : Handles) EXPECT_TRUE(Handle.IsCompleted());
		}
	}

	TEST(FGameThreadTaskQueueTests, DepthCountsOnlyReadyEntriesAcrossRepeatedBatches)
	{
		FTaskSchedulerTestScope Guard;
		ASSERT_TRUE(InitializeTaskScheduler(1));
		ASSERT_TRUE(InitializeGameThreadTaskExecutor());
		for (uint32 BatchSize : {6u, 3u})
		{
			Tasks::FTaskEvent Gate("Release Game callbacks");
			uint32 Runs = 0;
			for (uint32 Index = 0; Index < BatchSize; ++Index)
				Tasks::Launch("Deferred Game callback", [&] { ++Runs; }, Gate,
					Tasks::ETaskPriority::Default, Tasks::EExtendedTaskPriority::GameThreadNormalPri);
			EXPECT_EQ(BatchSize, GetTrackedTaskCount(Tasks::ETaskThread::GameThread));
			EXPECT_EQ(0u, GetGameThreadTaskQueueDiagnostics().QueueDepth);
			Gate.Trigger();
			EXPECT_EQ(BatchSize, GetGameThreadTaskQueueDiagnostics().QueueDepth);
			EXPECT_EQ(BatchSize, ProcessThreadUntilIdle());
			EXPECT_EQ(BatchSize, Runs);
			EXPECT_EQ(0u, GetGameThreadTaskQueueDiagnostics().QueueDepth);
		}
	}

	TEST(FGameThreadTaskQueueTests, UntilIdleProcessesWorkEnqueuedByACallback)
	{
		FTaskSchedulerTestScope Guard;
		ASSERT_TRUE(InitializeTaskScheduler(1));
		ASSERT_TRUE(InitializeGameThreadTaskExecutor());
		bool RanFollowup = false;
		auto First = Tasks::Launch("First callback", [&] {
			Tasks::Launch("Followup", [&] { RanFollowup = true; }, Tasks::ETaskPriority::Default, Tasks::EExtendedTaskPriority::GameThreadNormalPri);
		}, Tasks::ETaskPriority::Default, Tasks::EExtendedTaskPriority::GameThreadNormalPri);
		EXPECT_EQ(ProcessThreadUntilIdle(), 2u);
		EXPECT_TRUE(First.IsCompleted());
		EXPECT_TRUE(RanFollowup);
	}

	TEST(FGameThreadTaskQueueTests, ShutdownFromGameCallbackPreservesNestedCompletion)
	{
		FTaskSchedulerTestScope Guard;
		ASSERT_TRUE(InitializeTaskScheduler(1));
		ASSERT_TRUE(InitializeGameThreadTaskExecutor());
		Tasks::FTask Root = Tasks::Launch("DeferredFailureRoot", []() {});
		ASSERT_TRUE(Root.Wait());

		Tasks::FTaskEvent Child("DeferredFailureNestedGate");
		Tasks::FTask Failed = Tasks::Launch("DeferredFailure", [&Child]() {
			Tasks::AddNested(Child);
			ShutdownTaskSystem();
			EXPECT_TRUE(IsTaskSchedulerRunning());
		}, Root, Tasks::ETaskPriority::Default, Tasks::EExtendedTaskPriority::GameThreadNormalPri);
		EXPECT_EQ(1u, ProcessThreadUntilIdle());
		EXPECT_FALSE(Failed.IsCompleted());
		Child.Trigger();
		EXPECT_TRUE(Failed.Wait());
	}

	TEST(FGameThreadTaskQueueTests, CrossExecutorDrainLeavesEveryHandleTerminal)
	{
		FTaskSchedulerTestScope Guard;
		ASSERT_TRUE(InitializeTaskScheduler(1));
		ASSERT_TRUE(InitializeGameThreadTaskExecutor());

		FThreadEvent DrainRootStarted;
		FThreadEvent ReleaseDrainRoot;
		Tasks::FTask DrainRoot = Tasks::Launch("CrossDrainRoot", [&]() {
			DrainRootStarted.Trigger();
			ReleaseDrainRoot.Wait();
		});

		std::atomic<bool> bDrainRan = false;

		Tasks::FTask DrainTail = Tasks::Launch("CrossDrainTail", [&]() {
			bDrainRan = true;
			EXPECT_FALSE(InitializeTaskScheduler(1));
			EXPECT_DEATH({ (void)Tasks::Launch("RejectedShutdownRoot", []() {}); }, "");
		}, DrainRoot, Tasks::ETaskPriority::Default, Tasks::EExtendedTaskPriority::GameThreadNormalPri);
		ASSERT_TRUE(DrainRootStarted.WaitFor(1.0));
		std::thread Releaser([&]() { ReleaseDrainRoot.Trigger(); });
		ShutdownTaskScheduler();
		Releaser.join();
		EXPECT_TRUE(DrainRoot.IsCompleted());
		EXPECT_TRUE(DrainTail.IsCompleted());
		EXPECT_TRUE(bDrainRan.load());
		const auto Uninstalled = GetGameThreadTaskQueueDiagnostics();
		EXPECT_FALSE(Uninstalled.bInstalled);
		EXPECT_FALSE(Uninstalled.bAccepting);
		EXPECT_EQ(0u, Uninstalled.QueueDepth);

		ASSERT_TRUE(InitializeTaskScheduler(1));
		ASSERT_TRUE(InitializeGameThreadTaskExecutor());
		const auto Reinstalled = GetGameThreadTaskQueueDiagnostics();
		EXPECT_TRUE(Reinstalled.bInstalled);
		EXPECT_TRUE(Reinstalled.bAccepting);
		EXPECT_EQ(0u, Reinstalled.QueueDepth);
		Tasks::FTask RestartedRoot = Tasks::Launch("RestartedRoot", []() {});
		ASSERT_TRUE(RestartedRoot.Wait());

		bool bReinstalledCallbackRan = false;
		Tasks::FTask Tail = Tasks::Launch("ReinstalledQueueTail", [&] { bReinstalledCallbackRan = true; }, RestartedRoot, Tasks::ETaskPriority::Default, Tasks::EExtendedTaskPriority::GameThreadNormalPriLocalQueue);
		ASSERT_FALSE(Tail.IsCompleted());
		EXPECT_EQ(1u, GetGameThreadTaskQueueDiagnostics().QueueDepth);

		ShutdownTaskSystem();
		EXPECT_TRUE(Tail.IsCompleted());
		EXPECT_TRUE(bReinstalledCallbackRan);
	}

	TEST(FGameThreadTaskQueueTests, DeferredCallbacksPreserveAccounting)
	{
		FTaskSchedulerTestScope Guard;
		ASSERT_TRUE(InitializeTaskScheduler(1));
		ASSERT_TRUE(InitializeGameThreadTaskExecutor());
		Tasks::FTask Root = Tasks::Launch("DeferredAccountingRoot", []() {});
		ASSERT_TRUE(Root.Wait());

		constexpr uint32 CallbackCount = 16;
		std::atomic<uint32> ExecutedCount = 0;
		std::vector<Tasks::FTask> Handles;
		Handles.reserve(CallbackCount);
		for (uint32 Index = 0; Index < CallbackCount; ++Index)
		{

			Handles.emplace_back(Tasks::Launch("DeferredAccountingCallback", [&]() {
				ExecutedCount.fetch_add(1, std::memory_order::acq_rel);
			}, Root, Tasks::ETaskPriority::Default, Tasks::EExtendedTaskPriority::GameThreadNormalPri));
		}

		const FGameThreadTaskQueueDiagnostics BeforePump = GetGameThreadTaskQueueDiagnostics();
		ASSERT_EQ(CallbackCount, BeforePump.QueueDepth);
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
		FTaskSchedulerTestScope Guard;

		EXPECT_DEATH({ (void)Tasks::Launch("RejectedTask", []() {}); }, "");
	}
	TEST(FTaskDiagnosticsTests, NodeOwnsResultStorageBeforeExecutionAndAfterCompletion)
	{
		FTaskSchedulerTestScope Guard;
		ASSERT_TRUE(InitializeTaskScheduler(1));
		Tasks::FTaskEvent Gate("ResultOwnershipGate");
		EXPECT_EQ(GetTrackedTaskCount(), 0u);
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

	TEST(FTaskDiagnosticsTests, ErasedHandlesReleaseResultsAcrossWorkerRestart)
	{
		FTaskSchedulerTestScope Guard;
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
