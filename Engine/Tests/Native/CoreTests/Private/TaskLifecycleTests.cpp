#include "Threading/Private/TaskQueueLaunch.h"
#include "TaskLifecycleTestSupport.h"
#include "Threading/ThreadEvent.h"
#include "Threading/RunnableThread.h"
#include "Threading/Private/TaskPrerequisites.h"
#include "Containers/InlineAllocator.h"

#include <barrier>

namespace Durin
{
	TEST_F(FTaskCloseTests, BackgroundGroupHonorsAllFiveLanesAndInheritedPriority)
	{
		using enum Tasks::ETaskPriority;
		ASSERT_TRUE(InitializeTaskScheduler({.NumBackgroundWorkers = 1, .OversubscriptionRatio = 1.0f}));
		FThreadEvent Busy, Release, Drained;
		auto Blocker = Tasks::Launch("Hold background worker", [&] { Busy.Trigger(); Release.WaitFor(5); });
		EXPECT_TRUE(Busy.WaitFor(2));
		std::vector<Tasks::ETaskPriority> Order;
		const std::array Expected{High, Normal, BackgroundHigh, BackgroundNormal, BackgroundLow};
		for (auto Priority : Expected | std::views::reverse)
		{
			auto Handle = Tasks::Launch("Check lane", [&, Priority] {
				EXPECT_TRUE(std::string_view(GetCurrentThreadName()).starts_with("BackgroundWorker-"));
				Tasks::FTaskEvent Gate("Inheritance");
				auto Child = Tasks::Launch("Inherit", [] {}, Gate, Inherit);
				EXPECT_EQ(Child.GetPriority(), Priority);
				Gate.Trigger();
				Order.push_back(Priority);
				if (Order.size() == Expected.size()) Drained.Trigger();
			}, Priority);
			EXPECT_EQ(Handle.GetPriority(), Priority);
		}
		auto External = Tasks::Launch("External inheritance", [] {}, Inherit);
		EXPECT_EQ(External.GetPriority(), Normal);
		Release.Trigger();
		EXPECT_TRUE(Drained.WaitFor(5));
		ShutdownTaskScheduler();
		EXPECT_TRUE(std::ranges::equal(Order, Expected));
	}

