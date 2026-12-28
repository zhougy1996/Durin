#include "Tasks/Task.h"
#include "Tasks/TaskConcurrencyLimiter.h"
#include "Tasks/TaskScheduler.h"
#include "Tasks/Pipe.h"
#include "TaskLifecycleTestSupport.h"
#include "HAL/PlatformLTS.h"
#include "Threading/ThreadEvent.h"
#include "Threading/RunnableThread.h"

#include <barrier>
#include <latch>

namespace Durin
{
	TEST_F(FTaskCloseTests, BackgroundGroupHonorsAllFiveLanesAndInheritedPriority)
	{
		using enum Tasks::ETaskPriority;
		ASSERT_TRUE(InitializeTaskScheduler({.NumBackgroundWorkers = 1, .OversubscriptionRatio = 1.0f}));
		FThreadEvent Busy, Release, Drained;
		Tasks::Launch("Hold background worker", [&] { Busy.Trigger(); EXPECT_TRUE(Release.WaitFor(5)); });
		EXPECT_TRUE(Busy.WaitFor(2));
		std::vector<Tasks::ETaskPriority> Order, ChildOrder;
		std::vector<Tasks::FTaskEvent> ChildGates;
		const std::array Expected{High, Normal, BackgroundHigh, BackgroundNormal, BackgroundLow};
		for (auto Priority : Expected | std::views::reverse)
		{
			Tasks::Launch("Check lane", [&, Priority] {
				EXPECT_TRUE(IsInWorkerThread());
				auto& Gate = ChildGates.emplace_back("Inheritance");
				Tasks::Launch("Inherit", [&, Priority] { ChildOrder.push_back(Priority); }, Gate, Inherit);
				Order.push_back(Priority);
				if (Order.size() == Expected.size())
				{
					for (auto& ChildGate : ChildGates) ChildGate.Trigger();
					Drained.Trigger();
				}
			}, Priority == Normal ? Inherit : Priority);
		}
		Release.Trigger();
		EXPECT_TRUE(Drained.WaitFor(5));
		ShutdownTaskScheduler();
		EXPECT_TRUE(std::ranges::equal(Order, Expected));
		EXPECT_TRUE(std::ranges::equal(ChildOrder, Expected));
	}

	TEST_F(FTaskCloseTests, ForegroundWorkersLeaveBackgroundWorkForTheBackgroundGroup)
	{
		using enum Tasks::ETaskPriority;
		ASSERT_TRUE(InitializeTaskScheduler({.NumForegroundWorkers = 1, .NumBackgroundWorkers = 1, .OversubscriptionRatio = 1.0f}));
		FThreadEvent Busy, Release, ForegroundRan, BackgroundRan;
		auto Blocker = Tasks::Launch("Hold background group", [&] {
			Busy.Trigger();
			EXPECT_TRUE(Release.WaitFor(5));
		}, BackgroundNormal);
		EXPECT_TRUE(Busy.WaitFor(2));
		auto Background = Tasks::Launch("Background work", [&] {
			EXPECT_TRUE(IsInWorkerThread());
			BackgroundRan.Trigger();
		}, BackgroundHigh);
		auto Foreground = Tasks::Launch("Foreground work", [&] {
			EXPECT_TRUE(IsInWorkerThread());
			ForegroundRan.Trigger();
		}, Normal);
		EXPECT_TRUE(ForegroundRan.WaitFor(2));
		EXPECT_FALSE(BackgroundRan.IsTriggered());
		Release.Trigger();
		EXPECT_TRUE(BackgroundRan.WaitFor(2));
		ShutdownTaskScheduler();
	}

	TEST_F(FTaskCloseTests, ForegroundOnlyConfigurationRejectsUnserviceableBackgroundWork)
	{
		ASSERT_TRUE(InitializeTaskScheduler({.NumForegroundWorkers = 1}));
		EXPECT_DEATH(Tasks::Launch("No background workers", [] {}, Tasks::ETaskPriority::BackgroundNormal),
			"Background priority requires a background Worker group");
	}

	TEST_F(FTaskCloseTests, BlockingWakesBoundedStandbyInTheSameGroup)
	{
		for (bool Background : {false, true})
		{
			ASSERT_TRUE(InitializeTaskScheduler({.NumForegroundWorkers = Background ? 0u : 1u,
				.NumBackgroundWorkers = Background ? 1u : 0u, .OversubscriptionRatio = 2.0f}));
			const auto Priority = Background ? Tasks::ETaskPriority::BackgroundLow : Tasks::ETaskPriority::High;
			Tasks::FTaskEvent Release("Resume original worker");
			FThreadEvent Busy, SecondStarted, ReleaseSecond, ThirdRan;
			FThreadEvent Resumed, ProbeRan;
			// Hold both workers without requesting any further compensation.
			std::latch FinishOriginal(1), FinishThird(1);
			auto Original = Tasks::Launch("Block on task", [&] {
				Busy.Trigger();
				EXPECT_TRUE(Release.Wait(5));
				Resumed.Trigger();
				FinishOriginal.wait();
			}, Priority);
			EXPECT_TRUE(Busy.WaitFor(2));
			auto Second = Tasks::Launch("Use remaining capacity", [&] {
				SecondStarted.Trigger();
				EXPECT_TRUE(ReleaseSecond.WaitFor(5));
			}, Priority);
			EXPECT_TRUE(SecondStarted.WaitFor(2));
			auto Third = Tasks::Launch("Beyond group capacity", [&] {
				ThirdRan.Trigger();
				FinishThird.wait();
			}, Priority);
			EXPECT_FALSE(ThirdRan.WaitFor(0.02));
			ReleaseSecond.Trigger();
			EXPECT_TRUE(ThirdRan.WaitFor(2));
			Release.Trigger();
			EXPECT_TRUE(Resumed.WaitFor(2));

			// Once the original wait ends, the standby must park before taking more work.
			Tasks::Launch("After compensation", [&] { ProbeRan.Trigger(); }, Priority);
			FinishThird.count_down();
			EXPECT_TRUE(Third.Wait(2));
			EXPECT_FALSE(ProbeRan.WaitFor(0.05));
			FinishOriginal.count_down();
			EXPECT_TRUE(ProbeRan.WaitFor(2));
			ShutdownTaskScheduler();
			EXPECT_TRUE(Original.IsCompleted() && Second.IsCompleted() && Third.IsCompleted());
		}
	}

	TEST_F(FTaskCloseTests, WaitClaimsWorkerBodyWhilePublisherReleasesFinalPrerequisite)
	{
		ASSERT_TRUE(InitializeTaskScheduler({.NumBackgroundWorkers = 1, .OversubscriptionRatio = 1.0f}));
		FThreadEvent Started, Resume;
		auto Blocker = Tasks::Launch("Occupy worker", [&] { Started.Trigger(); EXPECT_TRUE(Resume.WaitFor(10)); });
		EXPECT_TRUE(Started.WaitFor(2));
		std::atomic<int> Runs = 0;
		constexpr int Iterations = 16;
		for (int Iteration = 0; Iteration < Iterations; ++Iteration)
		{
			Tasks::FTaskEvent Gate("Final worker prerequisite");
			auto Task = Tasks::Launch("Racing worker delivery", [&] {
				++Runs;
			}, Gate);
			std::barrier Start(2);
			std::thread Publisher([&] { Start.arrive_and_wait(); Gate.Trigger(); });
			Start.arrive_and_wait();
			EXPECT_TRUE(Task.Wait(2));
			Publisher.join();
		}
		EXPECT_EQ(Runs.load(), Iterations);
		Resume.Trigger();
		ShutdownTaskScheduler();
		EXPECT_EQ(Runs.load(), Iterations);
	}

