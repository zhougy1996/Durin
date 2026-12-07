#include "TaskLifecycleTestSupport.h"
#include "Threading/RunnableThread.h"
#include "Threading/ThreadEvent.h"
#include "Threading/TaskPipe.h"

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
		static_assert(CCanLaunchTask<FTaskAttribution>);
		static_assert(CCanLaunchTask<Tasks::ETaskPriority>);
		static_assert(CCanLaunchInPipe<Tasks::FTask, Tasks::ETaskPriority>);
		static_assert(!CCanLaunchTask<EQueuedWorkPriority>);
		static_assert(!CCanLaunchInPipe<EQueuedWorkPriority>);
		static_assert(!CCanLaunchTask<Tasks::ETaskThread>);
		static_assert(!CCanLaunchInPipe<Tasks::ETaskThread>);
		static_assert(!CCanLaunchTask<Tasks::ETaskThread, FTaskAttribution>);
		static_assert(!CCanLaunchTask<Tasks::FTask, FTaskAttribution>);
		static_assert(!CCanLaunchTask<Tasks::FTask, Tasks::ETaskThread, FTaskAttribution>);
		static_assert(!CCanLaunchInPipe<FTaskAttribution>);
		static_assert(!CCanLaunchInPipe<Tasks::FTask, FTaskAttribution>);
	}

#if DO_CHECK
	TEST_F(FTaskCloseTests, UnknownPriorityCannotLaunchWork)
	{
		EXPECT_DEATH(FTaskLaunchOptions::ForPriority(Tasks::ETaskPriority::Unknown), "Unsupported task schedule");
	}

	TEST_F(FTaskCloseTests, InternalPipeLaunchRejectsBlockingIO)
	{
		ASSERT_TRUE(InitializeTaskScheduler(1));
		Tasks::FPipe Pipe;
		FTaskLaunchOptions Options{.Pipe = &Pipe, .Target = Tasks::ETaskThread::BlockingIO};
		EXPECT_DEATH(Tasks::Detail::LaunchTaskImpl("Invalid pipe executor", [] {}, Options),
			"Unsupported pipe executor");
	}