	TEST_F(FTaskCloseTests, ForegroundWorkersLeaveBackgroundWorkForTheBackgroundGroup)
	{
		using enum Tasks::ETaskPriority;
		ASSERT_TRUE(InitializeTaskScheduler({.NumForegroundWorkers = 1, .NumBackgroundWorkers = 1}));
		FThreadEvent Busy, Release, ForegroundRan, BackgroundRan;
		auto Blocker = Tasks::Launch("Hold background group", [&] {
			LowLevelTasks::Private::FOversubscriptionAllowedScope NoCompensation(false);
			Busy.Trigger();
			Release.WaitFor(5);
		}, BackgroundNormal);
		EXPECT_TRUE(Busy.WaitFor(2));
		auto Background = Tasks::Launch("Background work", [&] {
			EXPECT_TRUE(std::string_view(GetCurrentThreadName()).starts_with("BackgroundWorker-"));
			BackgroundRan.Trigger();
		}, BackgroundHigh);
		auto Foreground = Tasks::Launch("Foreground work", [&] {
			EXPECT_TRUE(std::string_view(GetCurrentThreadName()).starts_with("ForegroundWorker-"));
			ForegroundRan.Trigger();
		}, Normal);
		EXPECT_TRUE(ForegroundRan.WaitFor(2));
		EXPECT_FALSE(BackgroundRan.IsTriggered());
		Release.Trigger();
		EXPECT_TRUE(BackgroundRan.WaitFor(2));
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
				.NumBackgroundWorkers = Background ? 1u : 0u}));
			const auto Priority = Background ? Tasks::ETaskPriority::BackgroundLow : Tasks::ETaskPriority::High;
			Tasks::FTaskEvent Release("Resume regular worker");
			FThreadEvent Busy, StandbyBusy, ReleaseStandby, ThirdRan, Resumed, Finish, ProbesDone;
			auto Original = Tasks::Launch("Block regular worker", [&] {
				Busy.Trigger();
				EXPECT_TRUE(Release.Wait(5));
				LowLevelTasks::Private::FOversubscriptionAllowedScope FixedCapacity(false);
				Resumed.Trigger();
				Finish.WaitFor(5);
			}, Priority);
			EXPECT_TRUE(Busy.WaitFor(2));
			auto Replacement = Tasks::Launch("Block standby", [&] {
				EXPECT_TRUE(std::string_view(GetCurrentThreadName()).starts_with(
					Background ? "BackgroundWorker-Standby-" : "ForegroundWorker-Standby-"));
				StandbyBusy.Trigger();
				ReleaseStandby.WaitFor(5);
			}, Priority);
			EXPECT_TRUE(StandbyBusy.WaitFor(2));
			auto Third = Tasks::Launch("Beyond standby cap", [&] { ThirdRan.Trigger(); }, Priority);
			EXPECT_FALSE(ThirdRan.WaitFor(0.02));
			ReleaseStandby.Trigger();
			EXPECT_TRUE(ThirdRan.WaitFor(2));
			Release.Trigger();
			EXPECT_TRUE(Resumed.WaitFor(2));
			std::atomic<uint32> Probes = 0;
			for (int Index = 0; Index < 2; ++Index)
				Tasks::Launch("After compensation", [&] { if (++Probes == 2) ProbesDone.Trigger(); }, Priority);
			EXPECT_FALSE(ProbesDone.WaitFor(0.02));
			Finish.Trigger();
			EXPECT_TRUE(ProbesDone.WaitFor(2));
			ShutdownTaskScheduler();
		}
	}

	TEST_F(FTaskCloseTests, WaitClaimsWorkerBodyWhilePublisherReleasesFinalPrerequisite)
	{
		ASSERT_TRUE(InitializeTaskScheduler({.NumBackgroundWorkers = 1, .OversubscriptionRatio = 1.0f}));
		FThreadEvent Started, Resume;
		auto Blocker = Tasks::Launch("Occupy worker", [&] { Started.Trigger(); EXPECT_TRUE(Resume.WaitFor(10)); });
		EXPECT_TRUE(Started.WaitFor(2));
		const auto WaitingThread = FPlatformLTS::GetCurrentThreadId();
		std::atomic<int> Runs = 0;
		constexpr int Iterations = 16;
		for (int Iteration = 0; Iteration < Iterations; ++Iteration)
		{
			Tasks::FTaskEvent Gate("Final worker prerequisite");
			auto Task = Tasks::Launch("Racing worker delivery", [&] {
				EXPECT_EQ(FPlatformLTS::GetCurrentThreadId(), WaitingThread);
				++Runs;
			}, Gate);
			std::barrier Start(2);
			std::thread Publisher([&] { Start.arrive_and_wait(); Gate.Trigger(); });
			Start.arrive_and_wait();
			EXPECT_TRUE(Task.Wait(2));
			Publisher.join();
		}
		EXPECT_EQ(Runs.load(), Iterations);
		EXPECT_EQ(GetTaskSchedulerDiagnostics().QueueDepth, Iterations);
		Resume.Trigger();
		ShutdownTaskScheduler();
		EXPECT_EQ(Runs.load(), Iterations);
	}

	TEST_F(FTaskCloseTests, IdleWorkerStealsReadySuccessorFromBusyWorker)
	{
		ASSERT_TRUE(InitializeTaskScheduler({.NumBackgroundWorkers = 2, .OversubscriptionRatio = 1.0f}));
		FThreadEvent Busy, ReleaseWorker, ReleaseParent, ParentRunning, Stolen, Finished;
		auto Blocker = Tasks::Launch("Hold second worker", [&] { Busy.Trigger(); ReleaseWorker.WaitFor(5); });
		ASSERT_TRUE(Busy.WaitFor(2));
		auto Parent = Tasks::Launch("Publish successors", [&] { ParentRunning.Trigger(); ReleaseParent.WaitFor(5); });
		ASSERT_TRUE(ParentRunning.WaitFor(2));

		uint32 LocalThread = 0, GlobalThread = 0;
		auto Local = Tasks::Launch("First ready successor", [&] {
			LocalThread = FPlatformLTS::GetCurrentThreadId();
			Stolen.Trigger();
		}, Parent, Tasks::ETaskPriority::BackgroundLow);
		auto Global = Tasks::Launch("High priority successor", [&] {
			GlobalThread = FPlatformLTS::GetCurrentThreadId();
			ReleaseWorker.Trigger();
			EXPECT_TRUE(Stolen.WaitFor(2));
			Finished.Trigger();
		}, Parent, Tasks::ETaskPriority::High);
		ReleaseParent.Trigger();
		EXPECT_TRUE(Finished.WaitFor(5));
		Local.Wait();
		Global.Wait();
		Blocker.Wait();
		EXPECT_NE(LocalThread, GlobalThread);
	}

	TEST_F(FTaskCloseTests, ConcurrentGlobalSubmissionsRetireOnceAcrossQueueSegments)
	{
		ASSERT_TRUE(InitializeTaskScheduler(4));
		constexpr size_t Producers = 4, PerProducer = 4096;
		std::vector<std::atomic<uint32>> Runs(Producers * PerProducer);
		std::barrier Start(Producers);
		std::array<std::thread, Producers> Threads;
		for (size_t Producer = 0; Producer < Producers; ++Producer)
		{
			Threads[Producer] = std::thread([&, Producer] {
				Start.arrive_and_wait();
				for (size_t Offset = 0; Offset < PerProducer; ++Offset)
					Tasks::Launch("External delivery", [&, Index = Producer * PerProducer + Offset] { ++Runs[Index]; });
			});
		}
		for (auto& Thread : Threads) Thread.join();
		ShutdownTaskScheduler();
		EXPECT_TRUE(std::ranges::all_of(Runs, [](const auto& Count) { return Count.load() == 1; }));
	}

	TEST_F(FTaskCloseTests, GameThreadWorkerSubmissionsDrainBeyondLocalQueueCapacity)
	{
		ASSERT_TRUE(InitializeTaskScheduler({.NumBackgroundWorkers = 1, .OversubscriptionRatio = 1.0f}));
		FThreadEvent Busy, ReleaseWorker;
		auto Blocker = Tasks::Launch("Hold worker", [&] { Busy.Trigger(); ReleaseWorker.WaitFor(5); });
		ASSERT_TRUE(Busy.WaitFor(2));
		constexpr uint32 Count = 1500;
		std::array<uint32, Count> Runs{};
		for (uint32 Index = 0; Index < Count; ++Index)
			Tasks::Launch("Queued delivery", [&, Index] { ++Runs[Index]; });
		EXPECT_EQ(GetTaskSchedulerDiagnostics().QueueDepth, Count);
		ReleaseWorker.Trigger();
		ShutdownTaskScheduler();
		EXPECT_TRUE(std::ranges::all_of(Runs, [](auto N) { return N == 1; }));
	}

	TEST_F(FTaskCloseTests, ClaimedWorkerDeliveryKeepsNodeAliveUntilDrain)
	{
		ASSERT_TRUE(InitializeTaskScheduler({.NumBackgroundWorkers = 1, .OversubscriptionRatio = 1.0f}));
		FThreadEvent Busy, Resume, Retired;
		auto Blocker = Tasks::Launch("Occupy worker", [&] { Busy.Trigger(); Resume.WaitFor(10); });
		EXPECT_TRUE(Busy.WaitFor(2));

		struct FTrackedTask final : FTaskBase
		{
			FTrackedTask(FThreadEvent& InRetired, int& InRuns)
				: FTaskBase("Tracked delivery", {}), Retired(InRetired), Runs(InRuns) {}
			~FTrackedTask() override { Retired.Trigger(); }
			auto ExecuteBody() -> void override { ++Runs; }
			FThreadEvent& Retired;
			int& Runs;
		};
		int Runs = 0;
		Tasks::FTask Task;
		FTaskBase::Launch(std::make_unique<FTrackedTask>(Retired, Runs), Task, nullptr, std::array<Tasks::FTask, 0>{});
		EXPECT_TRUE(Task.Wait(1));
		Task = {};
		EXPECT_FALSE(Retired.IsTriggered());
		EXPECT_EQ(GetTaskSchedulerDiagnostics().QueueDepth, 1u);
		Resume.Trigger();
		ShutdownTaskScheduler();
		EXPECT_TRUE(Retired.IsTriggered());
		EXPECT_EQ(Runs, 1);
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
	static_assert(sizeof(Tasks::TTask<void>) == sizeof(Tasks::FTask));
	static_assert(sizeof(Tasks::TTask<int>) == sizeof(Tasks::FTask));

	TEST_F(FTaskCloseTests, VoidTasksPublishOnlyAfterCaptureAndNestedRetirement)
	{
		ASSERT_TRUE(InitializeTaskScheduler(1));
		ASSERT_TRUE(InitializeGameThreadTaskExecutor());
		Tasks::FTaskEvent Gate("VoidNestedGate");
		auto Capture = std::make_shared<int>(42);
		std::weak_ptr<int> WeakCapture = Capture;
		auto Parent = Tasks::Launch("VoidParent", [Capture = std::move(Capture), Gate] { Tasks::AddNested(Gate); },
			Tasks::ETaskPriority::GameThreadNormal);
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
			}, Tasks::ETaskPriority::Inline);
			EXPECT_FALSE(Parent.IsCompleted());
		}
		EXPECT_FALSE(Result.expired());
		Child.Trigger();
		EXPECT_TRUE(Result.expired());
		EXPECT_EQ(0u, GetTaskSchedulerDiagnostics().CurrentTrackedTaskCount);
	}

	TEST_F(FTaskCloseTests, VoidTaskCompletesAfterItsPrerequisite)
	{
		ASSERT_TRUE(InitializeTaskScheduler(1));
		Tasks::FTaskEvent Ready("VoidOutcome");
		auto Task = Tasks::Launch("VoidOutcomeTask", [] {}, Ready);
		EXPECT_FALSE(Task.IsCompleted());
		Ready.Trigger();
		EXPECT_TRUE(Task.Wait());
	}

	TEST_F(FTaskCloseTests, ShutdownPumpsGameWorkWhileAcceptedWorkerWaits)
	{
		ASSERT_TRUE(InitializeTaskScheduler(1));
		ASSERT_TRUE(InitializeGameThreadTaskExecutor());
		auto GameTask = Tasks::Launch("Game work at shutdown", [] {
			EXPECT_FALSE(IsTaskSchedulerRunning());
		}, Tasks::ETaskPriority::GameThreadNormal);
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
			}, Signal, Tasks::ETaskPriority::GameThreadNormal);
		Started.Wait(); Producer = {};
		ShutdownTaskSystem();
		EXPECT_TRUE(Retired.load());
		EXPECT_TRUE(Publication.IsCompleted());
		const auto Diagnostics = GetTaskSchedulerDiagnostics();
		EXPECT_EQ(0u, Diagnostics.CurrentTrackedTaskCount);
		EXPECT_EQ(0u, Diagnostics.ActiveWorkerCount);
		EXPECT_EQ(0u, Diagnostics.QueueDepth);
		EXPECT_EQ(0u, GetGameThreadTaskQueueDiagnostics().QueueDepth);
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

	TEST_F(FTaskCloseTests, WideDependenciesKeepAllRegistrations)
	{
		ASSERT_TRUE(InitializeTaskScheduler(2));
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

	TEST_F(FTaskCloseTests, PrerequisiteClosesDuringRegistrationThenTriggerWaitsForLastInput)
	{
		ASSERT_TRUE(InitializeTaskScheduler(1));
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

	TEST_F(FTaskCloseTests, ThrowDuringEventPrerequisiteTraversalIsDiagnosed)
	{
		Tasks::FTaskEvent Join("Join"), Gate("First registered input");
		const auto Inputs = std::views::iota(0, 3) | std::views::transform([&](int Index) -> Tasks::FTask {
			if (Index == 1) throw std::runtime_error("input failed");
			return Gate;
		});
		EXPECT_DEATH(Join.AddPrerequisites(Inputs), "Enumerating prerequisites");
		Join.Trigger();
		Gate.Trigger();
	}

	TEST_F(FTaskCloseTests, PoppedPrerequisitesOwnInlineAndExpandedResultReferences)
	{
		ASSERT_TRUE(InitializeTaskScheduler(1));
		ASSERT_TRUE(InitializeGameThreadTaskExecutor());
		using FList = Private::TTaskPrerequisites<FTaskBase>;
		FList List;
		for (size_t Count : {1u, 4u, 1u})
		{
			std::vector<std::weak_ptr<int>> Results;
			for (size_t Index = 0; Index < Count; ++Index)
			{
				auto Task = Tasks::Launch("Stored prerequisite", [Index] {
					return std::make_shared<int>(static_cast<int>(Index));
				}, Tasks::ETaskPriority::GameThreadNormal);
				ASSERT_TRUE(Task.TryRetractAndExecute());
				Results.emplace_back(Task.GetResult());
				FList::FWriteBatch Batch(List);
				Batch.Push(&Private::FTaskRuntimeAccess::GetNode(Task));
			}

			EXPECT_EQ(ProcessThreadUntilIdle(), Count);
			auto Taken = List.PopAll();
			auto Empty = List.PopAll();
			EXPECT_TRUE(Empty.View().empty());
			auto Refs = Taken.View();
			ASSERT_EQ(Refs.size(), Count);
			const auto Address = reinterpret_cast<uintptr_t>(Refs.data());
			const auto Start = reinterpret_cast<uintptr_t>(&Taken);
			EXPECT_EQ(Address >= Start && Address < Start + sizeof(Taken), Count == 1);

			auto Moved = std::move(Taken);
			if (Count > 1) EXPECT_EQ(Moved.View().data(), Refs.data());
			for (size_t Index = 0; Index < Count; ++Index)
			{
				EXPECT_FALSE(Results[Index].expired());
				Moved.View()[Index] = nullptr;
				EXPECT_TRUE(Results[Index].expired());
			}
		}
	}

	TEST_F(FTaskCloseTests, SingleInlineSubsequentSurvivesExpansionAndBatchTransfer)
	{
		struct FPublisher : FTaskSubsequent { auto Unlock() -> void override {} };
		TInlineArray<FSubsequentRef, 1> Entries;
		auto Publisher = std::make_shared<FPublisher>();
		std::weak_ptr<FPublisher> Lifetime = Publisher;
		Entries.Push(std::move(Publisher));
		ASSERT_EQ(Entries.View().size(), 1u);
		const auto Address = reinterpret_cast<uintptr_t>(Entries.View().data());
		const auto Start = reinterpret_cast<uintptr_t>(&Entries);
		EXPECT_GE(Address, Start);
		EXPECT_LT(Address, Start + sizeof(Entries));

		Tasks::FTaskEvent Other("Ordinary subsequent");
		auto* Node = &Private::FTaskRuntimeAccess::GetNode(Other);
		Other.Trigger();
		Entries.Push(Node);
		Entries.Push(Node);
		auto* Expanded = Entries.View().data();
		auto Taken = std::exchange(Entries, {});
		EXPECT_TRUE(Entries.View().empty());
		ASSERT_EQ(Taken.View().size(), 3u);
		EXPECT_EQ(Taken.View().data(), Expanded);
		EXPECT_EQ(std::get<std::shared_ptr<FTaskSubsequent>>(Taken.View()[0]), Lifetime.lock());
		EXPECT_EQ(std::get<FTaskBase*>(Taken.View()[1]), Node);
		EXPECT_EQ(std::get<FTaskBase*>(Taken.View()[2]), Node);
		EXPECT_FALSE(Lifetime.expired());
		Taken = {};
		EXPECT_TRUE(Lifetime.expired());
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

	TEST_F(FTaskCloseTests, BlockingIOQueueUsesPriorityChangesAcrossAdmission)
	{
		ASSERT_TRUE(InitializeTaskScheduler({.NumBackgroundWorkers = 1, .OversubscriptionRatio = 1.0f, .NumBlockingIOThreads = 1}));
		constexpr auto Target = Tasks::ETaskThread::BlockingIO;
		for (int Iteration = 0; Iteration < 12; ++Iteration)
		{
			FThreadEvent Busy, Release, Drained;
			auto Blocker = Tasks::Private::LaunchOnQueue("Occupy pool", [&] { Busy.Trigger(); Release.WaitFor(5); }, Target);
			EXPECT_TRUE(Busy.WaitFor(2));
			Tasks::FTaskEvent Gate("Admission gate");
			std::atomic<int> Next = 0;
			int PromotedOrder = -1;
			auto Promoted = Tasks::Private::LaunchOnQueue("Promoted", [&] {
				PromotedOrder = Next.fetch_add(1);
				if (PromotedOrder == 1) Drained.Trigger();
			}, Gate, Target, EQueuedWorkPriority::Low);
			auto Promote = [&] { Private::FTaskRuntimeAccess::SetBlockingIOPriority(Promoted, EQueuedWorkPriority::High); };
			switch (Iteration % 3)
			{
			case 0: Promote(); Gate.Trigger(); break;
			case 1: Gate.Trigger(); Promote(); break;
			default:
			{
				std::barrier Start(2);
				std::thread Setter([&] { Start.arrive_and_wait(); Promote(); });
				Start.arrive_and_wait();
				Gate.Trigger();
				Setter.join();
				break;
			}
			}
			auto Normal = Tasks::Private::LaunchOnQueue("Normal", [&] { if (++Next == 2) Drained.Trigger(); }, Target);
			Release.Trigger();
			EXPECT_TRUE(Drained.WaitFor(2)); // Let the pool select both lanes before helping either task.
			Blocker.Wait();
			Normal.Wait();
			Promoted.Wait();
			EXPECT_EQ(PromotedOrder, 0);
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
			EXPECT_EQ(Task.GetPriority(), Tasks::ETaskPriority::Normal);
			EXPECT_FALSE(Task.TryRetractAndExecute());
			Finish.Trigger();
			Claimer.join();
			EXPECT_TRUE(Task.IsCompleted());
			EXPECT_EQ(Runs.load(), 1);
		}
		Release.Trigger();
		Blocker.Wait();
	}

	TEST_F(FTaskCloseTests, LastPrerequisiteAndRetractionClaimTheBodyOnceAcrossNestedCompletion)
	{
		ASSERT_TRUE(InitializeTaskScheduler(1));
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

	TEST_F(FTaskCloseTests, CompletionPollPublishesBodyAndNestedWritesAcrossRacingRegistration)
	{
		ASSERT_TRUE(InitializeTaskScheduler(1));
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
		const auto Schedule = Tasks::ETaskPriority::GameThreadNormal;
		int Runs = 0;
		auto Earlier = Tasks::Launch("Earlier batch", [&] { ++Runs; }, Schedule);
		auto First = Tasks::Launch("First in batch", [&] { ++Runs; }, Schedule);
		auto Last = Tasks::Launch("Last in batch", [&] { ++Runs; }, Schedule);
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

	TEST_F(FTaskCloseTests, LateEventRegistrationRacingCloseUnlocksItsDependentExactlyOnce)
	{
		ASSERT_TRUE(InitializeTaskScheduler(2));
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
			auto Child = Tasks::Launch("Game-thread input", [&] { ++Runs; }, Tasks::ETaskPriority::GameThreadNormal);
			auto Tail = Tasks::Launch("After join", [&] { EXPECT_EQ(++Runs, 2); },
				Join, Tasks::ETaskPriority::GameThreadNormal);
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
		const auto Schedule = Tasks::ETaskPriority::GameThreadNormal;
		auto FromRange = Tasks::Launch("Reallocated inputs", FBody(Inputs, Single, Replacement), Inputs, Schedule);
		Single = Original;
		auto FromHandle = Tasks::Launch("Rebound input", FBody(Inputs, Single, Replacement), Single, Schedule);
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
			auto Last = Tasks::Launch("Game-thread input", [&] { ++Runs; }, Gate, Tasks::ETaskPriority::GameThreadNormal);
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
		ASSERT_TRUE(InitializeTaskScheduler({.NumForegroundWorkers = 1, .NumBackgroundWorkers = 1, .TaskWarningThreshold = 32}));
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
					auto Admission = Tasks::Launch("PreparedClose", [&] { ++Runs; }, Gate);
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

	TEST_F(FTaskCloseTests, CancellationRequestsPreserveDependenciesBodiesAndResults)
	{
		ASSERT_TRUE(InitializeTaskScheduler(1));
		for (bool Shared : {false, true})
		{
			Tasks::FCancellationToken Cancellation;
			if (Shared) Cancellation.Cancel();
			Tasks::FTaskEvent Gate("CanceledPrerequisiteGate");
			uint32 Runs = 0;
			auto Task = Tasks::Launch("CooperativeRoot", [&]() {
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
			auto Next = Tasks::Launch(DURIN_SOURCE_LOCATION, [Task, &IndependentCancellation]() {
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
		FThreadEvent Started;
		auto Running = Tasks::Launch("CooperativeShutdownRunning", [&]() {
			const auto& Token = TestCancellation;
			Started.Trigger();
			const auto Deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
			while (!Token.IsCanceled() && std::chrono::steady_clock::now() < Deadline) std::this_thread::yield();
			EXPECT_TRUE(Token.IsCanceled());
		});
		ASSERT_TRUE(Started.WaitFor(1));
		uint32 Runs = 0;
		auto Deferred = Tasks::Launch(DURIN_SOURCE_LOCATION, [&]() {
			const auto& Token = TestCancellation;
			EXPECT_TRUE(Token.IsCanceled()); ++Runs;
		}, Tasks::ETaskPriority::GameThreadNormal);
		auto Dependent = Tasks::Launch("CooperativeShutdownDependent", [&]() {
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
			auto Child = Tasks::Launch("Named child", [&] { ++ChildRuns; }, Tasks::ETaskPriority::GameThreadNormal);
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
		const auto Schedule = Tasks::ETaskPriority::GameThreadNormal;
		Tasks::FTaskEvent Gate("Nested completion");
		std::vector<int> Order;
		auto Producer = Tasks::Launch("Producer", [&] { Order.push_back(1); }, Schedule);
		auto Parent = Tasks::Launch("Parent", [&] {
			Order.push_back(2);
			auto Child = Tasks::Launch("Nested child", [&] { Order.push_back(3); }, Schedule);
			Tasks::AddNested(Child);
			Tasks::AddNested(Gate);
		}, Producer, Schedule);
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
				Tasks::ETaskPriority::GameThreadNormal);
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
			auto Producer = Tasks::Launch("Producer", [Value] { return Value; }, Ready, Tasks::ETaskPriority::GameThreadNormal);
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
		const auto OuterAttribution = RegisterTaskAttribution("CoreTests", "OuterCloseContext");
		const auto InnerAttribution = RegisterTaskAttribution("CoreTests", "InnerCloseContext");
		Tasks::FTask Spawned;
		struct FLaunchOnDestruction
		{
			FLaunchOnDestruction(Tasks::FTask& Out, uint64 InOuterId) : OuterId(InOuterId), Spawned(Out) {}
			~FLaunchOnDestruction()
			{
				EXPECT_EQ(Private::FTaskRuntimeAccess::GetCurrentTaskId(), OuterId);
				Spawned = Tasks::Launch("From result destructor", [] {});
			}
			uint64 OuterId;
			Tasks::FTask& Spawned;
		};
		auto Outer = Tasks::Launch("Outer context", [&] {
			const uint64 OuterId = Private::FTaskRuntimeAccess::GetCurrentTaskId();
			auto Inner = Tasks::Launch("Inner context", [&] {
				Tasks::FTaskEvent StartChild("Run nested result without executor ownership");
				auto Child = Tasks::Launch("Nested result", [&] {
					return std::make_unique<FLaunchOnDestruction>(Spawned, OuterId);
				}, StartChild, Tasks::ETaskPriority::Inline);
				Tasks::AddNested(Child);
				StartChild.Trigger();
				EXPECT_TRUE(Child.IsCompleted());
			}, Tasks::ETaskPriority::GameThreadNormal, InnerAttribution);
			EXPECT_TRUE(Inner.TryRetractAndExecute());
			EXPECT_TRUE(Spawned.IsValid());
		}, Tasks::ETaskPriority::GameThreadNormal, OuterAttribution);
		ASSERT_TRUE(Outer.TryRetractAndExecute());
		ASSERT_TRUE(Spawned.IsValid());
		EXPECT_EQ(Private::FTaskRuntimeAccess::GetAttribution(Spawned), OuterAttribution);
		EXPECT_TRUE(Spawned.Wait());
	}

	TEST_F(FTaskCloseTests, BodyThreadCanWaitWhileNestedCompletionPublishesOnAnotherThread)
	{
		ASSERT_TRUE(InitializeTaskScheduler(1));
		ASSERT_TRUE(InitializeGameThreadTaskExecutor());
		const uint32 BodyThread = FPlatformLTS::GetCurrentThreadId();
		Tasks::FTaskEvent Child("Close on another thread");
		auto Parent = Tasks::Launch("Deferred parent", [&] { Tasks::AddNested(Child); }, Tasks::ETaskPriority::GameThreadNormal);
		EXPECT_EQ(ProcessThreadUntilIdle(), 1u);
		EXPECT_FALSE(Parent.Wait(0.001));
		FThreadEvent Publishing, Release;
		Private::SetTaskTerminalPublicationTestHook([&](uint64 Id) {
			if (Id != Parent.GetTaskId()) return;
			EXPECT_NE(BodyThread, FPlatformLTS::GetCurrentThreadId());
			EXPECT_EQ(0u, Private::FTaskRuntimeAccess::GetCurrentTaskId());
			Publishing.Trigger();
			Release.Wait();
		});
		std::thread Publisher([&] { Child.Trigger(); });
		EXPECT_TRUE(Publishing.WaitFor(2));
		EXPECT_FALSE(Parent.IsCompleted());
		EXPECT_FALSE(Parent.Wait(0.001));
		Release.Trigger();
		Publisher.join();
		Private::SetTaskTerminalPublicationTestHook({});
		EXPECT_TRUE(Parent.Wait(0));
	}

	TEST_F(FTaskCloseTests, ReentrantPublicationDiagnosesWaitOnOuterClosingEvent)
	{
		EXPECT_DEATH({
			Tasks::FTaskEvent Outer("Outer close");
			Tasks::FTaskEvent Inner("Inner close");
			Private::SetTaskTerminalPublicationTestHook([&](uint64 Id) {
				if (Id == Outer.GetTaskId()) Inner.Trigger();
				if (Id == Inner.GetTaskId()) Outer.Wait(0.5);
			});
			Outer.Trigger();
			Private::SetTaskTerminalPublicationTestHook({});
		}, "A task cannot wait for itself");
	}

	TEST_F(FTaskCloseTests, DepthLimitPublishesNodeBeforeDeferringItsSubsequent)
	{
		constexpr size_t DepthLimit = 128;
		std::vector<Tasks::FTaskEvent> Chain;
		Chain.reserve(DepthLimit + 2);
		for (size_t Index = 0; Index < DepthLimit + 2; ++Index)
			Chain.emplace_back("Depth boundary");
		for (size_t Index = 1; Index < Chain.size(); ++Index)
		{
			Chain[Index].AddPrerequisites(Chain[Index - 1]);
			Chain[Index].Trigger();
		}
		// The root visits this sibling after unwinding the chain and before draining deferred unlocks.
		Tasks::FTaskEvent Sibling("Observe depth boundary");
		Sibling.AddPrerequisites(Chain.front());
		Sibling.Trigger();
		bool Observed = false;
		Private::SetTaskTerminalPublicationTestHook([&](uint64 Id) {
			if (Id != Sibling.GetTaskId()) return;
			Observed = true;
			EXPECT_TRUE(Chain[DepthLimit].IsCompleted());
			EXPECT_FALSE(Chain.back().IsCompleted());
		});
		Chain.front().Trigger();
		Private::SetTaskTerminalPublicationTestHook({});
		EXPECT_TRUE(Observed);
		EXPECT_TRUE(Chain.back().IsCompleted());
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