	TEST_F(FTaskCloseTests, EqualPrioritySubmissionsFromDifferentSourcesDrainExactlyOnce)
	{
		ASSERT_TRUE(InitializeTaskScheduler({.NumBackgroundWorkers = 1, .OversubscriptionRatio = 1.0f}));
		FThreadEvent Started, Release;
		std::array<std::atomic<int>, 3> Runs{};
		auto Parent = Tasks::Launch("Hold worker", [&] { Started.Trigger(); EXPECT_TRUE(Release.WaitFor(5)); });
		EXPECT_TRUE(Started.WaitFor(2));
		std::thread Producer([&] {
			Tasks::Launch("External submission", [&] { ++Runs[0]; });
		});
		Producer.join();
		Tasks::Launch("Game submission", [&] { ++Runs[1]; });
		Tasks::Launch("Worker successor", [&] { ++Runs[2]; }, Parent);
		Release.Trigger();
		ShutdownTaskScheduler();
		for (const auto& Run : Runs) EXPECT_EQ(Run.load(), 1);
	}

	TEST_F(FTaskCloseTests, ReadySuccessorsCanOverlapWhenAnotherWorkerBecomesAvailable)
	{
		ASSERT_TRUE(InitializeTaskScheduler({.NumBackgroundWorkers = 2, .OversubscriptionRatio = 1.0f}));
		FThreadEvent Busy, ReleaseWorker, ReleaseParent, ParentRunning, HighStarted, LowRan;
		Tasks::Launch("Hold second worker", [&] { Busy.Trigger(); EXPECT_TRUE(ReleaseWorker.WaitFor(5)); });
		EXPECT_TRUE(Busy.WaitFor(2));
		auto Parent = Tasks::Launch("Publish successors", [&] {
			ParentRunning.Trigger();
			EXPECT_TRUE(ReleaseParent.WaitFor(5));
		});
		EXPECT_TRUE(ParentRunning.WaitFor(2));

		// The first successor can stay local. Keep its owner busy with higher-priority work.
		std::atomic<int> Runs = 0;
		auto Low = Tasks::Launch("Stealable successor", [&] {
			++Runs;
			EXPECT_TRUE(HighStarted.IsTriggered());
			LowRan.Trigger();
		}, Parent, Tasks::ETaskPriority::BackgroundLow);
		auto High = Tasks::Launch("Occupy publishing worker", [&] {
			++Runs;
			HighStarted.Trigger();
			EXPECT_TRUE(LowRan.WaitFor(5));
		}, Parent, Tasks::ETaskPriority::High);
		ReleaseParent.Trigger();
		EXPECT_TRUE(HighStarted.WaitFor(2));
		ReleaseWorker.Trigger();
		EXPECT_TRUE(LowRan.WaitFor(2));
		ShutdownTaskScheduler();
		EXPECT_TRUE(Low.IsCompleted() && High.IsCompleted());
		EXPECT_EQ(Runs.load(), 2);
	}

	TEST_F(FTaskCloseTests, ConcurrentGlobalSubmissionsRetireOnceAcrossQueueSegments)
	{
		ASSERT_TRUE(InitializeTaskScheduler(4));
		constexpr size_t Producers = 4, PerProducer = 4096;
		std::vector<std::atomic<uint32>> Runs(Producers * PerProducer);
		std::barrier Start(Producers);
		std::array<Tasks::FTask, Producers> Tails;
		std::array<std::thread, Producers> Threads;
		for (size_t Producer = 0; Producer < Producers; ++Producer)
		{
			Threads[Producer] = std::thread([&, Producer] {
				Start.arrive_and_wait();
				for (size_t Offset = 0; Offset < PerProducer; ++Offset)
				{
					auto Task = Tasks::Launch("External delivery", [&, Index = Producer * PerProducer + Offset] { ++Runs[Index]; });
					if (Offset + 1 == PerProducer) Tails[Producer] = std::move(Task);
				}
			});
		}
		for (auto& Thread : Threads) Thread.join();
		ShutdownTaskScheduler();
		for (const auto& Tail : Tails)
		{
			EXPECT_TRUE(Tail.IsValid());
			EXPECT_TRUE(Tail.IsCompleted());
		}
		EXPECT_TRUE(std::ranges::all_of(Runs, [](const auto& Count) { return Count.load() == 1; }));
	}

	TEST_F(FTaskCloseTests, GameThreadWorkerSubmissionsDrainBeyondLocalQueueCapacity)
	{
		ASSERT_TRUE(InitializeTaskScheduler({.NumBackgroundWorkers = 1, .OversubscriptionRatio = 1.0f}));
		FThreadEvent Busy, ReleaseWorker;
		Tasks::Launch("Hold worker", [&] { Busy.Trigger(); EXPECT_TRUE(ReleaseWorker.WaitFor(5)); });
		EXPECT_TRUE(Busy.WaitFor(2));
		constexpr uint32 Count = 1500;
		std::array<std::atomic<uint32>, Count> Runs{};
		for (uint32 Index = 0; Index < Count; ++Index)
			Tasks::Launch("Queued delivery", [&, Index] { ++Runs[Index]; });
		EXPECT_TRUE(std::ranges::all_of(Runs, [](const auto& N) { return N.load() == 0; }));
		ReleaseWorker.Trigger();
		ShutdownTaskScheduler();
		EXPECT_TRUE(std::ranges::all_of(Runs, [](const auto& N) { return N.load() == 1; }));
	}

	TEST_F(FTaskCloseTests, ClaimedWorkerDeliveryKeepsResultAliveUntilDrain)
	{
		ASSERT_TRUE(InitializeTaskScheduler({.NumBackgroundWorkers = 1, .OversubscriptionRatio = 1.0f}));
		FThreadEvent Busy, Resume;
		Tasks::Launch("Occupy worker", [&] { Busy.Trigger(); EXPECT_TRUE(Resume.WaitFor(5)); });
		EXPECT_TRUE(Busy.WaitFor(2));

		std::weak_ptr<int> Result;
		std::atomic<int> Runs = 0;
		{
			auto Task = Tasks::Launch("Tracked delivery", [&] {
				++Runs;
				return std::make_shared<int>(42);
			});
			EXPECT_TRUE(Task.Wait(1));
			if (Task.IsCompleted()) Result = Task.GetResult();
		}
		EXPECT_FALSE(Result.expired());
		Resume.Trigger();
		ShutdownTaskScheduler();
		EXPECT_TRUE(Result.expired());
		EXPECT_EQ(Runs.load(), 1);
	}

	TEST_F(FTaskCloseTests, DeepNestedTasksRetireCapturesBeforeShutdownCompletes)
	{
		ASSERT_TRUE(InitializeTaskScheduler(2));
		constexpr uint32 Depth = 2048;
		std::atomic<uint32> Retired = 0;
		struct FOwner { std::atomic<uint32>& Count; ~FOwner() { ++Count; } };
		Tasks::FTaskEvent Gate("NestedChainGate");
		Tasks::FTask Current = Gate;
		for (uint32 Index = 0; Index < Depth; ++Index)
		{
			Current = Tasks::Launch("NestedChain", [Child = Current,
				Owner = std::shared_ptr<FOwner>(new FOwner{Retired})] {
				Tasks::AddNested(Child);
			});
		}
		EXPECT_FALSE(Current.IsCompleted());
		// Bodies may release captures before their nested completion dependencies.
		Gate.Trigger();
		EXPECT_TRUE(Current.Wait());
		ShutdownTaskScheduler();
		EXPECT_EQ(Retired.load(), Depth);
	}

	namespace
	{
		template<typename T> concept CHasTaskResult = requires(const T& Task) { Task.GetResult(); };
		template<typename T> concept CHasSharedTaskResult = requires(const T& Task) { Task.GetResultShared(); };
	}
	static_assert(!CHasTaskResult<Tasks::TTask<void>>);
	static_assert(!CHasSharedTaskResult<Tasks::TTask<int>>);
	static_assert(CHasTaskResult<Tasks::TTask<std::monostate>>);

