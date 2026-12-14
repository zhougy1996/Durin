#include "TaskLifecycleTestSupport.h"
#include "Threading/Oversubscription.h"
#include "Threading/QueuedWorkPriority.h"
#include "Threading/RunnableThread.h"
#include "Threading/ThreadEvent.h"
#include "Tasks/Pipe.h"
#include "Tasks/TaskScheduler.h"

#include <barrier>

namespace Durin
{

	namespace
	{
		template<typename... Args>
		concept CCanLaunchTask = requires(Args... Options) { Tasks::Launch("Task", [] {}, Options...); };

		template<typename... Args>
		concept CCanLaunchInPipe = requires(Tasks::FPipe& Pipe, Args... Options) { Pipe.Launch("Task", [] {}, Options...); };

		using FUnsizedInputs = std::ranges::subrange<const Tasks::FTask*, std::unreachable_sentinel_t>;
		static_assert(!CCanLaunchTask<FUnsizedInputs>);
		static_assert(!CCanLaunchInPipe<FUnsizedInputs>);
		static_assert(CCanLaunchTask<Tasks::ETaskPriority, Tasks::EExtendedTaskPriority>);
		static_assert(CCanLaunchTask<Tasks::ETaskPriority>);
		static_assert(CCanLaunchInPipe<Tasks::FTask, Tasks::ETaskPriority>);
		static_assert(!CCanLaunchTask<EQueuedWorkPriority>);
		static_assert(!CCanLaunchInPipe<EQueuedWorkPriority>);
		static_assert(!CCanLaunchTask<Tasks::ETaskThread>);
		static_assert(!CCanLaunchInPipe<Tasks::ETaskThread>);
	}

#if DO_CHECK
	TEST_F(FTaskCloseTests, UnknownPriorityCannotLaunchWork)
	{
		EXPECT_DEATH(Tasks::Launch("Invalid priority", [] {}, Tasks::ETaskPriority::Unknown), "Unsupported task priority");
	}

#endif

	TEST_F(FTaskCloseTests, OnePipeWaitActivatesOnlyOneStandby)
	{
		// Leave room for two standbys so the capacity limit cannot hide double registration.
		ASSERT_TRUE(InitializeTaskScheduler({.NumBackgroundWorkers = 1, .OversubscriptionRatio = 3.0f}));
		Tasks::FPipe Pipe;
		Tasks::FTaskEvent Gate("Start pipe after waiter");
		FThreadEvent Waiting, InPipe, Release, ProbeRan, Drained;
		Pipe.Launch("Occupy replacement", [&] {
			LowLevelTasks::Private::FOversubscriptionAllowedScope NoCompensation(false);
			InPipe.Trigger();
			EXPECT_TRUE(Release.WaitFor(5));
		}, Gate);
		Tasks::Launch("Drain pipe", [&] {
			Waiting.Trigger();
			EXPECT_TRUE(Pipe.WaitUntilEmpty(5));
			Drained.Trigger();
		});
		EXPECT_TRUE(Waiting.WaitFor(2));
		Gate.Trigger();
		EXPECT_TRUE(InPipe.WaitFor(2));
		Tasks::Launch("Probe second standby", [&] { ProbeRan.Trigger(); });
		EXPECT_FALSE(ProbeRan.WaitFor(0.05));
		Release.Trigger();
		EXPECT_TRUE(Drained.WaitFor(2));
		EXPECT_TRUE(ProbeRan.WaitFor(2));
		ShutdownTaskScheduler();
	}

