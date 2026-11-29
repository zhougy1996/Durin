#include "TaskLifecycleTestSupport.h"
#include "Threading/ThreadEvent.h"

namespace Durin
{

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
			Current = Tasks::LaunchTask("NestedChain", [Child = Current,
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
	static_assert(sizeof(Tasks::TTask<void>) == sizeof(Tasks::FTask));
	static_assert(sizeof(Tasks::TTask<int>) == sizeof(Tasks::FTask));

	TEST_F(FTaskCloseTests, VoidTasksPublishOnlyAfterCaptureAndNestedRetirement)
	{
		ASSERT_TRUE(InitializeTaskScheduler(1));
		ASSERT_TRUE(InitializeGameThreadDeferredExecutor());
		Tasks::FTaskEvent Gate("VoidNestedGate");
		auto Capture = std::make_shared<int>(42);
		std::weak_ptr<int> WeakCapture = Capture;
		auto Parent = Tasks::LaunchTask("VoidParent", [Capture = std::move(Capture), Gate] { Tasks::AddNested(Gate); },
			Tasks::ETaskThread::GameThread);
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
		{
			Tasks::FTaskEvent Event("Triggered subsequent");
			Event.AddPrerequisites(Gate);
			auto Task = Tasks::LaunchTask("Detached subsequent", [&] { ++Calls; Ran.Trigger(); }, Event);
			Event.Trigger();
			// Consume the task's owning prerequisite link before dropping both handles.
			EXPECT_FALSE(Task.TryRetractAndExecute());
		}
		EXPECT_EQ(Calls.load(), 0);
		Gate.Trigger();
		EXPECT_TRUE(Ran.WaitFor(2));
		ShutdownTaskScheduler();
		EXPECT_EQ(Calls.load(), 1);
	}

	TEST_F(FTaskCloseTests, VoidTaskCompletesAfterItsPrerequisite)
	{
		ASSERT_TRUE(InitializeTaskScheduler(1));
		Tasks::FTaskEvent Ready("VoidOutcome");
		auto Task = Tasks::LaunchTask("VoidOutcomeTask", [] {}, Ready);
		EXPECT_FALSE(Task.IsCompleted());
		Ready.Trigger();
		EXPECT_TRUE(Task.Wait());
	}

	TEST_F(FTaskCloseTests, ClosedAdmissionDispatchesEventPublicationAndJoinsDroppedProducerCaptures)
	{
		ASSERT_TRUE(InitializeTaskScheduler(1));
		ASSERT_TRUE(InitializeGameThreadDeferredExecutor());
		Tasks::FTaskEvent Signal("EarlyProducerSignal");
		FThreadEvent Started, Release;
		std::atomic<bool> Retired = false;
		struct FRetirement { std::atomic<bool>& Flag; ~FRetirement() { Flag = true; } };
		auto Producer = Tasks::LaunchTask("TrackedProducer", [&, Signal,
			Capture = std::shared_ptr<FRetirement>(new FRetirement{Retired})]() mutable {
			Started.Trigger();
			// Observe the actual admission transition, not a timing approximation.
			while (IsTaskSchedulerRunning()) std::this_thread::yield();
			Signal.Trigger();
			Release.Wait();
		});
		auto Publication = Tasks::LaunchTask("PreadmittedPublication", [&] {
				EXPECT_FALSE(IsTaskSchedulerRunning());
				EXPECT_FALSE(Retired.load());
				Release.Trigger();
			}, Signal, Tasks::ETaskThread::GameThread);
		Started.Wait(); Producer = {};
		ShutdownTaskSystem();
		EXPECT_TRUE(Retired.load());
		EXPECT_TRUE(Publication.IsCompleted());
		const auto Diagnostics = GetTaskSchedulerDiagnostics();
		EXPECT_EQ(0u, Diagnostics.NonterminalTaskCount);
		EXPECT_EQ(0u, Diagnostics.ActiveWorkerCount);
		EXPECT_EQ(0u, Diagnostics.QueueDepth);
		EXPECT_EQ(0u, GetGameThreadDeferredWorkQueueDiagnostics().QueueDepth);
	}

	TEST_F(FTaskCloseTests, SharedPayloadOutlivesTaskHandlesAfterShutdown)
	{
		ASSERT_TRUE(InitializeTaskScheduler(2));
		std::atomic<uint32> Retired = 0;
		struct FOwner { std::atomic<uint32>& Count; ~FOwner() { ++Count; } };
		auto Seed = Tasks::LaunchTask("OwnedSeed", [&] { return std::make_shared<FOwner>(Retired); });
		auto Published = Tasks::LaunchTask("RetainView", [Seed] { return Seed.GetResult(); }, Seed);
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

	TEST_F(FTaskCloseTests, WideDependenciesKeepAllRegistrations)
	{
		ASSERT_TRUE(InitializeTaskScheduler(2));
		constexpr uint32 Count = 4096;
		Tasks::FTaskEvent Gate("WideGate");
		FThreadEvent Registered;
		std::atomic<uint32> Runs = 0;
		std::vector<Tasks::FTask> Children;
		for (uint32 Index = 0; Index < Count; ++Index)
			Children.push_back(Tasks::LaunchTask("WideChild", [&] { ++Runs; }, Gate));
		auto Parent = Tasks::LaunchTask("WideParent", [&] {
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

	TEST_F(FTaskCloseTests, PreparedDependenciesDrainAfterProducersStop)
	{
		ASSERT_TRUE(InitializeTaskScheduler({.NumWorkerThreads = 2, .TaskWarningThreshold = 32}));
		Tasks::FTaskEvent Gate("PreparationCloseGate");
		FThreadEvent Start;
		std::atomic<uint32> Ready = 0, Accepted = 0, Runs = 0;
		std::array<std::thread, 4> Producers;
		for (auto& Producer : Producers)
			Producer = std::thread([&] {
				++Ready;
				Start.Wait();
				for (uint32 Index = 0; Index < 128; ++Index)
				{
					auto Admission = Tasks::LaunchTask("PreparedClose", [&] { ++Runs; }, Gate);
					EXPECT_TRUE(Admission.IsValid());
					++Accepted;
				}
			});
		while (Ready.load() != Producers.size()) std::this_thread::yield();
		Start.Trigger();
		Gate.Trigger();
		for (auto& Producer : Producers) Producer.join();
		ShutdownTaskScheduler();
		EXPECT_EQ(Runs.load(), Accepted.load());
		EXPECT_EQ(GetTaskSchedulerDiagnostics().CurrentTrackedTaskCount, 0u);
		// Reusing the event in another lifetime also exercises completed-node
		// registration after all speculative reservations have been rolled back.
		ASSERT_TRUE(InitializeTaskScheduler(1));
		EXPECT_TRUE(Tasks::LaunchTask("AfterPreparedClose", [] {}, Gate).Wait());
	}

	TEST_F(FTaskCloseTests, CombinedWaitInspectionPreservesCyclePrecedenceAndClosedRequirements)
	{
		ASSERT_TRUE(InitializeTaskScheduler(1));
		Tasks::FTaskEvent ClosedUnknown("ClosedUnknown");
		ClosedUnknown.Trigger();
		Tasks::FTaskEvent Gate("KnownProgress");
		Tasks::FTask Tail = Gate;
		for (uint32 Index = 0; Index < 128; ++Index)
			Tail = Tasks::LaunchTask("SharedInspectionGraph", [] {}, Tasks::Prerequisites(Tail, ClosedUnknown));
		auto Observer = Tasks::LaunchTask("CheckClosedRequirements", [&] {
			EXPECT_FALSE(Tail.Wait(0.001));
			Gate.Trigger();
		});
		Observer.Wait();
		EXPECT_TRUE(Tail.Wait(2));

		EXPECT_DEATH({
			Tasks::FTaskEvent Unknown("PendingUnknown");
			Tasks::FTaskEvent Cycle("CycleAndUnknown");
			FThreadEvent Bound;
			auto Parent = Tasks::LaunchTask("CyclePrecedence", [&] {
				Bound.Wait();
				Cycle.Wait(2);
			});
			Cycle.AddPrerequisites(Tasks::Prerequisites(Parent, Unknown));
			Cycle.Trigger();
			Bound.Trigger();
			Parent.Wait();
		}, "Task wait would create a dependency cycle");
	}

	TEST_F(FTaskCloseTests, CancellationRequestsPreserveDependenciesBodiesAndResults)
	{
		ASSERT_TRUE(InitializeTaskScheduler(1));
		for (bool Shared : {false, true})
		{
			Tasks::FCancellationToken Cancellation;
			if (Shared) Cancellation.Cancel();
			Tasks::FTaskEvent Gate("CanceledPrerequisiteGate");
			uint32 Runs = 0;
			auto Task = Tasks::LaunchTask("CooperativeRoot", [&]() {
			const auto& Token = Cancellation;
				EXPECT_TRUE(Token.IsCanceled());
				++Runs;
				return std::make_unique<int>(42);
			}, Gate);
			if (!Shared) Cancellation.Cancel();
			EXPECT_FALSE(Task.IsCompleted());
			EXPECT_FALSE(Task.Wait(0));
			EXPECT_EQ(Runs, 0u);
			Tasks::FCancellationToken IndependentCancellation;
			auto Next = Tasks::LaunchTask(DURIN_SOURCE_LOCATION, [Task, &IndependentCancellation]() {
				const auto& Token = IndependentCancellation;
				auto& Value = Task.GetResult();
				EXPECT_FALSE(Token.IsCanceled());
				return *Value + 1;
			}, Task);
			Gate.Trigger();
			EXPECT_EQ(Next.GetResult(), 43);
			EXPECT_EQ(Runs, 1u);
			EXPECT_TRUE(Task.IsCompleted());
			EXPECT_EQ(*Task.GetResult(), 42);
		}
	}

	TEST_F(FTaskCloseTests, NestedParentRetainsItsValueUntilChildCompletes)
	{
		ASSERT_TRUE(InitializeTaskScheduler(1));
		Tasks::FTaskEvent Gate("CooperativeNestedGate");
		FThreadEvent BodyFinished;
		auto Parent = Tasks::LaunchTask("CooperativeNestedParent", [&] {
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
		ASSERT_TRUE(InitializeGameThreadDeferredExecutor());
		FThreadEvent Started;
		auto Running = Tasks::LaunchTask("CooperativeShutdownRunning", [&]() {
			const auto& Token = TestCancellation;
			Started.Trigger();
			const auto Deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
			while (!Token.IsCanceled() && std::chrono::steady_clock::now() < Deadline) std::this_thread::yield();
			EXPECT_TRUE(Token.IsCanceled());
		});
		ASSERT_TRUE(Started.WaitFor(1));
		uint32 Runs = 0;
		auto Deferred = Tasks::LaunchTask(DURIN_SOURCE_LOCATION, [&]() {
			const auto& Token = TestCancellation;
			EXPECT_TRUE(Token.IsCanceled()); ++Runs;
		}, Tasks::ETaskThread::GameThread);
		auto Dependent = Tasks::LaunchTask("CooperativeShutdownDependent", [&]() {
			const auto& Token = TestCancellation;
			EXPECT_TRUE(Token.IsCanceled()); ++Runs;
		}, Tasks::Prerequisites(Deferred));
		TestCancellation.Cancel();
		ShutdownTaskSystem();
		EXPECT_EQ(Runs, 2u);
		for (Tasks::FTask Task : {Tasks::FTask(Running), Tasks::FTask(Deferred), Tasks::FTask(Dependent)})
			EXPECT_TRUE(Task.IsCompleted());
		EXPECT_EQ(GetTaskSchedulerDiagnostics().CurrentTrackedTaskCount, 0u);
	}

	TEST_F(FTaskCloseTests, NestedRetractionReleasesResultPinsAndNotifiesExecutionWaiters)
	{
		ASSERT_TRUE(InitializeTaskScheduler(1));
		for (bool ChildFirst : {false, true})
		{
			Tasks::FTaskEvent Outer("MixedDependencyTarget");
			Tasks::FTaskEvent Gate("MixedDependencyGate");
			Tasks::FTaskEvent ChildGate("MixedChildGate");
			std::weak_ptr<int> Weak;
			{
				auto Value = std::make_shared<int>(42);
				Weak = Value;
				auto Child = Tasks::LaunchTask("PinnedChild", [Value] { return Value; }, ChildGate);
				if (!ChildFirst) Outer.AddPrerequisites(Gate);
				Outer.AddPrerequisites(Child);
				if (ChildFirst) Outer.AddPrerequisites(Gate);
				ChildGate.Trigger();
				ASSERT_TRUE(Child.Wait());
			}
			EXPECT_FALSE(Weak.expired());
			auto Waiter = Tasks::LaunchTask("MixedDependencyWaiter", [&] {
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


	TEST_F(FTaskCloseTests, LateBindingAfterRetractionPreservesPrerequisiteIdsAndUnlocksDependents)
	{
		ASSERT_TRUE(InitializeTaskScheduler(1));
		ASSERT_TRUE(InitializeGameThreadDeferredExecutor());
		Tasks::FTaskEvent Ready("Ready"), Gate("Gate"), Leaf("Leaf"), Independent("Independent");
		std::weak_ptr<int> Result;
		uint64 ProducerId;
		Tasks::FTask Join;
		{
			auto Value = std::make_shared<int>(42);
			Result = Value;
			auto Producer = Tasks::LaunchTask("Producer", [Value] { return Value; }, Ready, Tasks::ETaskThread::GameThread);
			ProducerId = Producer.GetTaskId();
			Join = Tasks::LaunchTask("Join", [] {}, Tasks::Prerequisites(Producer, Gate));
			Leaf.AddPrerequisites(Join);
			Ready.Trigger();
			EXPECT_FALSE(Join.TryRetractAndExecute());
			EXPECT_TRUE(Producer.IsCompleted());
		}
		EXPECT_TRUE(Result.expired());
		EXPECT_EQ(Join.GetDiagnostics().PrerequisiteTaskIds, (std::vector<uint64>{ProducerId, Gate.GetTaskId()}));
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
		ASSERT_TRUE(InitializeTaskScheduler(1));
		for (bool NestedParent : {false, true})
		{
			Tasks::FTaskEvent Gate("ReadinessGate");
			Tasks::FTaskEvent Event("NestedWaitTarget");
			auto Child = Tasks::LaunchTask("LateReadyChild", [] {}, Tasks::Prerequisites(Gate));
			Tasks::FTask Target;
			if (NestedParent)
			{
				Target = Tasks::LaunchTask("NestedWaitParent", [Child] { Tasks::AddNested(Child); });
			}
			else
			{
				Event.AddPrerequisites(Child);
				Target = Event;
			}
			Event.Trigger();
			FThreadEvent Waiting;
			auto Waiter = Tasks::LaunchTask("OnlyWorkerNodeWaiter", [&] {
				// Neither wait can claim a consumed child when its gate opens.
				EXPECT_FALSE(Target.Wait(0.005));
				Waiting.Trigger();
				EXPECT_FALSE(Target.Wait(0.05));
			});
			EXPECT_TRUE(Waiting.WaitFor(1));
			std::atomic<bool> UnrelatedRan = false;
			auto Unrelated = Tasks::LaunchTask("UnrelatedReadyNode", [&] { UnrelatedRan = true; });
			EXPECT_FALSE(UnrelatedRan.load());
			Gate.Trigger();
			EXPECT_TRUE(Waiter.Wait(3));
			EXPECT_TRUE(Target.Wait(2));
			EXPECT_TRUE(Child.IsCompleted());
			EXPECT_TRUE(Unrelated.Wait(1));
		}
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