	TEST_F(FTaskCloseTests, VoidTasksPublishOnlyAfterCaptureAndNestedRetirement)
	{
		ASSERT_TRUE(InitializeTaskScheduler(1));
		ASSERT_TRUE(InitializeGameThreadTaskExecutor());
		Tasks::FTaskEvent Gate("VoidNestedGate");
		auto Capture = std::make_shared<int>(42);
		std::weak_ptr<int> WeakCapture = Capture;
		auto Parent = Tasks::Launch("VoidParent", [Capture = std::move(Capture), Gate] { Tasks::AddNested(Gate); },
			Tasks::ETaskPriority::Default, Tasks::EExtendedTaskPriority::GameThreadNormalPri);
		EXPECT_FALSE(Parent.TryRetractAndExecute());
		EXPECT_TRUE(WeakCapture.expired());
		EXPECT_FALSE(Parent.IsCompleted());
		Gate.Trigger();
		EXPECT_TRUE(Parent.Wait());
	}

	TEST_F(FTaskCloseTests, RegisteredSubsequentsUnlockAfterCallersReleaseTheirHandles)
	{
		ASSERT_TRUE(InitializeTaskScheduler(1));
		Tasks::FTaskEvent Gate("Last prerequisite");
		FThreadEvent Ran;
		std::atomic<int> Calls = 0;
		std::weak_ptr<int> Capture;
		{
			Tasks::FTaskEvent Event("Triggered subsequent");
			Event.AddPrerequisites(Gate);
			auto Value = std::make_shared<int>(1);
			Capture = Value;
			auto Task = Tasks::Launch("Detached subsequent", [&, Value = std::move(Value)] { Calls += *Value; Ran.Trigger(); }, Event);
			Event.Trigger();
			// Consume the task's owning prerequisite link before dropping both handles.
			EXPECT_FALSE(Task.TryRetractAndExecute());
		}
		EXPECT_EQ(Calls.load(), 0);
		EXPECT_FALSE(Capture.expired());
		Gate.Trigger();
		EXPECT_TRUE(Ran.WaitFor(2));
		ShutdownTaskScheduler();
		EXPECT_EQ(Calls.load(), 1);
		EXPECT_TRUE(Capture.expired());
	}

	TEST_F(FTaskCloseTests, DetachedParentRetainsResultUntilLastNestedUnlock)
	{
		ASSERT_TRUE(InitializeTaskScheduler(1));
		Tasks::FTaskEvent Child("Last nested task");
		std::weak_ptr<int> Result;
		{
			auto Parent = Tasks::Launch("Detached parent", [&] {
				Tasks::AddNested(Child);
				auto Value = std::make_shared<int>(17);
				Result = Value;
				return Value;
			}, Tasks::ETaskPriority::Default, Tasks::EExtendedTaskPriority::Inline);
			EXPECT_FALSE(Parent.IsCompleted());
		}
		EXPECT_FALSE(Result.expired());
		Child.Trigger();
		EXPECT_TRUE(Result.expired());
		EXPECT_EQ(0u, GetTrackedTaskCount());
	}

	TEST_F(FTaskCloseTests, ShutdownPumpsGameWorkWhileAcceptedWorkerWaits)
	{
		ASSERT_TRUE(InitializeTaskScheduler(1));
		ASSERT_TRUE(InitializeGameThreadTaskExecutor());
		auto GameTask = Tasks::Launch("Game work at shutdown", [] {
			EXPECT_FALSE(IsTaskSchedulerRunning());
		}, Tasks::ETaskPriority::Default, Tasks::EExtendedTaskPriority::GameThreadNormalPri);
		FThreadEvent Entered;
		auto Producer = Tasks::Launch("Worker waits on Game", [&] {
			Entered.Trigger();
			EXPECT_TRUE(GameTask.Wait(5));
		});
		Entered.Wait();
		ShutdownTaskSystem();
		EXPECT_TRUE(Producer.IsCompleted());
		EXPECT_TRUE(GameTask.IsCompleted());
	}

	TEST_F(FTaskCloseTests, LateArrivalsOnBothGameQueuesWakeShutdown)
	{
		ASSERT_TRUE(InitializeTaskScheduler(1));
		ASSERT_TRUE(InitializeGameThreadTaskExecutor());
		Tasks::FTaskEvent MainGate("MainGate"), LocalGate("LocalGate");
		FThreadEvent MainRan, LocalRan;
		auto Main = Tasks::Launch("Late main", [&] { MainRan.Trigger(); }, MainGate,
			Tasks::ETaskPriority::Default, Tasks::EExtendedTaskPriority::GameThreadNormalPri);
		auto Local = Tasks::Launch("Late local", [&] { LocalRan.Trigger(); }, LocalGate,
			Tasks::ETaskPriority::Default, Tasks::EExtendedTaskPriority::GameThreadNormalPriLocalQueue);

		// Limiter retirement wakes shutdown even if an arrival is missed and the wait times out.
		Tasks::FTaskConcurrencyLimiter Limiter(1);
		Limiter.Push("Release both Game lanes", [&](uint32) {
			while (IsTaskSchedulerRunning()) std::this_thread::yield();
			// Let the one-shot shutdown warning expire before the first arrival.
			std::this_thread::sleep_for(std::chrono::milliseconds(150));
			MainGate.Trigger();
			EXPECT_TRUE(MainRan.WaitFor(2));
			std::this_thread::sleep_for(std::chrono::milliseconds(20));
			LocalGate.Trigger();
			EXPECT_TRUE(LocalRan.WaitFor(2));
		});
		ShutdownTaskSystem();
		EXPECT_TRUE(Main.IsCompleted());
		EXPECT_TRUE(Local.IsCompleted());
	}

	TEST_F(FTaskCloseTests, ClosedAdmissionDispatchesEventPublicationAndJoinsDroppedProducerCaptures)
	{
		ASSERT_TRUE(InitializeTaskScheduler(1));
		ASSERT_TRUE(InitializeGameThreadTaskExecutor());
		Tasks::FTaskEvent Signal("EarlyProducerSignal");
		FThreadEvent Started, Release;
		std::atomic<bool> Retired = false;
		struct FRetirement { std::atomic<bool>& Flag; ~FRetirement() { Flag = true; } };
		auto Producer = Tasks::Launch("TrackedProducer", [&, Signal,
			Capture = std::shared_ptr<FRetirement>(new FRetirement{Retired})]() mutable {
			Started.Trigger();
			// Observe the actual admission transition, not a timing approximation.
			while (IsTaskSchedulerRunning()) std::this_thread::yield();
			Signal.Trigger();
			Release.Wait();
		});
		auto Publication = Tasks::Launch("PreadmittedPublication", [&] {
				EXPECT_FALSE(IsTaskSchedulerRunning());
				EXPECT_FALSE(Retired.load());
				Release.Trigger();
			}, Signal, Tasks::ETaskPriority::Default, Tasks::EExtendedTaskPriority::GameThreadNormalPri);
		Started.Wait(); Producer = {};
		ShutdownTaskSystem();
		EXPECT_TRUE(Retired.load());
		EXPECT_TRUE(Publication.IsCompleted());
		EXPECT_EQ(0u, GetTrackedTaskCount());
		EXPECT_EQ(0u, GetWorkerQueueDepth());
	}

	TEST_F(FTaskCloseTests, SharedPayloadOutlivesTaskHandlesAfterShutdown)
	{
		ASSERT_TRUE(InitializeTaskScheduler(2));
		std::atomic<uint32> Retired = 0;
		struct FOwner { std::atomic<uint32>& Count; ~FOwner() { ++Count; } };
		auto Seed = Tasks::Launch("OwnedSeed", [&] { return std::make_shared<FOwner>(Retired); });
		auto Published = Tasks::Launch("RetainView", [Seed] { return Seed.GetResult(); }, Seed);
		ASSERT_TRUE(Published.Wait());
		auto View = Published.GetResult();
		ASSERT_TRUE(View);
		Tasks::FTask Retained = Seed;
		Seed = {}; Published = {};
		ShutdownTaskScheduler();
		EXPECT_EQ(Retired.load(), 0u);
		Retained = {};
		EXPECT_EQ(Retired.load(), 0u);
		View.reset();
		EXPECT_EQ(Retired.load(), 1u);
	}

