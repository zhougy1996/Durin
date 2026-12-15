#include "NativeTaskScheduler.h"
#include <gtest/gtest.h>

#include "CoreGlobals.h"
#include "HAL/PlatformLTS.h"
#include "RHICommandList.h"
#include "RHITaskPipe.h"
#include "RHIThread.h"
#include "Tasks/Task.h"
#include "Threading/Runnable.h"
#include "Threading/ThreadEvent.h"
#include "Threading/RunnableThread.h"

namespace Durin
{
	namespace
	{
		class FGameThreadRegistrationGuard
		{
		public:
			FGameThreadRegistrationGuard()
				: PreviousId(GGameThreadId), bPreviouslyInitialized(GIsGameThreadIdInitialized)
			{
				GGameThreadId = FPlatformLTS::GetCurrentThreadId();
				GIsGameThreadIdInitialized = true;
			}
			~FGameThreadRegistrationGuard()
			{
				GGameThreadId = PreviousId;
				GIsGameThreadIdInitialized = bPreviouslyInitialized;
			}
		private:
			uint32 PreviousId;
			bool bPreviouslyInitialized;
		};

		class FExecutionThreadProbe final : public FRunnable
		{
		public:
			auto Run() -> uint32 override
			{
				if (bWaitForPublication) Published.Wait();
				bAllowed = IsInRHIExecutionThread();
				bRHIRole = IsInRHIThread();
				if (bAllowed) CheckRHIExecutionThread();
				return 0;
			}
			bool bAllowed = false;
			bool bWaitForPublication = false;
			FThreadEvent Published;
			bool bRHIRole = false;
		};
	}

	using FRHIThreadTests = Testing::TTaskSchedulerTest<2>;

	TEST(FRHIThreadLifecycleTests, InlineExecutionUsesRenderingThreadOrStoppedRenderingGameThread)
	{
		ASSERT_EQ(GRHIThread, nullptr);
		FGameThreadRegistrationGuard Registration;
		EXPECT_TRUE(IsInRHIExecutionThread());
		CheckRHIExecutionThread();
		EXPECT_FALSE(IsInRHIThread());
		GIsGameThreadIdInitialized = false;
		EXPECT_FALSE(IsInRHIExecutionThread());
		GIsGameThreadIdInitialized = true;

		for (const auto Role : {EThreadRole::Unknown, EThreadRole::GameThread,
			EThreadRole::RenderingThread, EThreadRole::RHIThread,
			EThreadRole::WorkerThread, EThreadRole::IOThread})
		{
			FExecutionThreadProbe Probe;
			Probe.bWaitForPublication = Role == EThreadRole::RenderingThread;
			std::unique_ptr<FRunnableThread> Thread(FRunnableThread::Create(
				&Probe, "ExecutionProbe", 0, EThreadPriority::Normal, Role));
			ASSERT_TRUE(Thread);
			if (Probe.bWaitForPublication)
			{
				GRenderingThread = Thread.get();
				EXPECT_FALSE(IsInRHIExecutionThread());
				Probe.Published.Trigger();
			}
			Thread->WaitForCompletion();
			if (Probe.bWaitForPublication) GRenderingThread = nullptr;
			EXPECT_EQ(Probe.bAllowed, Role == EThreadRole::RenderingThread);
			EXPECT_TRUE(IsInRHIExecutionThread());
		}
	}

	TEST(FRHIThreadLifecycleTests, SchedulerMustOutliveDedicatedThread)
	{
		ASSERT_FALSE(IsTaskSchedulerRunning());
		FRHIThread Thread;
		EXPECT_FALSE(Thread.Start());
		EXPECT_EQ(GRHIThread, nullptr);
		EXPECT_EQ(Thread.GetStats().AdmissionState, ERHIThreadAdmissionState::Stopped);
		Testing::FScopedTestTaskScheduler Scheduler;
		ASSERT_TRUE(Thread.Start());
		Thread.Stop();
	}

	TEST(FRHIThreadDeathTest, SchedulerShutdownRejectsActiveRHIThread)
	{
		EXPECT_DEATH(([] {
			Testing::FScopedTestTaskScheduler Scheduler;
			FRHIThread Thread;
			require(Thread.Start());
			Thread.BeginDrain();
			ShutdownTaskSystem();
		}()), "Stop the RHI thread");
	}

