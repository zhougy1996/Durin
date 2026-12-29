#include "TaskLifecycleTestSupport.h"
#include "CoreMinimal.h"
#include <gtest/gtest.h>
#include "Tasks/TaskConcurrencyLimiter.h"
#include "Tasks/TaskScheduler.h"
#include "Threading/ThreadEvent.h"
#include "Tasks/Pipe.h"

namespace Durin
{
	TEST(FTaskConcurrencyLimiterTests, ConcurrentProducersRespectLimitAndAllWorkCompletes)
	{
		FTaskSchedulerTestScope Guard;
		ASSERT_TRUE(InitializeTaskScheduler(6));
		Tasks::FTaskConcurrencyLimiter Limiter(3);
		FThreadEvent Saturated, Release;
		std::atomic<int> Active = 0, Peak = 0, Runs = 0;
		std::array<std::atomic<bool>, 3> Slots{};
		std::array<std::thread, 4> Producers;
		for (auto& Producer : Producers) Producer = std::thread([&] {
			for (int Index = 0; Index < 16; ++Index) Limiter.Push("Limited", [&](uint32 Slot) {
				ASSERT_LT(Slot, Slots.size());
				EXPECT_FALSE(Slots[Slot].exchange(true));
				const int Count = ++Active;
				int Previous = Peak.load();
				while (Count > Previous && !Peak.compare_exchange_weak(Previous, Count)) {}
				if (Count == 3) Saturated.Trigger();
				(void)Release.WaitFor(5);
				++Runs;
				--Active;
				EXPECT_TRUE(Slots[Slot].exchange(false));
			});
		});
		for (auto& Producer : Producers) Producer.join();
		EXPECT_TRUE(Saturated.WaitFor(2));
		EXPECT_EQ(3, Peak.load());
		Release.Trigger();
		EXPECT_TRUE(Limiter.Wait(5));
		EXPECT_EQ(64, Runs.load());
		EXPECT_EQ(3, Peak.load());
		EXPECT_EQ(0, Active.load());
		EXPECT_TRUE(Limiter.IsCompleted());
	}

	TEST(FTaskConcurrencyLimiterTests, FreeSlotsProgressWhileEarlierTaskIsBlocked)
	{
		FTaskSchedulerTestScope Guard;
		ASSERT_TRUE(InitializeTaskScheduler(3));
		Tasks::FTaskConcurrencyLimiter Limiter(2);
		FThreadEvent Started, Release, Tail;
		Limiter.Push("Long", [&](uint32) { Started.Trigger(); (void)Release.WaitFor(5); });
		EXPECT_TRUE(Started.WaitFor(2));
		for (int Index = 0; Index < 32; ++Index) Limiter.Push("Short", [](uint32) {});
		Limiter.Push("Tail", [&](uint32) { Tail.Trigger(); });
		EXPECT_TRUE(Tail.WaitFor(2));
		Release.Trigger();
		EXPECT_TRUE(Limiter.Wait(5));
	}

	TEST(FTaskConcurrencyLimiterTests, HelpedCallbackPreservesPipeAndRestoresGraphParent)
	{
		FTaskSchedulerTestScope Guard;
		ASSERT_TRUE(InitializeTaskScheduler({.NumBackgroundWorkers = 1, .OversubscriptionRatio = 1.0f}));
		Tasks::FPipe Pipe;
		Tasks::FTaskEvent Child("Hold graph parent");
		FThreadEvent Registered;
		auto Parent = Pipe.Launch("Only worker", [&] {
			Tasks::FTaskConcurrencyLimiter Limiter(1);
			Limiter.Push("Help inside pipe", [&](uint32) {
				EXPECT_TRUE(Pipe.IsInContext());
			});
			EXPECT_TRUE(Limiter.Wait());
			EXPECT_TRUE(Pipe.IsInContext());
			Tasks::AddNested(Child);
			Registered.Trigger();
		});
		EXPECT_TRUE(Registered.WaitFor(2));
		EXPECT_FALSE(Parent.IsCompleted());
		Child.Trigger();
		EXPECT_TRUE(Pipe.WaitUntilEmpty(2));
		EXPECT_TRUE(Parent.IsCompleted());
	}

	TEST(FTaskConcurrencyLimiterTests, HelpedCallbackCannotAddNestedToWaitingTask)
	{
		GTEST_FLAG_SET(death_test_style, "threadsafe");
		EXPECT_DEATH({
			FTaskSchedulerTestScope Guard;
			InitializeTaskScheduler(1);
			FThreadEvent Done;
			Tasks::Launch("Only worker", [&] {
				Tasks::FTaskEvent Child("Already completed");
				Child.Trigger();
				Tasks::FTaskConcurrencyLimiter Limiter(1);
				Limiter.Push("No graph parent", [&](uint32) { Tasks::AddNested(Child); });
				Limiter.Wait();
				Done.Trigger();
			});
			Done.WaitFor(5);
		}, "AddNested requires a running task body");
	}