	TEST_F(FMultiWorkerTaskTests, WideDependenciesKeepAllRegistrations)
	{
		constexpr uint32 Count = 4096;
		Tasks::FTaskEvent Gate("WideGate");
		FThreadEvent Registered;
		std::atomic<uint32> Runs = 0;
		std::vector<Tasks::FTask> Children;
		for (uint32 Index = 0; Index < Count; ++Index)
			Children.push_back(Tasks::Launch("WideChild", [&] { ++Runs; }, Gate));
		auto Parent = Tasks::Launch("WideParent", [&] {
			for (const auto& Child : Children) Tasks::AddNested(Child);
			Registered.Trigger();
		});
		EXPECT_FALSE(Parent.TryRetractAndExecute());
		const bool bRegistered = Registered.WaitFor(5);
		Gate.Trigger();
		EXPECT_TRUE(bRegistered);
		EXPECT_TRUE(Parent.Wait());
		EXPECT_EQ(Runs.load(), Count);
	}

	TEST_F(FSingleWorkerTaskTests, PrerequisiteClosesDuringRegistrationThenTriggerWaitsForLastInput)
	{
		Tasks::FTaskEvent Join("Join"), First("First"), Last("Last");
		std::atomic<int> Runs = 0;
		auto Tail = Tasks::Launch("After join", [&] { ++Runs; }, Join);
		FThreadEvent InBatch, FirstClosed;
		std::thread Signaler([&] {
			InBatch.Wait();
			First.Trigger();
			EXPECT_FALSE(Join.IsCompleted());
			FirstClosed.Trigger();
		});
		const std::array<Tasks::FTask, 5> Handles{First, First, {}, Last, Last};
		int Visits = 0;
		const auto Inputs = std::views::iota(0, 5) | std::views::transform([&](int Index) {
			++Visits;
			if (Index == 1)
			{
				InBatch.Trigger();
				EXPECT_TRUE(FirstClosed.WaitFor(2));
			}
			return Handles[Index];
		});
		Join.AddPrerequisites(Inputs);
		Signaler.join();
		EXPECT_EQ(Visits, 5);
		EXPECT_FALSE(Join.IsCompleted());
		Join.Trigger();
		EXPECT_FALSE(Join.IsCompleted());
		EXPECT_EQ(Runs.load(), 0);
		Last.Trigger();
		EXPECT_TRUE(Tail.Wait(2));
		EXPECT_EQ(Runs.load(), 1);
	}

	TEST_F(FTaskCloseTests, TriggerInsideEventRegistrationViolatesCallerOrdering)
	{
		Tasks::FTaskEvent Join("Join");
		const auto Inputs = std::views::iota(0, 1) | std::views::transform([&](int) {
			Join.Trigger();
			return Tasks::FTask{};
		});
		EXPECT_DEATH(Join.AddPrerequisites(Inputs), "registration must finish before Trigger");
		Join.Trigger();
	}

	TEST_F(FTaskCloseTests, PendingEventRetainsPrerequisiteResultsUntilTriggered)
	{
		ASSERT_TRUE(InitializeTaskScheduler(1));
		for (size_t Count : {1u, 4u})
		{
			Tasks::FTaskEvent Gate("Start producers"), Join("Hold results");
			auto Any = Tasks::Any(Tasks::Prerequisites(Gate));
			std::vector<std::weak_ptr<int>> Results;
			for (size_t Index = 0; Index < Count; ++Index)
			{
				auto Producer = Tasks::Launch("Produce result", [&, Index] {
					auto Value = std::make_shared<int>(static_cast<int>(Index));
					Results.emplace_back(Value);
					return Value;
				}, Gate, Tasks::ETaskPriority::Default, Tasks::EExtendedTaskPriority::Inline);
				Join.AddPrerequisites(Producer);
			}

			EXPECT_FALSE(Any.IsCompleted());
			Gate.Trigger();
			EXPECT_TRUE(Any.IsCompleted());
			EXPECT_EQ(Results.size(), Count);
			for (const auto& Result : Results) EXPECT_FALSE(Result.expired());

			Join.Trigger();
			EXPECT_TRUE(Join.IsCompleted());
			for (const auto& Result : Results) EXPECT_TRUE(Result.expired());
		}
	}

	TEST_F(FTaskCloseTests, RacingCloseDeliversExactlyOneUnlockPerRegisteredSubsequent)
	{
		for (int Iteration = 0; Iteration < 32; ++Iteration)
		{
			Tasks::FTaskEvent Source("Racing close"), Last("Final prerequisite");
			std::vector<Tasks::FTaskEvent> Dependents;
			for (int Index = 0; Index < 12; ++Index)
			{
				auto& Event = Dependents.emplace_back("Dependent");
				Event.AddPrerequisites(Last);
			}
			// Exercise close racing both the first spill and an already expanded list.
			const size_t Initial = Iteration % 2 == 0 ? 1 : 4;
			for (size_t Index = 0; Index < Initial; ++Index) Dependents[Index].AddPrerequisites(Source);
			std::barrier Start(2);
			std::thread Closer([&] {
				Start.arrive_and_wait();
				Source.Trigger();
			});
			Start.arrive_and_wait();
			for (size_t Index = Initial; Index + 1 < Dependents.size(); ++Index)
				Dependents[Index].AddPrerequisites(Source);
			Closer.join();
			Dependents.back().AddPrerequisites(Source);
			for (auto& Event : Dependents)
			{
				Event.Trigger();
				EXPECT_FALSE(Event.IsCompleted()); // A duplicate unlock would consume the final prerequisite.
			}
			Last.Trigger();
			for (const auto& Event : Dependents) EXPECT_TRUE(Event.IsCompleted());
		}
	}


	TEST_F(FTaskCloseTests, WorkerDeliveryAndTargetedClaimExecuteOnce)
	{
		ASSERT_TRUE(InitializeTaskScheduler({.NumBackgroundWorkers = 1, .OversubscriptionRatio = 1.0f}));
		FThreadEvent Busy, Release;
		auto Blocker = Tasks::Launch("Occupy worker", [&] { Busy.Trigger(); Release.WaitFor(5); });
		EXPECT_TRUE(Busy.WaitFor(2));
		for (int Iteration = 0; Iteration < 32; ++Iteration)
		{
			FThreadEvent Claimed, Finish;
			std::atomic<int> Runs = 0;
			auto Task = Tasks::Launch("Contended task", [&] { ++Runs; Claimed.Trigger(); Finish.WaitFor(2); });
			std::barrier Start(2);
			std::thread Claimer([&] { Start.arrive_and_wait(); EXPECT_TRUE(Task.TryRetractAndExecute()); });
			Start.arrive_and_wait();
			EXPECT_TRUE(Claimed.WaitFor(2));
			EXPECT_FALSE(Task.TryRetractAndExecute());
			Finish.Trigger();
			Claimer.join();
			EXPECT_TRUE(Task.IsCompleted());
			EXPECT_EQ(Runs.load(), 1);
		}
		Release.Trigger();
		Blocker.Wait();
	}