	TEST_F(FRHIThreadTests, DedicatedExecutionRequiresExactOwnerAndRestoresGameFallbackAfterStop)
	{
		FGameThreadRegistrationGuard Registration;
		FRHIThread Thread;
		ASSERT_TRUE(Thread.Start());
		EXPECT_FALSE(IsInRHIExecutionThread());
		bool bOwnerAllowed = false;
		FRHIThreadWork Work;
		Work.Execute = [&] {
			bOwnerAllowed = IsInRHIExecutionThread();
			CheckRHIExecutionThread();
		};
		Thread.EnqueueSynchronous(std::move(Work));
		EXPECT_TRUE(bOwnerAllowed);
		for (const auto Role : {EThreadRole::Unknown, EThreadRole::RenderingThread,
			EThreadRole::RHIThread, EThreadRole::WorkerThread, EThreadRole::IOThread})
		{
			FExecutionThreadProbe Probe;
			std::unique_ptr<FRunnableThread> Other(FRunnableThread::Create(
				&Probe, "NonOwnerProbe", 0, EThreadPriority::Normal, Role));
			ASSERT_TRUE(Other);
			Other->WaitForCompletion();
			EXPECT_FALSE(Probe.bAllowed);
			EXPECT_EQ(Probe.bRHIRole, Role == EThreadRole::RHIThread);
		}
		Thread.Stop();
		EXPECT_TRUE(IsInRHIExecutionThread());
	}

	TEST(FRHIThreadDeathTest, UnhandledWorkExceptionsTerminate)
	{
		for (const bool bUnknown : {false, true})
		{
			EXPECT_DEATH(([] (bool bUnknown) {
				Testing::FScopedTestTaskScheduler Scheduler;
				FRHIThread Thread;
				if (!Thread.Start()) std::exit(0);
				FRHIThreadWork Work;
				Work.Execute = [bUnknown] {
					if (bUnknown) throw 42;
					throw std::runtime_error("unhandled RHI work failure");
				};
				Thread.EnqueueSynchronous(std::move(Work));
			}(bUnknown)), "");
		}
	}

	TEST_F(FRHIThreadTests, StartsNamedRoleAndPublishesSynchronousResult)
	{
		FRHIThread Thread;
		ASSERT_TRUE(Thread.Start());

		std::string ObservedName;
		EThreadRole ObservedRole = EThreadRole::Unknown;
		bool bObservedAffinity = false;
		bool bObservedGlobalOwner = false;
		int Value = 0;
		FRHIThreadWork Work;
		Work.Execute = [&]() {
			ObservedName = GetCurrentThreadName();
			ObservedRole = GetCurrentThreadRole();
			bObservedAffinity = IsInRHIThread();
			bObservedGlobalOwner = GetCurrentThread() == GRHIThread;
			Value = 42;
		};

		Thread.EnqueueSynchronous(std::move(Work));
		EXPECT_EQ(42, Value);
		EXPECT_EQ("RHIThread", ObservedName);
		EXPECT_EQ(EThreadRole::RHIThread, ObservedRole);
		EXPECT_TRUE(bObservedAffinity);
		EXPECT_TRUE(bObservedGlobalOwner);
	}

	TEST_F(FRHIThreadTests, TaskPipeAppendsReadyWorkAndExtendsCompletionAcrossClose)
	{
		using RHIPrivate::FTaskPipe;
		FRHIThread Thread;
		ASSERT_TRUE(Thread.Start());
		Tasks::FTaskEvent Start("Test.StartPipe"), Resume("Test.ResumePipe");
		FThreadEvent Marker;
		std::vector<int> Order;
		FTaskPipe Pipe(FTaskPipe::ETarget::RHIThread);
		Pipe.Enqueue("Test.First", Start, [&](FTaskPipe::FTask&) {
			Order.push_back(1);
			// A separately scheduled second task would run after this marker.
			Tasks::Launch("Test.Marker", [&] {
				Order.push_back(3);
				Marker.Trigger();
			}, Tasks::ETaskPriority::Default, Tasks::EExtendedTaskPriority::RHIThreadNormalPri);
		});
		Pipe.Enqueue("Test.Extend", {}, [&, First = true](FTaskPipe::FTask& Task) mutable {
			if (std::exchange(First, false))
			{
				Order.push_back(2);
				Task.ExtendTask(Resume);
				return;
			}
			Order.push_back(4);
		});
		Pipe.Enqueue("Test.Suffix", {}, [&](FTaskPipe::FTask&) { Order.push_back(5); });
		const auto Closed = Pipe.Close();
		Pipe.Enqueue("Test.Next", {}, [&](FTaskPipe::FTask&) {
			EXPECT_TRUE(Closed.IsCompleted());
			Order.push_back(6);
		});
		const auto Done = Pipe.Close();
		Start.Trigger();
		EXPECT_TRUE(Marker.WaitFor(5));
		EXPECT_FALSE(Closed.IsCompleted());
		EXPECT_FALSE(Done.IsCompleted());
		Resume.Trigger();
		ASSERT_TRUE(Done.Wait(5));
		EXPECT_EQ(Order, (std::vector<int>{1, 2, 3, 4, 5, 6}));
	}