	TEST_F(FTaskCloseTests, PipeScheduleFollowsReadyOrderAndNestedCompletionAcrossTargets)
	{
		ASSERT_TRUE(InitializeTaskScheduler(1));
		ASSERT_TRUE(InitializeGameThreadTaskExecutor());
		Tasks::FPipe Pipe;
		Tasks::FTaskEvent Ready("Game input"), Child("Nested child");
		auto Game = Pipe.Launch("Delayed game", [&] {
			EXPECT_TRUE(IsInGameThread());
			EXPECT_TRUE(Pipe.IsInContext());
			Tasks::AddNested(Child);
		}, Ready, Tasks::ETaskPriority::BackgroundLow, Tasks::EExtendedTaskPriority::GameThreadHiPriLocalQueue);
		auto Worker = Pipe.Launch("Ready worker", [] { return 17; }, Tasks::ETaskPriority::BackgroundLow);
		EXPECT_EQ(Worker.GetResult(), 17);
		Ready.Trigger();
		auto Inline = Pipe.Launch("Inline successor", [&] {
			EXPECT_TRUE(Pipe.IsInContext());
			return std::this_thread::get_id();
		}, Tasks::ETaskPriority::Default, Tasks::EExtendedTaskPriority::Inline);
		EXPECT_EQ(ProcessThreadUntilIdle(), 0u);
		EXPECT_EQ(ProcessThreadUntilIdle(Tasks::ETaskThread::GameThread_Local), 1u);
		EXPECT_FALSE(Game.IsCompleted());
		EXPECT_FALSE(Inline.IsCompleted());
		std::thread Unlock([&] { Child.Trigger(); });
		const auto Unlocker = Unlock.get_id();
		Unlock.join();
		EXPECT_EQ(Inline.GetResult(), Unlocker);
		EXPECT_TRUE(Game.IsCompleted());
		EXPECT_TRUE(Pipe.WaitUntilEmpty(1));
	}

	TEST_F(FTaskCloseTests, LaunchWaitsForAllPrerequisites)
	{
		ASSERT_TRUE(InitializeTaskScheduler(1));
		auto Root = Tasks::Launch("Root", [] { return 3; });
		Tasks::FTaskEvent Gate("Gate");
		auto Dependent = Tasks::Launch("Dependent", [Root] { return Root.GetResult() + 1; },
			Tasks::Prerequisites(Gate, Root), Tasks::ETaskPriority::High);
		EXPECT_FALSE(Dependent.IsCompleted());

		Gate.Trigger();
		EXPECT_EQ(Dependent.GetResult(), 4);
	}

	TEST_F(FTaskCloseTests, PipeSerializesReadyTasksInLaunchOrder)
	{
		static_assert(!std::is_copy_constructible_v<Tasks::FPipe> && !std::is_move_constructible_v<Tasks::FPipe>);
		ASSERT_TRUE(InitializeTaskScheduler(4));
		Tasks::FPipe Pipe("SerialPipe");
		EXPECT_STREQ(Pipe.GetDebugName(), "SerialPipe");
		EXPECT_FALSE(Pipe.HasWork());
		EXPECT_TRUE(Pipe.WaitUntilEmpty(0));
		FThreadEvent Started, Release;
		auto First = Pipe.Launch("First", [&] { Started.Trigger(); Release.Wait(); });
		const bool bStarted = Started.WaitFor(5);
		std::atomic<uint32> Active = 0, Next = 0;
		std::vector<Tasks::FTask> Tasks;
		for (uint32 Index = 0; Index < 256; ++Index)
			Tasks.push_back(Pipe.Launch("Ordered", [&, Index] {
				EXPECT_EQ(Active.fetch_add(1), 0u);
				EXPECT_TRUE(Pipe.IsInContext());
				EXPECT_EQ(Next.fetch_add(1), Index);
				std::this_thread::yield();
				EXPECT_EQ(Active.fetch_sub(1), 1u);
			}, Index % 2 ? Tasks::ETaskPriority::High : Tasks::ETaskPriority::Normal));
		EXPECT_TRUE(Pipe.HasWork());
		EXPECT_FALSE(Pipe.WaitUntilEmpty(0.001));
		Release.Trigger();
		EXPECT_TRUE(bStarted);
		EXPECT_TRUE(Pipe.WaitUntilEmpty(5));
		Tasks::Wait(Tasks);
		EXPECT_EQ(Next.load(), 256u);
		EXPECT_FALSE(Pipe.IsInContext());
	}