	TEST_F(FSingleWorkerTaskTests, LastPrerequisiteAndRetractionClaimTheBodyOnceAcrossNestedCompletion)
	{
		for (int Iteration = 0; Iteration < 64; ++Iteration)
		{
			Tasks::FTaskEvent Left("Left"), Right("Right"), Nested("Nested");
			FThreadEvent BodyReady, ChildReady;
			int LeftValue = 0, RightValue = 0, NestedValue = 0;
			std::atomic<int> Runs = 0;
			auto Parent = Tasks::Launch("Contended claim", [&] {
				++Runs;
				Tasks::AddNested(Nested);
				BodyReady.Trigger();
				EXPECT_TRUE(ChildReady.WaitFor(2));
				return LeftValue + RightValue;
			}, Tasks::Prerequisites(Left, Right));
			std::barrier Start(3);
			std::thread First([&] {
				Start.arrive_and_wait();
				LeftValue = 17;
				Left.Trigger();
			});
			std::thread Last([&] {
				Start.arrive_and_wait();
				RightValue = 25;
				Right.Trigger();
				EXPECT_TRUE(BodyReady.WaitFor(2));
				ChildReady.Trigger();
				NestedValue = 31;
				Nested.Trigger();
			});
			Start.arrive_and_wait();
			const auto Deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
			while (!Parent.TryRetractAndExecute() && std::chrono::steady_clock::now() < Deadline)
				std::this_thread::yield();
			if (Parent.IsCompleted())
			{
				EXPECT_EQ(Parent.GetResult(), 42);
				EXPECT_EQ(NestedValue, 31);
				EXPECT_EQ(Runs.load(), 1);
			}
			else ADD_FAILURE() << "Parent did not complete";
			First.join();
			Last.join();
		}
	}

	TEST_F(FSingleWorkerTaskTests, CompletionPollPublishesBodyAndNestedWritesAcrossRacingRegistration)
	{
		for (int Iteration = 0; Iteration < 32; ++Iteration)
		{
			int BodyValue = 0, NestedValue = 0;
			Tasks::FTaskEvent Last("Last nested dependency"), Join("Racing subsequent");
			auto Parent = Tasks::Launch("Published result", [&] {
				BodyValue = 17;
				Tasks::AddNested(Last);
				return BodyValue + 1;
			});
			std::barrier Start(2);
			std::thread Publisher([&] {
				Start.arrive_and_wait();
				NestedValue = 23;
				Last.Trigger();
			});
			Start.arrive_and_wait();
			Join.AddPrerequisites(Parent);
			Join.Trigger();

			// Read before joining the publisher or calling Wait/GetResult. Completion
			// alone must publish writes on either side of the registration race.
			const Tasks::FTask Observed = Iteration % 2 ? Tasks::FTask(Join) : Tasks::FTask(Parent);
			const auto Deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
			while (!Observed.IsCompleted() && std::chrono::steady_clock::now() < Deadline)
				std::this_thread::yield();
			if (Observed.IsCompleted())
			{
				EXPECT_EQ(BodyValue, 17);
				EXPECT_EQ(NestedValue, 23);
			}
			else ADD_FAILURE() << "Completion was not published";
			Publisher.join();
			EXPECT_EQ(Parent.GetResult(), 18);
			EXPECT_TRUE(Join.Wait(2));
		}
	}

	TEST_F(FTaskCloseTests, ConcurrentRetractionTakesTheEntireEventPrerequisiteBatch)
	{
		ASSERT_TRUE(InitializeTaskScheduler(1));
		ASSERT_TRUE(InitializeGameThreadTaskExecutor());
		const auto Schedule = Tasks::EExtendedTaskPriority::GameThreadNormalPri;
		int Runs = 0;
		auto Earlier = Tasks::Launch("Earlier batch", [&] { ++Runs; }, Tasks::ETaskPriority::Default, Schedule);
		auto First = Tasks::Launch("First in batch", [&] { ++Runs; }, Tasks::ETaskPriority::Default, Schedule);
		auto Last = Tasks::Launch("Last in batch", [&] { ++Runs; }, Tasks::ETaskPriority::Default, Schedule);
		Tasks::FTaskEvent Join("Join");
		Join.AddPrerequisites(Earlier);
		std::barrier FirstRegistered(2);
		const auto Inputs = std::views::iota(0, 3) | std::views::transform([&](int Index) -> Tasks::FTask {
			if (Index == 1) FirstRegistered.arrive_and_wait();
			return Index == 2 ? Last : First;
		});
		std::thread Binder([&] { Join.AddPrerequisites(Inputs); });
		FirstRegistered.arrive_and_wait();
		EXPECT_FALSE(Join.TryRetractAndExecute());
		Binder.join();
		EXPECT_EQ(Runs, 3);
		Join.Trigger();
		EXPECT_TRUE(Join.IsCompleted());
	}

	TEST_F(FMultiWorkerTaskTests, LateEventRegistrationRacingCloseUnlocksItsDependentExactlyOnce)
	{
		for (int Iteration = 0; Iteration < 64; ++Iteration)
		{
			Tasks::FTaskEvent Racing("Racing input"), Gate("Last input"), Join("Late-bound event");
			Join.AddPrerequisites(Gate);
			std::atomic<int> Runs = 0;
			auto Dependent = Tasks::Launch("After join", [&] { ++Runs; }, Join);
			std::barrier Start(2);
			std::thread Closer([&] {
				Start.arrive_and_wait();
				Racing.Trigger();
			});
			Start.arrive_and_wait();
			Join.AddPrerequisites(Racing);
			Join.Trigger();
			Closer.join();
			EXPECT_FALSE(Join.IsCompleted());
			EXPECT_EQ(Runs.load(), 0);
			Gate.Trigger();
			ASSERT_TRUE(Dependent.Wait(2));
			EXPECT_EQ(Runs.load(), 1);
		}
	}

	TEST_F(FTaskCloseTests, EventRegistrationRacesRetractionAndPublishesTheDependentOnce)
	{
		ASSERT_TRUE(InitializeTaskScheduler(1));
		ASSERT_TRUE(InitializeGameThreadTaskExecutor());
		for (int Iteration = 0; Iteration < 64; ++Iteration)
		{
			Tasks::FTaskEvent Join("Late-bound join");
			int Runs = 0;
			auto Child = Tasks::Launch("Game-thread input", [&] { ++Runs; }, Tasks::ETaskPriority::Default, Tasks::EExtendedTaskPriority::GameThreadNormalPri);
			auto Tail = Tasks::Launch("After join", [&] { EXPECT_EQ(++Runs, 2); },
				Join, Tasks::ETaskPriority::Default, Tasks::EExtendedTaskPriority::GameThreadNormalPri);
			std::barrier Start(2);
			std::thread Binder([&] {
				Start.arrive_and_wait();
				Join.AddPrerequisites(Child);
				Join.Trigger();
			});
			Start.arrive_and_wait();
			Join.TryRetractAndExecute();
			if (Iteration % 2 == 0) Child.TryRetractAndExecute();
			Binder.join();
			EXPECT_TRUE(Join.TryRetractAndExecute());
			EXPECT_TRUE(Tail.TryRetractAndExecute());
			EXPECT_EQ(Runs, 2);
		}
	}

	TEST_F(FTaskCloseTests, LaunchReadsPrerequisitesAfterMovingTheBody)
	{
		ASSERT_TRUE(InitializeTaskScheduler(1));
		ASSERT_TRUE(InitializeGameThreadTaskExecutor());
		Tasks::FTaskEvent Original("Original"), Replacement("Replacement");
		std::vector<Tasks::FTask> Inputs{Original};
		Tasks::FTask Single = Original;
		struct FBody
		{
			std::vector<Tasks::FTask>& Inputs;
			Tasks::FTask& Single;
			Tasks::FTask Replacement;
			FBody(std::vector<Tasks::FTask>& InInputs, Tasks::FTask& InSingle, Tasks::FTask Value)
				: Inputs(InInputs), Single(InSingle), Replacement(std::move(Value)) {}
			FBody(FBody&& Other) : Inputs(Other.Inputs), Single(Other.Single), Replacement(Other.Replacement)
			{
				std::vector<Tasks::FTask>{Replacement, Replacement}.swap(Inputs);
				Single = Replacement;
			}
			auto operator()() const -> int { return 42; }
		};
		const auto Schedule = Tasks::EExtendedTaskPriority::GameThreadNormalPri;
		auto FromRange = Tasks::Launch("Reallocated inputs", FBody(Inputs, Single, Replacement), Inputs, Tasks::ETaskPriority::Default, Schedule);
		Single = Original;
		auto FromHandle = Tasks::Launch("Rebound input", FBody(Inputs, Single, Replacement), Single, Tasks::ETaskPriority::Default, Schedule);
		Original.Trigger();
		EXPECT_FALSE(FromRange.TryRetractAndExecute());
		EXPECT_FALSE(FromHandle.TryRetractAndExecute());
		Replacement.Trigger();
		EXPECT_TRUE(FromRange.TryRetractAndExecute());
		EXPECT_TRUE(FromHandle.TryRetractAndExecute());
	}