	TEST_F(FRHIThreadTests, DispatchReturnsBeforeFIFOReplayAndExactSerialCompletes)
	{
		FRHIThread Thread;
		ASSERT_TRUE(Thread.Start());
		FThreadEvent FirstStarted;
		FThreadEvent ReleaseFirst;
		std::mutex OrderMutex;
		std::vector<int> Order;

		FRHIThreadWork First;
		First.Execute = [&]() {
			FirstStarted.Trigger();
			ReleaseFirst.Wait();
			std::lock_guard Lock(OrderMutex);
			Order.push_back(1);
		};
		const uint64 FirstSubmission = Thread.Enqueue(std::move(First));
		ASSERT_TRUE(bool(FirstSubmission));
		ASSERT_TRUE(FirstStarted.WaitFor(1.0));

		FRHICommandListExecutor Executor;
		Executor.SetThreadedMode(Thread);
		Executor.GetImmediateCommandList().EnqueueLambda([&] {
			EXPECT_TRUE(IsInRHIThread());
			EXPECT_EQ(Thread.GetStats().CompletedSerial, FirstSubmission);
			std::lock_guard Lock(OrderMutex);
			Order.push_back(2);
		});
		const auto Completion = Executor.Submit(ERHISubmitFlags::None);
		EXPECT_EQ(Thread.CaptureLastSubmittedSerial(), FirstSubmission);
		auto Fence = Executor.CreateFence();
		const uint64 SecondSubmission = Thread.CaptureLastSubmittedSerial();
		EXPECT_EQ(SecondSubmission, FirstSubmission + 1);
		EXPECT_FALSE(Thread.GetStats().CompletedSerial >= SecondSubmission);

		ReleaseFirst.Trigger();
		Fence.Wait();
		EXPECT_TRUE(Completion.IsCompleted());
		Executor.SetInlineMode();
		std::lock_guard Lock(OrderMutex);
		EXPECT_EQ((std::vector<int>{1, 2}), Order);
	}

	TEST_F(FRHIThreadTests, QueuePeaksIncludeRunningAndQueuedWork)
	{
		FRHIThread Thread;
		ASSERT_TRUE(Thread.Start());
		FThreadEvent Started, Release;
		struct FReleaseOnExit { FThreadEvent& Event; ~FReleaseOnExit() { Event.Trigger(); } } ReleaseGuard{Release};
		FRHIThreadWork First;
		First.Execute = [&] { Started.Trigger(); EXPECT_TRUE(Release.WaitFor(5.0)); };
		ASSERT_TRUE(Thread.Enqueue(std::move(First)));
		ASSERT_TRUE(Started.WaitFor(1.0));
		constexpr uint64 PayloadPerEntry = 5ull * 1024 * 1024;
		for (int Index = 0; Index < 8; ++Index)
		{
			FRHIThreadWork Ordinary;
			Ordinary.BatchCount = 3;
			Ordinary.PayloadBytes = PayloadPerEntry;
			Ordinary.Execute = [] {};
			Thread.Enqueue(std::move(Ordinary));
		}
		const auto Stats = Thread.GetStats();
		EXPECT_EQ(Stats.PeakOutstandingEntryCount, 9u);
		EXPECT_EQ(Stats.PeakOutstandingBatchCount, 24u);
		EXPECT_EQ(Stats.PeakOutstandingPayloadBytes, 8 * PayloadPerEntry);
		Release.Trigger();
		Thread.Flush();
		EXPECT_EQ(Thread.GetStats().OutstandingEntryCount, 0u);
	}

