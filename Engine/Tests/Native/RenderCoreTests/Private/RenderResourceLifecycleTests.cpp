#include "Tasks/Task.h"
#include "Tasks/TaskScheduler.h"
#include <gtest/gtest.h>

#include "CoreGlobals.h"
#include "HAL/PlatformLTS.h"
#include "RHICommandList.h"
#include "RHIThread.h"
#include "RenderResource.h"
#include "SceneViewState.h"
#include "RenderingThread.h"
#include "Tasks/TaskConcurrencyLimiter.h"
#include "Tasks/Pipe.h"
#include "Threading/ThreadEvent.h"

namespace Durin
{
	namespace
	{
		struct FRenderResourceEvents
		{
			int InitCount = 0;
			int ReleaseCount = 0;
			bool bCallbacksOnRenderingThread = true;
			bool bDestroyed = false;
			bool bDestroyedOnRenderingThread = false;
		};

		class FTestRenderResource final : public FRenderResource
		{
		public:
			explicit FTestRenderResource(
				std::shared_ptr<FRenderResourceEvents> InEvents)
				: Events(std::move(InEvents))
			{
			}

			~FTestRenderResource() override
			{
				Events->bDestroyed = true;
				Events->bDestroyedOnRenderingThread = IsInRenderingThread();
			}

			auto InitRHI(FRHICommandListBase&) -> void override
			{
				++Events->InitCount;
				Events->bCallbacksOnRenderingThread &= IsInRenderingThread();
			}

			auto ReleaseRHI() -> void override
			{
				++Events->ReleaseCount;
				Events->bCallbacksOnRenderingThread &= IsInRenderingThread();
			}

			auto GetFriendlyName() const -> std::string override
			{
				return "FTestRenderResource";
			}

		private:
			std::shared_ptr<FRenderResourceEvents> Events;
		};

		class FTestRHIResource final : public FRHIResource
		{
		public:
			explicit FTestRHIResource(std::atomic<bool>& InDestroyed)
				: FRHIResource(ERHIResourceType::Buffer)
				, Destroyed(InDestroyed)
			{
			}

			~FTestRHIResource() override
			{
				Destroyed.store(true, std::memory_order_release);
			}

		private:
			std::atomic<bool>& Destroyed;
		};

		class FRenderResourceLifecycleTests : public testing::Test
		{
		protected:
			void SetUp() override
			{
				if (!IsFNameInitialized()) FNameInit();
				if (!GIsGameThreadIdInitialized)
				{
					GGameThreadId = FPlatformLTS::GetCurrentThreadId();
					GIsGameThreadIdInitialized = true;
				}
				if (!IsTaskSchedulerRunning()) ASSERT_TRUE(InitializeTaskScheduler(2));
				InitRenderingThread();
			}

			void TearDown() override
			{
				FlushRenderingCommands();
				EXPECT_EQ(GetNumInitializedRenderResources(), 0u);
				EXPECT_EQ(GetNumPendingRenderResourceCleanup(), 0u);
				ShutdownRenderingThread();
				ShutdownTaskScheduler();
			}
		};
	}

	TEST_F(FRenderResourceLifecycleTests, RHIMainSharesReplayOrderAndOnlySubmissionsAdvanceSerial)
	{
		FRHIThread Thread;
		ASSERT_TRUE(Thread.Start());
		FThreadEvent Inside, Release;
		FRHIThreadWork Blocker;
		Blocker.Execute = [&] { Inside.Trigger(); EXPECT_TRUE(Release.WaitFor(5)); };
		EXPECT_EQ(Thread.Enqueue(std::move(Blocker)), 1u);
		ASSERT_TRUE(Inside.WaitFor(5));

		std::vector<int> Order;
		auto Record = [&](int Value) { EXPECT_TRUE(IsInRHIExecutionThread()); Order.push_back(Value); };
		Tasks::FTaskEvent Gate("External prerequisite");
		auto Gated = Tasks::Launch("Gated RHI", [&] { Record(5); }, Gate, Tasks::ETaskPriority::Default, Tasks::EExtendedTaskPriority::RHIThreadHiPri);
		FRHIThreadWork Replay;
		Replay.Execute = [&] { Record(2); };
		EXPECT_EQ(Thread.Enqueue(std::move(Replay)), 2u);
		auto Normal = Tasks::Launch("RHI normal", [&] { Record(3); }, Tasks::ETaskPriority::Default, Tasks::EExtendedTaskPriority::RHIThreadNormalPri);
		Tasks::FPipe Pipe;
		auto High = Pipe.Launch("RHI high", [&] { EXPECT_TRUE(Pipe.IsInContext()); Record(1); }, Tasks::ETaskPriority::Default, Tasks::EExtendedTaskPriority::RHIThreadHiPri);
		FRHIThreadWork Fence;
		Fence.Execute = [&] { Record(4); };
		const auto Serial = Thread.Enqueue(std::move(Fence));
		EXPECT_EQ(Serial, 3u);
		Release.Trigger();
		Thread.WaitForSerial(Serial);
		EXPECT_EQ(Order, (std::vector<int>{1, 2, 3, 4}));
		EXPECT_TRUE(High.IsCompleted() && Normal.IsCompleted());
		EXPECT_FALSE(Gated.IsCompleted());
		Gate.Trigger();
		ASSERT_TRUE(Gated.Wait(5));
		EXPECT_EQ(Order.back(), 5);
		EXPECT_EQ(Thread.GetStats().CompletedSerial, Serial);
	}

	TEST_F(FRenderResourceLifecycleTests, DrainingRHIRejectsNewTasksBeforeFallback)
	{
		FRHIThread Thread;
		ASSERT_TRUE(Thread.Start());
		Thread.BeginDrain();
		EXPECT_DEATH(Tasks::Launch("Late RHI", [] {}, Tasks::ETaskPriority::Default, Tasks::EExtendedTaskPriority::RHIThreadHiPri), "Named queue closed or changed");
	}

	TEST_F(FRenderResourceLifecycleTests, RHILocalWaitExcludesMainTasksAndReplay)
	{
		FRHIThread Thread;
		ASSERT_TRUE(Thread.Start());
		FThreadEvent Inside;
		Tasks::FTaskEvent Done("Local arrival");
		std::atomic<bool> Replayed = false;
		FRHIThreadWork Waiting;
		Waiting.Execute = [&] {
			auto Main = Tasks::Launch("Pending main", [] {}, Tasks::ETaskPriority::Default, Tasks::EExtendedTaskPriority::RHIThreadNormalPri);
			Inside.Trigger();
			EXPECT_TRUE(Private::FTaskRuntimeAccess::WaitWithNamedThreadSupport(Done, 5, Tasks::ETaskThread::RHIThread_Local));
			EXPECT_FALSE(Main.IsCompleted());
			EXPECT_FALSE(Replayed.load());
		};
		Thread.Enqueue(std::move(Waiting));
		ASSERT_TRUE(Inside.WaitFor(5));
		FRHIThreadWork Replay;
		Replay.Execute = [&] { Replayed = true; };
		const auto Serial = Thread.Enqueue(std::move(Replay));
		auto Local = Tasks::Launch("Wake local waiter", [&] { Done.Trigger(); }, Tasks::ETaskPriority::Default, Tasks::EExtendedTaskPriority::RHIThreadNormalPriLocalQueue);
		Thread.WaitForSerial(Serial);
		EXPECT_TRUE(Local.IsCompleted());
		EXPECT_TRUE(Replayed.load());
	}

