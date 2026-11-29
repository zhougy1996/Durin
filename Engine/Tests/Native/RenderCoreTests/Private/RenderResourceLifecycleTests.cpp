#include "Threading/Task.h"
#include <gtest/gtest.h>

#include "CoreGlobals.h"
#include "HAL/PlatformLTS.h"
#include "RHICommandList.h"
#include "RHIThread.h"
#include "RenderResource.h"
#include "SceneViewState.h"
#include "RenderingThread.h"
#include "Threading/TaskConcurrencyLimiter.h"
#include "Threading/TaskPipe.h"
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
			auto Local = Tasks::LaunchTask("Release aggregate work", [&] { ReleaseBody.Trigger(); },
				Tasks::ETaskThread::RenderThread_Local);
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
		ASSERT_TRUE(InitializeTaskScheduler(1));
		FThreadEvent WorkerStarted, ReleaseWorker;
		auto Worker = Tasks::LaunchTask("Occupy only worker", [&] {
			WorkerStarted.Trigger();
			EXPECT_TRUE(ReleaseWorker.WaitFor(10.0));
		});
		EXPECT_TRUE(WorkerStarted.WaitFor(5.0));
		Tasks::FTaskConcurrencyLimiter Limiter(1);
		Limiter.Push("Retracted limiter body", [&](uint32) {
			EXPECT_TRUE(IsInRenderingThread());
		});
		EnqueueRenderCommand("Help limited work", [&](FRHICommandListImmediate&) {
			auto Local = Tasks::LaunchTask("Pending local work", [] {}, Tasks::ETaskThread::RenderThread_Local);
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
		auto Worker = Tasks::LaunchTask("WorkerWaitingOnRenderLocal", [&] {
			WorkerStarted.Trigger();
			if (!StartLocalTask.WaitFor(5.0)) return false;
			auto Local = Tasks::LaunchTask("RenderLocalDependency", [&] {
				EXPECT_TRUE(IsInRenderingThread());
				RenderOrder.push_back(2);
			}, Tasks::ETaskThread::RenderThread_Local);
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

		auto Idle = Tasks::LaunchTask("RenderLocalWithoutMainCommand", [] {
			return IsInRenderingThread();
		}, Tasks::ETaskThread::RenderThread_Local);
		ASSERT_TRUE(Idle.Wait(5.0));
		EXPECT_TRUE(Idle.GetResult());
	}

	TEST_F(FRenderResourceLifecycleTests, LocalArrivalReleasesActiveWaitBeforeQueuedMainCommandRuns)
	{
		FThreadEvent InsideWait;
		Tasks::FTaskEvent Done("Released by local work");
		std::vector<int> Order;
		EnqueueRenderCommand("Enter local wait", [&](FRHICommandListImmediate&) {
			auto Marker = Tasks::LaunchTask("Signal active wait", [&] { InsideWait.Trigger(); },
				Tasks::ETaskThread::RenderThread_Local);
			EXPECT_TRUE(Private::FTaskRuntimeAccess::WaitWithNamedThreadSupport(Done, 5, Tasks::ETaskThread::RenderThread_Local));
			EXPECT_TRUE(Marker.IsCompleted());
			Order.push_back(2);
		});
		EXPECT_TRUE(InsideWait.WaitFor(5));
		EnqueueRenderCommandDeferred("Main work during wait", [&](FRHICommandListImmediate&) { Order.push_back(3); });
		auto Release = Tasks::LaunchTask("Local work during wait", [&] {
			Order.push_back(1);
			Done.Trigger();
		}, Tasks::ETaskThread::RenderThread_Local);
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
		auto Worker = Tasks::LaunchTask("Attach render child", [&] {
			Started.Trigger();
			if (!Attach.WaitFor(5.0)) { ADD_FAILURE(); return; }
			Tasks::AddNested(Tasks::LaunchTask("Nested render child", [&] {
				EXPECT_TRUE(IsInRenderingThread());
				++Calls;
			}, Tasks::ETaskThread::RenderThread_Local));
		});
		EXPECT_TRUE(Started.WaitFor(5.0));
		EnqueueRenderCommand("Join dynamically attached child", [&](FRHICommandListImmediate&) {
			auto Unrelated = Tasks::LaunchTask("Unrelated render task", [] {}, Tasks::ETaskThread::RenderThread_Local);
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
		ASSERT_TRUE(InitializeGameThreadDeferredExecutor());
		FThreadEvent WorkerStarted, ReleaseWorker;
		auto Worker = Tasks::LaunchTask("Pending worker prerequisite", [&] {
			WorkerStarted.Trigger();
			EXPECT_TRUE(ReleaseWorker.WaitFor(10.0));
		});
		EXPECT_TRUE(WorkerStarted.WaitFor(5.0));
		Tasks::FTaskEvent WorkerDone("Worker completion"), GameThreadDone("GameThread completion");
		WorkerDone.AddPrerequisites(Worker);
		GameThreadDone.AddPrerequisites(Tasks::LaunchTask("Pending GameThread prerequisite", [] {}, Tasks::ETaskThread::GameThread));
		WorkerDone.Trigger();
		GameThreadDone.Trigger();

		EnqueueRenderCommand("WaitForTriggeredEvents", [&](FRHICommandListImmediate&) {
			EXPECT_TRUE(IsInRenderingThread());
			EXPECT_FALSE(WorkerDone.IsCompleted());
			auto Local = Tasks::LaunchTask("Release worker during wait", [&] { ReleaseWorker.Trigger(); }, Tasks::ETaskThread::RenderThread_Local);
			EXPECT_FALSE(WorkerDone.Wait(0.01));
			EXPECT_EQ(Tasks::WaitAny(Tasks::Prerequisites(WorkerDone), 0.01), INDEX_NONE);
			EXPECT_FALSE(Local.IsCompleted());
			EXPECT_TRUE(Private::FTaskRuntimeAccess::WaitWithNamedThreadSupport(WorkerDone, 5.0, Tasks::ETaskThread::RenderThread_Local));
			EXPECT_FALSE(GameThreadDone.Wait(0.01));
		});
		FlushRenderingCommands();
		ReleaseWorker.Trigger();
		EXPECT_TRUE(WorkerDone.Wait(5.0));
		PumpGameThreadDeferredWork();
		EXPECT_TRUE(GameThreadDone.IsCompleted());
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
				Tasks::ParallelFor("TwoChunks", 2, 1, [&](uint64 Index) {
					if (Index == 0)
					{
						EXPECT_TRUE(IsInRenderingThread());
						EXPECT_TRUE(WorkerStarted.WaitFor(5));
						return;
					}
					EXPECT_TRUE(IsInWorkerThread());
					if (WithNestedCompletion) Tasks::AddNested(Nested);
					auto Local = Tasks::LaunchTask("LocalChunkDependency", [&] {
						EXPECT_TRUE(IsInRenderingThread());
						Order.push_back(2);
						Nested.Trigger();
					}, Tasks::ETaskThread::RenderThread_Local);
					WorkerStarted.Trigger();
					EXPECT_TRUE(Local.Wait(5));
					WorkerFinished.Trigger();
				});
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
		ASSERT_TRUE(InitializeGameThreadDeferredExecutor());
		for (auto Target : {Tasks::ETaskThread::GameThread, Tasks::ETaskThread::RenderThread_Local})
		{
			auto Outer = Tasks::LaunchTask("Named queue callback", [Target] {
				Tasks::FTaskEvent Gate("Unrelated completion");
				auto Unrelated = Tasks::LaunchTask("Signal from queue", [Gate]() mutable { Gate.Trigger(); }, Target);
				auto Inner = Tasks::LaunchTask("Targeted claim", [] {}, Target);
				EXPECT_TRUE(Inner.Wait(5.0));
				EXPECT_FALSE(Private::FTaskRuntimeAccess::WaitWithNamedThreadSupport(Gate, 0.01, Tasks::ETaskThread::RenderThread_Local));
				EXPECT_FALSE(Unrelated.IsCompleted());
				EXPECT_TRUE(Unrelated.Wait(5.0));
				EXPECT_TRUE(Gate.IsCompleted());
			}, Target);
			EXPECT_TRUE(Outer.Wait(5.0));
		}
	}

	TEST_F(FRenderResourceLifecycleTests, NestedRenderLocalWaitRejectsDependencyOnSuspendedTask)
	{
		EXPECT_DEATH({
			Tasks::FTaskEvent Start("Bind local dependency");
			Tasks::FTask Dependent;
			auto Outer = Tasks::LaunchTask("Outer local task", [&] {
				auto Inner = Tasks::LaunchTask("Nested local task", [&] {
					Dependent.Wait(2.0);
				}, Tasks::ETaskThread::RenderThread_Local);
				EXPECT_TRUE(Tasks::Wait(Tasks::Prerequisites(Inner), 5.0));
			}, Start, Tasks::ETaskThread::RenderThread_Local);
			Dependent = Tasks::LaunchTask("Depends on suspended outer task", [] {}, Outer);
			Start.Trigger();
			EXPECT_TRUE(Outer.Wait(5.0));
		}, "Task wait would create a dependency cycle");
	}

	TEST_F(FRenderResourceLifecycleTests, ShutdownExecutesAcceptedLocalWorkBehindGameThreadPrerequisite)
	{
		ASSERT_TRUE(InitializeGameThreadDeferredExecutor());
		const auto Gate = Tasks::LaunchTask("Deferred local prerequisite", [] {}, Tasks::ETaskThread::GameThreadDeferred);
		std::atomic_uint Runs{0};
		auto OldTask = Tasks::LaunchTask("Old render-thread lifetime", [&] {
			EXPECT_TRUE(IsInRenderingThread());
			++Runs;
		}, Gate, Tasks::ETaskThread::RenderThread_Local);
		ShutdownRenderingThread();
		EXPECT_TRUE(OldTask.IsCompleted());
		EXPECT_EQ(Runs.load(), 1u);
		EXPECT_DEATH({ (void)Tasks::LaunchTask("Closed local queue", [] {}, Tasks::ETaskThread::RenderThread_Local); }, "");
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
		Tasks::FTask Probe = Durin::Tasks::FTask(Tasks::LaunchTask("RenderLifecycle.AdmissionProbe", [&]() {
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
		EXPECT_EQ(0u, SchedulerDiagnostics.NonterminalTaskCount);
		EXPECT_GE(SchedulerDiagnostics.RetainedTerminalHandleCount, 1u);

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
		EXPECT_EQ(GetTaskSchedulerDiagnostics().NonterminalTaskCount, 0u);
		ShutdownTaskScheduler();
		EXPECT_FALSE(Fence.IsFenceComplete());
		FRenderCommandFence AfterShutdown;
		AfterShutdown.BeginFence();
		ReleaseCommand.Trigger();
		ShutdownRenderingThread();
		EXPECT_FALSE(IsTaskSchedulerRunning());
		EXPECT_EQ(GetTaskSchedulerDiagnostics().NonterminalTaskCount, 0u);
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