	TEST_F(FTaskCloseTests, PipePublishesCompletionAndUnlocksSuccessorsBeforeDraining)
	{
		ASSERT_TRUE(InitializeTaskScheduler(1));
		Tasks::FPipe Pipe;
		Tasks::FTaskEvent Gate("Hold last piped task");
		auto Last = Pipe.Launch("Last piped task", [] {}, Gate,
			Tasks::ETaskPriority::Default, Tasks::EExtendedTaskPriority::Inline);
		auto Observer = Tasks::Launch("Observe pipe during close", [&] {
			EXPECT_TRUE(Last.IsCompleted());
			EXPECT_FALSE(Pipe.WaitUntilEmpty(0));
		}, Last, Tasks::ETaskPriority::Default, Tasks::EExtendedTaskPriority::Inline);
		Gate.Trigger();
		EXPECT_TRUE(Pipe.WaitUntilEmpty(2));
		EXPECT_TRUE(Observer.IsCompleted());
	}

	TEST_F(FTaskCloseTests, PipePrerequisitesDoNotBlockReadyWork)
	{
		ASSERT_TRUE(InitializeTaskScheduler(2));
		Tasks::FPipe Pipe;
		Tasks::FTaskEvent Gate("PipePrerequisite");
		Tasks::FTaskEvent Second("SecondPipePrerequisite");
		std::atomic<uint32> Sequence = 0;
		auto Delayed = Pipe.Launch("Delayed", [&] { EXPECT_EQ(Sequence.fetch_add(1), 1u); return 42; },
			Tasks::Prerequisites(Gate, Second), Tasks::ETaskPriority::High);
		auto Ready = Pipe.Launch("Ready", [&] { EXPECT_EQ(Sequence.fetch_add(1), 0u); },
			Tasks::ETaskPriority::Normal);
		EXPECT_TRUE(Ready.Wait(2));
		EXPECT_FALSE(Delayed.IsCompleted());
		EXPECT_TRUE(Pipe.HasWork());
		EXPECT_FALSE(Pipe.WaitUntilEmpty(0.001));
		Gate.Trigger();
		EXPECT_FALSE(Delayed.IsCompleted());
		Second.Trigger();
		EXPECT_EQ(Delayed.GetResult(), 42);
		EXPECT_TRUE(Pipe.WaitUntilEmpty(2));
	}

	TEST_F(FTaskCloseTests, OneTaskUnlocksThroughPrerequisitesPipeAndNestedCompletion)
	{
		ASSERT_TRUE(InitializeTaskScheduler(2));
		Tasks::FPipe Pipe;
		Tasks::FTaskEvent Gate("Execution prerequisite"), HeadRelease("Pipe head"), Child("Nested completion");
		FThreadEvent HeadStarted, BodyRan;
		auto Head = Pipe.Launch("Hold pipe", [&] { Tasks::AddNested(HeadRelease); HeadStarted.Trigger(); });
		EXPECT_TRUE(HeadStarted.WaitFor(2));
		auto Target = Pipe.Launch("Three unlock phases", [&] { Tasks::AddNested(Child); BodyRan.Trigger(); }, Gate);
		const auto Inputs = Tasks::Prerequisites(Child, Target, Target);
		Gate.Trigger();
		EXPECT_EQ(Tasks::WaitAny(Inputs, 0.01), INDEX_NONE);
		EXPECT_FALSE(BodyRan.WaitFor(0));
		HeadRelease.Trigger();
		EXPECT_TRUE(BodyRan.WaitFor(2));
		EXPECT_FALSE(Target.IsCompleted());
		Child.Trigger();
		EXPECT_TRUE(Head.Wait(2));
		EXPECT_TRUE(Target.Wait(2));
		EXPECT_TRUE(Pipe.WaitUntilEmpty(2));
	}