	TEST_F(FRenderResourceLifecycleTests, RHIAdmissionPinsDedicatedRenderAndGameAcrossGenerations)
	{
		ASSERT_TRUE(InitializeGameThreadTaskExecutor());
		FRHIThread First;
		ASSERT_TRUE(First.Start());
		auto Release = Tasks::Launch("Release at RHI stop", [] {}, Tasks::ETaskPriority::Default, Tasks::EExtendedTaskPriority::GameThreadNormalPri);
		auto Dedicated = Tasks::Launch("Draining RHI", [] { return IsInRHIThread(); }, Release, Tasks::ETaskPriority::Default, Tasks::EExtendedTaskPriority::RHIThreadNormalPri);
		ASSERT_TRUE(Release.Wait());
		ASSERT_TRUE(Dedicated.Wait());
		First.BeginDrain();
		First.Stop();
		EXPECT_TRUE(Dedicated.IsCompleted());
		EXPECT_TRUE(Dedicated.GetResult());

		Tasks::FTaskEvent Gate("Restart RHI");
		auto OnRender = Tasks::Launch("Collapsed to Render", [] { return IsInRenderingThread(); }, Gate, Tasks::ETaskPriority::Default, Tasks::EExtendedTaskPriority::RHIThreadHiPri);
		FRHIThread Next;
		ASSERT_TRUE(Next.Start());
		Gate.Trigger();

		EXPECT_TRUE(OnRender.GetResult());
		auto Reopened = Tasks::Launch("Reopened RHI", [] { return IsInRHIThread(); }, Tasks::ETaskPriority::Default, Tasks::EExtendedTaskPriority::RHIThreadNormalPri);
		EXPECT_TRUE(Reopened.GetResult());
		Next.Stop();
		ShutdownRenderingThread();
		auto OnGame = Tasks::Launch("Collapsed to Game", [] { return IsInGameThread(); }, Tasks::ETaskPriority::Default, Tasks::EExtendedTaskPriority::RHIThreadHiPri);

		EXPECT_TRUE(OnGame.GetResult());
		InitRenderingThread();
	}

	TEST_F(FRenderResourceLifecycleTests, RenderMainOrdersReadyTasksWithCommandsAndFences)
	{
		FThreadEvent Inside, Release;
		EnqueueRenderCommand("Hold render owner", [&](FRHICommandListImmediate&) {
			Inside.Trigger();
			EXPECT_TRUE(Release.WaitFor(5));
		});
		ASSERT_TRUE(Inside.WaitFor(2));
		std::vector<int> Order;
		auto Record = [&](int Value) { EXPECT_TRUE(IsInRenderingThread()); Order.push_back(Value); };
		EnqueueRenderCommandDeferred("Before normal", [&](FRHICommandListImmediate&) { Record(1); });
		auto Normal = Tasks::Launch("Render normal", [&] { Record(2); }, Tasks::ETaskPriority::Default, Tasks::EExtendedTaskPriority::RenderThreadNormalPri);
		EnqueueRenderCommandDeferred("After normal", [&](FRHICommandListImmediate&) { Record(3); });
		auto High = Tasks::Launch("Render high", [&] { Record(4); }, Tasks::ETaskPriority::Default, Tasks::EExtendedTaskPriority::RenderThreadHiPri);
		auto HighNext = Tasks::Launch("Second render high", [&] { Record(5); }, Tasks::ETaskPriority::Default, Tasks::EExtendedTaskPriority::RenderThreadHiPri);
		FRenderCommandFence Fence;
		Fence.BeginFence();

		Release.Trigger();
		Fence.Wait();
		EXPECT_TRUE(Normal.IsCompleted() && High.IsCompleted() && HighNext.IsCompleted());
		EXPECT_EQ(Order, (std::vector<int>{4, 5, 1, 2, 3}));
	}

	TEST_F(FRenderResourceLifecycleTests, ExplicitPumpCanEnterTheOtherQueueOnEachOwner)
	{
		ASSERT_TRUE(InitializeGameThreadTaskExecutor());
		FRHIThread RHI;
		ASSERT_TRUE(RHI.Start());

		auto CheckQueues = [](Tasks::EExtendedTaskPriority Main, Tasks::EExtendedTaskPriority Local,
			Tasks::ETaskThread MainQueue, Tasks::ETaskThread LocalQueue) {
			auto MainTask = Tasks::Launch("Main task", [] {}, Tasks::ETaskPriority::Default, Main);
			auto LocalTask = Tasks::Launch("Local task", [&] {
				EXPECT_EQ(ProcessThreadUntilIdle(MainQueue), 1u);
			}, Tasks::ETaskPriority::Default, Local);
			EXPECT_EQ(ProcessThreadUntilIdle(LocalQueue), 1u);
			EXPECT_TRUE(LocalTask.IsCompleted());
			EXPECT_TRUE(MainTask.IsCompleted());
			EXPECT_EQ(ProcessThreadUntilIdle(MainQueue), 0u);
		};
		CheckQueues(Tasks::EExtendedTaskPriority::GameThreadNormalPri, Tasks::EExtendedTaskPriority::GameThreadNormalPriLocalQueue,
			Tasks::ETaskThread::GameThread, Tasks::ETaskThread::GameThread_Local);
		EnqueueRenderCommand("Pump Render queues", [&](FRHICommandListImmediate&) {
			CheckQueues(Tasks::EExtendedTaskPriority::RenderThreadNormalPri, Tasks::EExtendedTaskPriority::RenderThreadNormalPriLocalQueue,
				Tasks::ETaskThread::RenderThread, Tasks::ETaskThread::RenderThread_Local);
		});
		FlushRenderingCommands();
		FRHIThreadWork Replay;
		Replay.Execute = [&] {
			CheckQueues(Tasks::EExtendedTaskPriority::RHIThreadNormalPri, Tasks::EExtendedTaskPriority::RHIThreadNormalPriLocalQueue,
				Tasks::ETaskThread::RHIThread, Tasks::ETaskThread::RHIThread_Local);
		};
		RHI.EnqueueSynchronous(std::move(Replay));
	}

	TEST_F(FRenderResourceLifecycleTests, OrdinaryWorkerWaitLeavesBothCallingOwnerQueuesPending)
	{
		ASSERT_TRUE(InitializeGameThreadTaskExecutor());
		FRHIThread RHI;
		ASSERT_TRUE(RHI.Start());

		auto CheckWait = [](Tasks::EExtendedTaskPriority Main, Tasks::EExtendedTaskPriority LocalQueue) {
			FThreadEvent WorkerStarted, StartWait, ReleaseWorker;
			auto Worker = Tasks::Launch("Wait for main task", [&] {
				WorkerStarted.Trigger();
				StartWait.Wait();
				return ReleaseWorker.WaitFor(0.1);
			});
			EXPECT_TRUE(WorkerStarted.WaitFor(5));
			auto Local = Tasks::Launch("Unrelated local", [] {}, Tasks::ETaskPriority::Default, LocalQueue);
			auto Release = Tasks::Launch("Release worker on main", [&] { ReleaseWorker.Trigger(); }, Tasks::ETaskPriority::Default, Main);
			EXPECT_FALSE(Worker.Wait(0.01));
			EXPECT_FALSE(Release.IsCompleted());
			StartWait.Trigger();
			EXPECT_TRUE(Worker.Wait());
			EXPECT_FALSE(Worker.GetResult());
			EXPECT_FALSE(Release.IsCompleted());
			EXPECT_FALSE(Local.IsCompleted());
			Release.Wait();
			EXPECT_TRUE(Local.Wait());
		};
		CheckWait(Tasks::EExtendedTaskPriority::GameThreadNormalPri, Tasks::EExtendedTaskPriority::GameThreadNormalPriLocalQueue);
		EnqueueRenderCommand("Ordinary Render wait", [&](FRHICommandListImmediate&) {
			CheckWait(Tasks::EExtendedTaskPriority::RenderThreadNormalPri, Tasks::EExtendedTaskPriority::RenderThreadNormalPriLocalQueue);
		});
		FlushRenderingCommands();
		FRHIThreadWork Replay;
		Replay.Execute = [&] { CheckWait(Tasks::EExtendedTaskPriority::RHIThreadNormalPri, Tasks::EExtendedTaskPriority::RHIThreadNormalPriLocalQueue); };
		RHI.EnqueueSynchronous(std::move(Replay));
	}

