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

	TEST(FTaskConcurrencyLimiterTests, OnlyGraphTasksContributeToPipeAndWorkerGauges)
	{
		ShutdownTaskScheduler();
		FEngineThreadPoolTestGuard Guard;
		ASSERT_TRUE(InitializeTaskScheduler({.NumBackgroundWorkers = 1, .bCollectTaskTimingHistograms = true}));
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
		auto CheckCounts = [&](uint64 Pending, uint64 Running, uint64 Completed) {
			const auto Snapshot = GetTaskSchedulerDiagnostics();
			const auto Category = std::ranges::find(Snapshot.OwnerCategoryDiagnostics, "Unattributed", &FTaskOwnerCategoryDiagnostics::Category);
			ASSERT_NE(Category, Snapshot.OwnerCategoryDiagnostics.end());
			EXPECT_EQ(Pending, Category->CurrentPendingCount);
			EXPECT_EQ(Running, Category->CurrentRunningCount);
			EXPECT_EQ(Pending + Running, Category->CurrentNonterminalCount);
			EXPECT_EQ(Completed, Category->CompletedCount);
			EXPECT_EQ(2u, Category->AcceptedCount);
			uint64 QueueSamples = 0, ExecutionSamples = 0;
			for (uint64 Count : Category->QueueResidencyHistogram) QueueSamples += Count;
			for (uint64 Count : Category->ExecutionHistogram) ExecutionSamples += Count;
			EXPECT_EQ(Running + Completed, QueueSamples);
			EXPECT_EQ(Completed, ExecutionSamples);
		};

		EXPECT_FALSE(Head.IsCompleted());
		EXPECT_FALSE(Tail.IsCompleted());
		CheckCounts(1, 1, 0);
		const auto Snapshot = GetTaskSchedulerDiagnostics();
		EXPECT_EQ(0u, Snapshot.QueueDepth);

		Ready.Trigger();
		EXPECT_FALSE(Tail.IsCompleted());
		EXPECT_EQ(0u, GetTaskSchedulerDiagnostics().QueueDepth);
		CheckCounts(1, 1, 0);
		Nested.Trigger();
		EXPECT_TRUE(Head.IsCompleted());
		EXPECT_FALSE(Tail.IsCompleted());
		EXPECT_EQ(1u, GetTaskSchedulerDiagnostics().QueueDepth);
		CheckCounts(1, 0, 1);
		Release.Trigger();
		EXPECT_TRUE(Tail.Wait());
		EXPECT_TRUE(Limiter.Wait(5));
		const auto Deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
		while (GetTaskSchedulerDiagnostics().CurrentTrackedTaskCount != 0 && std::chrono::steady_clock::now() < Deadline)
		{
			std::this_thread::yield();
		}
		CheckCounts(0, 0, 2);
	}

	TEST(FTaskConcurrencyLimiterTests, DetachedTaskSurvivesPendingPermit)
	{
		ShutdownTaskScheduler();
		FEngineThreadPoolTestGuard Guard;
		ASSERT_TRUE(InitializeTaskScheduler(2));
		Tasks::FTaskConcurrencyLimiter Limiter(1);
		FThreadEvent Release;
		std::atomic<int> Runs = 0;
		Limiter.Push("Hold permit", [&](uint32) { EXPECT_TRUE(Release.WaitFor(5)); });
		// Push drops the waiter's launch handle before the holder returns its slot.
		Limiter.Push("Detached permit waiter", [&](uint32) { ++Runs; });
		EXPECT_EQ(0, Runs.load());
		Release.Trigger();
		EXPECT_TRUE(Limiter.Wait(5));
		ShutdownTaskScheduler();
		EXPECT_EQ(1, Runs.load());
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

	TEST(FTaskConcurrencyLimiterTests, HelpingAReleasedSlotRunsOutsideTheWaitingGraphTask)
	{
		FEngineThreadPoolTestGuard Guard;
		ASSERT_TRUE(InitializeTaskScheduler(1));
		std::atomic<int> Runs = 0;
		FThreadEvent Done;
		auto Parent = Tasks::Launch("Only worker", [&] {
			Tasks::FTaskConcurrencyLimiter Limiter(1);
			for (int Index = 0; Index < 2; ++Index)
			{
				Limiter.Push("Low-level slot body", [&](uint32 Slot) {
					EXPECT_EQ(0u, Slot);
					EXPECT_EQ(0u, Private::FTaskRuntimeAccess::GetCurrentTaskId());
					++Runs;
				});
			}
			EXPECT_TRUE(Limiter.Wait());
			EXPECT_NE(0u, Private::FTaskRuntimeAccess::GetCurrentTaskId());
			Done.Trigger();
		});
		EXPECT_TRUE(Done.WaitFor(2));
		EXPECT_TRUE(Parent.Wait());
		EXPECT_EQ(2, Runs.load());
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
	}

	TEST(FTaskConcurrencyLimiterTests, ScheduledAndPendingWorkOutliveAllExternalHandles)
	{
		ShutdownTaskScheduler();
		FEngineThreadPoolTestGuard Guard;
		ASSERT_TRUE(InitializeTaskScheduler(1));
		FThreadEvent Submitted;
		std::vector<int> Order;
		Tasks::Launch("Submit from the only worker", [&] {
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
	}

	TEST(FTaskConcurrencyLimiterTests, ZeroTimeoutDrainsQueuedWorkOnTheWaitingWorker)
	{
		ShutdownTaskScheduler();
		FEngineThreadPoolTestGuard Guard;
		ASSERT_TRUE(InitializeTaskScheduler(1));
		FThreadEvent Done;
		auto Parent = Tasks::Launch("LimiterWaiter", [&] {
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
		std::atomic<int> Runs = 0;
		FThreadEvent Done;
		auto Parent = Tasks::Launch("CrossSlotWaiter", [&] {
			Tasks::FTaskConcurrencyLimiter Limiter(2);
			Limiter.Push("First slot", [&](uint32) { ++Runs; });
			Limiter.Push("HandOffOtherSlot", [](uint32) {});
			Limiter.Push("Other slot", [&](uint32) { ++Runs; });
			EXPECT_TRUE(Limiter.Wait(0.1));
			EXPECT_EQ(2, Runs.load());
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
		std::atomic<int> Helpers = 0;
		for (size_t Index = 0; Index < Runs.size(); ++Index)
		{
			Limiter.Push("Claim slot", [&, Index](uint32) {
				++Runs[Index];
				if (Index < 2)
				{
					if (++Helpers == 2) BothHelping.Trigger();
					EXPECT_TRUE(ReleasePermits.WaitFor(5));
				}
			});
		}
		std::thread OtherWaiter([&] { EXPECT_TRUE(Limiter.Wait()); });
		std::thread Waiter([&] { EXPECT_TRUE(Limiter.Wait()); });
		EXPECT_TRUE(BothHelping.WaitFor(2));
		// Both waiters hold permits. Only their two deliveries may be in the
		// occupied worker's queue until a body gives its slot back.
		EXPECT_EQ(GetTaskSchedulerDiagnostics().QueueDepth, 2u);
		for (size_t Index = 2; Index < Runs.size(); ++Index) EXPECT_EQ(Runs[Index].load(), 0);
		ReleasePermits.Trigger();
		Waiter.join();
		OtherWaiter.join();
		for (const auto& Run : Runs) EXPECT_EQ(1, Run.load());
		EXPECT_EQ(GetTaskSchedulerDiagnostics().QueueDepth, Runs.size());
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
	}

}