	TEST_F(FTaskCloseTests, BatchLaunchPublishesOpenInputsWhileSharedPrerequisitesAreRetracted)
	{
		ASSERT_TRUE(InitializeTaskScheduler({.NumBackgroundWorkers = 1, .OversubscriptionRatio = 1.0f}));
		ASSERT_TRUE(InitializeGameThreadTaskExecutor());
		FThreadEvent Started, Release;
		auto Blocker = Tasks::Launch("Hold worker", [&] { Started.Trigger(); Release.Wait(); });
		EXPECT_TRUE(Started.WaitFor(2));

		for (int Iteration = 0; Iteration < 32; ++Iteration)
		{
			constexpr int Count = 64;
			std::atomic<int> Runs = 0;
			std::vector<Tasks::FTask> Shared, Inputs;
			Tasks::FTaskEvent Gate("Last gate");
			auto Last = Tasks::Launch("Game-thread input", [&] { ++Runs; }, Gate, Tasks::ETaskPriority::Default, Tasks::EExtendedTaskPriority::GameThreadNormalPri);
			for (int Index = 0; Index < Count; ++Index)
			{
				Tasks::FTaskEvent Closed("Closed before launch");
				Closed.Trigger();
				Inputs.push_back(Closed);
				Shared.push_back(Tasks::Launch("Shared input", [&] { ++Runs; }));
				Inputs.push_back(Shared.back());
			}
			Inputs.push_back(Last);
			auto Sibling = Tasks::Launch("Retract shared inputs", [] {}, Shared);
			std::barrier Start(2);
			std::thread Helper([&] {
				Start.arrive_and_wait();
				EXPECT_TRUE(Sibling.TryRetractAndExecute());
			});
			Start.arrive_and_wait();
			auto Joined = Tasks::Launch("Batch join", [&] { EXPECT_EQ(++Runs, Count + 2); }, Inputs);
			Helper.join();

			EXPECT_FALSE(Joined.IsCompleted());
			EXPECT_EQ(Runs.load(), Count);
			Gate.Trigger();
			EXPECT_TRUE(Joined.TryRetractAndExecute());
			EXPECT_EQ(Runs.load(), Count + 2);
		}
		Release.Trigger();
		EXPECT_TRUE(Blocker.Wait());
	}

	TEST_F(FTaskCloseTests, PreparedDependenciesDrainAfterProducersStop)
	{
		ASSERT_TRUE(InitializeTaskScheduler({.NumForegroundWorkers = 1, .NumBackgroundWorkers = 1}));
		Tasks::FTaskEvent Gate("PreparationCloseGate");
		constexpr uint32 PerProducer = 128;
		std::atomic<uint32> Runs = 0;
		std::array<std::thread, 4> Producers;
		std::barrier FirstSubmitted(Producers.size() + 1);
		for (auto& Producer : Producers)
			Producer = std::thread([&] {
				for (uint32 Index = 0; Index < PerProducer; ++Index)
				{
					auto Admission = Tasks::Launch("PreparedClose", [&] { ++Runs; }, Gate);
					EXPECT_TRUE(Admission.IsValid());
					if (Index == 0) FirstSubmitted.arrive_and_wait();
				}
			});
		FirstSubmitted.arrive_and_wait();
		EXPECT_EQ(Runs.load(), 0u);
		Gate.Trigger();
		for (auto& Producer : Producers) Producer.join();
		ShutdownTaskScheduler();
		EXPECT_EQ(Runs.load(), Producers.size() * PerProducer);
		EXPECT_EQ(GetTrackedTaskCount(), 0u);
		// A closed event also satisfies a new scheduler lifetime immediately.
		ASSERT_TRUE(InitializeTaskScheduler(1));
		EXPECT_TRUE(Tasks::Launch("AfterPreparedClose", [] {}, Gate).Wait());
	}

	TEST_F(FTaskCloseTests, CombinedWaitInspectionPreservesCyclePrecedenceAndClosedRequirements)
	{
		ASSERT_TRUE(InitializeTaskScheduler(1));
		Tasks::FTaskEvent ClosedUnknown("ClosedUnknown");
		ClosedUnknown.Trigger();
		Tasks::FTaskEvent Gate("KnownProgress");
		Tasks::FTask Tail = Gate;
		for (uint32 Index = 0; Index < 128; ++Index)
			Tail = Tasks::Launch("SharedInspectionGraph", [] {}, Tasks::Prerequisites(Tail, ClosedUnknown));
		auto Observer = Tasks::Launch("CheckClosedRequirements", [&] {
			EXPECT_FALSE(Tail.Wait(0.001));
			Gate.Trigger();
		});
		Observer.Wait();
		EXPECT_TRUE(Tail.Wait(2));

		EXPECT_DEATH({
			Tasks::FTaskEvent Unknown("PendingUnknown");
			Tasks::FTaskEvent Cycle("CycleAndUnknown");
			FThreadEvent Bound;
			auto Parent = Tasks::Launch("CyclePrecedence", [&] {
				Bound.Wait();
				Cycle.Wait(2);
			});
			Cycle.AddPrerequisites(Tasks::Prerequisites(Parent, Unknown));
			Cycle.Trigger();
			Bound.Trigger();
			Parent.Wait();
		}, "Task wait would create a dependency cycle");
	}

	TEST_F(FSingleWorkerTaskTests, CancellationRequestsPreserveDependenciesBodiesAndResults)
	{
		for (bool CancelBeforeLaunch : {false, true})
		{
			Tasks::FCancellationToken Cancellation;
			if (CancelBeforeLaunch) Cancellation.Cancel();
			Tasks::FTaskEvent Gate("Canceled prerequisite");
			uint32 Runs = 0;
			auto Task = Tasks::Launch("Cooperative root", [&] {
				EXPECT_TRUE(Cancellation.IsCanceled());
				++Runs;
				return std::make_unique<int>(42);
			}, Gate);
			if (!CancelBeforeLaunch) Cancellation.Cancel();
			auto Next = Tasks::Launch("Independent dependent", [Task] {
				return *Task.GetResult() + 1;
			}, Task);
			EXPECT_FALSE(Task.Wait(0));
			EXPECT_FALSE(Next.IsCompleted());
			EXPECT_EQ(Runs, 0u);
			Gate.Trigger();
			EXPECT_EQ(Next.GetResult(), 43);
			EXPECT_EQ(Runs, 1u);
			EXPECT_EQ(*Task.GetResult(), 42);
		}
	}

	TEST_F(FSingleWorkerTaskTests, NestedParentRetainsItsValueUntilChildCompletes)
	{
		Tasks::FTaskEvent Gate("CooperativeNestedGate");
		FThreadEvent BodyFinished;
		auto Parent = Tasks::Launch("CooperativeNestedParent", [&] {
			Tasks::AddNested(Gate);
			BodyFinished.Trigger();
			return std::make_unique<int>(17);
		});
		ASSERT_TRUE(BodyFinished.WaitFor(1));

		EXPECT_FALSE(Parent.IsCompleted());
		Gate.Trigger();
		EXPECT_EQ(*Parent.GetResult(), 17);
		EXPECT_TRUE(Parent.IsCompleted());
	}