	TEST_F(FRenderResourceLifecycleTests, OrdinaryEventAndForeignOwnerWaitLeaveGameMainPending)
	{
		ASSERT_TRUE(InitializeGameThreadTaskExecutor());
		for (const bool WaitOnEvent : {true, false})
		{
			Tasks::FTaskEvent Gate("External gate");
			auto Render = Tasks::Launch("Foreign owner", [] {}, Gate, Tasks::ETaskPriority::Default, Tasks::EExtendedTaskPriority::RenderThreadNormalPri);
			FThreadEvent MainRan;
			auto Main = Tasks::Launch("Unrelated Game main", [&] { MainRan.Trigger(); }, Tasks::ETaskPriority::Default, Tasks::EExtendedTaskPriority::GameThreadNormalPri);
			auto Producer = Tasks::Launch("Release external gate", [&] {
				const bool Ran = MainRan.WaitFor(0.1);
				Gate.Trigger();
				return Ran;
			});
			if (WaitOnEvent) EXPECT_TRUE(Gate.Wait());
			else EXPECT_TRUE(Render.Wait());
			EXPECT_FALSE(Producer.GetResult());
			EXPECT_FALSE(Main.IsCompleted());
			Main.Wait();
			Render.Wait();
		}
	}

	TEST_F(FRenderResourceLifecycleTests, RenderMainWaitServicesLateTasksWithoutReenteringCommands)
	{
		FThreadEvent InsideWait;
		Tasks::FTaskEvent Done("Late main task");
		std::atomic<bool> CommandRan = false;
		EnqueueRenderCommand("Wait for main arrival", [&](FRHICommandListImmediate&) {
			EnqueueRenderCommandDeferred("Pending command", [&](FRHICommandListImmediate&) { CommandRan = true; });
			auto Local = Tasks::Launch("Pending local", [] {}, Tasks::ETaskPriority::Default, Tasks::EExtendedTaskPriority::RenderThreadNormalPriLocalQueue);
			auto Marker = Tasks::Launch("Entered main wait", [&] { InsideWait.Trigger(); }, Tasks::ETaskPriority::Default, Tasks::EExtendedTaskPriority::RenderThreadNormalPri);
			auto Target = Tasks::Launch("Render task behind event", [] {}, Done, Tasks::ETaskPriority::Default, Tasks::EExtendedTaskPriority::RenderThreadNormalPri);
			EXPECT_TRUE(Target.Wait());
			EXPECT_TRUE(Marker.IsCompleted());
			EXPECT_FALSE(CommandRan.load());
			EXPECT_FALSE(Local.IsCompleted());
		});
		if (!InsideWait.WaitFor(5))
		{
			ADD_FAILURE() << "Render main marker did not execute during the same-owner wait";
			Done.Trigger();
			FlushRenderingCommands();
			return;
		}
		auto Late = Tasks::Launch("Wake main waiter", [&] { Done.Trigger(); }, Tasks::ETaskPriority::Default, Tasks::EExtendedTaskPriority::RenderThreadHiPri);
		FlushRenderingCommands();
		EXPECT_TRUE(Late.IsCompleted());
		EXPECT_TRUE(CommandRan.load());
	}

	TEST_F(FRenderResourceLifecycleTests, RenderMainPipeWaitsForGameNestedCompletion)
	{
		ASSERT_TRUE(InitializeGameThreadTaskExecutor());
		Tasks::FPipe Pipe;
		Tasks::FTaskEvent Child("Nested Game work");
		auto First = Pipe.Launch("Game parent", [&] { Tasks::AddNested(Child); }, Tasks::ETaskPriority::Default, Tasks::EExtendedTaskPriority::GameThreadNormalPri);
		auto Second = Pipe.Launch("Render successor", [&] {
			return IsInRenderingThread() && Pipe.IsInContext() && First.IsCompleted();
		}, Tasks::ETaskPriority::Default, Tasks::EExtendedTaskPriority::RenderThreadHiPri);
		EXPECT_EQ(ProcessThreadUntilIdle(), 1u);
		EXPECT_FALSE(Second.IsCompleted());
		Child.Trigger();
		ASSERT_TRUE(Second.Wait(5));
		EXPECT_TRUE(Second.GetResult());
		EXPECT_TRUE(Pipe.WaitUntilEmpty(5));
	}

	TEST_F(FRenderResourceLifecycleTests, RenderMainDrainsAndRebindsAcrossOwnerGenerations)
	{
		ASSERT_TRUE(InitializeGameThreadTaskExecutor());
		auto Gate = Tasks::Launch("Release at drain", [] {}, Tasks::ETaskPriority::Default, Tasks::EExtendedTaskPriority::GameThreadNormalPri);
		auto Old = Tasks::Launch("Old render generation", [] { return IsInRenderingThread(); },
			Gate, Tasks::ETaskPriority::Default, Tasks::EExtendedTaskPriority::RenderThreadNormalPri);
		ASSERT_TRUE(Gate.Wait());
		ASSERT_TRUE(Old.Wait());
		ShutdownRenderingThread();
		EXPECT_TRUE(Old.IsCompleted());
		EXPECT_TRUE(Old.GetResult());
		Tasks::FTaskEvent Reopen("Open next generation");
		auto Collapsed = Tasks::Launch("Collapsed render", [] { return IsInGameThread(); },
			Reopen, Tasks::ETaskPriority::Default, Tasks::EExtendedTaskPriority::RenderThreadHiPri);
		InitRenderingThread();
		Reopen.Trigger();

		EXPECT_TRUE(Collapsed.GetResult());
		auto New = Tasks::Launch("New render generation", [] { return IsInRenderingThread(); },
			Tasks::ETaskPriority::Default, Tasks::EExtendedTaskPriority::RenderThreadNormalPri);
		ASSERT_TRUE(New.Wait(5));
		EXPECT_TRUE(New.GetResult());
	}

	TEST_F(FRenderResourceLifecycleTests, RenderShutdownRejectsOutstandingOwnerTasks)
	{
		EXPECT_DEATH({
			Tasks::FTaskEvent Gate("Unresolved prerequisite");
			Tasks::Launch("Pending render task", [] {}, Gate, Tasks::ETaskPriority::Default, Tasks::EExtendedTaskPriority::RenderThreadNormalPri);
			ShutdownRenderingThread();
		}, "Named thread shutdown requires completed owner tasks");
	}

	TEST_F(FRenderResourceLifecycleTests, RHIDrainRejectsOutstandingOwnerTasks)
	{
		EXPECT_DEATH({
			FRHIThread Thread;
			require(Thread.Start());
			Tasks::FTaskEvent Gate("Unresolved prerequisite");
			Tasks::Launch("Pending RHI local task", [] {}, Gate, Tasks::ETaskPriority::Default, Tasks::EExtendedTaskPriority::RHIThreadNormalPriLocalQueue);
			Thread.BeginDrain();
		}, "Named thread shutdown requires completed owner tasks");
	}

	TEST_F(FRenderResourceLifecycleTests, AggregateWaitsLeaveRenderLocalProgressToTheCaller)
	{
		Tasks::FPipe Pipe;
		Tasks::FTaskConcurrencyLimiter Limiter(1);
		FThreadEvent BodyStarted, ReleaseBody;
		Limiter.Push("Waiting limiter body", [&](uint32) {
			BodyStarted.Trigger();
			EXPECT_TRUE(ReleaseBody.WaitFor(10.0));
		});
		EXPECT_TRUE(BodyStarted.WaitFor(5.0));

		EnqueueRenderCommand("Drain aggregates on render thread", [&](FRHICommandListImmediate&) {
			EXPECT_TRUE(IsInRenderingThread());
			auto Local = Tasks::Launch("Release aggregate work", [&] { ReleaseBody.Trigger(); },
				Tasks::ETaskPriority::Default, Tasks::EExtendedTaskPriority::RenderThreadNormalPriLocalQueue);
			Pipe.Launch("Pipe work after render dependency", [] {}, Local);
			const auto Start = std::chrono::steady_clock::now();
			EXPECT_FALSE(Pipe.WaitUntilEmpty(0.01));
			const auto AfterPipe = std::chrono::steady_clock::now();
			EXPECT_GE(AfterPipe - Start, std::chrono::milliseconds(10));
			EXPECT_FALSE(Local.IsCompleted());
			EXPECT_TRUE(Local.Wait(5.0));
			EXPECT_TRUE(Pipe.WaitUntilEmpty(5.0));
			EXPECT_TRUE(Limiter.Wait(5.0));
		});
		FlushRenderingCommands();
		ReleaseBody.Trigger();
		EXPECT_TRUE(Pipe.WaitUntilEmpty(5.0));
		EXPECT_TRUE(Limiter.Wait(5.0));
	}