#endif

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
		}, Ready, Tasks::ETaskPriority::GameThreadHigh);
		auto Worker = Pipe.Launch("Ready worker", [] { return 17; }, Tasks::ETaskPriority::PoolLow);
		EXPECT_EQ(Worker.GetPriority(), Tasks::ETaskPriority::PoolLow);
		EXPECT_EQ(Game.GetPriority(), Tasks::ETaskPriority::GameThreadHigh);
		EXPECT_EQ(Worker.GetResult(), 17);
		Ready.Trigger();
		auto Inline = Pipe.Launch("Inline successor", [&] {
			EXPECT_TRUE(Pipe.IsInContext());
			return std::this_thread::get_id();
		}, Tasks::ETaskPriority::Inline);
		EXPECT_EQ(ProcessThreadUntilIdle(), 1u);
		EXPECT_FALSE(Game.IsCompleted());
		EXPECT_FALSE(Inline.IsCompleted());
		std::thread Unlock([&] { Child.Trigger(); });
		const auto Unlocker = Unlock.get_id();
		Unlock.join();
		EXPECT_EQ(Inline.GetPriority(), Tasks::ETaskPriority::Inline);
		EXPECT_EQ(Inline.GetResult(), Unlocker);
		EXPECT_TRUE(Game.IsCompleted());
		EXPECT_TRUE(Pipe.WaitUntilEmpty(1));
	}

	TEST_F(FTaskCloseTests, AttributedLaunchPreservesPriorityTargetAndPrerequisites)
	{
		ASSERT_TRUE(InitializeTaskScheduler(1));
		const auto Attribution = RegisterTaskAttribution("CoreTests", "Launch");
		auto Root = Tasks::Launch("Root", [] { return 3; }, Attribution);
		Tasks::FTaskEvent Gate("Gate");
		auto Dependent = Tasks::LaunchBlockingIO("Dependent", [Root] { return Root.GetResult() + 1; },
			Tasks::Prerequisites(Gate, Root), EQueuedWorkPriority::Normal, Attribution);
		EXPECT_EQ(Tasks::FTask{}.GetPriority(), Tasks::ETaskPriority::Unknown);
		EXPECT_EQ(Gate.GetPriority(), Tasks::ETaskPriority::Unknown);
		EXPECT_EQ(Dependent.GetPriority(), Tasks::ETaskPriority::Unknown);
		EXPECT_EQ(Root.GetPriority(), Tasks::ETaskPriority::PoolNormal);
		EXPECT_FALSE(Dependent.IsCompleted());
		EXPECT_EQ(Dependent.GetTarget(), Tasks::ETaskThread::BlockingIO);
		EXPECT_EQ(Private::FTaskRuntimeAccess::GetAttribution(Root), Attribution);
		EXPECT_EQ(Private::FTaskRuntimeAccess::GetAttribution(Dependent), Attribution);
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
			}, Index % 2 ? Tasks::ETaskPriority::PoolHigh : Tasks::ETaskPriority::PoolNormal));
		EXPECT_TRUE(Pipe.HasWork());
		EXPECT_FALSE(Pipe.WaitUntilEmpty(0.001));
		Release.Trigger();
		EXPECT_TRUE(bStarted);
		EXPECT_TRUE(Pipe.WaitUntilEmpty(5));
		Tasks::Wait(Tasks);
		EXPECT_EQ(Next.load(), 256u);
		EXPECT_FALSE(Pipe.IsInContext());
	}

	TEST_F(FTaskCloseTests, PipeDrainAndCompletionPollAgreeOnTheLastTask)
	{
		ASSERT_TRUE(InitializeTaskScheduler(1));
		for (int Iteration = 0; Iteration < 32; ++Iteration)
		{
			Tasks::FPipe Pipe;
			Tasks::FTaskEvent Gate("Hold last piped task");
			auto Last = Pipe.Launch("Last piped task", [&] { Tasks::AddNested(Gate); });
			std::thread Publisher([&] { Gate.Trigger(); });
			if (Iteration % 2)
			{
				const auto Deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
				while (!Last.IsCompleted() && std::chrono::steady_clock::now() < Deadline)
					std::this_thread::yield();
				EXPECT_TRUE(Last.IsCompleted());
				EXPECT_FALSE(Pipe.HasWork());
			}
			else
			{
				EXPECT_TRUE(Pipe.WaitUntilEmpty(2));
				EXPECT_TRUE(Last.IsCompleted());
			}
			Publisher.join();
		}
	}

	TEST_F(FTaskCloseTests, PipePrerequisitesDoNotBlockReadyWork)
	{
		ASSERT_TRUE(InitializeTaskScheduler(2));
		Tasks::FPipe Pipe;
		Tasks::FTaskEvent Gate("PipePrerequisite");
		Tasks::FTaskEvent Second("SecondPipePrerequisite");
		const auto Attribution = RegisterTaskAttribution("CoreTests", "PipePrerequisites");
		std::atomic<uint32> Sequence = 0;
		auto Delayed = Pipe.Launch("Delayed", [&] { EXPECT_EQ(Sequence.fetch_add(1), 1u); return 42; },
			Tasks::Prerequisites(Gate, Second), Tasks::ETaskPriority::PoolHigh, Attribution);
		EXPECT_EQ(Private::FTaskRuntimeAccess::GetAttribution(Delayed), Attribution);
		auto Ready = Pipe.Launch("Ready", [&] { EXPECT_EQ(Sequence.fetch_add(1), 0u); },
			Tasks::ETaskPriority::PoolNormal, Attribution);
		EXPECT_EQ(Private::FTaskRuntimeAccess::GetAttribution(Ready), Attribution);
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
					else Pipe.Launch("ConcurrentDelayedPipe", std::move(Body), Gate, Tasks::ETaskPriority::PoolHigh);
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
	}

	TEST_F(FTaskCloseTests, PipeRegistrationRacingPredecessorCloseReleasesItsResult)
	{
		ASSERT_TRUE(InitializeTaskScheduler(2));
		Tasks::FPipe Pipe;
		std::vector<Tasks::FTask> Tails;
		std::vector<std::weak_ptr<int>> Results;
		std::atomic<int> Runs = 0;
		for (int Iteration = 0; Iteration < 64; ++Iteration)
		{
			Tasks::FTaskEvent FinishHead("Finish head"), AdmitTail("Admit tail");
			auto Value = std::make_shared<int>(Iteration);
			Results.emplace_back(Value);
			auto Head = Pipe.Launch("Head", [FinishHead, Value = std::move(Value)] {
				Tasks::AddNested(FinishHead);
				return Value;
			});
			Tails.push_back(Pipe.Launch("Tail", [FinishHead, &Runs] {
				EXPECT_TRUE(FinishHead.IsCompleted());
				++Runs;
			}, AdmitTail));
			std::barrier Start(2);
			std::thread Closer([&] {
				Start.arrive_and_wait();
				FinishHead.Trigger();
			});
			Start.arrive_and_wait();
			AdmitTail.Trigger();
			Tails.back().TryRetractAndExecute();
			Closer.join();
			ASSERT_TRUE(Tails.back().Wait(2));
		}
		ShutdownTaskScheduler();
		EXPECT_EQ(Runs.load(), 64);
		for (const auto& Result : Results) EXPECT_TRUE(Result.expired());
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
	}

	TEST_F(FTaskCloseTests, PipeTailWaitRetractsPredecessorsWithOneOccupiedWorker)
	{
		ASSERT_TRUE(InitializeTaskScheduler(1));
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

	TEST_F(FTaskCloseTests, BlockingPipeDrainDiagnosesDirectAndNestedBackWaits)
	{
		ASSERT_TRUE(InitializeTaskScheduler(1));
		auto Run = [](bool Nested) {
			Tasks::FPipe Outer("OuterPipe"), Inner("InnerPipe");
			FThreadEvent Returned;
			auto Parent = Outer.Launch("Hold outer pipe", [&] {
				if (Nested)
					Inner.Launch("Wait for suspended outer pipe", [&] { Outer.WaitUntilEmpty(2); }).Wait();
				else Outer.WaitUntilEmpty(2);
				Returned.Trigger();
			});
			// Leave the sole worker to run the parent and retract its child inline.
			EXPECT_TRUE(Returned.WaitFor(5));
			Parent.Wait();
		};
		EXPECT_DEATH(Run(false), "Cannot wait for pipe 'OuterPipe'");
		EXPECT_DEATH(Run(true), "Cannot wait for pipe 'OuterPipe'");
	}

	TEST_F(FTaskCloseTests, HelpedPipePollsAncestorAndDrainsIndependentPipe)
	{
		ASSERT_TRUE(InitializeTaskScheduler(1));
		Tasks::FPipe Outer, Inner, Independent;
		Tasks::FTaskEvent Gate("Independent pipe gate");
		auto Other = Independent.Launch("Independently completed work", [] {}, Gate);
		FThreadEvent BackWaitReturned;
		auto Parent = Outer.Launch("Hold outer pipe", [&] {
			auto Child = Inner.Launch("Check ancestor pipe", [&] {
				EXPECT_TRUE(Inner.IsInContext());
				EXPECT_FALSE(Outer.IsInContext());
				EXPECT_FALSE(Outer.WaitUntilEmpty(0));
				BackWaitReturned.Trigger();
				EXPECT_TRUE(Independent.WaitUntilEmpty(4));
			});
			EXPECT_TRUE(Child.Wait(8));
		});
		// The only Worker holds Outer and must run Child on the same stack.
		EXPECT_TRUE(BackWaitReturned.WaitFor(2));
		Gate.Trigger();
		EXPECT_TRUE(Other.Wait(4));
		EXPECT_TRUE(Parent.Wait(8));
		EXPECT_TRUE(Outer.WaitUntilEmpty(0));
	}

	TEST_F(FTaskCloseTests, PipeResultOutlivesDrainedPipeAndShutdownDrainsDelayedWork)
	{
		ASSERT_TRUE(InitializeTaskScheduler(2));
		Tasks::TTask<std::unique_ptr<int>> Result;
		{
			Tasks::FPipe Pipe;
			Tasks::FTaskEvent Gate("PipeShutdown");
			Result = Pipe.Launch("SurvivingResult", [] { return std::make_unique<int>(61); }, Gate);
			std::thread Signaler([&] { Gate.Trigger(); });
			ShutdownTaskScheduler();
			Signaler.join();
			EXPECT_TRUE(Pipe.WaitUntilEmpty(0));
		}
		EXPECT_EQ(*Result.GetResult(), 61);
	}

}