	TEST_F(FTaskCloseTests, ExplicitCancellationBeforeShutdownDrainsAcceptedWorkerAndDeferredBodies)
	{
		Tasks::FCancellationToken TestCancellation;
		ASSERT_TRUE(InitializeTaskScheduler(1));
		ASSERT_TRUE(InitializeGameThreadTaskExecutor());
		FThreadEvent Started, Resume;
		auto Running = Tasks::Launch("Cooperative shutdown", [&] {
			Started.Trigger();
			EXPECT_TRUE(Resume.WaitFor(5));
			EXPECT_TRUE(TestCancellation.IsCanceled());
		});
		EXPECT_TRUE(Started.WaitFor(2));
		uint32 Runs = 0;
		auto ObserveCancellation = [&] {
			EXPECT_TRUE(TestCancellation.IsCanceled());
			++Runs;
		};
		auto Deferred = Tasks::Launch("Deferred", ObserveCancellation, Tasks::ETaskPriority::Default,
			Tasks::EExtendedTaskPriority::GameThreadNormalPri);
		auto Dependent = Tasks::Launch("Dependent", ObserveCancellation, Deferred);
		TestCancellation.Cancel();
		Resume.Trigger();
		ShutdownTaskSystem();
		EXPECT_EQ(Runs, 2u);
		for (Tasks::FTask Task : {Tasks::FTask(Running), Tasks::FTask(Deferred), Tasks::FTask(Dependent)})
			EXPECT_TRUE(Task.IsCompleted());
		EXPECT_EQ(GetTrackedTaskCount(), 0u);
	}

	TEST_F(FSingleWorkerTaskTests, NestedRetractionReleasesResultPinsAndNotifiesExecutionWaiters)
	{
		for (bool ChildFirst : {false, true})
		{
			Tasks::FTaskEvent Outer("MixedDependencyTarget");
			Tasks::FTaskEvent Gate("MixedDependencyGate");
			Tasks::FTaskEvent ChildGate("MixedChildGate");
			std::weak_ptr<int> Weak;
			{
				auto Value = std::make_shared<int>(42);
				Weak = Value;
				auto Child = Tasks::Launch("PinnedChild", [Value] { return Value; }, ChildGate);
				if (!ChildFirst) Outer.AddPrerequisites(Gate);
				Outer.AddPrerequisites(Child);
				if (ChildFirst) Outer.AddPrerequisites(Gate);
				ChildGate.Trigger();
				ASSERT_TRUE(Child.Wait());
			}
			FThreadEvent DeliveryConsumed;
			auto Fence = Tasks::Launch("After child delivery", [&] { DeliveryConsumed.Trigger(); });
			ASSERT_TRUE(DeliveryConsumed.WaitFor(2));
			EXPECT_FALSE(Weak.expired());
			auto Waiter = Tasks::Launch("MixedDependencyWaiter", [&] {
				EXPECT_TRUE(Weak.expired());
				return 42;
			}, Tasks::Prerequisites(Outer, Gate));
			EXPECT_FALSE(Outer.TryRetractAndExecute());
			EXPECT_FALSE(Outer.TryRetractAndExecute());
			EXPECT_TRUE(Weak.expired());
			Outer.Trigger();
			EXPECT_FALSE(Outer.IsCompleted());
			Gate.Trigger();
			EXPECT_EQ(Waiter.GetResult(), 42);
			EXPECT_TRUE(Outer.IsCompleted());
		}
	}


	TEST_F(FTaskCloseTests, ConcurrentRetractionLeavesNestedWorkForTheThreadExecutingTheParent)
	{
		ASSERT_TRUE(InitializeTaskScheduler({.NumBackgroundWorkers = 1, .OversubscriptionRatio = 1.0f}));
		ASSERT_TRUE(InitializeGameThreadTaskExecutor());
		FThreadEvent WorkerBusy, ReleaseWorker, ChildRegistered, OtherAttemptFinished;
		auto Blocker = Tasks::Launch("Occupy worker", [&] { WorkerBusy.Trigger(); ReleaseWorker.Wait(); });
		EXPECT_TRUE(WorkerBusy.WaitFor(2));
		int ChildRuns = 0;
		auto Parent = Tasks::Launch("Retracted parent", [&] {
			auto Child = Tasks::Launch("Named child", [&] { ++ChildRuns; }, Tasks::ETaskPriority::Default, Tasks::EExtendedTaskPriority::GameThreadNormalPri);
			Tasks::AddNested(Child);
			ChildRegistered.Trigger();
			EXPECT_TRUE(OtherAttemptFinished.WaitFor(2));
		});
		std::thread Other([&] {
			if (ChildRegistered.WaitFor(2)) EXPECT_FALSE(Parent.TryRetractAndExecute());
			else ADD_FAILURE() << "Parent did not register its child";
			OtherAttemptFinished.Trigger();
		});
		const bool Completed = Parent.TryRetractAndExecute();
		Other.join();
		EXPECT_TRUE(Completed);
		EXPECT_EQ(ChildRuns, 1);
		ReleaseWorker.Trigger();
		EXPECT_TRUE(Blocker.Wait());
	}

	TEST_F(FTaskCloseTests, RetractionConsumesPrerequisitesThenChildrenAddedByTheBody)
	{
		ASSERT_TRUE(InitializeTaskScheduler(1));
		ASSERT_TRUE(InitializeGameThreadTaskExecutor());
		const auto Schedule = Tasks::EExtendedTaskPriority::GameThreadNormalPri;
		Tasks::FTaskEvent Gate("Nested completion");
		std::vector<int> Order;
		auto Producer = Tasks::Launch("Producer", [&] { Order.push_back(1); }, Tasks::ETaskPriority::Default, Schedule);
		auto Parent = Tasks::Launch("Parent", [&] {
			Order.push_back(2);
			auto Child = Tasks::Launch("Nested child", [&] { Order.push_back(3); }, Tasks::ETaskPriority::Default, Schedule);
			Tasks::AddNested(Child);
			Tasks::AddNested(Gate);
		}, Producer, Tasks::ETaskPriority::Default, Schedule);
		Producer = {};
		EXPECT_FALSE(Parent.TryRetractAndExecute());
		EXPECT_EQ(Order, (std::vector<int>{1, 2, 3}));
		EXPECT_FALSE(Parent.TryRetractAndExecute());
		Gate.Trigger();
		EXPECT_TRUE(Parent.IsCompleted());
		EXPECT_EQ(Order.size(), 3u);
	}

	TEST_F(FTaskCloseTests, CompletedPrerequisiteIsReleasedWhileAnotherInputStillBlocks)
	{
		ASSERT_TRUE(InitializeTaskScheduler(1));
		ASSERT_TRUE(InitializeGameThreadTaskExecutor());
		Tasks::FTaskEvent Gate("Pending input");
		std::weak_ptr<int> Result;
		Tasks::FTask Dependent;
		{
			auto Producer = Tasks::Launch("Completed input", [] { return std::make_shared<int>(42); },
				Tasks::ETaskPriority::Default, Tasks::EExtendedTaskPriority::GameThreadNormalPri);
			ASSERT_TRUE(Producer.TryRetractAndExecute());
			Result = Producer.GetResult();
			Dependent = Tasks::Launch("Blocked dependent", [] {}, Tasks::Prerequisites(Producer, Gate));
		}
		EXPECT_FALSE(Result.expired());
		EXPECT_EQ(ProcessThreadUntilIdle(), 1u);
		EXPECT_TRUE(Result.expired());
		EXPECT_FALSE(Dependent.TryRetractAndExecute());
		Gate.Trigger();
		EXPECT_TRUE(Dependent.Wait(2));
	}