	TEST_F(FRenderResourceLifecycleTests, RenderThreadHelpsLimitedWorkWithTheOnlyWorkerOccupied)
	{
		ShutdownTaskScheduler();
		ASSERT_TRUE(InitializeTaskScheduler({.NumBackgroundWorkers = 1, .OversubscriptionRatio = 1.0f}));
		FThreadEvent WorkerStarted, ReleaseWorker;
		auto Worker = Tasks::Launch("Occupy only worker", [&] {
			WorkerStarted.Trigger();
			EXPECT_TRUE(ReleaseWorker.WaitFor(10.0));
		});
		EXPECT_TRUE(WorkerStarted.WaitFor(5.0));
		Tasks::FTaskConcurrencyLimiter Limiter(1);
		Limiter.Push("Retracted limiter body", [&](uint32) {
			EXPECT_TRUE(IsInRenderingThread());
		});
		EnqueueRenderCommand("Help limited work", [&](FRHICommandListImmediate&) {
			auto Local = Tasks::Launch("Pending local work", [] {}, Tasks::ETaskPriority::Default, Tasks::EExtendedTaskPriority::RenderThreadNormalPriLocalQueue);
			EXPECT_TRUE(Limiter.Wait(0));
			EXPECT_FALSE(Local.IsCompleted());
			EXPECT_TRUE(Local.Wait(5.0));
		});
		FlushRenderingCommands();
		ReleaseWorker.Trigger();
		EXPECT_TRUE(Worker.Wait(5.0));
		EXPECT_TRUE(Limiter.Wait(5.0));
	}

	TEST_F(FRenderResourceLifecycleTests, WorkerCanJoinRenderLocalTaskWhileMainCommandsStayOrdered)
	{
		FThreadEvent WorkerStarted, StartLocalTask, LaterCommandFinished;
		std::vector<int> RenderOrder;
		auto Worker = Tasks::Launch("WorkerWaitingOnRenderLocal", [&] {
			WorkerStarted.Trigger();
			if (!StartLocalTask.WaitFor(5.0)) return false;
			auto Local = Tasks::Launch("RenderLocalDependency", [&] {
				EXPECT_TRUE(IsInRenderingThread());
				RenderOrder.push_back(2);
			}, Tasks::ETaskPriority::Default, Tasks::EExtendedTaskPriority::RenderThreadNormalPriLocalQueue);
			return Local.Wait(5.0);
		});
		EXPECT_TRUE(WorkerStarted.WaitFor(5.0));
		EnqueueRenderCommand("JoinWorker", [&](FRHICommandListImmediate&) {
			RenderOrder.push_back(1);
			EnqueueRenderCommandDeferred("LaterMainCommand", [&](FRHICommandListImmediate&) {
				RenderOrder.push_back(4);
				LaterCommandFinished.Trigger();
			});
			StartLocalTask.Trigger();
			EXPECT_TRUE(Private::FTaskRuntimeAccess::WaitWithNamedThreadSupport(Worker, 5.0, Tasks::ETaskThread::RenderThread_Local));
			RenderOrder.push_back(3);
		});
		EXPECT_TRUE(LaterCommandFinished.WaitFor(10.0));
		FlushRenderingCommands();
		EXPECT_TRUE(Worker.GetResult());
		EXPECT_EQ(RenderOrder, (std::vector<int>{1, 2, 3, 4}));

		auto Idle = Tasks::Launch("RenderLocalWithoutMainCommand", [] {
			return IsInRenderingThread();
		}, Tasks::ETaskPriority::Default, Tasks::EExtendedTaskPriority::RenderThreadNormalPriLocalQueue);
		ASSERT_TRUE(Idle.Wait(5.0));
		EXPECT_TRUE(Idle.GetResult());
	}

	TEST_F(FRenderResourceLifecycleTests, LocalArrivalReleasesActiveWaitBeforeQueuedMainCommandRuns)
	{
		FThreadEvent InsideWait;
		Tasks::FTaskEvent Done("Released by local work");
		std::vector<int> Order;
		EnqueueRenderCommand("Enter local wait", [&](FRHICommandListImmediate&) {
			auto Marker = Tasks::Launch("Signal active wait", [&] { InsideWait.Trigger(); },
				Tasks::ETaskPriority::Default, Tasks::EExtendedTaskPriority::RenderThreadNormalPriLocalQueue);
			EXPECT_TRUE(Private::FTaskRuntimeAccess::WaitWithNamedThreadSupport(Done, 5, Tasks::ETaskThread::RenderThread_Local));
			EXPECT_TRUE(Marker.IsCompleted());
			Order.push_back(2);
		});
		EXPECT_TRUE(InsideWait.WaitFor(5));
		EnqueueRenderCommandDeferred("Main work during wait", [&](FRHICommandListImmediate&) { Order.push_back(3); });
		auto Release = Tasks::Launch("Local work during wait", [&] {
			Order.push_back(1);
			Done.Trigger();
		}, Tasks::ETaskPriority::Default, Tasks::EExtendedTaskPriority::RenderThreadNormalPriLocalQueue);
		FlushRenderingCommands();
		EXPECT_TRUE(Release.Wait(5));
		EXPECT_EQ(Order, (std::vector<int>{1, 2, 3}));
	}

	TEST_F(FRenderResourceLifecycleTests, RenderQueueSupportCompletesChildOfAlreadyRunningWorker)
	{
		ShutdownTaskScheduler();
		ASSERT_TRUE(InitializeTaskScheduler(1));
		FThreadEvent Started, Attach;
		int Calls = 0;
		auto Worker = Tasks::Launch("Attach render child", [&] {
			Started.Trigger();
			if (!Attach.WaitFor(5.0)) { ADD_FAILURE(); return; }
			Tasks::AddNested(Tasks::Launch("Nested render child", [&] {
				EXPECT_TRUE(IsInRenderingThread());
				++Calls;
			}, Tasks::ETaskPriority::Default, Tasks::EExtendedTaskPriority::RenderThreadNormalPriLocalQueue));
		});
		EXPECT_TRUE(Started.WaitFor(5.0));
		EnqueueRenderCommand("Join dynamically attached child", [&](FRHICommandListImmediate&) {
			auto Unrelated = Tasks::Launch("Unrelated render task", [] {}, Tasks::ETaskPriority::Default, Tasks::EExtendedTaskPriority::RenderThreadNormalPriLocalQueue);
			Attach.Trigger();
			EXPECT_FALSE(Worker.Wait(0.02));
			EXPECT_EQ(Calls, 0);
			EXPECT_FALSE(Unrelated.IsCompleted());
			EXPECT_TRUE(Private::FTaskRuntimeAccess::WaitWithNamedThreadSupport(Worker, 5.0, Tasks::ETaskThread::RenderThread_Local));
			EXPECT_EQ(Calls, 1);
		});
		FlushRenderingCommands();
	}