	TEST_F(FTaskCloseTests, PipeConcurrentProducersExecuteExactlyOnceWithoutOverlap)
	{
		ASSERT_TRUE(InitializeTaskScheduler(4));
		Tasks::FPipe Pipe;
		Tasks::FTaskEvent Gate("ConcurrentPipePrerequisite");
		std::atomic<uint32> Active = 0, Runs = 0, Seeded = 0;
		std::array<std::thread, 4> Producers;
		for (auto& Producer : Producers)
			Producer = std::thread([&] {
				for (uint32 Index = 0; Index < 256; ++Index)
				{
					auto Body = [&] {
						EXPECT_EQ(Active.fetch_add(1), 0u);
						std::this_thread::yield();
						++Runs;
						EXPECT_EQ(Active.fetch_sub(1), 1u);
					};
					if (Index % 2) Pipe.Launch("ConcurrentReadyPipe", std::move(Body));
					else Pipe.Launch("ConcurrentDelayedPipe", std::move(Body), Gate, Tasks::ETaskPriority::High);
					if (Index == 0) ++Seeded;
				}
			});
		while (Seeded.load() != Producers.size()) std::this_thread::yield();
		Gate.Trigger();
		for (auto& Producer : Producers) Producer.join();
		EXPECT_TRUE(Pipe.WaitUntilEmpty(5));
		EXPECT_EQ(Runs.load(), 1024u);
	}

	TEST_F(FTaskCloseTests, PipeWaitIncludesNestedCompletionAndOtherPipesProgress)
	{
		ASSERT_TRUE(InitializeTaskScheduler(2));
		Tasks::FPipe Pipe, Other;
		Tasks::FTaskEvent Nested("PipeNested");
		FThreadEvent BodyFinished;
		auto Parent = Pipe.Launch("Parent", [&] { Tasks::AddNested(Nested); BodyFinished.Trigger(); });
		const bool bBodyFinished = BodyFinished.WaitFor(5);
		auto Next = Pipe.Launch("AfterNested", [] {});
		auto Independent = Other.Launch("OtherPipe", [&] {
			EXPECT_TRUE(Other.IsInContext());
			EXPECT_FALSE(Pipe.IsInContext());
		});
		EXPECT_TRUE(Independent.Wait(2));
		EXPECT_TRUE(Other.WaitUntilEmpty(2));
		EXPECT_FALSE(Parent.IsCompleted());
		EXPECT_FALSE(Next.IsCompleted());
		EXPECT_FALSE(Pipe.WaitUntilEmpty(0.001));
		Nested.Trigger();
		EXPECT_TRUE(bBodyFinished);
		EXPECT_TRUE(Next.Wait(2));
		EXPECT_TRUE(Pipe.WaitUntilEmpty(2));
	}

	TEST_F(FTaskCloseTests, PipeLaunchRegistersNoncontiguousTypedHandles)
	{
		ASSERT_TRUE(InitializeTaskScheduler(1));
		Tasks::FTaskEvent Gate("Pipe input");
		auto Input = Tasks::Launch("Typed input", [] { return 42; }, Gate);
		const std::array Handles{Input, Tasks::TTask<int>{}, Input};
		const auto Reversed = Handles | std::views::reverse;
		static_assert(!std::ranges::contiguous_range<decltype(Reversed)>);
		Tasks::FPipe Pipe;
		auto Tail = Pipe.Launch("Read input", [Input] { return Input.GetResult(); }, Reversed);
		EXPECT_FALSE(Tail.TryRetractAndExecute());
		Gate.Trigger();
		ASSERT_TRUE(Tail.Wait(2));
		EXPECT_EQ(Tail.GetResult(), 42);
		EXPECT_TRUE(Pipe.WaitUntilEmpty(2));
	}

	TEST_F(FTaskCloseTests, EmptyAndClosedInputsLeaveTheFinalPipeLockOutstanding)
	{
		ASSERT_TRUE(InitializeTaskScheduler(2));
		Tasks::FPipe Pipe;
		Tasks::FTaskEvent ReleaseHead("Hold pipe head"), Closed("Closed input");
		Closed.Trigger();
		auto Head = Pipe.Launch("Head", [ReleaseHead] { Tasks::AddNested(ReleaseHead); });
		const auto Inputs = Tasks::Prerequisites(Tasks::FTask{}, Closed, Tasks::FTask{}, Closed);
		std::atomic<int> Runs = 0;
		auto Tail = Pipe.Launch("Tail", [&] { ++Runs; }, Inputs);
		EXPECT_FALSE(Tail.TryRetractAndExecute());
		EXPECT_EQ(Runs.load(), 0);
		ReleaseHead.Trigger();
		EXPECT_TRUE(Tail.Wait(2));
		EXPECT_TRUE(Head.IsCompleted());
		EXPECT_EQ(Runs.load(), 1);
		EXPECT_TRUE(Pipe.WaitUntilEmpty(2));
	}