	TEST_F(FRHIThreadTests, SynchronousSubmissionRetiresCaptureExactlyOnce)
	{
		FRHIThread Thread;
		ASSERT_TRUE(Thread.Start());
		std::atomic<uint32> AcceptedDestroyedCount = 0;

		struct FTrackedCapture
		{
			explicit FTrackedCapture(std::atomic<uint32>& InCount)
				: Count(InCount)
			{
			}
			~FTrackedCapture() { Count.fetch_add(1, std::memory_order::acq_rel); }
			std::atomic<uint32>& Count;
		};

		FRHIThreadWork Accepted;
		Accepted.PayloadBytes = 8;
		Accepted.Execute = [Tracked = std::make_shared<FTrackedCapture>(AcceptedDestroyedCount)]() {
		};
		Thread.EnqueueSynchronous(std::move(Accepted));
		EXPECT_EQ(1u, AcceptedDestroyedCount.load(std::memory_order::acquire));
	}

	TEST_F(FRHIThreadTests, RunningWorkRetainsSerialCapacityAndOwnershipThroughDrain)
	{
		FRHIThread Thread;
		ASSERT_TRUE(Thread.Start());
		FThreadEvent Entered, Release;
		uint32 Calls = 0;
		auto Owner = std::make_shared<int>(1);
		std::weak_ptr<int> Lifetime = Owner;
		FRHIThreadWork Work;
		Work.BatchCount = 1;
		Work.Execute = [&, Owner] {
			++Calls;
			Entered.Trigger();
			Release.Wait();
		};
		const auto Accepted = Thread.Enqueue(std::move(Work));
		EXPECT_TRUE(bool(Accepted));
		Owner.reset();
		EXPECT_TRUE(Entered.WaitFor(5.0));
		Thread.BeginDrain();
		EXPECT_EQ(Thread.GetStats().CompletedSerial, 0u);
		EXPECT_EQ(Thread.GetStats().OutstandingBatchCount, 1u);
		EXPECT_FALSE(Lifetime.expired());
		Release.Trigger();
		Thread.WaitForSerial(Accepted);
		EXPECT_EQ(Thread.GetStats().CompletedSerial, Accepted);
		EXPECT_TRUE(Lifetime.expired());
		Thread.Stop();
		EXPECT_EQ(Calls, 1u);
		EXPECT_EQ(Thread.GetStats().OutstandingEntryCount, 0u);
		EXPECT_EQ(Thread.GetStats().OutstandingBatchCount, 0u);
	}

	TEST_F(FRHIThreadTests, RHIThreadSelfWaitIsFatal)
	{
		EXPECT_DEATH(([] {
			FRHIThread Thread;
			const bool Started = Thread.Start(); require(Started);
			FRHIThreadWork Work;
			Work.Execute = [&] { Thread.WaitForSerial(1); };
			Thread.EnqueueSynchronous(std::move(Work));
		}()), "SelfWait");
	}

	TEST_F(FRHIThreadTests, RHIThreadSelfEnqueueIsFatal)
	{
		EXPECT_DEATH(([] {
			FRHIThread Thread;
			const bool Started = Thread.Start(); require(Started);
			FRHIThreadWork Work;
			Work.Execute = [&] { FRHIThreadWork Nested; Nested.Execute = [] {}; Thread.Enqueue(std::move(Nested)); };
			Thread.EnqueueSynchronous(std::move(Work));
		}()), "SelfEnqueue");
	}

	TEST_F(FRHIThreadTests, DrainAndStopPermanentlyCloseSubmission)
	{
		FRHIThread Thread;
		ASSERT_TRUE(Thread.Start());
		FRHIThreadWork Work;
		Work.Execute = [] {};
		const uint64 Serial = Thread.Enqueue(std::move(Work));
		ASSERT_NE(Serial, 0u);
		Thread.BeginDrain();
		FRHIThreadWork Late;
		Late.Execute = [] {};
		EXPECT_DEATH(Thread.Enqueue(std::move(Late)), "RHI thread is closed");
		Thread.Stop();
		EXPECT_FALSE(Thread.Start());
		EXPECT_EQ(Thread.GetStats().CompletedSerial, Serial);
		Thread.WaitForSerial(Serial);
		Thread.WaitForSerial(0);
		EXPECT_DEATH(Thread.EnqueueSynchronous(std::move(Late)), "RHI thread is closed");
		EXPECT_DEATH(Thread.WaitForSerial(Serial + 1), "Wait for unsubmitted serial");
	}
} // namespace Durin