	TEST_F(FRenderResourceLifecycleTests, TriggeredEventsWaitForTheirProducers)
	{
		ASSERT_TRUE(InitializeGameThreadTaskExecutor());
		FThreadEvent WorkerStarted, ReleaseWorker;
		auto Worker = Tasks::Launch("Pending worker prerequisite", [&] {
			WorkerStarted.Trigger();
			EXPECT_TRUE(ReleaseWorker.WaitFor(10.0));
		});
		EXPECT_TRUE(WorkerStarted.WaitFor(5.0));
		Tasks::FTaskEvent WorkerDone("Worker completion"), GameThreadDone("GameThread completion");
		WorkerDone.AddPrerequisites(Worker);
		GameThreadDone.AddPrerequisites(Tasks::Launch("Pending GameThread prerequisite", [] {}, Tasks::ETaskPriority::Default, Tasks::EExtendedTaskPriority::GameThreadNormalPri));
		WorkerDone.Trigger();
		GameThreadDone.Trigger();

		EnqueueRenderCommand("WaitForTriggeredEvents", [&](FRHICommandListImmediate&) {
			EXPECT_TRUE(IsInRenderingThread());
			EXPECT_FALSE(WorkerDone.IsCompleted());
			auto Local = Tasks::Launch("Release worker during wait", [&] { ReleaseWorker.Trigger(); }, Tasks::ETaskPriority::Default, Tasks::EExtendedTaskPriority::RenderThreadNormalPriLocalQueue);
			EXPECT_FALSE(WorkerDone.Wait(0.01));
			EXPECT_EQ(Tasks::WaitAny(Tasks::Prerequisites(WorkerDone), 0.01), INDEX_NONE);
			EXPECT_FALSE(Local.IsCompleted());
			EXPECT_TRUE(Private::FTaskRuntimeAccess::WaitWithNamedThreadSupport(WorkerDone, 5.0, Tasks::ETaskThread::RenderThread_Local));
			EXPECT_FALSE(GameThreadDone.Wait(0.01));
		});
		FlushRenderingCommands();
		ReleaseWorker.Trigger();
		EXPECT_TRUE(WorkerDone.Wait(5.0));
		ProcessThreadUntilIdle();
		EXPECT_TRUE(GameThreadDone.IsCompleted());
	}

	TEST_F(FRenderResourceLifecycleTests, DefaultParallelForLeavesUnrelatedRenderLocalWorkQueued)
	{
		FThreadEvent WorkerStarted, CallerFinishedChunk, LocalRan;
		EnqueueRenderCommand("Default parallel loop", [&](FRHICommandListImmediate&) {
			auto Local = Tasks::Launch("Unrelated render callback", [&] {
				LocalRan.Trigger();
			}, Tasks::ETaskPriority::Default, Tasks::EExtendedTaskPriority::RenderThreadNormalPriLocalQueue);
			Tasks::ParallelFor("Default join", 2, 1, [&](uint64) {
				if (IsInRenderingThread())
				{
					EXPECT_TRUE(WorkerStarted.WaitFor(5));
					CallerFinishedChunk.Trigger();
				}
				else
				{
					WorkerStarted.Trigger();
					EXPECT_TRUE(CallerFinishedChunk.WaitFor(5));
					// Keep the worker busy while the rendering thread joins it.
					EXPECT_FALSE(LocalRan.WaitFor(0.1));
				}
			});
			EXPECT_FALSE(Local.IsCompleted());
			EXPECT_EQ(ProcessThreadUntilIdle(Tasks::ETaskThread::RenderThread_Local), 1u);
			EXPECT_TRUE(Local.IsCompleted());
		});
		FlushRenderingCommands();
	}

	TEST_F(FRenderResourceLifecycleTests, ParallelForJoinsWorkerBodiesAndKeepsMainCommandsOrdered)
	{
		for (bool WithNestedCompletion : {false, true})
		{
			SCOPED_TRACE(WithNestedCompletion);
			FThreadEvent WorkerStarted, WorkerFinished, LaterCommandFinished;
			Tasks::FTaskEvent Nested("External nested completion");
			std::vector<int> Order;
			EnqueueRenderCommand("ParallelLoop", [&](FRHICommandListImmediate&) {
				Order.push_back(1);
				EnqueueRenderCommandDeferred("AfterParallelLoop", [&](FRHICommandListImmediate&) {
					Order.push_back(4);
					LaterCommandFinished.Trigger();
				});
				Tasks::ParallelFor("TwoChunks", 2, 1, [&](uint64) {
					if (IsInRenderingThread())
					{
						EXPECT_TRUE(WorkerStarted.WaitFor(5));
						return;
					}
					EXPECT_TRUE(IsInWorkerThread());
					if (WithNestedCompletion) Tasks::AddNested(Nested);
					auto Local = Tasks::Launch("LocalChunkDependency", [&] {
						EXPECT_TRUE(IsInRenderingThread());
						Order.push_back(2);
						Nested.Trigger();
					}, Tasks::ETaskPriority::Default, Tasks::EExtendedTaskPriority::RenderThreadNormalPriLocalQueue);
					WorkerStarted.Trigger();
					EXPECT_TRUE(Local.Wait(5));
					WorkerFinished.Trigger();
				}, Tasks::EParallelForFlags::PumpRenderingThread);
				EXPECT_TRUE(WorkerFinished.IsTriggered());
				Order.push_back(3);
				Nested.Trigger();
			});
			if (!LaterCommandFinished.WaitFor(15))
			{
				ADD_FAILURE() << "ParallelFor did not release the render thread";
				Nested.Trigger();
			}
			FlushRenderingCommands();
			EXPECT_EQ(Order, (std::vector<int>{1, 2, 3, 4}));
		}
	}

	TEST_F(FRenderResourceLifecycleTests, NestedNamedWaitCanClaimItsTargetButCannotDriveTheQueue)
	{
		ASSERT_TRUE(InitializeGameThreadTaskExecutor());
		FRHIThread RHI;
		ASSERT_TRUE(RHI.Start());
		using enum Tasks::EExtendedTaskPriority;
		for (auto [Target, Queue] : {std::pair{GameThreadNormalPri, Tasks::ETaskThread::GameThread},
			std::pair{RenderThreadNormalPriLocalQueue, Tasks::ETaskThread::RenderThread_Local},
			std::pair{RHIThreadNormalPri, Tasks::ETaskThread::RHIThread}})
		{
			auto Outer = Tasks::Launch("Named queue callback", [Target, Queue] {
				Tasks::FTaskEvent Gate("Unrelated completion");
				auto Unrelated = Tasks::Launch("Signal from queue", [Gate]() mutable { Gate.Trigger(); }, Tasks::ETaskPriority::Default, Target);
				auto Inner = Tasks::Launch("Targeted claim", [] {}, Tasks::ETaskPriority::Default, Target);
				EXPECT_TRUE(Inner.Wait());
				EXPECT_FALSE(Private::FTaskRuntimeAccess::WaitWithNamedThreadSupport(Gate, 0.01, Queue));
				EXPECT_FALSE(Unrelated.IsCompleted());
				EXPECT_TRUE(Unrelated.Wait(5.0));
				EXPECT_TRUE(Gate.IsCompleted());
			}, Tasks::ETaskPriority::Default, Target);
			if (Queue == Tasks::ETaskThread::GameThread) ProcessThreadUntilIdle(Queue);
			EXPECT_TRUE(Outer.Wait(5.0));
		}
	}

	TEST_F(FRenderResourceLifecycleTests, NestedRenderLocalWaitRejectsDependencyOnSuspendedTask)
	{
		EXPECT_DEATH({
			Tasks::FTaskEvent Start("Bind local dependency");
			Tasks::FTask Dependent;
			auto Outer = Tasks::Launch("Outer local task", [&] {
				auto Inner = Tasks::Launch("Nested local task", [&] {
					Dependent.Wait(2.0);
				}, Tasks::ETaskPriority::Default, Tasks::EExtendedTaskPriority::RenderThreadNormalPriLocalQueue);
				EXPECT_TRUE(Tasks::Wait(Tasks::Prerequisites(Inner), 5.0));
			}, Start, Tasks::ETaskPriority::Default, Tasks::EExtendedTaskPriority::RenderThreadNormalPriLocalQueue);
			Dependent = Tasks::Launch("Depends on suspended outer task", [] {}, Outer);
			Start.Trigger();
			EXPECT_TRUE(Outer.Wait(5.0));
		}, "Task wait would create a dependency cycle");
	}