	TEST_F(FTaskCloseTests, PipeRegistrationRacingPredecessorCloseRunsSuccessorOnce)
	{
		ASSERT_TRUE(InitializeTaskScheduler(2));
		Tasks::FPipe Pipe;
		std::atomic<int> Runs = 0;
		for (int Iteration = 0; Iteration < 64; ++Iteration)
		{
			Tasks::FTaskEvent FinishHead("Finish head"), AdmitTail("Admit tail");
			auto Head = Pipe.Launch("Head", [FinishHead] { Tasks::AddNested(FinishHead); });
			auto Tail = Pipe.Launch("Tail", [Head, &Runs] {
				EXPECT_TRUE(Head.IsCompleted());
				++Runs;
			}, AdmitTail);
			std::barrier Start(2);
			std::thread Closer([&] {
				Start.arrive_and_wait();
				FinishHead.Trigger();
			});
			Start.arrive_and_wait();
			AdmitTail.Trigger();
			Tail.TryRetractAndExecute();
			Closer.join();
			ASSERT_TRUE(Tail.Wait(2));
		}
		ShutdownTaskScheduler();
		EXPECT_EQ(Runs.load(), 64);
	}

	TEST_F(FTaskCloseTests, ClosingAnOlderNodePreservesTheNewTail)
	{
		ASSERT_TRUE(InitializeTaskScheduler(2));
		Tasks::FPipe Pipe;
		Tasks::FTaskEvent FirstGate("First gate"), SecondGate("Second gate");
		auto First = Pipe.Launch("First", [&] { Tasks::AddNested(FirstGate); });
		auto Second = Pipe.Launch("Second", [&] { Tasks::AddNested(SecondGate); });
		FirstGate.Trigger();
		EXPECT_TRUE(First.Wait(2));
		auto Third = Pipe.Launch("Third", [Second] { EXPECT_TRUE(Second.IsCompleted()); });
		EXPECT_FALSE(Third.Wait(0.01));
		SecondGate.Trigger();
		EXPECT_TRUE(Pipe.WaitUntilEmpty(2));
		auto NewHead = Pipe.Launch("New head", [] {});
		EXPECT_TRUE(NewHead.Wait(2));
		EXPECT_TRUE(Pipe.WaitUntilEmpty(2));
	}

	TEST_F(FTaskCloseTests, PipeTailWaitRetractsPredecessorsWithOneOccupiedWorker)
	{
		ASSERT_TRUE(InitializeTaskScheduler({.NumBackgroundWorkers = 1, .OversubscriptionRatio = 1.0f}));
		FThreadEvent Started, Release;
		auto Blocker = Tasks::Launch("OccupiedWorker", [&] { Started.Trigger(); Release.Wait(); });
		const bool bStarted = Started.WaitFor(5);
		Tasks::FPipe Pipe;
		std::atomic<uint32> Runs = 0;
		Tasks::TTask<void> Tail;
		for (uint32 Index = 0; Index < 64; ++Index)
			Tail = Pipe.Launch("RetractedPipe", [&] { ++Runs; });
		const auto Result = Tail.Wait(2);
		Release.Trigger();
		Blocker.Wait();
		EXPECT_TRUE(bStarted);
		EXPECT_TRUE(Result);
		EXPECT_EQ(Runs.load(), 64u);
		EXPECT_TRUE(Pipe.WaitUntilEmpty(2));
	}

