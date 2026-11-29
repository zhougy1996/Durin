#include "CoreMinimal.h"
#include <gtest/gtest.h>
#include "CoreGlobals.h"
#include "HAL/PlatformLTS.h"
#include "Threading/TaskConcurrencyLimiter.h"
#include "Threading/ThreadEvent.h"
#include "Threading/TaskPipe.h"

namespace Durin
{
	namespace
	{
		auto EnsureGameThreadForTaskTest() -> void
		{
			if (!GIsGameThreadIdInitialized)
			{
				GGameThreadId = FPlatformLTS::GetCurrentThreadId();
				GIsGameThreadIdInitialized = true;
			}
		}
		class FEngineThreadPoolTestGuard
		{
		public:
			FEngineThreadPoolTestGuard() { EnsureGameThreadForTaskTest(); }
			~FEngineThreadPoolTestGuard() { ShutdownTaskScheduler(); }
		};
	}

	TEST(FTaskConcurrencyLimiterTests, PipeAndPermitWaitsUseQueuedGaugeBeforeExecutorDispatch)
	{
		ShutdownTaskScheduler();
		FEngineThreadPoolTestGuard Guard;
		ASSERT_TRUE(InitializeTaskScheduler(1));
		Tasks::FPipe Pipe;
		Tasks::FTaskConcurrencyLimiter Limiter(1);
		Tasks::FTaskEvent Nested("Hold pipe head"), Ready("Pipe tail prerequisite");
		FThreadEvent HeadStarted, Started, Release;
		auto Head = Pipe.Launch("Pipe head", [&] { Tasks::AddNested(Nested); HeadStarted.Trigger(); });
		EXPECT_TRUE(HeadStarted.WaitFor(2));
		Limiter.Push("Permit holder", [&](uint32) { Started.Trigger(); Release.WaitFor(10); });
		EXPECT_TRUE(Started.WaitFor(2));
		Limiter.Push("Permit waiter", [](uint32) {});
		auto Tail = Pipe.Launch("Pipe tail", [] {}, Ready);
		const auto CategoryId = Tail.GetDiagnostics().AttributionCategoryId;
		auto CheckCounts = [&](uint64 Waiting, uint64 Queued, uint64 Running, uint64 Completed) {
			const auto Snapshot = GetTaskSchedulerDiagnostics();
			const auto Category = std::ranges::find(Snapshot.OwnerCategoryDiagnostics, CategoryId, &FTaskOwnerCategoryDiagnostics::CategoryId);
			ASSERT_NE(Category, Snapshot.OwnerCategoryDiagnostics.end());
			EXPECT_EQ(Waiting, Category->CurrentWaitingCount);
			EXPECT_EQ(Queued, Category->CurrentQueuedCount);
			EXPECT_EQ(Running, Category->CurrentRunningCount);
			EXPECT_EQ(Waiting + Queued + Running, Category->CurrentNonterminalCount);
			EXPECT_EQ(Completed, Category->CompletedCount);
			EXPECT_EQ(4u, Category->AcceptedCount);
		};

		EXPECT_EQ(FTaskDiagnostics::EState::Running, Head.GetDiagnostics().State);
		EXPECT_EQ(FTaskDiagnostics::EState::Waiting, Tail.GetDiagnostics().State);
		CheckCounts(1, 1, 2, 0);
		const auto Snapshot = GetTaskSchedulerDiagnostics();
		const auto Pending = std::ranges::find(Snapshot.NonterminalTasks, "Permit waiter", &FTaskDiagnostics::DebugName);
		if (Pending != Snapshot.NonterminalTasks.end())
		{
			EXPECT_EQ(FTaskDiagnostics::EState::Queued, Pending->State);
			EXPECT_EQ(0u, Pending->DispatchTimeNanoseconds);
		}
		EXPECT_NE(Pending, Snapshot.NonterminalTasks.end());

		Ready.Trigger();
		EXPECT_EQ(FTaskDiagnostics::EState::Queued, Tail.GetDiagnostics().State);
		EXPECT_EQ(0u, Tail.GetDiagnostics().DispatchTimeNanoseconds);
		CheckCounts(0, 2, 2, 0);
		Nested.Trigger();
		EXPECT_TRUE(Head.IsCompleted());
		EXPECT_EQ(FTaskDiagnostics::EState::Queued, Tail.GetDiagnostics().State);
		EXPECT_GT(Tail.GetDiagnostics().DispatchTimeNanoseconds, 0u);
		CheckCounts(0, 2, 1, 1);
		Release.Trigger();
		EXPECT_TRUE(Tail.Wait());
		EXPECT_TRUE(Limiter.Wait(5));
		ShutdownTaskScheduler();
		CheckCounts(0, 0, 0, 4);
	}