	TEST_F(FRenderResourceLifecycleTests, HostCompletesLocalWorkBeforeStoppingRender)
	{
		ASSERT_TRUE(InitializeGameThreadTaskExecutor());
		const auto Gate = Tasks::Launch("Deferred local prerequisite", [] {}, Tasks::ETaskPriority::Default, Tasks::EExtendedTaskPriority::GameThreadNormalPri);
		std::atomic_uint Runs{0};
		auto OldTask = Tasks::Launch("Old render-thread lifetime", [&] {
			EXPECT_TRUE(IsInRenderingThread());
			++Runs;
		}, Gate, Tasks::ETaskPriority::Default, Tasks::EExtendedTaskPriority::RenderThreadNormalPriLocalQueue);
		ASSERT_TRUE(Gate.Wait());
		ASSERT_TRUE(OldTask.Wait());
		auto Unrelated = Tasks::Launch("Unrelated Game work", [] {}, Tasks::ETaskPriority::Default, Tasks::EExtendedTaskPriority::GameThreadNormalPri);
		ShutdownRenderingThread();
		EXPECT_FALSE(Unrelated.IsCompleted());
		EXPECT_TRUE(Unrelated.Wait());
		EXPECT_TRUE(OldTask.IsCompleted());
		EXPECT_EQ(Runs.load(), 1u);
		EXPECT_DEATH({ (void)Tasks::Launch("Closed local queue", [] {}, Tasks::ETaskPriority::Default, Tasks::EExtendedTaskPriority::RenderThreadNormalPriLocalQueue); }, "");
		InitRenderingThread();
	}

	TEST_F(FRenderResourceLifecycleTests, ShutdownDrainsDeferredSourceAndChildResources)
	{
		struct FSource final : FRenderResource
		{
			explicit FSource(std::shared_ptr<FTestRenderResource> InChild) : Child(std::move(InChild)) {}
			std::shared_ptr<FTestRenderResource> Child;
		};
		const auto Events = std::make_shared<FRenderResourceEvents>();
		auto Source = CreateRenderResource<FSource>(CreateRenderResource<FTestRenderResource>(Events));
		EnqueueRenderCommand("InitializeNestedSource", [Source](FRHICommandListImmediate& Commands) {
			Source->InitResource(Commands);
			Source->Child->InitResource(Commands);
		});
		FlushRenderingCommands();
		Source.reset();
		ShutdownRenderingThread();
		EXPECT_EQ(Events->ReleaseCount, 1);
		EXPECT_TRUE(Events->bDestroyedOnRenderingThread);
		EXPECT_EQ(GetNumInitializedRenderResources(), 0u);
		EXPECT_EQ(GetNumPendingRenderResourceCleanup(), 0u);
		InitRenderingThread();
	}

	TEST_F(FRenderResourceLifecycleTests, SharedSourceReleaseUsesOrderedCleanup)
	{
		const auto Events = std::make_shared<FRenderResourceEvents>();
		auto Resource = CreateRenderResource<FTestRenderResource>(Events);
		EnqueueRenderCommand("InitializeSharedSource", [Resource](FRHICommandListImmediate& Commands) {
			Resource->InitResource(Commands);
		});
		// The accepted initialization owns the last reference; deletion must order
		// release after initialization even without a game-thread initialization read.
		Resource.reset();
		FlushRenderingCommands();
		FlushRenderingCommands();
		EXPECT_EQ(Events->InitCount, 1);
		EXPECT_EQ(Events->ReleaseCount, 1);
		EXPECT_TRUE(Events->bDestroyed);
		EXPECT_TRUE(Events->bDestroyedOnRenderingThread);
		EXPECT_EQ(GetNumInitializedRenderResources(), 0u);
		EXPECT_EQ(GetNumPendingRenderResourceCleanup(), 0u);
	}

	TEST_F(FRenderResourceLifecycleTests,
		AsynchronousInitUpdateReleaseAndCleanupPreserveAffinity)
	{
		const auto Events = std::make_shared<FRenderResourceEvents>();
		auto Resource = std::make_unique<FTestRenderResource>(Events);
		FTestRenderResource* ResourceView = Resource.get();

#if DURIN_BUILD_DEBUG
		ResourceView->SetDebugOwner(FName("/Test/RenderResource"));
#endif
		ResourceView->BeginInit_GameThread();
		ResourceView->BeginUpdateRHI_GameThread();
#if DURIN_BUILD_DEBUG
		ENQUEUE_RENDER_COMMAND(ObserveResourceDiagnostics)(
			[ResourceView](FRHICommandListImmediate&) {
				EXPECT_EQ(ResourceView->GetDebugOwner(),
					FName("/Test/RenderResource"));
			});
#endif
		ResourceView->BeginRelease_GameThread();
		BeginCleanupRenderResource(
			FDeferredRenderResourceCleanup(std::move(Resource)));
		FlushRenderingCommands();

		EXPECT_EQ(Events->InitCount, 2);
		EXPECT_EQ(Events->ReleaseCount, 2);
		EXPECT_TRUE(Events->bCallbacksOnRenderingThread);
		EXPECT_TRUE(Events->bDestroyed);
		EXPECT_TRUE(Events->bDestroyedOnRenderingThread);
		EXPECT_EQ(GetNumInitializedRenderResources(), 0u);
		EXPECT_EQ(GetNumPendingRenderResourceCleanup(), 0u);
	}

	TEST_F(FRenderResourceLifecycleTests,
		DoubleOperationsAreIdempotentAndRegistryRemovalRemainsStable)
	{
		const auto FirstEvents = std::make_shared<FRenderResourceEvents>();
		const auto SecondEvents = std::make_shared<FRenderResourceEvents>();
		auto First = std::make_unique<FTestRenderResource>(FirstEvents);
		auto Second = std::make_unique<FTestRenderResource>(SecondEvents);
		FTestRenderResource* FirstView = First.get();
		FTestRenderResource* SecondView = Second.get();

		FirstView->BeginRelease_GameThread();
		FirstView->BeginInit_GameThread();
		FirstView->BeginInit_GameThread();
		SecondView->BeginInit_GameThread();
		FirstView->BeginRelease_GameThread();
		FirstView->BeginRelease_GameThread();
		SecondView->BeginRelease_GameThread();
		BeginCleanupRenderResource(
			FDeferredRenderResourceCleanup(std::move(First)));
		BeginCleanupRenderResource(
			FDeferredRenderResourceCleanup(std::move(Second)));
		FlushRenderingCommands();

		EXPECT_EQ(FirstEvents->InitCount, 1);
		EXPECT_EQ(FirstEvents->ReleaseCount, 1);
		EXPECT_EQ(SecondEvents->InitCount, 1);
		EXPECT_EQ(SecondEvents->ReleaseCount, 1);
		EXPECT_TRUE(FirstEvents->bDestroyedOnRenderingThread);
		EXPECT_TRUE(SecondEvents->bDestroyedOnRenderingThread);
		EXPECT_EQ(GetNumInitializedRenderResources(), 0u);
	}

	TEST_F(FRenderResourceLifecycleTests,
		ShutdownDrainsAcceptedWorkAndRestarts)
	{
		std::atomic<bool> bAcceptedCommandExecuted = false;
		EnqueueRenderCommand("AcceptedBeforeShutdown",
			[&bAcceptedCommandExecuted](FRHICommandListImmediate&) {
				bAcceptedCommandExecuted.store(true, std::memory_order_release);
			});

		ShutdownRenderingThread();

		EXPECT_TRUE(bAcceptedCommandExecuted.load(
			std::memory_order_acquire));
		EXPECT_FALSE(IsRenderingThreadRunning());
		FlushRenderingCommands();

		InitRenderingThread();
		EXPECT_TRUE(IsRenderingThreadRunning());
	}