	TEST(FTaskConcurrencyLimiterTests, EarlyDestructionAndCancellationPreserveAcceptedWork)
	{
		FTaskSchedulerTestScope Guard;
		ASSERT_TRUE(InitializeTaskScheduler(2));
		FThreadEvent Started, Release;
		Tasks::FCancellationToken Cancellation;
		std::atomic<int> Runs = 0, Destroyed = 0;
		{
			Tasks::FTaskConcurrencyLimiter Limiter(1);
			Limiter.Push("Blocker", [&](uint32) { Started.Trigger(); (void)Release.WaitFor(5); });
			EXPECT_TRUE(Started.WaitFor(2));
			auto Capture = std::shared_ptr<int>(new int(1), [&](int* Value) { delete Value; ++Destroyed; });
			Limiter.Push("Canceled", [Capture = std::move(Capture), &Runs, &Cancellation](uint32) {
				EXPECT_TRUE(Cancellation.IsCanceled()); ++Runs;
			});
			Limiter.Push("Tail", [&](uint32) { ++Runs; });
			Cancellation.Cancel();
		}
		Release.Trigger();
		ShutdownTaskScheduler();
		EXPECT_EQ(2, Runs.load());
		EXPECT_EQ(1, Destroyed.load());
	}

	TEST_F(FSingleWorkerTaskTests, LimiterPollDoesNotRunWorkAndOwnerCanHelp)
	{
		FThreadEvent Done;
		auto Parent = Tasks::Launch("Only worker", [&] {
			Tasks::FTaskConcurrencyLimiter Limiter(1);
			EXPECT_TRUE(Limiter.IsCompleted());
			int Runs = 0;
			for (int Index = 0; Index < 3; ++Index)
				Limiter.Push("Limited work", [&](uint32) { ++Runs; });

			EXPECT_FALSE(Limiter.IsCompleted());
			EXPECT_FALSE(Limiter.Wait(0));
			EXPECT_EQ(0, Runs);
			EXPECT_TRUE(Limiter.Wait());
			EXPECT_EQ(3, Runs);
			EXPECT_TRUE(Limiter.IsCompleted());
			Done.Trigger();
		});
		EXPECT_TRUE(Done.WaitFor(5));
		EXPECT_TRUE(Parent.Wait());
	}

	TEST(FTaskConcurrencyLimiterTests, ExpeditedBodyInheritsLimiterPriorityAndRestoresWaiterPriority)
	{
		FTaskSchedulerTestScope Guard;
		ASSERT_TRUE(InitializeTaskScheduler({.NumBackgroundWorkers = 1, .OversubscriptionRatio = 1.0f}));
		FThreadEvent Started, Release;
		auto Worker = Tasks::Launch("Occupy worker", [&] {
			Started.Trigger();
			EXPECT_TRUE(Release.WaitFor(5));
		});
		EXPECT_TRUE(Started.WaitFor(2));

		// BackgroundHigh separates the waiter's Normal priority from the limiter's BackgroundNormal.
		std::vector<int> Order;
		Tasks::FTaskConcurrencyLimiter Limiter(1, Tasks::ETaskPriority::BackgroundNormal);
		Limiter.Push("Background work", [&](uint32) {
			Tasks::Launch("Inherit limiter", [&] { Order.push_back(1); }, Tasks::ETaskPriority::Inherit);
		});
		EXPECT_TRUE(Limiter.Wait());
		Tasks::Launch("Inherit waiter", [&] { Order.push_back(2); }, Tasks::ETaskPriority::Inherit);
		Tasks::Launch("Priority marker", [&] { Order.push_back(3); }, Tasks::ETaskPriority::BackgroundHigh);
		Release.Trigger();
		ShutdownTaskScheduler();
		EXPECT_EQ(Order, (std::vector<int>{2, 3, 1}));
	}

	TEST_F(FSingleWorkerTaskTests, LimiterDeadlineStopsHelpingAfterCurrentBody)
	{
		FThreadEvent Done;
		auto Parent = Tasks::Launch("Only worker", [&] {
			Tasks::FTaskConcurrencyLimiter Limiter(1);
			int Runs = 0;
			for (int Index = 0; Index < 2; ++Index)
				Limiter.Push("Slow first claim", [&](uint32) {
					if (++Runs == 1) std::this_thread::sleep_for(std::chrono::milliseconds(40));
				});
			EXPECT_FALSE(Limiter.Wait(0.02));
			EXPECT_EQ(1, Runs);
			EXPECT_TRUE(Limiter.Wait());
			EXPECT_EQ(2, Runs);
			Done.Trigger();
		});
		EXPECT_TRUE(Done.WaitFor(5));
		EXPECT_TRUE(Parent.Wait());
	}