	TEST(FTaskConcurrencyLimiterTests, ConcurrentProducersRespectLimitAndAllWorkCompletes)
	{
		ShutdownTaskScheduler();
		FEngineThreadPoolTestGuard Guard;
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
		EXPECT_TRUE(Limiter.Wait(0));
	}

	TEST(FTaskConcurrencyLimiterTests, FreeSlotsProgressWhileEarlierTaskIsBlocked)
	{
		ShutdownTaskScheduler();
		FEngineThreadPoolTestGuard Guard;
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

	TEST(FTaskConcurrencyLimiterTests, BodyCompletionReleasesSlotBeforeNestedCompletion)
	{
		ShutdownTaskScheduler();
		FEngineThreadPoolTestGuard Guard;
		ASSERT_TRUE(InitializeTaskScheduler(2));
		Tasks::FTaskConcurrencyLimiter Limiter(1);
		Tasks::FTaskEvent Nested("LimiterNested");
		FThreadEvent BodyFinished;
		std::atomic<int> Destroyed = 0, Runs = 0;
		auto Capture = std::shared_ptr<int>(new int(1), [&](int* Value) { delete Value; ++Destroyed; });
		Limiter.Push("Parent", [Capture = std::move(Capture), &Nested, &BodyFinished](uint32) {
			Tasks::AddNested(Nested);
			BodyFinished.Trigger();
		});
		EXPECT_TRUE(BodyFinished.WaitFor(2));
		Limiter.Push("AfterBody", [&](uint32) { ++Runs; });
		EXPECT_TRUE(Limiter.Wait(2));
		EXPECT_EQ(1, Runs.load());
		EXPECT_FALSE(Nested.IsCompleted());
		EXPECT_GT(GetTaskSchedulerDiagnostics().CurrentTrackedTaskCount, 0u);
		Nested.Trigger();
		ShutdownTaskScheduler();
		EXPECT_EQ(1, Destroyed.load());
		EXPECT_EQ(0u, GetTaskSchedulerDiagnostics().CurrentTrackedTaskCount);
	}

	TEST(FTaskConcurrencyLimiterTests, SlotAndWaitCompleteBeforeCaptureDestruction)
	{
		ShutdownTaskScheduler();
		FEngineThreadPoolTestGuard Guard;
		ASSERT_TRUE(InitializeTaskScheduler(2));
		Tasks::FTaskConcurrencyLimiter Limiter(1);
		FThreadEvent BodyStarted, ReleaseBody, Destroying, ReleaseCapture;
		std::atomic<int> Destroyed = 0, Runs = 0;
		auto Capture = std::shared_ptr<int>(new int(1), [&](int* Value) {
			Destroying.Trigger();
			(void)ReleaseCapture.WaitFor(5);
			delete Value;
			++Destroyed;
		});
		Limiter.Push("RetiringCapture", [Capture = std::move(Capture), &BodyStarted, &ReleaseBody](uint32) {
			BodyStarted.Trigger();
			(void)ReleaseBody.WaitFor(5);
		});
		EXPECT_TRUE(BodyStarted.WaitFor(2));
		Limiter.Push("NextBody", [&](uint32) { ++Runs; });
		ReleaseBody.Trigger();
		EXPECT_TRUE(Destroying.WaitFor(2));
		EXPECT_TRUE(Limiter.Wait(0.1));
		EXPECT_EQ(1, Runs.load());
		EXPECT_EQ(0, Destroyed.load());
		ReleaseCapture.Trigger();
		ShutdownTaskScheduler();
		EXPECT_EQ(1, Destroyed.load());
	}

	TEST(FTaskConcurrencyLimiterTests, EarlyDestructionAndCancellationPreserveAcceptedWork)
	{
		ShutdownTaskScheduler();
		FEngineThreadPoolTestGuard Guard;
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
		EXPECT_EQ(0u, GetTaskSchedulerDiagnostics().CurrentTrackedTaskCount);
		EXPECT_EQ(0u, GetTaskSchedulerDiagnostics().RetainedTerminalHandleCount);
	}

	TEST(FTaskConcurrencyLimiterTests, ScheduledAndPendingWorkOutliveAllExternalHandles)
	{
		ShutdownTaskScheduler();
		FEngineThreadPoolTestGuard Guard;
		ASSERT_TRUE(InitializeTaskScheduler(1));
		FThreadEvent Submitted;
		std::vector<int> Order;
		Tasks::LaunchTask("Submit from the only worker", [&] {
			{
				Tasks::FTaskConcurrencyLimiter Limiter(1);
				Limiter.Push("Scheduled", [&](uint32) { Order.push_back(1); });
				Limiter.Push("Pending", [&](uint32) { Order.push_back(2); });
			}
			Submitted.Trigger();
		});
		EXPECT_TRUE(Submitted.WaitFor(5));
		ShutdownTaskScheduler();
		EXPECT_EQ(Order, (std::vector<int>{1, 2}));
		EXPECT_EQ(GetTaskSchedulerDiagnostics().RetainedTerminalHandleCount, 0u);
	}

	TEST(FTaskConcurrencyLimiterTests, ZeroTimeoutDrainsQueuedWorkOnTheWaitingWorker)
	{
		ShutdownTaskScheduler();
		FEngineThreadPoolTestGuard Guard;
		ASSERT_TRUE(InitializeTaskScheduler(1));
		FThreadEvent Done;
		auto Parent = Tasks::LaunchTask("LimiterWaiter", [&] {
			Tasks::FTaskConcurrencyLimiter Limiter(1);
			int Runs = 0;
			Limiter.Push("First", [&](uint32) { ++Runs; });
			Limiter.Push("Next", [&](uint32) { ++Runs; });
			EXPECT_TRUE(Limiter.Wait(0));
			EXPECT_EQ(2, Runs);
			Done.Trigger();
		});
		EXPECT_TRUE(Done.WaitFor(5));
		EXPECT_TRUE(Parent.Wait());
	}

	TEST(FTaskConcurrencyLimiterTests, RetiringCaptureCanDrainTheFormerLimiter)
	{
		ShutdownTaskScheduler();
		FEngineThreadPoolTestGuard Guard;
		ASSERT_TRUE(InitializeTaskScheduler(1));
		Tasks::FTaskConcurrencyLimiter Limiter(1);
		FThreadEvent Started, Release, TailRan, CaptureRetired;
		auto Capture = std::shared_ptr<int>(new int(0), [&](int* Value) {
			delete Value;
			EXPECT_TRUE(Limiter.Wait(2));
			EXPECT_TRUE(TailRan.IsTriggered());
			CaptureRetired.Trigger();
		});
		Limiter.Push("Release permit before captures", [&, Capture = std::move(Capture)](uint32) {
			Started.Trigger();
			EXPECT_TRUE(Release.WaitFor(5));
		});
		EXPECT_TRUE(Started.WaitFor(2));
		Limiter.Push("Next permit owner", [&](uint32) { TailRan.Trigger(); });
		Release.Trigger();
		EXPECT_TRUE(CaptureRetired.WaitFor(4));
		ShutdownTaskScheduler();
	}

	TEST(FTaskConcurrencyLimiterTests, WorkerWaitProgressesEverySlotBeforeBlocking)
	{
		ShutdownTaskScheduler();
		FEngineThreadPoolTestGuard Guard;
		ASSERT_TRUE(InitializeTaskScheduler(1));
		Tasks::FTaskEvent Event("CrossSlotCompletion");
		FThreadEvent Done;
		auto Parent = Tasks::LaunchTask("CrossSlotWaiter", [&] {
			Tasks::FTaskConcurrencyLimiter Limiter(2);
			Limiter.Push("NestedWaiter", [&](uint32) { Tasks::AddNested(Event); });
			Limiter.Push("HandOffOtherSlot", [](uint32) {});
			Limiter.Push("SignalOtherSlot", [&](uint32) { Event.Trigger(); });
			EXPECT_TRUE(Limiter.Wait(0.1));
			Event.Trigger(); // Keep a failing regression bounded and drainable.
			Done.Trigger();
		});
		EXPECT_TRUE(Done.WaitFor(5));
		EXPECT_TRUE(Parent.Wait());
		ShutdownTaskScheduler();
	}

	TEST(FTaskConcurrencyLimiterTests, TimeoutAppliesAfterRunningBodiesFinish)
	{
		ShutdownTaskScheduler();
		FEngineThreadPoolTestGuard Guard;
		ASSERT_TRUE(InitializeTaskScheduler(1));
		Tasks::FTaskConcurrencyLimiter Limiter(2);
		EXPECT_TRUE(Limiter.Wait(0));
		FThreadEvent Started, Release, Helping, Returned;
		Limiter.Push("Running body", [&](uint32) {
			Started.Trigger();
			EXPECT_TRUE(Release.WaitFor(5));
		});
		EXPECT_TRUE(Started.WaitFor(2));
		Limiter.Push("Signal wait thread is draining", [&](uint32) { Helping.Trigger(); });
		std::thread Waiter([&] {
			EXPECT_TRUE(Limiter.Wait(0.001));
			Returned.Trigger();
		});
		EXPECT_TRUE(Helping.WaitFor(2));
		EXPECT_FALSE(Returned.WaitFor(0.02));
		Release.Trigger();
		Waiter.join();
		EXPECT_TRUE(Limiter.Wait());
	}

	TEST(FTaskConcurrencyLimiterTests, ConcurrentWaitersClaimEachSlotHandoffOnceWithWorkerOccupied)
	{
		ShutdownTaskScheduler();
		FEngineThreadPoolTestGuard Guard;
		ASSERT_TRUE(InitializeTaskScheduler(1));
		FThreadEvent WorkerStarted, ReleaseWorker;
		auto Worker = Tasks::LaunchTask("Occupy worker", [&] {
			WorkerStarted.Trigger();
			EXPECT_TRUE(ReleaseWorker.WaitFor(5));
		});
		EXPECT_TRUE(WorkerStarted.WaitFor(2));

		Tasks::FTaskConcurrencyLimiter Limiter(2);
		std::array<std::atomic<int>, 32> Runs{};
		FThreadEvent BothHelping;
		std::atomic<int> Helpers = 0;
		for (size_t Index = 0; Index < Runs.size(); ++Index)
		{
			Limiter.Push("Claim slot", [&, Index](uint32) {
				++Runs[Index];
				if (Index < 2)
				{
					if (++Helpers == 2) BothHelping.Trigger();
					EXPECT_TRUE(BothHelping.WaitFor(2));
				}
			});
		}
		std::thread OtherWaiter([&] { EXPECT_TRUE(Limiter.Wait()); });
		EXPECT_TRUE(Limiter.Wait());
		OtherWaiter.join();
		for (const auto& Run : Runs) EXPECT_EQ(1, Run.load());
		ReleaseWorker.Trigger();
		EXPECT_TRUE(Worker.Wait());
	}

	TEST(FTaskConcurrencyLimiterTests, ConcurrentWaitersObserveBodyCompletion)
	{
		ShutdownTaskScheduler();
		FEngineThreadPoolTestGuard Guard;
		ASSERT_TRUE(InitializeTaskScheduler(1));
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
		std::array<std::thread, 2> Waiters;
		for (auto& Waiter : Waiters) Waiter = std::thread([&] {
			++Entered;
			EXPECT_TRUE(Limiter.Wait(2));
		});
		while (Entered.load() != 2) std::this_thread::yield();
		ReleaseBody.Trigger();
		for (auto& Waiter : Waiters) Waiter.join();
		EXPECT_EQ(1, Runs.load());
		EXPECT_TRUE(Limiter.Wait(0));
	}

	TEST(FTaskConcurrencyLimiterTests, ExplicitCancellationBeforeShutdownDrainsQueuedTasksAndReleasesLimiterState)
	{
		Tasks::FCancellationToken TestCancellation;
		ShutdownTaskScheduler();
		FEngineThreadPoolTestGuard Guard;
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
		EXPECT_TRUE(Limiter.Wait(1));
		EXPECT_EQ(64, Runs.load());
		EXPECT_EQ(0u, GetTaskSchedulerDiagnostics().CurrentTrackedTaskCount);
	}

}