	TEST_F(FRenderResourceLifecycleTests,
		OwnerTasksDrainBeforeRenderStopsAndSchedulerStopsLast)
	{
		ShutdownTaskScheduler();
		ASSERT_TRUE(InitializeTaskScheduler(1));

		FThreadEvent ProbeStarted;
		FThreadEvent ReleaseProbe;
		std::atomic<bool> bRenderCommandAccepted = false;
		std::atomic<bool> bRenderCommandExecuted = false;
		Tasks::FTask Probe = Durin::Tasks::FTask(Tasks::Launch("RenderLifecycle.AdmissionProbe", [&]() {
			ProbeStarted.Trigger();
			ReleaseProbe.Wait();
			EnqueueRenderCommand("AcceptedDuringOwnerRetirement",
				[&bRenderCommandExecuted](FRHICommandListImmediate&) {
					bRenderCommandExecuted.store(
						true, std::memory_order_release);
				});
			bRenderCommandAccepted.store(true, std::memory_order_release);
		}));
		const bool bStarted = ProbeStarted.WaitFor(1.0);
		ReleaseProbe.Trigger();
		EXPECT_TRUE(bStarted);
		EXPECT_TRUE(Probe.Wait());

		EXPECT_TRUE(Probe.IsCompleted());
		EXPECT_TRUE(bRenderCommandAccepted.load(std::memory_order_acquire));
		FlushRenderingCommands();
		EXPECT_TRUE(bRenderCommandExecuted.load(std::memory_order_acquire));
		EXPECT_TRUE(IsTaskSchedulerRunning());
		ShutdownRenderingThread();
		EXPECT_FALSE(IsRenderingThreadRunning());
		ShutdownTaskScheduler();
		const FTaskSchedulerDiagnostics SchedulerDiagnostics =
			GetTaskSchedulerDiagnostics();
		EXPECT_FALSE(SchedulerDiagnostics.bRunning);
		EXPECT_EQ(0u, SchedulerDiagnostics.CurrentTrackedTaskCount);

		ASSERT_TRUE(InitializeTaskScheduler(2));
		InitRenderingThread();
	}

	TEST_F(FRenderResourceLifecycleTests,
		ShutdownAuditRejectsLiveRenderResources)
	{
		const auto Events = std::make_shared<FRenderResourceEvents>();
		auto Resource = std::make_unique<FTestRenderResource>(Events);
		FTestRenderResource* ResourceView = Resource.get();
		std::atomic<bool> bAuditAcceptedInvalidState = true;

		ResourceView->BeginInit_GameThread();
		ENQUEUE_RENDER_COMMAND(AuditLiveTestResource)(
			[&bAuditAcceptedInvalidState](FRHICommandListImmediate&) {
				bAuditAcceptedInvalidState.store(
					ValidateRenderResourceShutdown_RenderThread(),
					std::memory_order_release);
			});
		ResourceView->BeginRelease_GameThread();
		FlushRenderingCommands();

		EXPECT_FALSE(bAuditAcceptedInvalidState.load(
			std::memory_order_acquire));
		BeginCleanupRenderResource(
			FDeferredRenderResourceCleanup(std::move(Resource)));
		FlushRenderingCommands();
	}

	TEST_F(FRenderResourceLifecycleTests,
		ShutdownAuditRejectsPendingResourceCleanup)
	{
		const auto Events = std::make_shared<FRenderResourceEvents>();
		auto Resource = std::make_unique<FTestRenderResource>(Events);
		std::mutex GateMutex;
		std::condition_variable GateCV;
		bool bAuditCommandStarted = false;
		bool bRunAudit = false;
		std::atomic<bool> bAuditAcceptedInvalidState = true;

		ENQUEUE_RENDER_COMMAND(AuditPendingTestResourceCleanup)(
			[&](FRHICommandListImmediate&) {
				{
					std::unique_lock Lock(GateMutex);
					bAuditCommandStarted = true;
					GateCV.notify_one();
					GateCV.wait(Lock, [&bRunAudit]() {
						return bRunAudit;
					});
				}
				bAuditAcceptedInvalidState.store(
					ValidateRenderResourceShutdown_RenderThread(),
					std::memory_order_release);
			});

		{
			std::unique_lock Lock(GateMutex);
			GateCV.wait(Lock, [&bAuditCommandStarted]() {
				return bAuditCommandStarted;
			});
		}
		BeginCleanupRenderResource(
			FDeferredRenderResourceCleanup(std::move(Resource)));
		EXPECT_EQ(GetNumPendingRenderResourceCleanup(), 1u);
		{
			std::lock_guard Lock(GateMutex);
			bRunAudit = true;
		}
		GateCV.notify_one();
		FlushRenderingCommands();

		EXPECT_FALSE(bAuditAcceptedInvalidState.load(
			std::memory_order_acquire));
		EXPECT_TRUE(Events->bDestroyedOnRenderingThread);
	}

	TEST_F(FRenderResourceLifecycleTests,
		FinalShutdownDrainsPendingRHIDeletesBeforeStopping)
	{
		std::atomic<bool> bDestroyed = false;
		auto* Resource = new FTestRHIResource(bDestroyed);
		Resource->AddRef();
		Resource->Release();

		EXPECT_EQ(FRHIResource::GetNumPendingDeletes(), 1u);
		ShutdownRenderingThread();

		EXPECT_TRUE(bDestroyed.load(std::memory_order_acquire));
		EXPECT_EQ(FRHIResource::GetNumPendingDeletes(), 0u);
		EXPECT_FALSE(IsRenderingThreadRunning());

		InitRenderingThread();
	}

	TEST_F(FRenderResourceLifecycleTests,
		FenceCompletionBeforeWaitRemainsVisibleAcrossReuse)
	{
		FRenderCommandFence Fence;
		EXPECT_TRUE(Fence.IsFenceComplete());
		Fence.Wait();
		for (int Index = 0; Index < 128; ++Index)
		{
			int PublishedValue = 0;
			FThreadEvent RenderQueueReachedEnd;
			ENQUEUE_RENDER_COMMAND(PublishFenceTestValue)([&](FRHICommandListImmediate&) {
				PublishedValue = Index + 1;
			});
			Fence.BeginFence();
			ENQUEUE_RENDER_COMMAND(ObserveFenceTestCompletion)([&](FRHICommandListImmediate&) {
				RenderQueueReachedEnd.Trigger();
			});
			RenderQueueReachedEnd.Wait();
			EXPECT_TRUE(Fence.IsFenceComplete());
			Fence.Wait();
			EXPECT_EQ(PublishedValue, Index + 1);
			Fence.Wait();
		}
	}

	TEST_F(FRenderResourceLifecycleTests,
		FenceWaitRacesCompletionWithoutLosingWakeups)
	{
		FRenderCommandFence Fence;
		for (int Index = 0; Index < 1024; ++Index)
		{
			int PublishedValue = 0;
			ENQUEUE_RENDER_COMMAND(PublishRacingFenceTestValue)([&](FRHICommandListImmediate&) {
				PublishedValue = Index + 1;
			});
			Fence.BeginFence();
			Fence.Wait();
			EXPECT_EQ(PublishedValue, Index + 1);
			EXPECT_TRUE(Fence.IsFenceComplete());
		}
	}