	TEST(FTaskConcurrencyLimiterTests, ConcurrentWaitersRunEachBodyOnceWithWorkerOccupied)
	{
		FTaskSchedulerTestScope Guard;
		ASSERT_TRUE(InitializeTaskScheduler({.NumBackgroundWorkers = 1, .OversubscriptionRatio = 1.0f}));
		FThreadEvent WorkerStarted, ReleaseWorker;
		auto Worker = Tasks::Launch("Occupy worker", [&] {
			WorkerStarted.Trigger();
			EXPECT_TRUE(ReleaseWorker.WaitFor(5));
		});
		EXPECT_TRUE(WorkerStarted.WaitFor(2));

		Tasks::FTaskConcurrencyLimiter Limiter(2);
		std::array<std::atomic<int>, 32> Runs{};
		FThreadEvent BothHelping, ReleasePermits;
		std::atomic<int> StartedBodies = 0;
		for (size_t Index = 0; Index < Runs.size(); ++Index)
		{
			Limiter.Push("Claim slot", [&, Index](uint32) {
				++Runs[Index];
				if (++StartedBodies == 2) BothHelping.Trigger();
				EXPECT_TRUE(ReleasePermits.WaitFor(5));
			});
		}
		std::thread OtherWaiter([&] { EXPECT_TRUE(Limiter.Wait()); });
		std::thread Waiter([&] { EXPECT_TRUE(Limiter.Wait()); });
		EXPECT_TRUE(BothHelping.WaitFor(2));
		EXPECT_EQ(2, StartedBodies.load());
		ReleasePermits.Trigger();
		Waiter.join();
		OtherWaiter.join();
		for (const auto& Run : Runs) EXPECT_EQ(1, Run.load());
		ReleaseWorker.Trigger();
		ShutdownTaskScheduler();
		EXPECT_TRUE(Worker.IsCompleted());
		for (const auto& Run : Runs) EXPECT_EQ(1, Run.load());
	}

	TEST_F(FSingleWorkerTaskTests, ConcurrentWaitersObserveBodyCompletion)
	{
		Tasks::FTaskConcurrencyLimiter Limiter(1);
		FThreadEvent BodyStarted, ReleaseBody;
		std::atomic<int> Runs = 0, Entered = 0;
		Limiter.Push("SharedWait", [Capture = std::make_unique<int>(7), &BodyStarted, &ReleaseBody, &Runs](uint32) {
			EXPECT_EQ(7, *Capture);
			BodyStarted.Trigger();
			(void)ReleaseBody.WaitFor(5);
			++Runs;
		});
		EXPECT_TRUE(BodyStarted.WaitFor(2));
		EXPECT_FALSE(Limiter.Wait(0.01));
		std::array<std::thread, 2> Waiters;
		for (auto& Waiter : Waiters) Waiter = std::thread([&] {
			++Entered;
			EXPECT_TRUE(Limiter.Wait(2));
			EXPECT_EQ(Runs.load(), 1);
		});
		while (Entered.load() != 2) std::this_thread::yield();
		ReleaseBody.Trigger();
		for (auto& Waiter : Waiters) Waiter.join();
		EXPECT_EQ(1, Runs.load());
		EXPECT_TRUE(Limiter.IsCompleted());
	}

	TEST(FTaskConcurrencyLimiterTests, ExplicitCancellationBeforeShutdownDrainsQueuedTasksAndReleasesLimiterState)
	{
		Tasks::FCancellationToken TestCancellation;
		FTaskSchedulerTestScope Guard;
		ASSERT_TRUE(InitializeTaskScheduler(2));
		Tasks::FTaskConcurrencyLimiter Limiter(1);
		FThreadEvent Started;
		std::atomic<int> Runs = 0;
		Limiter.Push("ObserveShutdown", [&](uint32) {
			Started.Trigger();
			while (!TestCancellation.IsCanceled()) std::this_thread::yield();
		});
		EXPECT_TRUE(Started.WaitFor(2));
		for (int Index = 0; Index < 64; ++Index) Limiter.Push("QueuedAtShutdown", [&](uint32) { ++Runs; });
		TestCancellation.Cancel();
		ShutdownTaskScheduler();
		EXPECT_TRUE(Limiter.IsCompleted());
		EXPECT_EQ(64, Runs.load());
	}

}