	TEST_F(FTaskCloseTests, LateBindingAfterRetractionUnlocksDependentsAfterProducerDestruction)
	{
		ASSERT_TRUE(InitializeTaskScheduler(1));
		ASSERT_TRUE(InitializeGameThreadTaskExecutor());
		Tasks::FTaskEvent Ready("Ready"), Gate("Gate"), Leaf("Leaf"), Independent("Independent");
		std::weak_ptr<int> Result;
		Tasks::FTask Join;
		{
			auto Value = std::make_shared<int>(42);
			Result = Value;
			auto Producer = Tasks::Launch("Producer", [Value] { return Value; }, Ready, Tasks::ETaskPriority::Default, Tasks::EExtendedTaskPriority::GameThreadNormalPri);
			Join = Tasks::Launch("Join", [] {}, Tasks::Prerequisites(Producer, Gate));
			Leaf.AddPrerequisites(Join);
			Ready.Trigger();
			EXPECT_FALSE(Join.TryRetractAndExecute());
			EXPECT_TRUE(Producer.IsCompleted());
		}
		EXPECT_FALSE(Result.expired());
		EXPECT_EQ(ProcessThreadUntilIdle(), 1u);
		EXPECT_TRUE(Result.expired());
		EXPECT_FALSE(Leaf.TryRetractAndExecute());
		Independent.AddPrerequisites(Leaf);
		Independent.Trigger();
		Leaf.Trigger();
		EXPECT_FALSE(Independent.IsCompleted());
		Gate.Trigger();
		EXPECT_TRUE(Independent.Wait(2));
	}

	TEST_F(FTaskCloseTests, ConsumedDependenciesNeedExecutorProgress)
	{
		ASSERT_TRUE(InitializeTaskScheduler({.NumBackgroundWorkers = 1, .OversubscriptionRatio = 1.0f}));
		for (bool NestedParent : {false, true})
		{
			Tasks::FTaskEvent Gate("ReadinessGate");
			Tasks::FTaskEvent Event("NestedWaitTarget");
			auto Child = Tasks::Launch("LateReadyChild", [] {}, Tasks::Prerequisites(Gate));
			Tasks::FTask Target;
			if (NestedParent)
			{
				Target = Tasks::Launch("NestedWaitParent", [Child] { Tasks::AddNested(Child); });
			}
			else
			{
				Event.AddPrerequisites(Child);
				Target = Event;
			}
			Event.Trigger();
			FThreadEvent Waiting;
			auto Waiter = Tasks::Launch("OnlyWorkerNodeWaiter", [&] {
				// Neither wait can claim a consumed child when its gate opens.
				EXPECT_FALSE(Target.Wait(0.005));
				Waiting.Trigger();
				EXPECT_FALSE(Target.Wait(0.05));
			});
			EXPECT_TRUE(Waiting.WaitFor(1));
			std::atomic<bool> UnrelatedRan = false;
			auto Unrelated = Tasks::Launch("UnrelatedReadyNode", [&] { UnrelatedRan = true; });
			EXPECT_FALSE(UnrelatedRan.load());
			Gate.Trigger();
			EXPECT_TRUE(Waiter.Wait(3));
			EXPECT_TRUE(Target.Wait(2));
			EXPECT_TRUE(Child.IsCompleted());
			EXPECT_TRUE(Unrelated.Wait(1));
		}
	}

	TEST_F(FTaskCloseTests, ReleasingNestedResultDuringCloseInheritsOuterTaskContext)
	{
		ASSERT_TRUE(InitializeTaskScheduler(1));
		ASSERT_TRUE(InitializeGameThreadTaskExecutor());
		Tasks::FTask Spawned;
		struct FLaunchOnDestruction
		{
			~FLaunchOnDestruction()
			{
				EXPECT_FALSE(Outer.IsAwaitable());
				EXPECT_TRUE(OuterPipe.IsInContext());
				Spawned = Tasks::Launch("From result destructor", [] {});
			}
			const Tasks::FTask& Outer;
			const Tasks::FPipe& OuterPipe;
			Tasks::FTask& Spawned;
		};
		Tasks::FPipe OuterPipe("Outer context");
		Tasks::FTask Outer;
		Outer = OuterPipe.Launch("Outer context", [&] {
			auto Inner = Tasks::Launch("Inner context", [&] {
				Tasks::FTaskEvent StartChild("Run nested result without executor ownership");
				auto Child = Tasks::Launch("Nested result", [&] {
					return std::make_unique<FLaunchOnDestruction>(Outer, OuterPipe, Spawned);
				}, StartChild, Tasks::ETaskPriority::Default, Tasks::EExtendedTaskPriority::Inline);
				Tasks::AddNested(Child);
				StartChild.Trigger();
				EXPECT_TRUE(Child.IsCompleted());
			}, Tasks::ETaskPriority::Default, Tasks::EExtendedTaskPriority::GameThreadNormalPri);
			EXPECT_TRUE(Inner.TryRetractAndExecute());
			EXPECT_TRUE(Spawned.IsValid());
		}, Tasks::ETaskPriority::Default, Tasks::EExtendedTaskPriority::GameThreadNormalPri);
		ASSERT_TRUE(Outer.TryRetractAndExecute());
		ASSERT_TRUE(Spawned.IsValid());
		EXPECT_TRUE(Spawned.Wait());
	}

	TEST_F(FTaskCloseTests, NestedCompletionPublishesResultBeforeRunningInlineDependent)
	{
		ASSERT_TRUE(InitializeTaskScheduler(1));
		ASSERT_TRUE(InitializeGameThreadTaskExecutor());
		Tasks::FTaskEvent Child("Hold parent completion");
		auto Parent = Tasks::Launch("Game thread parent", [&] {
			Tasks::AddNested(Child);
			return 42;
		}, Tasks::ETaskPriority::Default, Tasks::EExtendedTaskPriority::GameThreadNormalPri);
		EXPECT_EQ(ProcessThreadUntilIdle(), 1u);

		const auto BodyThread = FPlatformLTS::GetCurrentThreadId();
		auto Dependent = Tasks::Launch("Observe published parent", [Parent, BodyThread] {
			EXPECT_NE(BodyThread, FPlatformLTS::GetCurrentThreadId());
			EXPECT_TRUE(Parent.IsCompleted());
			return Parent.GetResult();
		}, Parent, Tasks::ETaskPriority::Default, Tasks::EExtendedTaskPriority::Inline);

		const auto Inputs = Tasks::Prerequisites(Parent, Dependent);
		EXPECT_TRUE(Parent.IsAwaitable());
		EXPECT_FALSE(Parent.Wait(0.001));
		EXPECT_EQ(Tasks::WaitAny(Inputs, 0.001), INDEX_NONE);
		EXPECT_FALSE(Dependent.IsCompleted());
		std::thread Publisher([&] { Child.Trigger(); });
		Publisher.join();
		EXPECT_TRUE(Parent.Wait(0));
		EXPECT_TRUE(Dependent.IsCompleted());
		EXPECT_EQ(Dependent.GetResult(), 42);
		EXPECT_EQ(GetTrackedTaskCount(), 0u);
	}

	TEST_F(FTaskCloseTests, DeepNestedClosePropagationUsesBoundedStack)
	{
		constexpr uint32 Count = 8192;
		std::vector<Tasks::FTaskEvent> Events;
		Events.reserve(Count);
		for (uint32 Index = 0; Index < Count; ++Index) Events.emplace_back("DeepClose");
		for (uint32 Index = 0; Index + 1 < Count; ++Index)
		{
			Events[Index].AddPrerequisites(Events[Index + 1]);
			Events[Index].Trigger();
		}
		EXPECT_FALSE(Events.front().IsCompleted());
		Events.back().Trigger();
		for (const auto& Event : Events) ASSERT_TRUE(Event.IsCompleted());
	}
}