	TEST_F(FRenderResourceLifecycleTests,
		ReplacingPendingFenceKeepsEachQueuedEventAlive)
	{
		FThreadEvent CommandStarted;
		FThreadEvent ReleaseCommand;
		ENQUEUE_RENDER_COMMAND(BlockReplacedFence)([&](FRHICommandListImmediate&) {
			CommandStarted.Trigger();
			ReleaseCommand.Wait();
		});
		CommandStarted.Wait();
		FRenderCommandFence Fence;
		Fence.BeginFence();
		EXPECT_FALSE(Fence.IsFenceComplete());
		Fence.BeginFence();
		EXPECT_FALSE(Fence.IsFenceComplete());
		ReleaseCommand.Trigger();
		Fence.Wait();
		EXPECT_TRUE(Fence.IsFenceComplete());
	}

	TEST_F(FRenderResourceLifecycleTests,
		PendingFenceSurvivesSchedulerShutdownAndCanBeCreatedAfterward)
	{
		FThreadEvent CommandStarted, ReleaseCommand;
		ENQUEUE_RENDER_COMMAND(BlockFenceUntilRenderShutdown)([&](FRHICommandListImmediate&) {
			CommandStarted.Trigger();
			ReleaseCommand.Wait();
		});
		CommandStarted.Wait();
		FRenderCommandFence Fence;
		Fence.BeginFence();
		EXPECT_FALSE(Fence.IsFenceComplete());
		EXPECT_EQ(GetTaskSchedulerDiagnostics().CurrentTrackedTaskCount, 0u);
		ShutdownTaskScheduler();
		EXPECT_FALSE(Fence.IsFenceComplete());
		FRenderCommandFence AfterShutdown;
		AfterShutdown.BeginFence();
		ReleaseCommand.Trigger();
		ShutdownRenderingThread();
		EXPECT_FALSE(IsTaskSchedulerRunning());
		EXPECT_EQ(GetTaskSchedulerDiagnostics().CurrentTrackedTaskCount, 0u);
		EXPECT_TRUE(Fence.IsFenceComplete());
		Fence.Wait();
		AfterShutdown.Wait();
		ASSERT_TRUE(InitializeTaskScheduler(2));
		InitRenderingThread();
	}

	TEST_F(FRenderResourceLifecycleTests,
		RHIInclusiveFenceWaitsItsCapturedWorkWithoutWaitingLaterWork)
	{
		FRHIThread RHIThread;
		ASSERT_TRUE(RHIThread.Start());
		GCommandListExecutor.SetThreadedMode(RHIThread);
		FThreadEvent WorkStarted, ReleaseWork, ReceiptPublished, LaterWorkStarted, ReleaseLaterWork;
		ENQUEUE_RENDER_COMMAND(DispatchFenceTestRHIWork)([&](FRHICommandListImmediate& Commands) {
			Commands.EnqueueLambda([&]() {
				WorkStarted.Trigger();
				ReleaseWork.Wait();
			});
		});
		FRenderCommandFence Fence;
		Fence.BeginFence(ERenderCommandFenceMode::RHIThread);
		ENQUEUE_RENDER_COMMAND(ObserveFenceTestRHIReceipt)([&](FRHICommandListImmediate&) {
			ReceiptPublished.Trigger();
		});
		ReceiptPublished.Wait();
		WorkStarted.Wait();
		EXPECT_FALSE(Fence.IsFenceComplete());
		FRHIThreadWork LaterWork;
		LaterWork.Execute = [&]() {
			LaterWorkStarted.Trigger();
			ReleaseLaterWork.Wait();
		};
		EXPECT_TRUE(RHIThread.Enqueue(std::move(LaterWork)) != 0);
		ReleaseWork.Trigger();
		LaterWorkStarted.Wait();
		Fence.Wait();
		EXPECT_TRUE(Fence.IsFenceComplete());
		ReleaseLaterWork.Trigger();
		GCommandListExecutor.SetInlineMode();
		RHIThread.Stop();
	}

	TEST_F(FRenderResourceLifecycleTests,
		DestroyingPendingFenceLeavesCallbackStateAlive)
	{
		FThreadEvent CommandStarted;
		FThreadEvent ReleaseCommand;
		ENQUEUE_RENDER_COMMAND(BlockFenceCallback)(
			[&](FRHICommandListImmediate&) {
				CommandStarted.Trigger();
				ReleaseCommand.Wait();
			});
		if (!CommandStarted.WaitFor(1.0))
		{
			ReleaseCommand.Trigger();
			FAIL() << "blocking render command did not start";
		}

		{
			FRenderCommandFence Fence;
			Fence.BeginFence();
		}

		ReleaseCommand.Trigger();
		FlushRenderingCommands();
	}

	TEST_F(FRenderResourceLifecycleTests,
		EndFrameWaitsForRHIFrameNMinusTwoWhileRenderThreadKeepsSubmitting)
	{
		FRHIThread RHIThread;
		ASSERT_TRUE(RHIThread.Start());
		GCommandListExecutor.SetThreadedMode(RHIThread);
		FThreadEvent ReleaseFirst, ReleaseSecond, ThirdFrameSubmitted, ThirdFrameReturned;
		std::atomic<bool> FirstComplete = false;
		std::atomic<bool> SecondComplete = false;
		ENQUEUE_RENDER_COMMAND(FirstFrame)([&](FRHICommandListImmediate& Commands) {
			Commands.EnqueueLambda([&] {
				EXPECT_TRUE(ReleaseFirst.WaitFor(5.0));
				FirstComplete = true;
			});
		});
		FFrameSync::Sync(FFrameSync::EFlushMode::EndFrame);
		ENQUEUE_RENDER_COMMAND(SecondFrame)([&](FRHICommandListImmediate& Commands) {
			Commands.EnqueueLambda([&] {
				EXPECT_TRUE(ReleaseSecond.WaitFor(5.0));
				SecondComplete = true;
			});
		});
		FFrameSync::Sync(FFrameSync::EFlushMode::EndFrame);
		EXPECT_FALSE(FirstComplete.load());
		ENQUEUE_RENDER_COMMAND(ThirdFrame)([&](FRHICommandListImmediate& Commands) {
			Commands.EnqueueLambda([] {});
			Commands.ImmediateFlush(EImmediateFlushType::DispatchToRHIThread);
			ThirdFrameSubmitted.Trigger();
		});
		std::thread Release([&] {
			EXPECT_TRUE(ThirdFrameSubmitted.WaitFor(2.0));
			EXPECT_FALSE(ThirdFrameReturned.WaitFor(0.1));
			ReleaseFirst.Trigger();
		});
		FFrameSync::Sync(FFrameSync::EFlushMode::EndFrame);
		ThirdFrameReturned.Trigger();
		EXPECT_TRUE(FirstComplete.load());
		EXPECT_FALSE(SecondComplete.load());
		ReleaseSecond.Trigger();
		Release.join();
		FFrameSync::Sync(FFrameSync::EFlushMode::Threads);
		EXPECT_TRUE(SecondComplete.load());
		GCommandListExecutor.SetInlineMode();
		RHIThread.Stop();
	}

#if DO_CHECK
	TEST_F(FRenderResourceLifecycleTests,
		FinalShutdownRejectsASecondInvocation)
	{
		EXPECT_DEATH_IF_SUPPORTED(
			{
				ShutdownRenderingThread();
				ShutdownRenderingThread();
			},
			"");
	}
#endif
}

static_assert(!std::is_copy_constructible_v<Durin::FSceneViewStateOwner>);
static_assert(!std::is_copy_assignable_v<Durin::FSceneViewStateOwner>);
static_assert(std::is_nothrow_move_constructible_v<Durin::FSceneViewStateOwner>);
static_assert(std::is_nothrow_move_assignable_v<Durin::FSceneViewStateOwner>);

TEST(FSceneViewStatePublicContractTests, DefaultIdentityAndOwnerAreStateless)
{
	const Durin::FSceneViewStateId Id;
	Durin::FSceneViewStateOwner Owner;
	EXPECT_FALSE(Id.IsValid());
	EXPECT_FALSE(static_cast<bool>(Id));
	EXPECT_FALSE(static_cast<bool>(Owner));
	EXPECT_EQ(Owner.GetId(), Id);
	Owner.Reset();
}