	TEST_F(FTaskCloseTests, PipeFailureCancellationAndContextPreserveTaskSemantics)
	{
		ASSERT_TRUE(InitializeTaskScheduler(2));
		Tasks::FPipe Pipe;
		Tasks::FTaskEvent Gate("PipeCancellation");
		Tasks::FCancellationToken Cancellation;
		Cancellation.Cancel();
		auto Canceled = Pipe.Launch("CooperativePipe", [&]() {
			const auto& Token = Cancellation;
			EXPECT_TRUE(Token.IsCanceled());
			EXPECT_TRUE(Pipe.IsInContext());
			EXPECT_FALSE(Pipe.WaitUntilEmpty(0));
			return std::make_unique<int>(17);
		}, Gate);
		FThreadEvent ThrowStarted, AllowThrow;
		auto Failed = Pipe.Launch("ThrowingPipe", [&] {
			ThrowStarted.Trigger();
			AllowThrow.Wait();
			return false;
		});
		const bool bThrowStarted = ThrowStarted.WaitFor(5);
		auto Next = Pipe.Launch("AfterFailure", [] { return 23; });
		AllowThrow.Trigger();
		EXPECT_TRUE(bThrowStarted);
		EXPECT_EQ(Next.GetResult(), 23);
		EXPECT_FALSE(Failed.GetResult());
		Gate.Trigger();
		EXPECT_EQ(*Canceled.GetResult(), 17);
		EXPECT_TRUE(Canceled.IsCompleted());
		EXPECT_TRUE(Pipe.WaitUntilEmpty(2));
	}

	TEST_F(FTaskCloseTests, PipeSuccessorWaitsForCurrentTaskToLeavePipe)
	{
		ASSERT_TRUE(InitializeTaskScheduler(1));
		Tasks::FPipe Pipe;
		Tasks::TTask<void> Child;
		auto Parent = Pipe.Launch("PipeParent", [&] {
			Child = Pipe.Launch("PipeChild", [] {});
			std::thread Observer([&] { EXPECT_FALSE(Child.TryRetractAndExecute()); });
			Observer.join();
			EXPECT_FALSE(Pipe.WaitUntilEmpty(0));
			EXPECT_TRUE(Pipe.IsInContext());
		});
		Parent.Wait();
		EXPECT_TRUE(Child.Wait(2));
		EXPECT_TRUE(Pipe.WaitUntilEmpty(2));
	}

	TEST_F(FTaskCloseTests, HelpedPipePollsAncestorAndDrainsIndependentPipe)
	{
		ASSERT_TRUE(InitializeTaskScheduler(1));
		Tasks::FPipe Outer, Inner, Independent;
		Tasks::FTaskEvent Gate("Independent pipe gate");
		auto Other = Independent.Launch("Independently completed work", [] {}, Gate);
		FThreadEvent BackWaitReturned;
		auto Parent = Outer.Launch("Hold outer pipe", [&] {
			Tasks::Launch("Observe outer pipe", [&] { EXPECT_TRUE(Outer.IsInContext()); },
				Tasks::ETaskPriority::Default, Tasks::EExtendedTaskPriority::Inline);
			auto Child = Inner.Launch("Check ancestor pipe", [&] {
				EXPECT_TRUE(Inner.IsInContext());
				EXPECT_FALSE(Outer.IsInContext());
				EXPECT_FALSE(Outer.WaitUntilEmpty(0));
				BackWaitReturned.Trigger();
				EXPECT_TRUE(Independent.WaitUntilEmpty(4));
			});
			EXPECT_TRUE(Child.Wait(8));
			EXPECT_TRUE(Outer.IsInContext());
		});
		// The only Worker holds Outer and must run Child on the same stack.
		EXPECT_TRUE(BackWaitReturned.WaitFor(2));
		Gate.Trigger();
		EXPECT_TRUE(Other.Wait(4));
		EXPECT_TRUE(Parent.Wait(8));
		EXPECT_TRUE(Outer.WaitUntilEmpty(2));
	}

	TEST_F(FTaskCloseTests, PipeResultOutlivesDrainedPipeAndShutdownDrainsDelayedWork)
	{
		ASSERT_TRUE(InitializeTaskScheduler(2));
		Tasks::TTask<std::unique_ptr<int>> Result;
		{
			Tasks::FPipe Pipe;
			Tasks::FTaskEvent Gate("PipeShutdown");
			Result = Pipe.Launch("SurvivingResult", [] { return std::make_unique<int>(61); }, Gate);
			Gate.Trigger();
			ShutdownTaskScheduler();
			EXPECT_TRUE(Pipe.WaitUntilEmpty(0));
		}
		EXPECT_EQ(*Result.GetResult(), 61);
	}

}
