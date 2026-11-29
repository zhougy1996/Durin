#include <gtest/gtest.h>
#include <barrier>
#include "HAL/PlatformLTS.h"
#include "CoreGlobals.h"
#include "Threading/Task.h"
#include "Threading/Future.h"
#include "Threading/ThreadEvent.h"
#include "Threading/RunnableThread.h"
#ifdef _WIN32
#include <Windows.h>
#include <Psapi.h>
#endif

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
		auto WaitOffGameThread(const Tasks::FTask& Task) -> bool
		{
			bool Result;
			std::thread Caller([&] { Result = Task.Wait(); });
			Caller.join();
			return Result;
		}
		// A configured ordinary task, never a manually settled task result source.
		template<typename T>
		auto LaunchOutcome(const Tasks::FTask& Gate, T Value) -> Tasks::TTask<T>
		{
			return Tasks::LaunchTask("ControlledOutcome", [Value = std::move(Value)]() mutable -> T {
				return std::move(Value);
			}, Gate);
		}
	}
	template<typename T> concept CHasTaskCancellationQuery = requires(const T& Task) { Task.IsCancellationRequested(); };
	static_assert(!CHasTaskCancellationQuery<Tasks::FTask>);
	static_assert(!CHasTaskCancellationQuery<Tasks::TTask<int>>);

	static_assert(!std::is_copy_constructible_v<Tasks::FCancellationToken>);
	static_assert(!std::is_move_constructible_v<Tasks::FCancellationToken>);
	static_assert(sizeof(Tasks::FCancellationToken) == sizeof(std::atomic<bool>));
	TEST(FCancellationTokenTests, CancellationIsAnIdempotentFlag)
	{
		Tasks::FCancellationToken Token;
		EXPECT_FALSE(Token.IsCanceled());
		Token.Cancel(); Token.Cancel();
		EXPECT_TRUE(Token.IsCanceled());
	}

	static_assert(!std::is_same_v<Tasks::FTask, Tasks::TTask<void>>);
	static_assert(std::is_convertible_v<const Tasks::TTask<void>&, Tasks::FTask>);
	static_assert(!std::is_convertible_v<Tasks::TTask<void>&, Tasks::FTask&>);
	static_assert(std::is_copy_constructible_v<Tasks::TTask<void>>);
	static_assert(std::is_copy_constructible_v<Tasks::FTaskEvent>);
	static_assert(sizeof(Tasks::FTaskEvent) == sizeof(Tasks::FTask));
	static_assert(std::is_convertible_v<const Tasks::TTask<int>&, Tasks::FTask>);
	static_assert(!std::is_convertible_v<Tasks::TTask<int>&, Tasks::FTask&>);
	static_assert(std::derived_from<Tasks::FTaskEvent, Tasks::FTask>);
	static_assert(std::is_copy_constructible_v<Tasks::FTask>);
	static_assert(std::is_copy_assignable_v<Tasks::FTask>);
	static_assert(std::is_nothrow_move_constructible_v<Tasks::FTask>);
	static_assert(sizeof(Tasks::FTask) == sizeof(void*));
	static_assert(!Tasks::Detail::CTaskDependency<TFuture<int>>);
	static_assert(!Tasks::Detail::CTaskDependency<TSharedFuture<int>>);
	static_assert(!Tasks::Detail::CTaskDependency<TPromise<int>>);
	template<typename T> concept CHasTaskStateQuery = requires(const T& Task) { Task.GetState(); };
	static_assert(!CHasTaskStateQuery<Tasks::FTask>);
	static_assert(!CHasTaskStateQuery<Tasks::TTask<int>>);
	template<typename T> concept CHasDetailedWait = requires(const T& Task) { Task.WaitDetailed(); };
	static_assert(!CHasDetailedWait<Tasks::FTask>);
	static_assert(!CHasDetailedWait<Tasks::TTask<int>>);
	static_assert(std::same_as<decltype(std::declval<FTaskBase&>().Wait()), void>);
	static_assert(std::same_as<decltype(std::declval<Tasks::FTask>().Wait()), bool>);
	static_assert(std::same_as<decltype(std::declval<Tasks::TTask<int>>().Wait()), bool>);
	static_assert(std::same_as<decltype(std::declval<Tasks::TTask<int>>().Wait(0)), bool>);
	static_assert(std::same_as<decltype(Tasks::Wait(std::declval<const std::array<Tasks::FTask, 2>&>())), bool>);
	static_assert(std::same_as<decltype(Tasks::WaitAny(std::declval<const std::array<Tasks::FTask, 2>&>())), int32>);
	static_assert(std::same_as<decltype(Tasks::LaunchTask("VoidHandleResult", [] { return Tasks::TTask<void>{}; })),
		Tasks::TTask<Tasks::TTask<void>>>);

	TEST(FTaskCompositionTests, ReturnedTaskHandlesAreValuesWithoutImplicitCompletionEdges)
	{
		ShutdownTaskScheduler();
		FEngineThreadPoolTestGuard Guard;
		ASSERT_TRUE(InitializeTaskScheduler(1));
		Tasks::FTaskEvent Gate("ReturnedHandleGate");
		struct FTrigger { Tasks::FTaskEvent& Event; ~FTrigger() { Event.Trigger(); } } Cleanup{Gate};
		auto Inner = LaunchOutcome(Gate, 42);
		auto Outer = Tasks::LaunchTask("ReturnedHandleOuter", [Inner] { return Inner; });
		static_assert(std::same_as<decltype(Outer), Tasks::TTask<Tasks::TTask<int>>>);
		ASSERT_TRUE(Outer.Wait(2));
		EXPECT_TRUE(Outer.IsCompleted());
		EXPECT_FALSE(Inner.IsCompleted());
		EXPECT_EQ(Outer.GetResult().GetTaskId(), Inner.GetTaskId());
		auto AfterOuter = Tasks::LaunchTask("ReturnedHandleDependent", [Inner] { return Inner.IsCompleted(); }, Outer);
		EXPECT_FALSE(AfterOuter.GetResult());
		Gate.Trigger();
		EXPECT_TRUE(Outer.GetResult().Wait(2));
		EXPECT_TRUE(Outer.GetResult().IsCompleted());
		EXPECT_TRUE(Outer.IsCompleted());
		EXPECT_EQ(Outer.GetResult().GetResult(), 42);
	}

	TEST(FTaskCompositionTests, ReturnedTaskHandlesJoinOnlyThroughExplicitAddNested)
	{
		ShutdownTaskScheduler();
		FEngineThreadPoolTestGuard Guard;
		ASSERT_TRUE(InitializeTaskScheduler(1));
		Tasks::FTaskEvent Gate("NestedReturnedHandleGate");
		struct FTrigger { Tasks::FTaskEvent& Event; ~FTrigger() { Event.Trigger(); } } Cleanup{Gate};
		auto Inner = LaunchOutcome(Gate, 42);
		FThreadEvent Registered;
		auto Outer = Tasks::LaunchTask("NestedReturnedHandleOuter", [Inner, &Registered] {
			Tasks::AddNested(Inner);
			Registered.Trigger();
			return Inner;
		});
		EXPECT_FALSE(Outer.Wait(0.01));
		EXPECT_TRUE(Registered.WaitFor(2));
		EXPECT_FALSE(Outer.IsCompleted());
		Gate.Trigger();
		ASSERT_TRUE(Outer.Wait(2));
		EXPECT_TRUE(Outer.IsCompleted());
		EXPECT_EQ(Outer.GetResult().GetTaskId(), Inner.GetTaskId());
		EXPECT_TRUE(Outer.GetResult().IsCompleted());
	}

	TEST(FTaskCompositionTests, ErasedOuterHandlesRetainReturnedTaskAndMoveOnlyResults)
	{
		ShutdownTaskScheduler();
		FEngineThreadPoolTestGuard Guard;
		ASSERT_TRUE(InitializeTaskScheduler(1));
		std::atomic<uint32> Destroyed = 0;
		struct FValue { std::atomic<uint32>& Count; ~FValue() { ++Count; } };
		auto Inner = Tasks::LaunchTask("RetainedInnerResult", [&] { return std::make_unique<FValue>(Destroyed); });
		auto Outer = Tasks::LaunchTask("RetainedOuterResult", [Inner] { return Inner; });
		ASSERT_TRUE(Outer.Wait(2));
		EXPECT_EQ(Outer.GetResult().GetTaskId(), Inner.GetTaskId());
		EXPECT_NE(Outer.GetResult().GetResult(), nullptr);
		Tasks::FTask Erased = std::move(Outer);
		EXPECT_FALSE(Outer.IsValid());
		Inner = {};
		ShutdownTaskScheduler();
		EXPECT_EQ(Destroyed.load(), 0u);
		Erased = {};
		EXPECT_EQ(Destroyed.load(), 1u);
	}

	TEST(FTaskWaitTests, OrdinaryWaitReportsCompletionIndependentlyOfOutcome)
	{
		ShutdownTaskScheduler();
		FEngineThreadPoolTestGuard Guard;
		ASSERT_TRUE(InitializeTaskScheduler(1));
		EXPECT_TRUE(Tasks::FTask{}.Wait());
		EXPECT_TRUE(Tasks::TTask<int>{}.Wait(0));
		EXPECT_TRUE(Tasks::Wait(std::array<Tasks::FTask, 0>{}, 0));
		Tasks::FTaskEvent Gate("BoolWaitGate");
		auto Success = LaunchOutcome(Gate, 42);
		auto Failed = Tasks::LaunchTask("Read failed", [] { return std::expected<int, int>(std::unexpected(5)); }, Gate);
		Tasks::FCancellationToken Token;
		enum class EReadError { Canceled };
		auto Canceled = Tasks::LaunchTask("Observe cancellation", [&]() -> std::expected<int, EReadError> {
			if (Token.IsCanceled()) return std::unexpected(EReadError::Canceled);
			return 42;
		}, Gate);
		Token.Cancel();
		EXPECT_FALSE(Success.Wait(0));
		EXPECT_FALSE(Tasks::Wait(Tasks::Prerequisites(Success, Failed, Canceled), 0));
		Gate.Trigger();
		EXPECT_TRUE(Tasks::Wait(Tasks::Prerequisites(Success, Failed, Canceled)));
		ASSERT_TRUE(Failed.Wait());
		ASSERT_FALSE(Failed.GetResult());
		EXPECT_EQ(Failed.GetResult().error(), 5);
		EXPECT_TRUE(Canceled.Wait());
		EXPECT_TRUE(Failed.IsCompleted());
		EXPECT_TRUE(Canceled.IsCompleted());
		ASSERT_FALSE(Canceled.GetResult());
		EXPECT_EQ(Canceled.GetResult().error(), EReadError::Canceled);
		EXPECT_EQ(Success.GetResult(), 42);
		EXPECT_TRUE(Tasks::Wait(Tasks::Prerequisites(Canceled, Tasks::FTask{}, Failed), 0));
	}

	TEST(FTaskWaitTests, CollectionWaitHelpsLaterInputsThatReleaseEarlierOnes)
	{
		ShutdownTaskScheduler();
		FEngineThreadPoolTestGuard Guard;
		ASSERT_TRUE(InitializeTaskScheduler(1));
		auto Parent = Tasks::LaunchTask("BoolWaitParent", [] {
			Tasks::FTaskEvent Signal("BoolWaitEarlierSignal");
			auto Child = Tasks::LaunchTask("BoolWaitLaterSignaler", [Signal]() mutable { Signal.Trigger(); });
			const auto Inputs = Tasks::Prerequisites(Signal, Child, Signal);
			return Tasks::Wait(Inputs, 2);
		});
		EXPECT_TRUE(Parent.GetResult());
	}

	TEST(FTaskWaitTests, CollectionWaitPinsInputsBeforeHelpingReentersTheCaller)
	{
		ShutdownTaskScheduler();
		FEngineThreadPoolTestGuard Guard;
		ASSERT_TRUE(InitializeTaskScheduler(1));
		FThreadEvent Started, Release;
		struct FRelease { FThreadEvent& Event; ~FRelease() { Event.Trigger(); } } Resume{Release};
		auto Blocker = Tasks::LaunchTask("SnapshotOccupiedWorker", [&] { Started.Trigger(); Release.Wait(); });
		ASSERT_TRUE(Started.WaitFor(2));
		std::vector<Tasks::FTask> Inputs;
		auto Child = Tasks::LaunchTask("SnapshotClearsCallerCollection", [&] { std::vector<Tasks::FTask>().swap(Inputs); });
		Inputs.push_back(Child);
		EXPECT_TRUE(Tasks::Wait(Inputs, 2));
		EXPECT_TRUE(Inputs.empty());
		EXPECT_TRUE(Child.IsCompleted());
		Release.Trigger();
		EXPECT_TRUE(Blocker.Wait());
	}

	TEST(FTaskWaitTests, WaitObservesOriginalTaskWhenCallbackRebindsHandle)
	{
		ShutdownTaskScheduler();
		FEngineThreadPoolTestGuard Guard;
		ASSERT_TRUE(InitializeTaskScheduler(1));
		ASSERT_TRUE(InitializeGameThreadDeferredExecutor());
		for (bool Timed : {false, true})
		{
			Tasks::FTaskEvent Replacement("Still pending after wait");
			Tasks::FTask Handle;
			Handle = Tasks::LaunchTask("Replace waiting handle", [&] {
				EXPECT_TRUE(IsInGameThread());
				Handle = Replacement;
			}, Tasks::ETaskThread::GameThread);
			EXPECT_TRUE(Timed ? Handle.Wait(2) : Handle.Wait());
			EXPECT_FALSE(Handle.IsCompleted());
			Replacement.Trigger();
		}
	}

	TEST(FTaskWaitTests, RetractionObservesOriginalTaskWhenCallbackRebindsHandle)
	{
		ShutdownTaskScheduler();
		FEngineThreadPoolTestGuard Guard;
		ASSERT_TRUE(InitializeTaskScheduler(1));
		ASSERT_TRUE(InitializeGameThreadDeferredExecutor());
		Tasks::FTaskEvent Pending("Pending replacement");
		Tasks::FTask Handle;
		Handle = Tasks::LaunchTask("Replace retracted handle", [&] { Handle = Pending; }, Tasks::ETaskThread::GameThread);
		EXPECT_TRUE(Handle.TryRetractAndExecute());
		EXPECT_EQ(Handle.GetTaskId(), Pending.GetTaskId());
		EXPECT_FALSE(Handle.IsCompleted());
		Pending.Trigger();
	}

	TEST(FTaskWaitTests, GetResultBorrowsOriginalStorageWhenCallbackRebindsHandle)
	{
		ShutdownTaskScheduler();
		FEngineThreadPoolTestGuard Guard;
		ASSERT_TRUE(InitializeTaskScheduler(1));
		ASSERT_TRUE(InitializeGameThreadDeferredExecutor());
		auto Replacement = Tasks::MakeCompletedTask(std::make_unique<int>(2));
		Tasks::TTask<std::unique_ptr<int>> Handle;
		Handle = Tasks::LaunchTask("Replace result handle", [&] {
			Handle = Replacement;
			return std::make_unique<int>(1);
		}, Tasks::ETaskThread::GameThread);
		Tasks::FTask Original = Handle;
		auto& Result = Handle.GetResult();
		EXPECT_TRUE(Original.IsCompleted());
		EXPECT_NE(&Result, &Handle.GetResult());
		EXPECT_EQ(*Result, 1);
		EXPECT_EQ(*Handle.GetResult(), 2);
	}

	TEST(FTaskWaitTests, UntimedHandleWaitCompletesAfterTimedWaitExpires)
	{
		FEngineThreadPoolTestGuard Guard;
		ASSERT_TRUE(InitializeTaskScheduler(1));
		ASSERT_TRUE(InitializeGameThreadDeferredExecutor());
		EXPECT_TRUE(Tasks::FTask{}.Wait());

		Tasks::FTaskEvent Gate("Hold game-thread task");
		auto Task = Tasks::LaunchTask("Untimed wait target", [] { return 42; }, Gate, Tasks::ETaskThread::GameThread);
		Tasks::FTask Handle = Task;
		EXPECT_FALSE(Handle.Wait(0.001));
		Gate.Trigger();
		EXPECT_FALSE(Task.IsCompleted());
		EXPECT_TRUE(Handle.Wait());
		EXPECT_TRUE(Task.IsCompleted());
		EXPECT_TRUE(Task.Wait(0));
		EXPECT_EQ(Task.GetResult(), 42);
	}

	TEST(FTaskWaitTests, CollectionPollAcceptsEmptyAndDuplicateHandles)
	{
		Tasks::FTaskEvent Pending("Pending input");
		Tasks::FTask Empty;
		const std::array<Tasks::FTask, 3> Inputs{Pending, Empty, Pending};
		EXPECT_FALSE(Empty.IsValid());
		EXPECT_TRUE(Empty.IsCompleted());
		EXPECT_FALSE(Tasks::Wait(Inputs, 0));
		EXPECT_FALSE(Pending.IsCompleted());
		Pending.Trigger();
		EXPECT_TRUE(Tasks::Wait(Inputs, 0));
	}

	TEST(FTaskWaitTests, SpanWaitKeepsOriginalInputsAfterCallbackReplacesStorage)
	{
		ShutdownTaskScheduler();
		FEngineThreadPoolTestGuard Guard;
		ASSERT_TRUE(InitializeTaskScheduler(1));
		ASSERT_TRUE(InitializeGameThreadDeferredExecutor());
		for (bool Timed : {false, true})
		{
			Tasks::FTaskEvent Earlier("Completed by a later input");
			std::vector<Tasks::FTask> Inputs{Earlier, {}};
			Inputs.push_back(Tasks::LaunchTask("Replace input storage", [&] {
				EXPECT_TRUE(IsInGameThread());
				std::vector<Tasks::FTask>(1).swap(Inputs);
				Earlier.Trigger();
			}, Tasks::ETaskThread::GameThread));
			Inputs.push_back(Inputs.back());
			const std::span<const Tasks::FTask> View(Inputs);
			EXPECT_TRUE(Timed ? Tasks::Wait(View, 2) : Tasks::Wait(View));
			EXPECT_EQ(Inputs.size(), 1u);
		}
	}

	TEST(FTaskWaitTests, OrdinaryWaitPreservesDeadlockAndOwnerThreadGuards)
	{
		ShutdownTaskScheduler();
		FEngineThreadPoolTestGuard Guard;
		ASSERT_TRUE(InitializeTaskScheduler(1));
		Tasks::FTaskEvent Gate("BoolSelfWaitGate"), Unknown("BoolUnknownSignal");
		EXPECT_FALSE(Tasks::Wait(Tasks::Prerequisites(Unknown), 0.01));
		EXPECT_FALSE(Unknown.Wait(0.01));
		Tasks::TTask<bool> Self;
		Self = Tasks::LaunchTask("BoolSelfWait", [&] {
			EXPECT_FALSE(Self.Wait(0));
			EXPECT_EQ(Tasks::WaitAny(Tasks::Prerequisites(Self), 0), INDEX_NONE);
			return Tasks::Wait(Tasks::Prerequisites(Self), 0);
		}, Gate);
		Gate.Trigger();
		EXPECT_FALSE(Self.GetResult());
		Unknown.Trigger();
	}

	TEST(FTaskCompositionTests, LaunchReadsInputCountOnceForRegistrationAndStorage)
	{
		FEngineThreadPoolTestGuard Guard;
		ASSERT_TRUE(InitializeTaskScheduler(1));
		Tasks::FTaskEvent Gate("Counted launch input");
		struct FCountedInputs
		{
			std::span<const Tasks::FTask> Handles;
			mutable int SizeReads = 0;
			auto size() const -> size_t { ++SizeReads; return Handles.size(); }
			auto begin() const { return Handles.begin(); }
			auto end() const { return Handles.end(); }
		};
		const std::array<Tasks::FTask, 3> Handles{Gate, {}, Gate};
		const FCountedInputs One{std::span(Handles).first(1)}, Three{Handles};
		auto PendingBytes = [] {
			return GetTaskSchedulerDiagnostics().ExecutorStorage[
				static_cast<size_t>(Tasks::ETaskThread::Worker)].CurrentPendingBytes;
		};
		std::atomic<int> Runs = 0;
		auto Body = [&] { ++Runs; };
		const auto Before = PendingBytes();
		auto First = Tasks::LaunchTask("One input", Body, One);
		const auto AfterOne = PendingBytes();
		auto Second = Tasks::LaunchTask("Three inputs", Body, Three);
		const auto AfterThree = PendingBytes();
		EXPECT_EQ(One.SizeReads, 1);
		EXPECT_EQ(Three.SizeReads, 1);
		// One prerequisite fits inline. The larger estimate counts all input slots.
		EXPECT_EQ(AfterThree - AfterOne, AfterOne - Before + Handles.size() * sizeof(TRefCountPtr<FTaskBase>));
		EXPECT_EQ(Runs.load(), 0);
		Gate.Trigger();
		EXPECT_TRUE(First.Wait(2));
		EXPECT_TRUE(Second.Wait(2));
		EXPECT_EQ(Runs.load(), 2);
	}

	TEST(FTaskCompositionTests, LaunchVisitsSizedSinglePassPrerequisitesOnce)
	{
		FEngineThreadPoolTestGuard Guard;
		ASSERT_TRUE(InitializeTaskScheduler(1));
		Tasks::FTaskEvent First("Closes during registration"), Last("Last input");
		const std::array<Tasks::FTask, 4> Handles{First, First, Tasks::FTask{}, Last};
		std::istringstream Stream("0 1 2 3");
		int Visits = 0;
		const auto Inputs = std::ranges::subrange(std::istream_iterator<int>{Stream},
			std::istream_iterator<int>{}, Handles.size()) | std::views::transform([&](int Index) {
				EXPECT_EQ(Index, Visits++);
				if (Index == 1) First.Trigger();
				return Handles[Index];
			});
		static_assert(std::ranges::sized_range<const decltype(Inputs)>);
		static_assert(!std::ranges::forward_range<const decltype(Inputs)>);
		std::atomic<int> Runs = 0;
		auto Task = Tasks::LaunchTask("Single-pass launch", [&] { ++Runs; }, Inputs);
		EXPECT_EQ(Visits, 4);
		EXPECT_FALSE(Task.TryRetractAndExecute());
		Last.Trigger();
		ASSERT_TRUE(Task.Wait(2));
		EXPECT_EQ(Runs.load(), 1);
	}

	TEST(FTaskCompositionTests, ThrowDuringAcceptedPrerequisiteTraversalIsDiagnosed)
	{
		FEngineThreadPoolTestGuard Guard;
		ASSERT_TRUE(InitializeTaskScheduler(1));
		Tasks::FTaskEvent First("Registered input");
		const auto Inputs = std::views::iota(0, 2) | std::views::transform([&](int Index) -> Tasks::FTask {
			if (Index == 1) throw std::runtime_error("input conversion failed");
			return First;
		});
		EXPECT_DEATH(Tasks::LaunchTask("Throwing range", [] {}, Inputs),
			"Enumerating prerequisites for task Throwing range threw an exception");
		First.Trigger();
	}

	TEST(FTaskCompositionTests, ThrowingInputAtStorageThresholdUsesRegistrationDiagnostic)
	{
		FEngineThreadPoolTestGuard Guard;
		ASSERT_TRUE(InitializeTaskScheduler({.NumWorkerThreads = 1, .TaskWarningThreshold = 1}));
		Tasks::FTaskEvent Gate("Hold first accepted task");
		std::atomic<int> Runs = 0;
		auto First = Tasks::LaunchTask("First accepted task", [&] { ++Runs; }, Gate);
		const auto Inputs = std::views::iota(0, 2) | std::views::transform([&](int Index) -> Tasks::FTask {
			if (Index == 1) throw std::bad_alloc();
			return Gate;
		});
		EXPECT_DEATH(Tasks::LaunchTask("Throwing input at threshold", [] {}, Inputs),
			"Enumerating prerequisites for task Throwing input at threshold threw an exception");

		auto Second = Tasks::LaunchTask("Valid input at threshold", [&] { ++Runs; }, First);
		EXPECT_EQ(GetTaskSchedulerDiagnostics().ExecutorStorage[static_cast<size_t>(Tasks::ETaskThread::Worker)].OverloadCrossings, 1u);
		EXPECT_FALSE(Second.IsCompleted());
		Gate.Trigger();
		EXPECT_TRUE(Second.Wait(2));
		EXPECT_EQ(Runs.load(), 2);
	}

	template<typename R> concept CCanAddEventInputs = requires(Tasks::FTaskEvent& Event, const R& Range) {
		Event.AddPrerequisites(Range);
	};
	template<typename R> concept CCanWaitAll = requires(const R& Range) { Tasks::Wait(Range); };
	template<typename R> concept CCanWaitAny = requires(const R& Range) { Tasks::WaitAny(Range); };

	TEST(FTaskWaitTests, CollectionHelpersBorrowMoveOnlyCallbacks)
	{
		Tasks::FTaskEvent Gate("Borrowed registration");
		auto Register = [Dependency = std::make_unique<Tasks::FTask>(Gate)](Tasks::FTaskEvent& Join) {
			Join.AddPrerequisites(*Dependency);
		};
		EXPECT_FALSE(Tasks::Detail::WaitCollection(Register, 0.01));
		Gate.Trigger();
		EXPECT_TRUE(Tasks::Detail::WaitCollection(Register, 2.0));

		Tasks::FTaskEvent Pending("Borrowed lookup");
		const auto Index = Tasks::Detail::WaitAnyCollection(2,
			[Ready = std::make_unique<Tasks::FTask>(Gate), &Pending](size_t Position) -> Tasks::FTask {
				if (Position == 0) return Pending;
				return *Ready;
			}, 0.0);
		EXPECT_EQ(Index, 1);
		Pending.Trigger();
	}

	TEST(FTaskWaitTests, SizedSinglePassWaitRegistersEachInputOnce)
	{
		FEngineThreadPoolTestGuard Guard;
		ASSERT_TRUE(InitializeTaskScheduler(1));
		Tasks::FTaskEvent Pending("Pending");
		const std::array<Tasks::FTask, 3> Handles{Tasks::FTask{}, Pending, Pending};
		std::istringstream Stream("0 1 2");
		int Visits = 0;
		const auto Project = [&](int Index) {
			EXPECT_EQ(Visits++, Index);
			if (Index == 2) Pending.Trigger();
			return Handles[Index];
		};
		using FIterator = std::istream_iterator<int>;
		const auto Inputs = std::ranges::subrange(FIterator{Stream}, FIterator{}, Handles.size())
			| std::views::transform(Project);
		using FUnsized = decltype(std::ranges::subrange(FIterator{}, FIterator{}) | std::views::transform(Project));
		static_assert(!CCanWaitAll<FUnsized> && !CCanWaitAny<FUnsized> && !CCanAddEventInputs<FUnsized>);
		static_assert(CCanAddEventInputs<decltype(Inputs)>);
		static_assert(CCanWaitAll<decltype(Inputs)> && !CCanWaitAny<decltype(Inputs)>);
		EXPECT_TRUE(Tasks::Wait(Inputs, 2));
		EXPECT_EQ(Visits, 3);
	}

	TEST(FTaskWaitTests, WaitingOnRvalueReferencesPreservesInputHandles)
	{
		Tasks::FTaskEvent Pending("Borrowed input");
		std::array<Tasks::FTask, 1> Handles{Pending};
		const auto Inputs = Handles | std::views::transform([](Tasks::FTask& Handle) -> Tasks::FTask&& {
			return std::move(Handle);
		});
		EXPECT_FALSE(Tasks::Wait(Inputs, 0));
		EXPECT_TRUE(Handles.front().IsValid());
		EXPECT_EQ(Tasks::WaitAny(Inputs, 0.001), INDEX_NONE);
		EXPECT_TRUE(Handles.front().IsValid());
		Pending.Trigger();
	}

	TEST(FTaskWaitTests, ThrowDuringWaitTraversalReleasesTheJoinWhenRegisteredInputsClose)
	{
		Tasks::FTaskEvent Pending("Registered before exception");
		const auto Inputs = std::views::iota(0, 2) | std::views::transform([&](int Index) -> Tasks::FTask {
			if (Index == 1) throw std::runtime_error("failed to read input");
			return Pending;
		});
		EXPECT_THROW(Tasks::Wait(Inputs, 2), std::runtime_error);
		Pending.Trigger();
		EXPECT_TRUE(Pending.IsCompleted());
	}

	TEST(FTaskWaitTests, WaitAnyReturnsIndicesForEmptyInvalidAndAlreadyCompletedInputs)
	{
		ShutdownTaskScheduler();
		FEngineThreadPoolTestGuard Guard;
		Tasks::FTaskEvent Pending("WaitAnyPending"), Ready("WaitAnyReady");
		Ready.Trigger();
		EXPECT_EQ(Tasks::WaitAny(std::array<Tasks::FTask, 0>{}), INDEX_NONE);
		EXPECT_EQ(Tasks::WaitAny(Tasks::Prerequisites(Pending, Tasks::FTask{}, Ready), 0), 1);
		EXPECT_EQ(Tasks::WaitAny(Tasks::Prerequisites(Pending, Ready, Ready), 0), 1);
		EXPECT_EQ(Tasks::WaitAny(std::span<const Tasks::FTask>{}, 0), INDEX_NONE);
		Pending.Trigger();
		EXPECT_EQ(Tasks::WaitAny(Tasks::Prerequisites(Pending, Ready)), 0);
	}

	TEST(FTaskWaitTests, WaitAnyRegistersEachPositionAfterTheCompletionScan)
	{
		Tasks::FTaskEvent Repeated("Repeated input"), Pending("Pending last input");
		const std::array<Tasks::FTask, 3> Handles{Repeated, Repeated, Pending};
		const auto Inputs = std::views::iota(0, 3) | std::views::transform([&](int Index) {
			// Both duplicate positions have been checked before the last input is inspected.
			if (Index == 2 && !Repeated.IsCompleted()) Repeated.Trigger();
			return Handles[Index];
		});
		// Both publishers run synchronously at registration, before the waiting thread reads the index.
		EXPECT_EQ(Tasks::WaitAny(Inputs, 2), 1);
		EXPECT_EQ(Tasks::WaitAny(Handles, 0), 0);
		Pending.Trigger();
	}

	TEST(FTaskWaitTests, WaitAnyAcceptsIndependentInputAlongsideSelfAndDependent)
	{
		ShutdownTaskScheduler();
		FEngineThreadPoolTestGuard Guard;
		ASSERT_TRUE(InitializeTaskScheduler(1));
		Tasks::FTaskEvent Start("Bind self handle"), Independent("External completion");
		FThreadEvent Entered;
		Tasks::FTask Self;
		Self = Tasks::LaunchTask("WaitAny from inside candidate", [&] {
			auto Dependent = Tasks::LaunchTask("Needs current task", [] {}, Self);
			const auto Inputs = Tasks::Prerequisites(Self, Dependent, Independent, Independent);
			EXPECT_EQ(Tasks::WaitAny(Inputs, 0), INDEX_NONE);
			EXPECT_EQ(Tasks::WaitAny(Inputs, 0.01), INDEX_NONE);
			Entered.Trigger();
			const int32 Index = Tasks::WaitAny(Inputs, 2);
			EXPECT_TRUE(Index == 2 || Index == 3);
		}, Start);
		Start.Trigger();
		EXPECT_TRUE(Entered.WaitFor(2));
		Independent.Trigger();
		Self.Wait();
	}

	TEST(FTaskWaitTests, WaitAnyTimesOutWhenEveryCandidateNeedsTheSuspendedStack)
	{
		ShutdownTaskScheduler();
		FEngineThreadPoolTestGuard Guard;
		ASSERT_TRUE(InitializeTaskScheduler(1));
		ASSERT_TRUE(InitializeGameThreadDeferredExecutor());
		Tasks::FTaskEvent Start("Bind outer handle");
		Tasks::FTask Outer;
		Outer = Tasks::LaunchTask("Suspended outer", [&] {
			auto Dependent = Tasks::LaunchTask("Depends on outer", [] {}, Outer);
			auto Inner = Tasks::LaunchTask("Inspect suspended stack", [&] {
				auto Inputs = Tasks::Prerequisites(Outer, Dependent, Outer);
				EXPECT_EQ(Tasks::WaitAny(Inputs, 0), INDEX_NONE);
				EXPECT_EQ(Tasks::WaitAny(Inputs, 0.01), INDEX_NONE);
			}, Tasks::ETaskThread::GameThread);
			Inner.Wait();
		}, Start, Tasks::ETaskThread::GameThread);
		Start.Trigger();
		Outer.Wait();
	}

	TEST(FTaskWaitTests, WaitAnyTimesOutDuringItsOwnTerminalPublication)
	{
		Tasks::FTaskEvent Publishing("Self wait during close");
		Private::SetTaskTerminalPublicationTestHook([&](uint64 Id) {
			if (Id == Publishing.GetTaskId())
				EXPECT_EQ(Tasks::WaitAny(Tasks::Prerequisites(Publishing), 0.01), INDEX_NONE);
		});
		std::thread Publisher([&] { Publishing.Trigger(); });
		Publisher.join();
		Private::SetTaskTerminalPublicationTestHook({});
	}

	TEST(FTaskWaitTests, WaitAnyOnGameThreadDoesNotPumpLocalWorkOrRejectAnExternalAlternative)
	{
		ShutdownTaskScheduler();
		FEngineThreadPoolTestGuard Guard;
		ASSERT_TRUE(InitializeTaskScheduler(1));
		ASSERT_TRUE(InitializeGameThreadDeferredExecutor());
		auto Local = Tasks::LaunchTask("Owned by waiter", [] {}, Tasks::ETaskThread::GameThread);
		Tasks::FTaskEvent External("Independent alternative");
		EXPECT_EQ(Tasks::WaitAny(Tasks::Prerequisites(Local, External), 0.01), INDEX_NONE);
		EXPECT_FALSE(Local.IsCompleted());
		EXPECT_EQ(Tasks::WaitAny(Tasks::Prerequisites(Local), 0.01), INDEX_NONE);
		External.Trigger();
		EXPECT_EQ(Tasks::WaitAny(Tasks::Prerequisites(Local, External)), 1);
		EXPECT_TRUE(Local.Wait());
	}

	TEST(FTaskWaitTests, WaitAnyTimesOutAfterALateDependencyOnTheCaller)
	{
		ShutdownTaskScheduler();
		FEngineThreadPoolTestGuard Guard;
		ASSERT_TRUE(InitializeTaskScheduler(1));
		Tasks::FTaskEvent Start("Bind self");
		Tasks::FTaskEvent Late("Initially independent");
		FThreadEvent Entered;
		Tasks::FTask Self;
		Self = Tasks::LaunchTask("Wait on late dependency", [&] {
			Entered.Trigger();
			EXPECT_EQ(Tasks::WaitAny(Tasks::Prerequisites(Self, Late), 0.05), INDEX_NONE);
		}, Start);
		Start.Trigger();
		EXPECT_TRUE(Entered.WaitFor(2));
		Late.AddPrerequisites(Self);
		Late.Trigger();
		Self.Wait();
		EXPECT_TRUE(Late.Wait(2));
	}

	TEST(FTaskWaitTests, WaitAnyDoesNotExecuteQueuedCandidatesOrCancelOnTimeout)
	{
		ShutdownTaskScheduler();
		FEngineThreadPoolTestGuard Guard;
		ASSERT_TRUE(InitializeTaskScheduler(1));
		FThreadEvent Started, Release;
		struct FRelease { FThreadEvent& Event; ~FRelease() { Event.Trigger(); } } Resume{Release};
		auto Blocker = Tasks::LaunchTask("WaitAnyOccupiedWorker", [&] { Started.Trigger(); Release.Wait(); });
		ASSERT_TRUE(Started.WaitFor(2));
		std::atomic<uint32> Runs = 0;
		const std::array Inputs{
			Tasks::LaunchTask("WaitAnyQueuedFirst", [&] { ++Runs; return 1; }),
			Tasks::LaunchTask("WaitAnyQueuedSecond", [&] { ++Runs; return 2; })};
		EXPECT_EQ(Tasks::WaitAny(Inputs, 0), INDEX_NONE);
		EXPECT_EQ(Tasks::WaitAny(Inputs, 0.01), INDEX_NONE);
		EXPECT_EQ(Runs.load(), 0u);
		Release.Trigger();
		EXPECT_TRUE(Tasks::Wait(Inputs, 2));
		EXPECT_TRUE(Blocker.Wait());
		EXPECT_EQ(Runs.load(), 2u);
	}

	TEST(FTaskWaitTests, WaitAnyReturnsCompletedInput)
	{
		ShutdownTaskScheduler();
		FEngineThreadPoolTestGuard Guard;
		ASSERT_TRUE(InitializeTaskScheduler(1));
		Tasks::FTaskEvent Pending("WaitAnyUnfinished"), Gate("WaitAnyOutcomeGate");
		auto Work = LaunchOutcome(Gate, 1);
		Gate.Trigger();
		EXPECT_EQ(Tasks::WaitAny(Tasks::Prerequisites(Pending, Work), 2), 1);
		EXPECT_TRUE(Work.IsCompleted());
		EXPECT_FALSE(Pending.IsCompleted());
		Pending.Trigger();
	}

	TEST(FTaskWaitTests, TimedOutWaitAnyAndTaskDependentsShareAPrerequisite)
	{
		ShutdownTaskScheduler();
		FEngineThreadPoolTestGuard Guard;
		ASSERT_TRUE(InitializeTaskScheduler(1));
		Tasks::FTaskEvent Source("Shared prerequisite"), Pending("Other input");
		FThreadEvent Started, Release;
		auto Blocker = Tasks::LaunchTask("Occupy worker during publication", [&] {
			Started.Trigger();
			Release.Wait();
		});
		EXPECT_TRUE(Started.WaitFor(2));
		auto First = LaunchOutcome(Source, 1);
		const auto Inputs = Tasks::Prerequisites(Pending, Source, Source);
		EXPECT_EQ(Tasks::WaitAny(Inputs, 0.01), INDEX_NONE);
		auto Second = LaunchOutcome(Source, 2);
		EXPECT_EQ(Tasks::WaitAny(Inputs, 0.01), INDEX_NONE);
		auto Third = LaunchOutcome(Source, 3);
		std::thread Publisher([&] { Source.Trigger(); });
		const int32 Index = Tasks::WaitAny(Inputs, 2);
		EXPECT_TRUE(Index == 1 || Index == 2);
		Publisher.join();
		EXPECT_FALSE(First.IsCompleted());
		EXPECT_FALSE(Second.IsCompleted());
		EXPECT_FALSE(Third.IsCompleted());
		Release.Trigger();
		Pending.Trigger();
		EXPECT_TRUE(Blocker.Wait(2));
		ASSERT_TRUE(Tasks::Wait(Tasks::Prerequisites(First, Second, Third), 2));
		EXPECT_EQ(First.GetResult() + Second.GetResult() + Third.GetResult(), 6);
	}

	TEST(FTaskWaitTests, CloseUnlocksRegisteredDependentsInOrder)
	{
		ShutdownTaskScheduler();
		FEngineThreadPoolTestGuard Guard;
		Tasks::FTaskEvent Source("Shared prerequisite"), First("First dependent"), Second("Second dependent");
		First.AddPrerequisites(Source);
		Second.AddPrerequisites(Source);
		First.Trigger();
		Second.Trigger();

		const auto Inputs = Tasks::Prerequisites(Second, First, Source);
		std::vector<int32> Observed;
		Private::SetTaskTerminalPublicationTestHook([&](uint64 Id) {
			if (Id == First.GetTaskId() || Id == Second.GetTaskId())
				Observed.push_back(Tasks::WaitAny(Inputs, 0));
		});
		Source.Trigger();
		Private::SetTaskTerminalPublicationTestHook({});
		// During First's close only Source is published. During Second's close First is published too.
		EXPECT_EQ(Observed, (std::vector<int32>{2, 1}));
		EXPECT_EQ(Tasks::WaitAny(Inputs, 0), 0);
	}

	TEST(FTaskWaitTests, WaitAnyCannotReturnBeforeTerminalPublication)
	{
		ShutdownTaskScheduler();
		FEngineThreadPoolTestGuard Guard;
		Tasks::FTaskEvent Signal("WaitAnyPublication");
		FThreadEvent Entered, Release;
		Private::SetTaskTerminalPublicationTestHook([&](uint64 TaskId) {
			if (TaskId != Signal.GetTaskId()) return;
			Entered.Trigger();
			Release.Wait();
		});
		std::thread Publisher([&] { Signal.Trigger(); });
		EXPECT_TRUE(Entered.WaitFor(2));
		EXPECT_EQ(Tasks::WaitAny(Tasks::Prerequisites(Signal), 0.01), INDEX_NONE);
		EXPECT_FALSE(Signal.IsCompleted());
		Release.Trigger();
		Publisher.join();
		Private::SetTaskTerminalPublicationTestHook({});
		EXPECT_EQ(Tasks::WaitAny(Tasks::Prerequisites(Signal), 0), 0);
	}

	TEST(FTaskWaitTests, WaitAnyTimeoutReleasesInputHandlesBeforeLatePublication)
	{
		Tasks::FTaskEvent Pending("Late publication");
		{
			std::vector<Tasks::FTask> Inputs(4096, Pending);
			EXPECT_EQ(Tasks::WaitAny(Inputs, 0.01), INDEX_NONE);
		}
		Tasks::FTaskEvent Ready("Independent completion");
		std::thread Publisher([&] { Pending.Trigger(); });
		EXPECT_EQ(Tasks::WaitAny(Tasks::Prerequisites(Ready, Pending), 2), 1);
		Publisher.join();
		Ready.Trigger();
	}

	TEST(FTaskWaitTests, TimedOutWaitAnyReleasesLateResultWhileAnotherInputIsStillPending)
	{
		ShutdownTaskScheduler();
		FEngineThreadPoolTestGuard Guard;
		ASSERT_TRUE(InitializeTaskScheduler(1));
		Tasks::FTaskEvent Gate("Delayed task"), Pending("Still pending");
		std::weak_ptr<int> ResultLifetime;
		FThreadEvent BodyRan;
		{
			auto Value = std::make_shared<int>(42);
			ResultLifetime = Value;
			auto Late = Tasks::LaunchTask("Complete after waiter exits", [Value = std::move(Value), &BodyRan] {
				BodyRan.Trigger();
				return Value;
			}, Gate);
			EXPECT_EQ(Tasks::WaitAny(Tasks::Prerequisites(Pending, Late, Late), 0.01), INDEX_NONE);
		}
		Gate.Trigger();
		EXPECT_TRUE(BodyRan.WaitFor(2));
		ShutdownTaskScheduler();
		EXPECT_TRUE(ResultLifetime.expired());
		EXPECT_FALSE(Pending.IsCompleted());
		Pending.Trigger();
	}

	TEST(FTaskWaitTests, WaitAnyRetryPublishesNewIndicesAfterEarlierWaitTimesOut)
	{
		std::vector<Tasks::FTaskEvent> Events;
		for (int Index = 0; Index < 128; ++Index) Events.emplace_back("WaitAny input");
		EXPECT_EQ(Tasks::WaitAny(Events, 0.01), INDEX_NONE);
		std::ranges::reverse(Events);
		std::thread Publisher([&] { Events[95].Trigger(); });
		EXPECT_EQ(Tasks::WaitAny(Events, 2), 95);
		Publisher.join();
		for (auto& Event : Events) Event.Trigger();
	}

	TEST(FTaskWaitTests, LatePublishersPreserveOrdinaryDependentLifetimeChecks)
	{
		EXPECT_DEATH({
			Tasks::FTaskEvent Input("Pending source");
			{
				Tasks::FTaskEvent Parent("Untriggered dependent");
				Parent.AddPrerequisites(Input);
				EXPECT_EQ(Tasks::WaitAny(Tasks::Prerequisites(Input, Parent), 0.01), INDEX_NONE);
			}
			// A strong reverse task edge would hide the abandonment until Input closes.
			std::_Exit(0);
		}, "Task event nodes must be completed");
	}

	TEST(FTaskWaitTests, WaitAnyConcurrentPublishersReturnOneOriginalIndex)
	{
		for (int Iteration = 0; Iteration < 32; ++Iteration)
		{
			Tasks::FTaskEvent First("First publisher"), Second("Second publisher"), Pending("Unpublished");
			FThreadEvent Start;
			std::thread A([&] { Start.Wait(); First.Trigger(); });
			std::thread B([&] { Start.Wait(); Second.Trigger(); });
			Start.Trigger();
			const int32 Index = Tasks::WaitAny(Tasks::Prerequisites(First, Pending, Second, Pending), 2);
			EXPECT_TRUE(Index == 0 || Index == 2);
			A.join();
			B.join();
			Pending.Trigger();
		}
	}

	TEST(FTaskWaitTests, WaitAnyRegistrationRacesPublicationWithoutLostWakeups)
	{
		ShutdownTaskScheduler();
		FEngineThreadPoolTestGuard Guard;
		for (uint32 Iteration = 0; Iteration < 64; ++Iteration)
		{
			std::array Events{Tasks::FTaskEvent("WaitAnyRaceFirst"), Tasks::FTaskEvent("WaitAnyRaceSecond")};
			FThreadEvent Start;
			std::thread Publisher([&] { Start.Wait(); Events[1].Trigger(); });
			Start.Trigger();
			EXPECT_EQ(Tasks::WaitAny(Events, 1), 1);
			Publisher.join();
			Events[0].Trigger();
		}
	}

	TEST(FTaskCompositionTests, ErasedHandleReplacementPreservesTypedResultBinding)
	{
		ShutdownTaskScheduler();
		FEngineThreadPoolTestGuard Guard;
		ASSERT_TRUE(InitializeTaskScheduler(1));
		auto Typed = Tasks::LaunchTask("TypedBinding", [] { return std::make_unique<int>(42); });
		auto Copy = Typed;
		Tasks::FTask Erased = Typed;
		Erased = Tasks::LaunchTask("Replacement", [] {});
		ASSERT_TRUE(Erased.Wait());
		EXPECT_EQ(*Typed.GetResult(), 42);
		EXPECT_EQ(&Typed.GetResult(), &Copy.GetResult());
		Erased = std::move(Typed);
		EXPECT_FALSE(Typed.IsValid());
		Copy = {};
		Erased = {};
	}

	TEST(FTaskCompositionTests, LaunchRegistersTemporaryPrerequisitesBeforeReturning)
	{
		ShutdownTaskScheduler();
		FEngineThreadPoolTestGuard Guard;
		ASSERT_TRUE(InitializeTaskScheduler(1));
		Tasks::FTaskEvent First("TemporaryDependenciesFirst"), Second("TemporaryDependenciesSecond");
		std::atomic<uint32> Runs = 0;
		auto Task = Tasks::LaunchTask("TemporaryDependenciesConsumer", [&] { ++Runs; return 42; }, Tasks::Prerequisites(First, Second));
		EXPECT_FALSE(Task.Wait(0));
		First.Trigger();
		EXPECT_FALSE(Task.Wait(0));
		EXPECT_EQ(Runs.load(), 0u);
		Second.Trigger();
		EXPECT_EQ(Task.GetResult(), 42);
		EXPECT_EQ(Runs.load(), 1u);
	}

	TEST(FTaskCompositionTests, WaitAllProgressesEveryInputOnASingleWorker)
	{
		ShutdownTaskScheduler();
		FEngineThreadPoolTestGuard Guard;
		ASSERT_TRUE(InitializeTaskScheduler(1));
		Tasks::FTaskEvent Event("WaitAllProgress");
		FThreadEvent Done;
		auto Parent = Tasks::LaunchTask("WaitAllParent", [&] {
			auto First = Tasks::LaunchTask("WaitAllNested", [&] { Tasks::AddNested(Event); });
			auto Second = Tasks::LaunchTask("WaitAllSignal", [&] { Event.Trigger(); });
			const std::array<Tasks::FTask, 4> Inputs{First, Second, First, Tasks::FTask{}};
			EXPECT_TRUE(Tasks::Wait(Inputs, 0.1));
			Event.Trigger();
			Done.Trigger();
		});
		EXPECT_TRUE(Done.WaitFor(5));
		EXPECT_TRUE(Parent.Wait());
		ShutdownTaskScheduler();
	}

	TEST(FTaskCompositionTests, WaitAllPollsWithoutHelpingAndTimesOutOnPendingInputs)
	{
		ShutdownTaskScheduler();
		FEngineThreadPoolTestGuard Guard;
		ASSERT_TRUE(InitializeTaskScheduler(1));
		Tasks::FTaskEvent Gate("WaitAllGate");
		int Runs = 0;
		auto Ready = Tasks::LaunchTask("WaitAllReady", [&] { ++Runs; }, Gate);
		const std::array<Tasks::FTask, 2> Polled{Ready, {}};
		EXPECT_FALSE(Tasks::Wait(Polled, 0));
		EXPECT_EQ(0, Runs);
		Gate.Trigger();
		EXPECT_TRUE(Ready.Wait());

		Tasks::FTaskEvent Unknown("WaitAllUnknown");
		auto Failed = Tasks::LaunchTask("WaitAllFailure", [] { return false; });
		const std::array<Tasks::FTask, 3> Inputs{Unknown, Failed, Ready};
		EXPECT_FALSE(Tasks::Wait(Inputs, 0.1));
		Unknown.Trigger();
	}

	TEST(FTaskCompositionTests, OveralignedImmovableResultRetainsAddressAndDestroysOnce)
	{
		ShutdownTaskScheduler();
		FEngineThreadPoolTestGuard Guard;
		ASSERT_TRUE(InitializeTaskScheduler(1));
		std::atomic<int> Destroyed = 0;
		struct alignas(128) FValue
		{
			std::unique_ptr<int> Payload;
			std::atomic<int>* Destroyed;
			explicit FValue(std::atomic<int>& Count) : Payload(std::make_unique<int>(42)), Destroyed(&Count) {}
			FValue(FValue&&) = delete;
			auto operator=(FValue&&) -> FValue& = delete;
			~FValue()
			{
				if (Payload) { (void)GetTaskSchedulerDiagnostics(); ++*Destroyed; }
			}
		};
		auto Task = Tasks::LaunchTask("InlineAlignedResult", [&] { return FValue(Destroyed); });
		auto* Address = &Task.GetResult();
		EXPECT_EQ(0u, reinterpret_cast<uintptr_t>(Address) % alignof(FValue));
		EXPECT_EQ(42, *Address->Payload);
		auto Alias = Task;
		EXPECT_EQ(Address, &Alias.GetResult());
		Tasks::FTask Generic = std::move(Alias);
		ShutdownTaskScheduler();
		Task = {};
		EXPECT_EQ(0, Destroyed.load());
		Generic = {};
		EXPECT_EQ(1, Destroyed.load());
	}

	TEST(FTaskCompositionTests, ExecutionDependenciesRetainPendingResultsAndReleaseBeforeTheBody)
	{
		FEngineThreadPoolTestGuard Guard;
		ASSERT_TRUE(InitializeTaskScheduler(1));
		for (bool AlreadyCompleted : {false, true})
		{
			FThreadEvent Started, Release;
			struct FRelease { FThreadEvent& Event; ~FRelease() { Event.Trigger(); } } Resume{Release};
			auto Blocker = Tasks::LaunchTask("DependencyLifetimeBlocker", [&] { Started.Trigger(); Release.Wait(); });
			ASSERT_TRUE(Started.WaitFor(2));
			Tasks::FTaskEvent Ready("ResultReady"), Gate("DependencyLifetimeGate");
			std::weak_ptr<int> Weak;
			Tasks::TTask<void> Dependent;
			FThreadEvent BodyEntered;
			{
				auto Value = std::shared_ptr<int>(new int(42), [](int* P) { (void)GetTaskSchedulerDiagnostics(); delete P; });
				Weak = Value;
				auto Input = LaunchOutcome(Ready, std::move(Value));
				if (AlreadyCompleted) { Ready.Trigger(); EXPECT_TRUE(Input.TryRetractAndExecute()); }
				Dependent = Tasks::LaunchTask("DependencyLifetimeBody", [&] {
					EXPECT_TRUE(Weak.expired()); BodyEntered.Trigger();
				}, Tasks::Prerequisites(Input, Gate));
				if (!AlreadyCompleted) { Ready.Trigger(); EXPECT_TRUE(Input.TryRetractAndExecute()); }
			}
			EXPECT_EQ(Weak.expired(), AlreadyCompleted);
			Gate.Trigger();
			// Normal dispatch must release the dependent's pins before its body.
			Release.Trigger();
			ASSERT_TRUE(BodyEntered.WaitFor(2));
			EXPECT_TRUE(Dependent.Wait());
			Blocker.Wait();
		}
	}

	TEST(FTaskCompositionTests, NestedDependenciesRetainResultsUntilTheirParentCloses)
	{
		FEngineThreadPoolTestGuard Guard;
		ASSERT_TRUE(InitializeTaskScheduler(1));
		Tasks::FTaskEvent Gate("NestedLifetimeGate"), Ready("ChildReady");
		std::weak_ptr<int> Weak;
		Tasks::TTask<void> Parent;
		{
			auto Value = std::shared_ptr<int>(new int(42), [&Parent](int* P) {
				EXPECT_TRUE(Parent.IsCompleted());
				EXPECT_TRUE(Parent.Wait(0));
				(void)GetTaskSchedulerDiagnostics(); delete P;
			});
			Weak = Value;
			auto Child = LaunchOutcome(Ready, std::move(Value));
			FThreadEvent Bound, ProbeRan;
			Parent = Tasks::LaunchTask("NestedLifetimeParent", [Child, &Gate, &Bound] {
				Tasks::AddNested(Child); Tasks::AddNested(Gate); Bound.Trigger();
			});
			ASSERT_TRUE(Bound.WaitFor(2));
			auto Probe = Tasks::LaunchTask("NestedLifetimeBodyRetired", [&] { ProbeRan.Trigger(); });
			ASSERT_TRUE(ProbeRan.WaitFor(2)); Probe.Wait();
			Ready.Trigger();
			ASSERT_TRUE(Child.Wait());
			FThreadEvent ChildRetired;
			auto RetirementProbe = Tasks::LaunchTask("NestedChildRetired", [&] { ChildRetired.Trigger(); });
			ASSERT_TRUE(ChildRetired.WaitFor(2)); RetirementProbe.Wait();
		}
		EXPECT_FALSE(Weak.expired());
		EXPECT_FALSE(Parent.IsCompleted());
		Gate.Trigger();
		EXPECT_TRUE(Parent.Wait());
		EXPECT_TRUE(Weak.expired());
	}

	TEST(FTaskCompositionTests, EmptyPrerequisitesDoNotDelayTasksEventsOrDependents)
	{
		ShutdownTaskScheduler();
		FEngineThreadPoolTestGuard Guard;
		ASSERT_TRUE(InitializeTaskScheduler(1));
		Tasks::FTask Empty;
		Tasks::TTask<int> EmptyTyped;
		Tasks::FTaskEvent Gate("NonemptyGate"), Join("EmptyPrerequisiteJoin");
		Join.AddPrerequisites(Tasks::Prerequisites(Empty, Gate, EmptyTyped));
		Join.Trigger();
		std::atomic<uint32> Runs = 0;
		auto Root = Tasks::LaunchTask("MixedEmptyPrerequisites", [&] { ++Runs; return 42; },
			Tasks::Prerequisites(EmptyTyped, Join, Empty));
		const auto Extra = Tasks::Prerequisites(Empty, EmptyTyped);
		auto Next = Tasks::LaunchTask(DURIN_SOURCE_LOCATION, [&, Root]() {
			auto& Value = Root.GetResult(); ++Runs; return Value + 1; }, Tasks::Prerequisites(Root, Empty, EmptyTyped));
		EXPECT_FALSE(Root.Wait(0));
		EXPECT_EQ(Runs.load(), 0u);
		Gate.Trigger();
		EXPECT_EQ(Next.GetResult(), 43);
		EXPECT_EQ(Runs.load(), 2u);
		Tasks::FTaskEvent EmptyJoin("OnlyEmptyPrerequisites");
		EmptyJoin.AddPrerequisites(Extra);
		EmptyJoin.Trigger();
		EXPECT_TRUE(EmptyJoin.IsCompleted());
		auto Independent = Tasks::LaunchTask("IndependentEmptyPrerequisites", [] { return 7; },
			Extra);
		EXPECT_EQ(Independent.GetResult(), 7);
	}

	TEST(FTaskCompositionTests, PublicGenericHandlesObserveTypedTasksAndEventsTogether)
	{
		ShutdownTaskScheduler();
		FEngineThreadPoolTestGuard Guard;
		ASSERT_TRUE(InitializeTaskScheduler(1));
		Tasks::FTaskEvent Gate("PublicHandleGate");
		auto Unique = Tasks::LaunchTask("PublicHandleUnique", [] { return 42; }, Gate);
		auto Shared = Tasks::LaunchTask("PublicHandleShared", [] { return 7; }, Gate);
		std::atomic<uint32> Runs = 0;
		auto Void = Tasks::LaunchTask("PublicHandleVoid", [&] { ++Runs; }, Gate);
		const std::array<Tasks::FTask, 4> Handles{Unique, Shared, Void, Gate};
		auto Copies = Handles;
		Tasks::FTask Signal = Gate;
		EXPECT_TRUE(Gate.IsValid());
		EXPECT_EQ(Signal.GetTaskId(), Copies.back().GetTaskId());
		EXPECT_FALSE(Signal.IsCompleted());
		auto Predecessor = Copies.front();
		auto Continuation = Tasks::LaunchTask(DURIN_SOURCE_LOCATION, [Predecessor](){ return 9; }, Predecessor);
		Gate.Trigger();
		EXPECT_TRUE(Tasks::Wait(Copies));
		EXPECT_EQ(Runs.load(), 1u);
		EXPECT_EQ(Shared.GetResult(), 7);
		EXPECT_EQ(std::move(Unique.GetResult()), 42);
		EXPECT_TRUE(Unique.IsValid());
		EXPECT_TRUE(Handles.front().Wait());
		EXPECT_EQ(std::move(Continuation.GetResult()), 9);
	}

	TEST(FTaskCompositionTests, ExplicitCancellationCaptureDoesNotAffectIndependentDependents)
	{
		ShutdownTaskScheduler();
		FEngineThreadPoolTestGuard Guard;
		ASSERT_TRUE(InitializeTaskScheduler(1));
		Tasks::FCancellationToken Cancellation;
		FThreadEvent Started, Release;
		bool ObservedCancellation = false;
		auto Root = Tasks::LaunchTask("TokenRoot", [&]() {
			const auto& Token = Cancellation;
			Started.Trigger();
			Release.Wait();
			ObservedCancellation = Token.IsCanceled();
		});
		const bool DidStart = Started.WaitFor(1.0);
		Cancellation.Cancel();
		Release.Trigger();
		ASSERT_TRUE(DidStart);
		ASSERT_TRUE(Root.Wait());
		EXPECT_TRUE(ObservedCancellation);
		Tasks::FCancellationToken IndependentCancellation;

		auto ValueInput = Tasks::LaunchTask("TokenValue", [] { return std::make_unique<int>(13); });
		auto Value = Tasks::LaunchTask(DURIN_SOURCE_LOCATION, [ValueInput, &IndependentCancellation]() {
			const auto& Token = IndependentCancellation;
				auto& Input = ValueInput.GetResult();
				EXPECT_FALSE(Token.IsCanceled());
				return *Input + 2;
			}, ValueInput);
		EXPECT_EQ(std::move(Value.GetResult()), 15);
		auto VoidInput = Tasks::LaunchTask("TokenVoid", [] {});
		auto Void = Tasks::LaunchTask(DURIN_SOURCE_LOCATION, [VoidInput, &IndependentCancellation]() {
			const auto& Token = IndependentCancellation; EXPECT_FALSE(Token.IsCanceled()); return 17; }, VoidInput);
		EXPECT_EQ(std::move(Void.GetResult()), 17);
		Tasks::TTask<int> Child;
		auto ParentInput = Tasks::LaunchTask("TokenNested", [] { return 19; });
		auto Parent = Tasks::LaunchTask(DURIN_SOURCE_LOCATION, [&, ParentInput]() {
			const auto& Token = IndependentCancellation;
				auto& Input = ParentInput.GetResult();
				EXPECT_FALSE(Token.IsCanceled());
				Child = Tasks::LaunchTask("TokenChild", [Input] { return Input + 2; });
				Tasks::AddNested(Child);
			}, ParentInput);
		ASSERT_TRUE(WaitOffGameThread(Parent));
		EXPECT_EQ(Child.GetResult(), 21);
	}

	TEST(FTaskCompositionTests, DirectLaunchAndAddNestedKeepParentPendingWithoutBlockingWorker)
	{
		ShutdownTaskScheduler();
		FEngineThreadPoolTestGuard Guard;
		ASSERT_TRUE(InitializeTaskScheduler({.NumWorkerThreads = 1, .NumBlockingIOThreads = 1}));
		FThreadEvent WorkerFreed, ReleaseChild;
		Tasks::FTask ChildObservation;
		auto Parent = Tasks::LaunchTask("DirectNestedParent", [&]() {
			auto Child = Tasks::LaunchTask(DURIN_SOURCE_LOCATION, [&] { ReleaseChild.Wait(); }, Tasks::ETaskThread::BlockingIO);
			ChildObservation = Child;
			Tasks::AddNested(Child);
			auto Marker = Tasks::LaunchTask("AfterParentBody", [&] { WorkerFreed.Trigger(); });
			return 42;
		});
		const bool WorkerWasFreed = WorkerFreed.WaitFor(1.0);
		EXPECT_TRUE(WorkerWasFreed);
		if (WorkerWasFreed)
		{
			EXPECT_FALSE(Parent.IsCompleted());
			EXPECT_FALSE(ChildObservation.IsCompleted());
		}
		ReleaseChild.Trigger();
		ASSERT_TRUE(Parent.Wait());
		EXPECT_EQ(std::move(Parent.GetResult()), 42);
	}

	TEST(FTaskCompositionTests, CommonHandleObservationTracksMovesAndResultOwnership)
	{
		ShutdownTaskScheduler();
		FEngineThreadPoolTestGuard Guard;
		ASSERT_TRUE(InitializeTaskScheduler(1));
		std::atomic<uint32> Destroyed = 0;
		struct FValue
		{
			explicit FValue(std::atomic<uint32>& InDestroyed) : Counter(InDestroyed) {}
			~FValue() { ++Counter; }
			std::atomic<uint32>& Counter;
		};
		auto Original = Tasks::LaunchTask("BaseObservation", [&] { return std::make_unique<FValue>(Destroyed); });
		const Durin::Tasks::FTask Observer = Original;
		auto AssignedSource = Original;
		auto ContainerSource = Original;
		auto TypedSource = Original;
		const Durin::Tasks::FTask RvalueObserver(std::move(Original));
		EXPECT_FALSE(Original.IsValid());
		EXPECT_EQ(RvalueObserver.GetTaskId(), Observer.GetTaskId());
		Tasks::FTask AssignedObserver;
		AssignedObserver = std::move(AssignedSource);
		std::vector<Tasks::FTask> Observations;
		Observations.emplace_back(std::move(ContainerSource));
		EXPECT_FALSE(AssignedSource.IsValid());
		EXPECT_FALSE(ContainerSource.IsValid());
		EXPECT_EQ(AssignedObserver.GetTaskId(), Observer.GetTaskId());
		EXPECT_EQ(Observations.front().GetTaskId(), Observer.GetTaskId());
		auto MovedObserver = std::move(AssignedObserver);
		EXPECT_FALSE(AssignedObserver.IsValid());
		AssignedObserver = std::move(MovedObserver);
		EXPECT_FALSE(MovedObserver.IsValid());
		EXPECT_EQ(AssignedObserver.GetTaskId(), Observer.GetTaskId());
		const Durin::Tasks::FTask& TemporaryObserver = Tasks::LaunchTask("TemporaryObservation", [] {});
		ASSERT_TRUE(TemporaryObserver.IsValid());
		EXPECT_TRUE(TemporaryObserver.Wait());
		auto Moved = std::move(TypedSource);
		EXPECT_FALSE(TypedSource.IsValid());
		const Tasks::FTask& Base = Moved;
		ASSERT_TRUE(Base.Wait());
		EXPECT_EQ(Base.GetTaskId(), Observer.GetTaskId());
		EXPECT_TRUE(Base.IsCompleted());
		EXPECT_EQ(Destroyed, 0u);
		Moved = Tasks::LaunchTask("OverwriteResult", [&] { return std::make_unique<FValue>(Destroyed); });
		EXPECT_EQ(Destroyed, 0u); // Generic observers still retain the first result.
		ASSERT_TRUE(Moved.Wait());
		auto Shared = Moved;
		EXPECT_TRUE(Moved.IsValid());
		{
			// A const reference extends the lifetime of the erased value conversion.
			const Tasks::FTask& SharedBase = Shared;
			EXPECT_TRUE(SharedBase.IsCompleted());
			Shared = {};
			EXPECT_EQ(Destroyed, 0u);
			Moved = {};
			ShutdownTaskScheduler(); // Retire the executor's final node reference.
			EXPECT_EQ(Destroyed, 0u); // The erased value still owns the result.
		}
		EXPECT_EQ(Destroyed, 1u);
		EXPECT_TRUE(Observer.IsCompleted());
	}

	TEST(FTaskCompositionTests, SharedResultLivesUntilLastGenericHandleReleased)
	{
		ShutdownTaskScheduler();
		FEngineThreadPoolTestGuard Guard;
		ASSERT_TRUE(InitializeTaskScheduler(1));
		std::atomic<uint32> Destroyed = 0;
		struct FValue { std::atomic<uint32>& Count; ~FValue() { ++Count; } };
		Tasks::FTask Generic, Copy;
		{
			auto Typed = Tasks::LaunchTask("SharedResult", [&] { return std::make_unique<FValue>(Destroyed); });
			auto TypedCopy = Typed;
			ASSERT_TRUE(Typed.Wait());
			EXPECT_EQ(&Typed.GetResult(), &TypedCopy.GetResult());
			Generic = Typed;
			Copy = Generic;
		}
		ShutdownTaskScheduler(); // Execution references retire; generic handles still own the result.
		EXPECT_EQ(Destroyed, 0u);
		EXPECT_TRUE(Generic.Wait());
		Generic = {};
		EXPECT_EQ(Destroyed, 0u);
		Copy = {};
		EXPECT_EQ(Destroyed, 1u);
	}

	TEST(FTaskCompositionTests, DependentSharesExplicitPayloadAcrossShutdown)
	{
		ShutdownTaskScheduler();
		FEngineThreadPoolTestGuard Guard;
		ASSERT_TRUE(InitializeTaskScheduler(1));
		std::atomic<uint32> Destroyed = 0;
		struct FValue { std::atomic<uint32>& Count; ~FValue() { ++Count; } };
		Tasks::FTask Generic;
		{
			auto Inner = Tasks::LaunchTask("SharedValue", [&] { return std::make_shared<FValue>(Destroyed); });
			auto View = Tasks::LaunchTask("ResultView", [Inner] { return Inner.GetResult(); }, Inner);
			ASSERT_TRUE(WaitOffGameThread(View));
			EXPECT_EQ(View.GetResult(), Inner.GetResult());
			Generic = View;
		}
		ShutdownTaskScheduler();
		EXPECT_EQ(Destroyed, 0u);
		Generic = {};
		EXPECT_EQ(Destroyed, 1u);
	}

	TEST(FTaskCompositionTests, DirectMixedPrerequisitesPreserveTypedResults)
	{
		ShutdownTaskScheduler();
		FEngineThreadPoolTestGuard Guard;
		ASSERT_TRUE(InitializeTaskScheduler(1));
		Tasks::FTaskEvent Gate("MixedPrerequisites");
		auto Unique = Tasks::LaunchTask(DURIN_SOURCE_LOCATION,
			[] { return std::make_unique<int>(17); }, Gate);
		auto Shared = Tasks::LaunchTask(DURIN_SOURCE_LOCATION,
			[] { return 23; }, Gate);
		const auto Inputs = Tasks::Prerequisites(Unique, Shared, Gate);
		auto Dependent = Tasks::LaunchTask("MixedDependent", [] { return 31; }, Inputs);
		EXPECT_FALSE(Dependent.IsCompleted());
		Gate.Trigger();
		ASSERT_TRUE(Dependent.Wait());
		EXPECT_EQ(Dependent.GetResult(), 31);
		EXPECT_EQ(*std::move(Unique.GetResult()), 17);
		EXPECT_EQ(Shared.GetResult(), 23);
	}

	TEST(FTaskCompositionTests, EventPrerequisitesReleaseOrdinaryDependents)
	{
		ShutdownTaskScheduler();
		FEngineThreadPoolTestGuard Guard;
		ASSERT_TRUE(InitializeTaskScheduler(1));
		Tasks::FTaskEvent Gate("EventContinuation");
		std::atomic<uint32> Runs = 0;
		auto Canceled = Tasks::LaunchTask("CanceledEventDependent", [&] { ++Runs; }, Gate);
		auto Continuation = Tasks::LaunchTask(DURIN_SOURCE_LOCATION, [Gate](){ return 41; }, Gate);

		EXPECT_FALSE(Gate.IsCompleted());
		Gate.Trigger();
		EXPECT_TRUE(Canceled.Wait());
		ASSERT_TRUE(Continuation.Wait());
		EXPECT_EQ(Continuation.GetResult(), 41);
		EXPECT_EQ(Runs, 1u);
	}

	TEST(FTaskCompositionTests, TimedWaitPreservesPendingResultsAndSharesCollectionDeadline)
	{
		EnsureGameThreadForTaskTest(); ShutdownTaskScheduler();
		FEngineThreadPoolTestGuard Guard; ASSERT_TRUE(InitializeTaskScheduler(1));
		Tasks::FTaskEvent Gate("TimedWaitGate");
		auto Pending = Tasks::LaunchTask("TimedWaitValue", [] { return 42; }, Gate);
		EXPECT_FALSE(Pending.Wait(0));
		EXPECT_FALSE(Pending.Wait(0.002));
		EXPECT_FALSE(Pending.IsCompleted());
		EXPECT_FALSE(Pending.IsCompleted());
		Gate.Trigger();
		ASSERT_TRUE(Pending.Wait(1));
		EXPECT_EQ(std::move(Pending.GetResult()), 42);
		EXPECT_TRUE(Tasks::Wait(std::array<Tasks::TTask<void>, 0>{}, 0));
		EXPECT_TRUE(Tasks::TTask<void>{}.Wait(0));

		std::atomic<uint32> LateRuns = 0;
		FThreadEvent ParentBodyFinished;
		auto Parent = Tasks::LaunchTask("TimedCollectionParent", [&] {
			FThreadEvent NeverSignaled;
			std::vector<Tasks::TTask<void>> Inputs;
			Inputs.push_back(Tasks::LaunchTask("BudgetConsumingBody", [&] { NeverSignaled.WaitFor(0.06); }));
			Inputs.push_back(Tasks::LaunchTask("AfterCollectionDeadline", [&] { ++LateRuns; }, Inputs.front()));
			EXPECT_FALSE(Tasks::Wait(Inputs, 0.02));
			EXPECT_EQ(LateRuns.load(), 0u);
			// Even a failed timing assertion must retire captures before returning.
			Inputs[0].Wait();
			Tasks::AddNested(Inputs[1]);
			ParentBodyFinished.Trigger();
		});
		// Keep the caller from retracting the parent or racing its child on the
		// single worker: this case specifically tests inline timeout overrun.
		EXPECT_TRUE(ParentBodyFinished.WaitFor(5));
		EXPECT_TRUE(Parent.Wait());
		EXPECT_EQ(LateRuns.load(), 1u);
	}

	TEST(FTaskCompositionTests, WaitHelpsOnlyTargetDependenciesAndNestedWork)
	{
		EnsureGameThreadForTaskTest(); ShutdownTaskScheduler();
		FEngineThreadPoolTestGuard Guard; ASSERT_TRUE(InitializeTaskScheduler(1));
		std::atomic<uint32> UnrelatedRuns = 0;
		FThreadEvent ParentStarted;
		auto Parent = Tasks::LaunchTask("DirectedWaitParent", [&] {
			ParentStarted.Trigger();
			auto Unrelated = Tasks::LaunchTask("UnrelatedHighPriority", [&] { ++UnrelatedRuns; },
				ETaskPriority::High);
			std::vector<Tasks::TTask<int>> Inputs;
			Inputs.push_back(Tasks::LaunchTask("DirectedPrerequisite", [] { return 3; }));
			auto Target = Tasks::LaunchTask("DirectedTarget", [] { return 7; }, Inputs);
			ASSERT_TRUE(Target.Wait(1));
			EXPECT_EQ(UnrelatedRuns.load(), 0u);
			EXPECT_EQ(std::move(Inputs.front().GetResult()), 3);
			EXPECT_EQ(std::move(Target.GetResult()), 7);
			auto Nested = Tasks::LaunchTask("DirectedNestedParent", [] {
				auto Child = Tasks::LaunchTask("DirectedNestedChild", [] {});
				Tasks::AddNested(Child);
			});
			ASSERT_TRUE(Nested.Wait(1));
			auto Immediate = Tasks::LaunchTask("ZeroTimeoutRetraction", [] { return 5; });
			EXPECT_FALSE(Immediate.Wait(0));
			EXPECT_TRUE(Immediate.TryRetractAndExecute());
			EXPECT_EQ(std::move(Immediate.GetResult()), 5);
			Tasks::AddNested(Unrelated);
		});
		ASSERT_TRUE(ParentStarted.WaitFor(2));
		EXPECT_TRUE(Parent.Wait());
		EXPECT_EQ(UnrelatedRuns.load(), 1u);
	}

	TEST(FTaskCompositionTests, RetractionHandlesSharedDagsAndNewNestedWork)
	{
		EnsureGameThreadForTaskTest(); ShutdownTaskScheduler();
		FEngineThreadPoolTestGuard Guard; ASSERT_TRUE(InitializeTaskScheduler(1));
		std::atomic<uint32> Runs = 0, UnrelatedRuns = 0;
		FThreadEvent ParentStarted;
		auto Parent = Tasks::LaunchTask("RetractionGraphParent", [&] {
			ParentStarted.Trigger();
			auto Unrelated = Tasks::LaunchTask("UnrelatedDuringRetraction", [&] { ++UnrelatedRuns; }, ETaskPriority::High);
			std::vector<Tasks::FTask> Chain;
			Chain.push_back(Tasks::LaunchTask("DeepRoot", [&] { ++Runs; }));
			for (uint32 Index = 1; Index < 32; ++Index)
			{
				std::array<Tasks::FTask, 1> Previous{Chain.back()};
				Chain.push_back(Tasks::LaunchTask("DeepStep", [&] { ++Runs; }, Previous));
			}
			std::vector<Tasks::FTask> Branches;
			for (uint32 Index = 0; Index < 64; ++Index)
			{
				std::array<Tasks::FTask, 1> SharedLeaf{Chain.back()};
				Branches.push_back(Tasks::LaunchTask("SharedDagBranch", [&] { ++Runs; }, SharedLeaf));
			}
			auto Target = Tasks::LaunchTask("DagNestedTarget", [&] {
				auto Child = Tasks::LaunchTask("NewNestedChild", [&] {
					auto Grandchild = Tasks::LaunchTask("NewNestedGrandchild", [&] { ++Runs; });
					Tasks::AddNested(Grandchild);
				});
				Tasks::AddNested(Child);
			}, Branches);
			EXPECT_TRUE(Target.Wait(3));
			EXPECT_EQ(Runs.load(), 97u);
			EXPECT_EQ(UnrelatedRuns.load(), 0u);
			Tasks::AddNested(Unrelated);
		});
		ASSERT_TRUE(ParentStarted.WaitFor(2));
		EXPECT_TRUE(Parent.Wait(5));
		EXPECT_EQ(UnrelatedRuns.load(), 1u);
	}

	TEST(FTaskCompositionTests, RetractionStopsAtDepthLimitAndLeavesDeepChainForWorker)
	{
		FEngineThreadPoolTestGuard Guard;
		ASSERT_TRUE(InitializeTaskScheduler(1));
		FThreadEvent Occupied, Release;
		auto Blocker = Tasks::LaunchTask("Hold worker", [&] { Occupied.Trigger(); Release.Wait(); });
		EXPECT_TRUE(Occupied.WaitFor(2));
		auto Tail = Tasks::LaunchTask("Deep root", [] {});
		for (int Index = 1; Index < 512; ++Index)
			Tail = Tasks::LaunchTask("Deep step", [] {}, Tail);
		EXPECT_FALSE(Tail.TryRetractAndExecute());
		EXPECT_FALSE(Tail.Wait(0.01));
		Release.Trigger();
		EXPECT_TRUE(Tail.Wait(5));
		EXPECT_TRUE(Blocker.Wait(2));
	}

	TEST(FTaskCompositionTests, ExplicitRetractionDiagnosesAnExecutingPrerequisite)
	{
		ShutdownTaskScheduler();
		FEngineThreadPoolTestGuard Guard;
		ASSERT_TRUE(InitializeTaskScheduler(1));
		EXPECT_DEATH({
			Tasks::FTaskEvent Start("Bind parent");
			Tasks::FTask Parent;
			Parent = Tasks::LaunchTask("Executing parent", [&] {
				auto Child = Tasks::LaunchTask("Needs parent", [] {}, Parent);
				Child.TryRetractAndExecute();
			}, Start);
			Start.Trigger();
			Parent.Wait();
		}, "Task wait would create a dependency cycle");
	}

	TEST(FTaskCompositionTests, ConcurrentRetractionWaitersExecuteSharedDependenciesOnce)
	{
		EnsureGameThreadForTaskTest(); ShutdownTaskScheduler();
		FEngineThreadPoolTestGuard Guard; ASSERT_TRUE(InitializeTaskScheduler(2));
		FThreadEvent FirstStarted, SecondStarted, Release;
		Tasks::FTask Target;
		std::atomic<uint32> Runs = 0;
		auto First = Tasks::LaunchTask("FirstRetractionWaiter", [&] {
			FirstStarted.Trigger(); Release.WaitFor(2);
			EXPECT_TRUE(Target.Wait(2));
		});
		auto Second = Tasks::LaunchTask("SecondRetractionWaiter", [&] {
			SecondStarted.Trigger(); Release.WaitFor(2);
			EXPECT_TRUE(Target.Wait(2));
		});
		EXPECT_TRUE(FirstStarted.WaitFor(1)); EXPECT_TRUE(SecondStarted.WaitFor(1));
		std::vector<Tasks::FTask> Inputs;
		for (uint32 Index = 0; Index < 64; ++Index)
			Inputs.push_back(Tasks::LaunchTask("SharedRetractionInput", [&] { ++Runs; }));
		auto Joined = Tasks::LaunchTask("SharedRetractionTarget", [&] { ++Runs; }, Inputs);
		Target = Joined;
		Release.Trigger();
		EXPECT_TRUE(First.Wait(3));
		EXPECT_TRUE(Second.Wait(3));
		EXPECT_TRUE(Joined.Wait(1));
		EXPECT_EQ(Runs.load(), 65u);
	}

	TEST(FTaskCompositionTests, ExternalRetractionExecutesOnlyTargetGraphWithoutWaiting)
	{
		FEngineThreadPoolTestGuard Guard;
		ASSERT_TRUE(InitializeTaskScheduler(1));
		FThreadEvent Started, Release;
		struct FRelease { FThreadEvent& Event; ~FRelease() { Event.Trigger(); } } Resume{Release};
		auto Blocker = Tasks::LaunchTask("RetractionBlocker", [&] { Started.Trigger(); Release.Wait(); });
		ASSERT_TRUE(Started.WaitFor(1));
		std::atomic<uint32> UnrelatedRuns = 0;
		auto Unrelated = Tasks::LaunchTask("RetractionUnrelated", [&] { ++UnrelatedRuns; }, ETaskPriority::High);
		auto Input = Tasks::LaunchTask("RetractionInput", [] { return 41; });
		const auto CallerId = FPlatformLTS::GetCurrentThreadId();
		auto Target = Tasks::LaunchTask(DURIN_SOURCE_LOCATION, [CallerId, Input]() {
			auto& Value = Input.GetResult();
			EXPECT_EQ(CallerId, FPlatformLTS::GetCurrentThreadId());
			return Value + 1;
		}, Input);
		EXPECT_FALSE(Target.Wait(0));
		EXPECT_FALSE(Target.Wait(-1));
		EXPECT_FALSE(Target.Wait(std::numeric_limits<double>::quiet_NaN()));
		const std::array<Tasks::FTask, 2> PollTargets{Input, Target};
		EXPECT_FALSE(Tasks::Wait(PollTargets, 0));
		EXPECT_FALSE(Input.IsCompleted());
		EXPECT_FALSE(Blocker.TryRetractAndExecute());
		EXPECT_TRUE(Target.TryRetractAndExecute());
		EXPECT_EQ(Target.GetResult(), 42);
		EXPECT_EQ(UnrelatedRuns, 0u);
		Release.Trigger();
		EXPECT_TRUE(Unrelated.Wait());
		EXPECT_TRUE(Blocker.Wait());
	}

	TEST(FTaskCompositionTests, OrdinaryThreadWaitRetractsItsGraphAndRestoresTaskContext)
	{
		FEngineThreadPoolTestGuard Guard;
		ASSERT_TRUE(InitializeTaskScheduler(1));
		FThreadEvent Started, Release;
		struct FRelease { FThreadEvent& Event; ~FRelease() { Event.Trigger(); } } Resume{Release};
		auto Blocker = Tasks::LaunchTask("OrdinaryWaitBlocker", [&] { Started.Trigger(); Release.Wait(); });
		ASSERT_TRUE(Started.WaitFor(2));
		std::atomic<uint32> UnrelatedRuns = 0, NestedRuns = 0;
		auto Unrelated = Tasks::LaunchTask("OrdinaryWaitUnrelated", [&] { ++UnrelatedRuns; }, ETaskPriority::High);
		auto Input = Tasks::LaunchTask("OrdinaryWaitInput", [] { return 41; });
		uint32 CallerId = 0;
		auto Target = Tasks::LaunchTask(DURIN_SOURCE_LOCATION, [&, Input]() {
			auto& Value = Input.GetResult();
			EXPECT_EQ(CallerId, FPlatformLTS::GetCurrentThreadId());
			auto Child = Tasks::LaunchTask("OrdinaryWaitNested", [&] {
				EXPECT_EQ(CallerId, FPlatformLTS::GetCurrentThreadId()); ++NestedRuns;
			});
			Tasks::AddNested(Child);
			return Value + 1;
		}, Input);
		Tasks::FTaskEvent Join("OrdinaryWaitEvent");
		Join.AddPrerequisites(Target); Join.Trigger();
		bool Result;
		std::thread Caller([&] {
			CallerId = FPlatformLTS::GetCurrentThreadId();
			Result = Join.Wait(2);
			EXPECT_EQ(Private::FTaskRuntimeAccess::GetCurrentTaskId(), 0u);
		});
		Caller.join();
		const auto UnrelatedBeforeRelease = UnrelatedRuns.load();
		Release.Trigger();
		EXPECT_TRUE(Result);
		EXPECT_EQ(Target.GetResult(), 42);
		EXPECT_EQ(NestedRuns.load(), 1u);
		EXPECT_EQ(UnrelatedBeforeRelease, 0u);
		Blocker.Wait(); Unrelated.Wait();
	}

	TEST(FTaskCompositionTests, OrdinaryWaitRetractsCpuPrerequisitesWithoutBlockingIoAuthority)
	{
		FEngineThreadPoolTestGuard Guard;
		ASSERT_TRUE(InitializeTaskScheduler({.NumWorkerThreads = 1, .NumBlockingIOThreads = 1}));
		FThreadEvent CpuStarted, IoStarted, Release;
		struct FRelease { FThreadEvent& Event; ~FRelease() { Event.Trigger(); } } Resume{Release};
		auto CpuBlocker = Tasks::LaunchTask("ExternalCpuBlocker", [&] { CpuStarted.Trigger(); Release.Wait(); });
		auto IoBlocker = Tasks::LaunchTask(DURIN_SOURCE_LOCATION, [&] { IoStarted.Trigger(); Release.Wait(); }, Tasks::ETaskThread::BlockingIO);
		ASSERT_TRUE(CpuStarted.WaitFor(2)); ASSERT_TRUE(IoStarted.WaitFor(2));
		std::atomic<uint32> CpuRuns = 0, IoRuns = 0;
		auto Cpu = Tasks::LaunchTask("ExternalCpuPrerequisite", [&] { ++CpuRuns; });
		const auto Dependencies = Tasks::Prerequisites(Cpu);
		auto Io = Tasks::LaunchTask(DURIN_SOURCE_LOCATION, [&] { ++IoRuns; }, Dependencies, Tasks::ETaskThread::BlockingIO);
		bool Result;
		std::thread Caller([&] { Result = Io.Wait(0.02); });
		Caller.join();
		const auto CpuBeforeRelease = CpuRuns.load(), IoBeforeRelease = IoRuns.load();
		Release.Trigger();
		EXPECT_FALSE(Result);
		EXPECT_EQ(CpuBeforeRelease, 1u); EXPECT_EQ(IoBeforeRelease, 0u);
		EXPECT_TRUE(Io.Wait());
		CpuBlocker.Wait(); IoBlocker.Wait();
	}

	TEST(FTaskCompositionTests, ZeroTimeoutOnlyPollsAndExplicitRetractionExecutesNestedWork)
	{
		EnsureGameThreadForTaskTest(); ShutdownTaskScheduler();
		FEngineThreadPoolTestGuard Guard; ASSERT_TRUE(InitializeTaskScheduler(1));
		FThreadEvent ParentStarted;
		auto Parent = Tasks::LaunchTask("ZeroNestedWaiter", [&] {
			ParentStarted.Trigger();
			uint32 ChildRuns = 0;
			bool BodyRan = false;
			auto Target = Tasks::LaunchTask("ZeroNestedTarget", [&] {
				BodyRan = true;
				auto Child = Tasks::LaunchTask("ZeroNestedChild", [&] { ++ChildRuns; });
				Tasks::AddNested(Child);
			});
			EXPECT_FALSE(Target.Wait(0));
			EXPECT_FALSE(BodyRan);
			EXPECT_EQ(ChildRuns, 0u);
			EXPECT_TRUE(Target.TryRetractAndExecute());
			EXPECT_TRUE(BodyRan);
			EXPECT_EQ(ChildRuns, 1u);
		});
		ASSERT_TRUE(ParentStarted.WaitFor(2));
		EXPECT_TRUE(Parent.Wait(3));
	}

	TEST(FTaskCompositionTests, NotifiedWaitResumesForLateEventPrerequisite)
	{
		EnsureGameThreadForTaskTest(); ShutdownTaskScheduler();
		FEngineThreadPoolTestGuard Guard; ASSERT_TRUE(InitializeTaskScheduler(1));
		for (uint32 Iteration = 0; Iteration < 32; ++Iteration)
		{
			Tasks::FTaskEvent Result("LatePrerequisiteTarget");
			FThreadEvent Ready;
			auto Waiter = Tasks::LaunchTask("LatePrerequisiteWaiter", [&] {
				EXPECT_FALSE(Result.Wait(0.001));
				Ready.Trigger();
				EXPECT_TRUE(Result.Wait(2));
			});
			EXPECT_TRUE(Ready.WaitFor(1));
			auto Child = Tasks::LaunchTask("LatePrerequisiteChild", [] { return 17; });
			Result.AddPrerequisites(Child);
			Result.Trigger();
			EXPECT_TRUE(Waiter.Wait(3));
			EXPECT_EQ(Child.GetResult(), 17);
		}
	}

	TEST(FTaskWaitTests, NamedAndOrdinaryWaitersShareTargetProgressAcrossTimeout)
	{
		FEngineThreadPoolTestGuard Guard;
		ASSERT_TRUE(InitializeTaskScheduler(1));
		ASSERT_TRUE(InitializeGameThreadDeferredExecutor());
		Tasks::FTaskEvent Target("Shared wait target");
		FThreadEvent OrdinaryStarted, QueuePumped;
		std::thread Ordinary([&] {
			OrdinaryStarted.Trigger();
			EXPECT_TRUE(Target.Wait(5));
		});
		EXPECT_TRUE(OrdinaryStarted.WaitFor(2));
		auto Arrival = Tasks::LaunchTask("Queue-only arrival", [&] { QueuePumped.Trigger(); }, Tasks::ETaskThread::GameThread);
		EXPECT_FALSE(Private::FTaskRuntimeAccess::WaitWithNamedThreadSupport(Target, 0.02, Tasks::ETaskThread::GameThread));
		EXPECT_TRUE(QueuePumped.IsTriggered());
		EXPECT_FALSE(Target.IsCompleted());
		auto Publish = Tasks::LaunchTask("Release both waiters", [&] { Target.Trigger(); }, Tasks::ETaskThread::GameThread);
		EXPECT_TRUE(Private::FTaskRuntimeAccess::WaitWithNamedThreadSupport(Target, 2, Tasks::ETaskThread::GameThread));
		Ordinary.join();
		EXPECT_TRUE(Arrival.Wait());
		EXPECT_TRUE(Publish.Wait());
	}

	TEST(FTaskWaitTests, RenderLocalWaitOnGameThreadLeavesGameQueueForItsOwner)
	{
		ShutdownTaskScheduler();
		FEngineThreadPoolTestGuard Guard;
		ASSERT_TRUE(InitializeTaskScheduler(1));
		ASSERT_TRUE(InitializeGameThreadDeferredExecutor());
		Tasks::FTaskEvent Gate("Released by GameThread queue");
		auto Release = Tasks::LaunchTask("Release unrelated wait", [&] { Gate.Trigger(); }, Tasks::ETaskThread::GameThread);
		EXPECT_FALSE(Private::FTaskRuntimeAccess::WaitWithNamedThreadSupport(Gate, 0.01, Tasks::ETaskThread::RenderThread_Local));
		EXPECT_FALSE(Release.IsCompleted());
		EXPECT_TRUE(Private::FTaskRuntimeAccess::WaitWithNamedThreadSupport(Gate, 2, Tasks::ETaskThread::GameThread));
		EXPECT_TRUE(Release.IsCompleted());
	}

	TEST(FTaskWaitTests, BlockingWaitDiagnosesDependencyCycleAndHostPhaseRestriction)
	{
		ShutdownTaskScheduler();
		FEngineThreadPoolTestGuard Guard;
		ASSERT_TRUE(InitializeTaskScheduler(1));
		ASSERT_TRUE(InitializeGameThreadDeferredExecutor());
		EXPECT_DEATH({
			Tasks::FTaskEvent Ready("Bind parent before running");
			Tasks::FTask Parent;
			Parent = Tasks::LaunchTask("Parent", [&] {
				auto Child = Tasks::LaunchTask("Dependent child", [] {}, Parent);
				Child.Wait();
			}, Ready);
			Ready.Trigger();
			Parent.Wait();
		}, "Task wait would create a dependency cycle");
		EXPECT_DEATH({
			auto Deferred = Tasks::LaunchTask("Requires host pump", [] {}, Tasks::ETaskThread::GameThreadDeferred);
			Deferred.Wait();
		}, "Task wait is unsupported on this thread");
	}

	TEST(FTaskCompositionTests, LateBindingOnConsumedBranchNeedsExecutorProgress)
	{
		FThreadEvent Started, Release;
		FEngineThreadPoolTestGuard Guard;
		ShutdownTaskScheduler();
		ASSERT_TRUE(InitializeTaskScheduler(1));
		ASSERT_TRUE(InitializeGameThreadDeferredExecutor());
		auto Blocker = Tasks::LaunchTask("Occupy only worker", [&] { Started.Trigger(); Release.Wait(); });
		struct FRelease { FThreadEvent& Event; ~FRelease() { Event.Trigger(); } } Resume{Release};
		ASSERT_TRUE(Started.WaitFor(2));
		Tasks::FTaskEvent Shared("Shared event");
		auto Left = Tasks::LaunchTask("Left branch", [] {}, Shared);
		auto Right = Tasks::LaunchTask("Right branch", [] {}, Shared);
		auto Root = Tasks::LaunchTask("Join branches", [] {}, Tasks::Prerequisites(Left, Right));
		// The wait pumps this unrelated callback only after inspecting both branches.
		auto Bind = Tasks::LaunchTask("Bind shared event", [Shared]() mutable {
			auto Child = Tasks::LaunchTask("Late worker prerequisite", [] {});
			Shared.AddPrerequisites(Child);
			Shared.Trigger();
		}, Tasks::ETaskThread::GameThread);
		const auto Result = Private::FTaskRuntimeAccess::WaitWithNamedThreadSupport(Root, 0.05, Tasks::ETaskThread::GameThread);
		EXPECT_FALSE(Result);
		EXPECT_TRUE(Bind.IsCompleted());
		Release.Trigger();
		EXPECT_TRUE(Root.Wait(2));
		EXPECT_TRUE(Bind.Wait(2));
		EXPECT_TRUE(Blocker.Wait(2));
	}

	TEST(FTaskCompositionTests, WaitDoesNotRetractNestedWorkFromAnotherExecutorsBody)
	{
		EnsureGameThreadForTaskTest(); ShutdownTaskScheduler();
		FEngineThreadPoolTestGuard Guard;
		ASSERT_TRUE(InitializeTaskScheduler({.NumWorkerThreads = 1, .NumBlockingIOThreads = 1}));
		FThreadEvent Waiting, AllowNested, NestedRan;
		std::atomic<uint32> ChildRuns = 0;
		auto Parent = Tasks::LaunchTask("CrossExecutorWaiter", [&] {
			auto Io = Tasks::LaunchTask(DURIN_SOURCE_LOCATION, [&] {
				AllowNested.WaitFor(2);
				auto Child = Tasks::LaunchTask("LateCpuNestedChild", [&] { ++ChildRuns; NestedRan.Trigger(); });
				Tasks::AddNested(Child);
			}, Tasks::ETaskThread::BlockingIO);
			EXPECT_FALSE(Io.Wait(0.003));
			Waiting.Trigger();
			EXPECT_FALSE(Io.Wait(0.05));
		});
		EXPECT_TRUE(Waiting.WaitFor(1));
		AllowNested.Trigger();
		EXPECT_TRUE(Parent.Wait(3));
		EXPECT_TRUE(NestedRan.WaitFor(2));
		EXPECT_EQ(ChildRuns.load(), 1u);
	}

	TEST(FTaskCompositionTests, TimedWaitIncludesTerminalPublicationAndKeepsOwnerThreadPolicy)
	{
		EnsureGameThreadForTaskTest(); ShutdownTaskScheduler();
		FEngineThreadPoolTestGuard Guard; ASSERT_TRUE(InitializeTaskScheduler(1));
		Tasks::FTaskEvent Ready("TerminalHookReady");
		auto Result = LaunchOutcome(Ready, 23);
		FThreadEvent HookEntered, ReleaseHook;
		Private::SetTaskTerminalPublicationTestHook([&](uint64 TaskId) {
			if (TaskId != Result.GetTaskId()) return;
			HookEntered.Trigger();
			ReleaseHook.Wait();
		});
		Ready.Trigger();
		EXPECT_TRUE(HookEntered.WaitFor(1));
		bool TimedResult;
		std::thread Waiter([&] { TimedResult = Result.Wait(0.002); });
		Waiter.join();
		EXPECT_FALSE(TimedResult);
		EXPECT_FALSE(Result.IsCompleted());
		ReleaseHook.Trigger();
		Private::SetTaskTerminalPublicationTestHook({});
		ASSERT_TRUE(WaitOffGameThread(Result));
		EXPECT_TRUE(Result.Wait(0));
		EXPECT_EQ(std::move(Result.GetResult()), 23);
		Tasks::FTaskEvent Unknown("UnknownTimedWait");
		EXPECT_FALSE(Unknown.Wait(0));
		EXPECT_FALSE(Unknown.TryRetractAndExecute());
		Unknown.Trigger();
		EXPECT_TRUE(Unknown.Wait(0));
	}

	TEST(FTaskCompositionTests, DirectedHelpingRacesWorkersWithoutDuplicateExecution)
	{
		EnsureGameThreadForTaskTest(); ShutdownTaskScheduler();
		FEngineThreadPoolTestGuard Guard; ASSERT_TRUE(InitializeTaskScheduler(2));
		std::array<std::atomic<uint32>, 128> Runs{};
		auto Parent = Tasks::LaunchTask("RetractionRaceParent", [&] {
			std::vector<Tasks::TTask<void>> Children;
			for (size_t Index = 0; Index < Runs.size(); ++Index)
				Children.push_back(Tasks::LaunchTask("RetractionRaceChild", [&, Index] { ++Runs[Index]; }));
			EXPECT_TRUE(Tasks::Wait(Children, 2));
		});
		ASSERT_TRUE(Parent.Wait());
		for (const auto& Count : Runs) EXPECT_EQ(Count.load(), 1u);
		ShutdownTaskScheduler();
	}

	TEST(FTaskCompositionTests, DependencyCollectionsPreserveResultsAndBindBeforeContainersExpire)
	{
		EnsureGameThreadForTaskTest(); ShutdownTaskScheduler();
		FEngineThreadPoolTestGuard Guard; ASSERT_TRUE(InitializeTaskScheduler(1));
		Tasks::FTaskEvent Gate("CollectionGate"), Extra("ExtraGate"), Join("CollectionJoin");
		std::vector<Tasks::TTask<int>> Unique;
		Unique.push_back(Tasks::LaunchTask("CollectionValue", [] { return 42; },
			std::vector<Tasks::FTaskEvent>{Gate, Extra}));
		Join.AddPrerequisites(std::span(Unique));
		Join.Trigger();
		auto Dependent = Tasks::LaunchTask(DURIN_SOURCE_LOCATION, [] { return 7; }, std::move(Unique));
		Gate.Trigger();
		EXPECT_FALSE(Unique.front().IsCompleted());
		EXPECT_FALSE(Join.IsCompleted());
		Extra.Trigger();
		ASSERT_TRUE(Tasks::Wait(std::as_const(Unique)));
		ASSERT_TRUE(Join.Wait());
		EXPECT_EQ(std::move(Dependent.GetResult()), 7);
		EXPECT_EQ(std::move(Unique.front().GetResult()), 42);

		const std::array Shared{Tasks::LaunchTask("SharedCollectionValue", [] { return 13; })};
		Tasks::FTaskEvent SharedJoin("SharedCollectionJoin");
		SharedJoin.AddPrerequisites(Shared);
		SharedJoin.Trigger();
		auto AfterShared = Tasks::LaunchTask("SharedCollectionDependent", [] {}, std::span(Shared));
		ASSERT_TRUE(Tasks::Wait(Shared));
		EXPECT_EQ(Shared.front().GetResult(), 13);
		EXPECT_TRUE(AfterShared.Wait());
		EXPECT_TRUE(SharedJoin.Wait());
	}

	TEST(FTaskCompositionTests, CollectionWaitAcceptsEventsTypedTasksAndEmptyInputs)
	{
		EnsureGameThreadForTaskTest(); ShutdownTaskScheduler();
		FEngineThreadPoolTestGuard Guard; ASSERT_TRUE(InitializeTaskScheduler(1));
		std::array Events{Tasks::FTaskEvent("SucceededCollectionEvent"),
			Tasks::FTaskEvent("CanceledCollectionEvent")};

		for (auto& Event : Events) Event.Trigger();
		EXPECT_TRUE(Tasks::Wait(std::span(Events)));
		std::vector<Tasks::TTask<void>> Inputs;
		Inputs.push_back(Tasks::LaunchTask("CollectionValue", [] {}));
		Inputs.emplace_back();
		EXPECT_TRUE(Tasks::Wait(std::span(Inputs)));
		Inputs.clear();
		EXPECT_TRUE(Tasks::Wait(Inputs));
		const std::array<Tasks::FTaskEvent, 0> Empty;
		Tasks::FTaskEvent EmptyJoin("EmptyCollectionJoin");
		EmptyJoin.AddPrerequisites(Inputs);
		EmptyJoin.AddPrerequisites(Empty);
		EmptyJoin.AddPrerequisites(std::span(Empty));
		EmptyJoin.Trigger();
		EXPECT_TRUE(EmptyJoin.Wait());
		auto EmptyLaunch = Tasks::LaunchTask("EmptyCollectionLaunch", [] {}, Empty);
		EXPECT_TRUE(EmptyLaunch.Wait());
		EXPECT_TRUE(Tasks::Wait(std::span(Empty)));
	}

	TEST(FTaskCompositionTests, NestedCompletionReleasesWorkerAndDefersResultPublication)
	{
		EnsureGameThreadForTaskTest(); ShutdownTaskScheduler();
		FEngineThreadPoolTestGuard Guard; ASSERT_TRUE(InitializeTaskScheduler(1));
		Tasks::FTaskEvent Gate("NestedGate");
		auto Parent = Tasks::LaunchTask("NestedParent", [&] {
			auto Child = Tasks::LaunchTask("NestedChild", [] { return 21; }, Gate);
			Tasks::AddNested(Child);
			Tasks::AddNested(Gate);
			return 42;
		});
		// On one worker this can finish only after the parent body has returned.
		FThreadEvent ProbeRan;
		auto Probe = Tasks::LaunchTask("FreeWorkerProbe", [&] { ProbeRan.Trigger(); });
		ASSERT_TRUE(ProbeRan.WaitFor(2));
		EXPECT_TRUE(Probe.Wait());
		EXPECT_FALSE(Parent.IsCompleted());
		EXPECT_EQ(GetTaskSchedulerDiagnostics().ExecutorStorage[0].CurrentRunningBodies, 0u);
		FThreadEvent ReaderStarted, ReaderFinished;
		std::thread Reader([&] {
			ReaderStarted.Trigger();
			EXPECT_EQ(Parent.GetResult(), 42);
			ReaderFinished.Trigger();
		});
		EXPECT_TRUE(ReaderStarted.WaitFor(2));
		EXPECT_FALSE(ReaderFinished.WaitFor(0.02));
		Gate.Trigger();
		Reader.join();
	}

	TEST(FTaskCompositionTests, TaskEventJoinsCompletionWithoutPropagatingFailure)
	{
		EnsureGameThreadForTaskTest(); ShutdownTaskScheduler();
		FEngineThreadPoolTestGuard Guard; ASSERT_TRUE(InitializeTaskScheduler(1));
		Tasks::FTaskEvent First("FirstSignal"), Second("SecondSignal"), Join("JoinedSignal");
		auto Failed = Tasks::LaunchTask("Prerequisite", [] { return false; });
		EXPECT_TRUE(Failed.Wait());
		Join.AddPrerequisites(Failed);
		const std::array Inputs{First, Second};
		Join.AddPrerequisites(Inputs);
		Join.AddPrerequisites(std::span(Inputs));
		Join.Trigger();
		EXPECT_FALSE(Join.IsCompleted());
		First.Trigger();
		EXPECT_FALSE(Join.IsCompleted());

		EXPECT_FALSE(Second.IsCompleted());
		Second.Trigger();
		EXPECT_TRUE(Second.Wait());
		EXPECT_TRUE(Join.Wait());
	}

	TEST(FTaskCompositionTests, NestedParentFailureStillDrainsChildren)
	{
		EnsureGameThreadForTaskTest(); ShutdownTaskScheduler();
		FEngineThreadPoolTestGuard Guard; ASSERT_TRUE(InitializeTaskScheduler(1));
		Tasks::FTaskEvent Signal("FailureSignal");
		auto Parent = Tasks::LaunchTask("FailedNestedParent", [&] {
			Tasks::AddNested(Signal);
			return false;
		});
		FThreadEvent ProbeRan;
		auto Probe = Tasks::LaunchTask("FailureBodyReturned", [&] { ProbeRan.Trigger(); });
		ASSERT_TRUE(ProbeRan.WaitFor(2));
		EXPECT_TRUE(Probe.Wait());
		EXPECT_FALSE(Parent.IsCompleted());

		Signal.Trigger();
		EXPECT_TRUE(Parent.Wait());
	}

	TEST(FTaskCompositionTests, GameThreadWaitClaimsOnlyItsReadyDependencies)
	{
		EnsureGameThreadForTaskTest(); ShutdownTaskScheduler();
		FEngineThreadPoolTestGuard Guard;
		ASSERT_TRUE(InitializeTaskScheduler(1));
		ASSERT_TRUE(InitializeGameThreadDeferredExecutor());
		int Executions = 0;
		auto Deferred = Tasks::LaunchTask("Host callback", [&] { ++Executions; }, Tasks::ETaskThread::GameThreadDeferred);
		auto Unrelated = Tasks::LaunchTask("Unrelated callback", [&] { ++Executions; }, Tasks::ETaskThread::GameThread);
		auto First = Tasks::LaunchTask("Game prerequisite", [&] {
			EXPECT_TRUE(IsInGameThread());
			EXPECT_EQ(++Executions, 1);
		}, Tasks::ETaskThread::GameThread);
		auto Second = Tasks::LaunchTask("Game dependent", [&] {
			EXPECT_EQ(++Executions, 2);
			EXPECT_EQ(PumpGameThreadDeferredWork().ExecutedCallbacks, 0u);
		}, First, Tasks::ETaskThread::GameThread);
		EXPECT_FALSE(Second.Wait(0.0));
		EXPECT_TRUE(Second.Wait(2.0));
		EXPECT_TRUE(First.IsCompleted());
		EXPECT_FALSE(Deferred.IsCompleted());
		EXPECT_FALSE(Unrelated.IsCompleted());
		EXPECT_EQ(GetGameThreadDeferredWorkQueueDiagnostics().QueueDepth, 2u);
		EXPECT_EQ(PumpGameThreadDeferredWork({.bUnlimited = true}).ExecutedCallbacks, 2u);
		EXPECT_EQ(Executions, 4);
	}

	TEST(FTaskCompositionTests, UntimedNamedWaitServicesAffinityQueueAfterTargetedRetraction)
	{
		EnsureGameThreadForTaskTest(); ShutdownTaskScheduler();
		FEngineThreadPoolTestGuard Guard;
		ASSERT_TRUE(InitializeTaskScheduler(1));
		ASSERT_TRUE(InitializeGameThreadDeferredExecutor());
		FThreadEvent Started, Release;
		auto Worker = Tasks::LaunchTask("Running prerequisite", [&] {
			Started.Trigger();
			EXPECT_TRUE(Release.WaitFor(5));
		});
		ASSERT_TRUE(Started.WaitFor(2));
		auto Phase = Tasks::LaunchTask("Phase callback", [] {}, Tasks::ETaskThread::GameThreadDeferred);
		auto ReleaseTask = Tasks::LaunchTask("Release running worker", [&] { Release.Trigger(); }, Tasks::ETaskThread::GameThread);
		auto Target = Tasks::LaunchTask("Game result", [] {}, Worker, Tasks::ETaskThread::GameThread);
		EXPECT_FALSE(Target.Wait(0.01));
		EXPECT_FALSE(ReleaseTask.IsCompleted());
		EXPECT_TRUE(Target.Wait());
		EXPECT_TRUE(ReleaseTask.IsCompleted());
		EXPECT_FALSE(Phase.IsCompleted());
		EXPECT_EQ(PumpGameThreadDeferredWork({.bUnlimited = true}).ExecutedCallbacks, 1u);
	}

	TEST(FTaskCompositionTests, NestedDependenciesPreserveGameThreadWaitPolicy)
	{
		EnsureGameThreadForTaskTest(); ShutdownTaskScheduler();
		FEngineThreadPoolTestGuard Guard; ASSERT_TRUE(InitializeTaskScheduler(1));
		ASSERT_TRUE(InitializeGameThreadDeferredExecutor());
		FThreadEvent Started, Release;
		struct FRelease { FThreadEvent& Event; ~FRelease() { Event.Trigger(); } } Resume{Release};
		auto Blocker = Tasks::LaunchTask("DeferredNestedBlocker", [&] { Started.Trigger(); Release.Wait(); });
		ASSERT_TRUE(Started.WaitFor(2));
		FThreadEvent Bound;
		auto Parent = Tasks::LaunchTask("DeferredNestedParent", [&] {
			auto Child = Tasks::LaunchTask(DURIN_SOURCE_LOCATION, [] {}, Tasks::ETaskThread::GameThreadDeferred);
			Tasks::AddNested(Child);
			Bound.Trigger();
		});
		EXPECT_DEATH(Parent.Wait(2), "Task wait is unsupported on this thread");
		Release.Trigger();
		EXPECT_TRUE(Bound.WaitFor(2));
		PumpGameThreadDeferredWork();
		EXPECT_TRUE(Parent.Wait());
		Blocker.Wait();
	}

	TEST(FTaskCompositionTests, DirectSelfDependencyAndInvalidNestedContextAreRejected)
	{
		EnsureGameThreadForTaskTest(); ShutdownTaskScheduler();
		FEngineThreadPoolTestGuard Guard; ASSERT_TRUE(InitializeTaskScheduler(1));
		Tasks::FTaskEvent First("CycleFirst"), Second("CycleSecond");
		First.AddPrerequisites(Second);
		EXPECT_DEATH(Second.AddPrerequisites(Second), "Task .+ cannot depend on itself");
		EXPECT_DEATH(Tasks::AddNested(First), "AddNested requires a running task body");
		First.Trigger();
		EXPECT_FALSE(First.IsCompleted());
		EXPECT_FALSE(First.Wait(0));
		EXPECT_FALSE(First.IsCompleted());
		Second.Trigger();
		EXPECT_TRUE(First.Wait());
		EXPECT_TRUE(First.IsCompleted());
		EXPECT_TRUE(First.IsCompleted());
		EXPECT_TRUE(Second.IsCompleted());
	}

	TEST(FTaskCompositionTests, NestedEventCompletionRacesBodyReturn)
	{
		EnsureGameThreadForTaskTest(); ShutdownTaskScheduler();
		FEngineThreadPoolTestGuard Guard; ASSERT_TRUE(InitializeTaskScheduler(2));
		for (int Index = 0; Index != 64; ++Index)
		{
			Tasks::FTaskEvent Signal("RacingSignal");
			std::barrier FinishTogether(2);
			auto Parent = Tasks::LaunchTask("RacingNestedParent", [&] {
				Tasks::AddNested(Signal);
				FinishTogether.arrive_and_wait();
				return 42;
			});
			FinishTogether.arrive_and_wait();
			Signal.Trigger();
			EXPECT_EQ(std::move(Parent.GetResult()), 42);
		}
	}

	TEST(FTaskCompositionTests, EventMovesTransferHandlesAndConcurrentTriggersRemainOneShot)
	{
		FEngineThreadPoolTestGuard Guard;
		ASSERT_TRUE(InitializeTaskScheduler(1));
		Tasks::FTaskEvent Gate("TriggerGate"), Event("IdempotentEvent");
		Event.AddPrerequisites(Gate);
		auto Signaler = Event;
		Tasks::FTask Observer = std::move(Event);
		EXPECT_FALSE(Event.IsValid());
		Event.Trigger(); // A moved-from event is an already-completed empty handle.
		std::atomic<uint32> Runs = 0;
		auto Dependent = Tasks::LaunchTask("TriggeredOnce", [&] { ++Runs; }, Observer);
		std::vector<std::thread> Callers;
		for (uint32 Index = 0; Index < 4; ++Index) Callers.emplace_back([Signaler]() mutable { Signaler.Trigger(); });
		for (auto& Caller : Callers) Caller.join();
		EXPECT_FALSE(Observer.IsCompleted());
		Gate.Trigger();
		EXPECT_TRUE(Dependent.Wait());
		Signaler.Trigger();
		EXPECT_EQ(Runs, 1u);
		EXPECT_TRUE(Observer.IsCompleted());
	}

	TEST(FTaskCompositionTests, EventsSurviveSchedulerStartupDrainAndRestart)
	{
		ShutdownTaskScheduler();
		FEngineThreadPoolTestGuard Guard;
		Tasks::FTaskEvent Event("AcrossSchedulerLifetimes");
		const auto Id = Event.GetTaskId();
		EXPECT_FALSE(Event.Wait(0));
		ASSERT_TRUE(InitializeTaskScheduler(1));
		EXPECT_EQ(GetTaskSchedulerDiagnostics().CurrentTrackedTaskCount, 0u);
		ShutdownTaskSystem(); // An untriggered event alone cannot hold Drain.
		EXPECT_FALSE(Event.IsCompleted());
		ASSERT_TRUE(InitializeTaskScheduler(1));

		ShutdownTaskSystem();

		EXPECT_FALSE(Event.IsCompleted());
		ASSERT_TRUE(InitializeTaskScheduler(1));
		auto Next = Tasks::LaunchTask("RestartedEventWaiter", [] { return 42; }, Event);
		Event.Trigger();
		EXPECT_EQ(Next.GetResult(), 42);
		ShutdownTaskScheduler();
		EXPECT_EQ(Event.GetTaskId(), Id);
		EXPECT_TRUE(Event.Wait());
		Tasks::FTaskEvent AfterShutdown("AfterShutdown");
		AfterShutdown.AddPrerequisites(Event);
		AfterShutdown.Trigger();
		EXPECT_TRUE(AfterShutdown.IsCompleted());
	}

	TEST(FTaskCompositionTests, TriggeredEventsRetainPendingCompletionWithoutFacadeOrScheduler)
	{
		ShutdownTaskScheduler();
		FEngineThreadPoolTestGuard Guard;
		Tasks::FTaskEvent Gate("StandaloneGate"), Join("StandaloneJoin");
		{
			Tasks::FTaskEvent Intermediate("StandaloneIntermediate");
			Intermediate.AddPrerequisites(Gate);
			Join.AddPrerequisites(Intermediate);
			Intermediate.Trigger();
		}
		Join.Trigger();
		EXPECT_FALSE(Join.IsCompleted());
		Gate.Trigger();
		EXPECT_TRUE(Join.Wait());
	}

	TEST(FTaskCompositionTests, EventWaitRetractsPrerequisitesOnTheOnlyWorker)
	{
		ShutdownTaskScheduler();
		FEngineThreadPoolTestGuard Guard;
		ASSERT_TRUE(InitializeTaskScheduler(1));
		auto Parent = Tasks::LaunchTask("EventHelpingParent", [] {
			Tasks::FTaskEvent Event("EventHelpingJoin");
			auto Child = Tasks::LaunchTask("EventHelpingChild", [] { return 42; });
			Event.AddPrerequisites(Child);
			Event.Trigger();
			EXPECT_TRUE(Event.Wait(2.0));
			return Child.GetResult();
		});
		EXPECT_EQ(Parent.GetResult(), 42);
		Tasks::FTaskEvent External("ExternalEventWait");
		FThreadEvent Waiting;
		auto Waiter = Tasks::LaunchTask("EventExternalWaiter", [&] {
			Waiting.Trigger();
			return External.Wait(2.0);
		});
		const bool Started = Waiting.WaitFor(2.0);
		External.Trigger();
		EXPECT_TRUE(Started);
		EXPECT_TRUE(Waiter.GetResult());
	}

	TEST(FTaskCompositionTests, EventRetractionExecutesScheduledPrerequisites)
	{
		ShutdownTaskScheduler();
		FEngineThreadPoolTestGuard Guard;
		ASSERT_TRUE(InitializeTaskScheduler(1));
		FThreadEvent Started, Release;
		auto Blocker = Tasks::LaunchTask("EventRetractionBlocker", [&] { Started.Trigger(); Release.Wait(); });
		const bool Running = Started.WaitFor(2.0);
		Tasks::FTaskEvent Event("RetractableEvent");
		auto Child = Tasks::LaunchTask("RetractableEventChild", [] { return 42; });
		Event.AddPrerequisites(Child);
		Event.Trigger();
		const bool Retracted = Event.TryRetractAndExecute();
		Release.Trigger();
		EXPECT_TRUE(Running);
		EXPECT_TRUE(Retracted);
		EXPECT_EQ(Child.GetResult(), 42);
		EXPECT_TRUE(Blocker.Wait());
	}

	TEST(FTaskCompositionTests, EventLifecycleChecksFollowTheNodeAcrossErasedHandles)
	{
		ShutdownTaskScheduler();
		FEngineThreadPoolTestGuard Guard;
		Tasks::FTask Observer;
		{
			Tasks::FTaskEvent Event("RetainedUntriggeredNode");
			Observer = Event;
		}
		EXPECT_FALSE(Observer.IsCompleted());
		// Exercise the node directly after the last event facade has been released.
		Private::FTaskRuntimeAccess::TriggerTaskEvent(Observer);
		EXPECT_TRUE(Observer.IsCompleted());
		Observer = {};
		EXPECT_DEATH({
			Tasks::FTask Erased;
			{ Tasks::FTaskEvent Event("UncompletedErasedNode"); Erased = Event; }
			Erased = {};
		}, "Task event nodes must be completed");
	}

	TEST(FTaskCompositionTests, TaskEventEnforcesSharedOneShotSignalAndNodeLifetime)
	{
		EnsureGameThreadForTaskTest(); ShutdownTaskScheduler();
		FEngineThreadPoolTestGuard Guard; ASSERT_TRUE(InitializeTaskScheduler(1));
		Tasks::FTaskEvent Signal("SharedSignal");
		{
			auto Copy = Signal;
			EXPECT_EQ(Copy.GetTaskId(), Signal.GetTaskId());
		}
		EXPECT_DEATH({ Tasks::AddNested(Signal); }, "AddNested requires a running task body");
		Signal.Trigger();
		EXPECT_TRUE(Signal.IsCompleted());
		EXPECT_DEATH({ Signal.AddPrerequisites(Signal); }, "before Trigger");
		EXPECT_DEATH({ Tasks::FTaskEvent Unsignaled("Unsignaled"); }, "Task event nodes must be completed");
	}

	TEST(FTaskCompositionTests, TrackedProducerSignalsEventDuringDrain)
	{
		EnsureGameThreadForTaskTest(); ShutdownTaskScheduler();
		FEngineThreadPoolTestGuard Guard;
		{
			ASSERT_TRUE(InitializeTaskScheduler(1));
			ASSERT_TRUE(InitializeGameThreadDeferredExecutor());
			Tasks::FTaskEvent Signal("ShutdownSignal");
			int Calls = 0;
			std::atomic<bool> Retired = false;
			auto Handoff = Tasks::LaunchTask(DURIN_SOURCE_LOCATION, [&] { ++Calls; }, Signal, Tasks::ETaskThread::GameThread);
			struct FOwner { std::atomic<bool>& Flag; ~FOwner() { Flag = true; } };
			auto Producer = Tasks::LaunchTask(DURIN_SOURCE_LOCATION,
				[Signal, Owner = std::shared_ptr<FOwner>(new FOwner{Retired})]() mutable {
					while (IsTaskSchedulerRunning()) std::this_thread::yield();
					Signal.Trigger();
				}, Tasks::ETaskThread::BlockingIO);
			Producer = {}; // Scheduler drain must retain the actual producer, not just its signal.
			ShutdownTaskSystem();
			EXPECT_TRUE(Retired.load());
			EXPECT_EQ(Calls, 1);
			EXPECT_TRUE(Handoff.IsCompleted());
		}
	}

	TEST(FTaskCompositionTests, ShutdownAllowsCompletionFromDeferredCaptureDestruction)
	{
		EnsureGameThreadForTaskTest();
		ShutdownTaskScheduler();
		FEngineThreadPoolTestGuard Guard;
		ASSERT_TRUE(InitializeTaskScheduler(1));
		ASSERT_TRUE(InitializeGameThreadDeferredExecutor());
		Tasks::FTaskEvent Source("CaptureRetirementSignal");
		auto Handoff = Tasks::LaunchTask(DURIN_SOURCE_LOCATION, [Source](){}, Source, Tasks::ETaskThread::GameThread);
		int ReleasedCaptures = 0;
		auto Capture = std::shared_ptr<int>(new int(0), [Source, &ReleasedCaptures](int* Value) mutable {
			delete Value;
			++ReleasedCaptures;
			// Cancellation releases the queued callable before its task finishes
			// publishing. Completing another accepted task may dispatch a continuation.
			Source.Trigger();
		});
		auto Queued = Tasks::LaunchTask(DURIN_SOURCE_LOCATION,
			[Capture = std::move(Capture)] {
				(void)Capture;

			}, Tasks::ETaskThread::GameThread);

		ShutdownTaskSystem();

		EXPECT_EQ(ReleasedCaptures, 1);
		EXPECT_TRUE(Queued.IsCompleted());
		EXPECT_TRUE(Handoff.IsCompleted());
		EXPECT_EQ(GetGameThreadDeferredWorkQueueDiagnostics().QueueDepth, 0u);
		EXPECT_FALSE(GetGameThreadDeferredWorkQueueDiagnostics().bInstalled);
		EXPECT_EQ(GetTaskSchedulerDiagnostics().CurrentTrackedTaskCount, 0u);
	}

	TEST(FTaskCompositionTests, ResultAccessWaitsAndExplicitMovesPreserveHandles)
	{
		ShutdownTaskScheduler();
		FEngineThreadPoolTestGuard Guard;
		ASSERT_TRUE(InitializeTaskScheduler(1));
		Tasks::TTask<int> Invalid;
		EXPECT_FALSE(Invalid.IsValid());
		EXPECT_TRUE(Invalid.IsCompleted());
		EXPECT_TRUE(Invalid.Wait());
		EXPECT_TRUE(Invalid.TryRetractAndExecute());
		auto Task = Tasks::LaunchTask(DURIN_SOURCE_LOCATION,
			[] { return std::make_unique<int>(42); });
		EXPECT_EQ(42, *Task.GetResult());
		EXPECT_TRUE(Task.IsCompleted());
		EXPECT_TRUE(Task.IsCompleted());
		auto Value = std::move(Task.GetResult());
		EXPECT_EQ(42, *Value);
		EXPECT_TRUE(Task.IsValid());
		EXPECT_FALSE(Task.GetResult()); // Explicit movement leaves a shared moved-from value.
		auto VoidTask = Tasks::LaunchTask(DURIN_SOURCE_LOCATION, [] {});
		EXPECT_TRUE(VoidTask.Wait());
		EXPECT_TRUE(VoidTask.IsValid());
		auto EmptyValue = Tasks::LaunchTask(DURIN_SOURCE_LOCATION, [] { return std::monostate{}; });
		EXPECT_EQ(std::monostate{}, EmptyValue.GetResult());
	}

	TEST(FTaskCompositionTests, OrdinaryDependentsPreserveInputOutcomesMoveOnlyCapturesAndFanOut)
	{
		ShutdownTaskScheduler();
		FEngineThreadPoolTestGuard Guard;
		ASSERT_TRUE(InitializeTaskScheduler(2));
		Tasks::FTaskEvent Gate("DependentOutcome");
		auto Input = LaunchOutcome(Gate, std::make_unique<int>(7));
		auto MakeDependent = [Input] {
			return [Capture = std::make_unique<int>(5), Input] {
				const auto& Task = Input;
				return *Task.GetResult() + *Capture;
			};
		};
		auto First = Tasks::LaunchTask(DURIN_SOURCE_LOCATION, MakeDependent(), Input);
		auto Second = Tasks::LaunchTask(DURIN_SOURCE_LOCATION, MakeDependent(), Input);

		EXPECT_FALSE(Second.IsCompleted());
		Gate.Trigger();
		ASSERT_TRUE(First.Wait());
		ASSERT_TRUE(Second.Wait());
		constexpr int Expected = 12;
		EXPECT_EQ(First.GetResult(), Expected);
		EXPECT_EQ(Second.GetResult(), Expected);
		EXPECT_TRUE(Input.IsValid());
		EXPECT_TRUE(Input.IsCompleted());
	}

	TEST(FTaskCompositionTests, CancellationWaitsForTrackedProducerAndRemainsAdvisory)
	{
		EnsureGameThreadForTaskTest(); ShutdownTaskScheduler();
		FEngineThreadPoolTestGuard Guard;
		ASSERT_TRUE(InitializeTaskScheduler(1));
		Tasks::FCancellationToken Cancellation;
		Tasks::FTaskEvent Gate("ExternalProgressGate");
		bool Observed = false;
		auto Result = Tasks::LaunchTask(DURIN_SOURCE_LOCATION,
			[&]() {
			const auto& Token = Cancellation; Observed = Token.IsCanceled(); return 42; }, Gate);
		EXPECT_FALSE(Result.Wait(0.01));
		Cancellation.Cancel();
		EXPECT_FALSE(Result.IsCompleted());
		Gate.Trigger();
		ASSERT_TRUE(Result.Wait());
		EXPECT_TRUE(Observed);
		EXPECT_EQ(Result.GetResult(), 42);
	}

	TEST(FTaskCompositionTests, RepeatedPrerequisitesWaitForBothInputsAndExecuteOnce)
	{
		ShutdownTaskScheduler();
		FEngineThreadPoolTestGuard Guard;
		ASSERT_TRUE(InitializeTaskScheduler(1));
		Tasks::FTaskEvent Primary("Primary"), Extra("Extra");
		const std::array<Tasks::FTask, 5> Dependencies{Primary, {}, Extra, Primary, Extra};
		std::atomic<uint32> Calls = 0;
		auto Task = Tasks::LaunchTask(DURIN_SOURCE_LOCATION, [&] { ++Calls; }, Dependencies);
		Primary.Trigger();
		EXPECT_FALSE(Task.Wait(0.0));
		Extra.Trigger();
		EXPECT_TRUE(Task.Wait());
		EXPECT_EQ(Calls.load(), 1u);
		auto AfterClose = Tasks::LaunchTask("Repeated closed inputs", [&] { ++Calls; }, Dependencies);
		EXPECT_TRUE(AfterClose.Wait(2));
		EXPECT_EQ(Calls.load(), 2u);
	}

	TEST(FTaskCompositionTests, SharedHandlesRetainBusinessErrorAfterOriginalRelease)
	{
		ShutdownTaskScheduler();
		FEngineThreadPoolTestGuard Guard;
		ASSERT_TRUE(InitializeTaskScheduler(1));
		auto Failed = Tasks::LaunchTask("DomainErrorBeforeShare", []() -> std::expected<int, std::string> { return std::unexpected("expected failure"); });
		ASSERT_TRUE(Failed.Wait());
		ASSERT_FALSE(Failed.GetResult());
		const auto Diagnostic = Failed.GetResult().error();
		EXPECT_EQ(Diagnostic, "expected failure");
		auto Shared = Failed;
		Failed = {};
		EXPECT_TRUE(Shared.IsCompleted());
		EXPECT_EQ(Shared.GetResult().error(), Diagnostic);
	}

	TEST(FTaskCompositionTests, NestedCompletionDoesNotForwardChildFailureOrCancellation)
	{
		ShutdownTaskScheduler();
		FEngineThreadPoolTestGuard Guard;
		ASSERT_TRUE(InitializeTaskScheduler(1));
		for (bool Canceled : {false, true})
		{
			Tasks::FTaskEvent Gate("NestedOutcome");
			Tasks::FCancellationToken Token;
			if (Canceled) Token.Cancel();
			auto Child = Tasks::LaunchTask("NestedOutcomeChild", [&Token] {
				return Token.IsCanceled();
			}, Gate);
			FThreadEvent Attached;
			auto Parent = Tasks::LaunchTask("NestedOutcomeParent", [&] {
				Tasks::AddNested(Child);
				Attached.Trigger();
				return 42;
			});
			const bool DidAttach = Attached.WaitFor(1.0);
			EXPECT_FALSE(Parent.IsCompleted());
			Gate.Trigger();
			ASSERT_TRUE(DidAttach);
			EXPECT_TRUE(WaitOffGameThread(Parent));
			EXPECT_EQ(Parent.GetResult(), 42);
			EXPECT_TRUE(Child.IsCompleted());
			EXPECT_EQ(Child.GetResult(), Canceled);
		}
	}

	TEST(FTaskCompositionTests, NestedRunnerBindsBorrowedPrerequisitesBeforeReturning)
	{
		EnsureGameThreadForTaskTest(); ShutdownTaskScheduler();
		FEngineThreadPoolTestGuard Guard; ASSERT_TRUE(InitializeTaskScheduler(1));
		auto Check = []<typename T>(const Tasks::TTask<T>& Shared) {
			for (const bool bDestroyCollection : {false, true})
			{
				Tasks::FTaskEvent RootSource("BorrowedPrerequisiteRoot");
				Tasks::FTaskEvent Gate("BorrowedPrerequisiteGate");
				std::vector<Tasks::FTask> Borrowed{Gate, RootSource};
				std::atomic<bool> bFactoryRan = false;
				auto Output = Tasks::LaunchTask("BorrowedPrerequisiteNested", [&, RootSource](){
						Tasks::AddNested(Shared); bFactoryRan.store(true);
					}, Borrowed);
				// Mutation catches a second binding deterministically; destruction also
				// exercises the lifetime of the borrowed storage without changing the API.
				if (bDestroyCollection) std::vector<Tasks::FTask>().swap(Borrowed);
				else Borrowed.front() = {};
				RootSource.Trigger();
				auto Probe = Tasks::LaunchTask("BorrowedPrerequisiteProbe", [] {});
				EXPECT_TRUE(Probe.Wait(1));
				const bool bRanBeforePrerequisite = bFactoryRan.load();
				Gate.Trigger();
				EXPECT_FALSE(bRanBeforePrerequisite);
				ASSERT_TRUE(WaitOffGameThread(Output));
				EXPECT_TRUE(bFactoryRan.load());
				if constexpr (!std::is_void_v<T>) EXPECT_EQ(Shared.GetResult(), 42);
			}
		};
		auto Value = Tasks::LaunchTask("SharedBorrowedValue", [] { return 42; });
		ASSERT_TRUE(Value.Wait());
		Check(Value);
		auto Void = Tasks::LaunchTask("SharedBorrowedVoid", [] {});
		ASSERT_TRUE(Void.Wait());
		Check(Void);
	}

	TEST(FTaskCompositionTests, NestedCancellationDoesNotCancelSharedDeferredChild)
	{
		Tasks::FCancellationToken ParentCancellation, ChildCancellation;
		EnsureGameThreadForTaskTest();
		ShutdownTaskScheduler();
		FEngineThreadPoolTestGuard Guard;
		ASSERT_TRUE(InitializeTaskScheduler(1));
		ASSERT_TRUE(InitializeGameThreadDeferredExecutor());
		auto Root = Tasks::LaunchTask(DURIN_SOURCE_LOCATION, [] {});
		std::atomic<int> Called = 0;
		FThreadEvent Spawned;
		Tasks::TTask<int> Inner;
		auto Outer = Tasks::LaunchTask(DURIN_SOURCE_LOCATION, [&, Root](){
			EXPECT_FALSE(ParentCancellation.IsCanceled());
			Inner = Tasks::LaunchTask(DURIN_SOURCE_LOCATION, [&] {
				EXPECT_FALSE(ChildCancellation.IsCanceled()); ++Called; return 12;
			}, Tasks::ETaskThread::GameThreadDeferred);
			Tasks::AddNested(Inner);
			Spawned.Trigger();
		}, Root);
		ASSERT_TRUE(Spawned.WaitFor(1.0));
		EXPECT_FALSE(Outer.Wait(0));
		ParentCancellation.Cancel();
		EXPECT_EQ(0, Called.load());
		EXPECT_FALSE(Inner.IsCompleted());
		PumpGameThreadDeferredWork();
		EXPECT_TRUE(WaitOffGameThread(Outer));
		EXPECT_EQ(12, Inner.GetResult());
		EXPECT_EQ(1, Called.load());
	}

	TEST(FTaskExecutorTests, CpuRootsAndDependentsHonorPriorityWithBoundedOldestService)
	{
		FEngineThreadPoolTestGuard Guard;
		ASSERT_TRUE(InitializeTaskScheduler(1));
		FThreadEvent Started;
		FThreadEvent Release;
		auto Blocker = Durin::Tasks::FTask(Tasks::LaunchTask("PriorityBlocker", [&] { Started.Trigger(); Release.Wait(); }));
		ASSERT_TRUE(Started.WaitFor(1.0));
		std::vector<int> Order;
		FThreadEvent LastHighRan;
		std::vector<Tasks::TTask<void>> Completions;
		auto Low = Tasks::LaunchTask(DURIN_SOURCE_LOCATION, [&] { Order.push_back(-1); }, ETaskPriority::Low);
		Completions.push_back(std::move(Low));
		Tasks::FTaskEvent Source("PrioritySignal");
		const Tasks::FTask Input = Source;
		auto Edge = Tasks::LaunchTask(DURIN_SOURCE_LOCATION, [&, Input](){ Order.push_back(99); }, Input, ETaskPriority::High);
		Completions.push_back(std::move(Edge));
		Source.Trigger();
		for (int Index = 0; Index < 24; ++Index)
		{
			auto High = Tasks::LaunchTask(DURIN_SOURCE_LOCATION, [&, Index] {
				Order.push_back(Index);
				if (Index == 23) LastHighRan.Trigger();
			}, ETaskPriority::High);
			Completions.push_back(std::move(High));
		}
		Release.Trigger();
		ASSERT_TRUE(LastHighRan.WaitFor(2));
		EXPECT_TRUE(Tasks::Wait(Completions));
		ASSERT_EQ(26u, Order.size());
		EXPECT_EQ(99, Order.front());
		EXPECT_LE(std::ranges::find(Order, -1) - Order.begin(), 7);
		std::erase(Order, -1);
		for (int Index = 0; Index < 24; ++Index) EXPECT_EQ(Index, Order[Index + 1]);
	}
	TEST(FTaskExecutorTests, BlockingIoChildWaitAndCrossExecutorShutdownDrain)
	{
		FEngineThreadPoolTestGuard Guard;
		ASSERT_TRUE(InitializeTaskScheduler({.NumWorkerThreads = 1, .NumBlockingIOThreads = 1}));
		auto Parent = Tasks::LaunchTask(DURIN_SOURCE_LOCATION, [] {
			auto Child = Tasks::LaunchTask(DURIN_SOURCE_LOCATION, [] { return 11; }, Tasks::ETaskThread::BlockingIO);
			Tasks::AddNested(Child);

			auto Task = std::move(Child);
			EXPECT_TRUE(Task.Wait());
		}, Tasks::ETaskThread::BlockingIO);
		auto ParentTask = std::move(Parent);
		EXPECT_TRUE(ParentTask.Wait());
		FThreadEvent Started, Release;
		auto IO = Tasks::LaunchTask(DURIN_SOURCE_LOCATION, [&] { Started.Trigger(); Release.Wait(); return 3; }, Tasks::ETaskThread::BlockingIO);
		auto Task = std::move(IO);
		auto Edge = Tasks::LaunchTask(DURIN_SOURCE_LOCATION, [Task]() { return Task.GetResult() + 1; }, Task);
		auto Tail = std::move(Edge);
		ASSERT_TRUE(Started.WaitFor(1.0));
		std::thread Shutdown([] { ShutdownTaskScheduler(); });
		Release.Trigger();
		Shutdown.join();
		EXPECT_TRUE(Tail.IsCompleted());
		EXPECT_TRUE(Tail.IsCompleted());
		EXPECT_EQ(0u, GetTaskSchedulerDiagnostics().BlockingIOTrackedTasks);
	}

	TEST(FTaskExecutorTests, ParallelPoliciesBoundWorkerSubmissions)
	{
		FEngineThreadPoolTestGuard Guard;
		ASSERT_TRUE(InitializeTaskScheduler(2));
		std::atomic<uint64> Count = 0;
		const auto Accepted = [] {
			uint64 Count = 0;
			for (const auto& Category : GetTaskSchedulerDiagnostics().OwnerCategoryDiagnostics)
				Count += Category.AcceptedCount;
			return Count;
		};
		const auto Before = Accepted();
		Tasks::ParallelFor("BelowAutoThreshold", 16383, [](uint64) {});
		Tasks::ParallelFor("Serial", 16384, [&](uint64) { ++Count; }, Tasks::EParallelForFlags::ForceSingleThread);
		EXPECT_EQ(Before, Accepted());
		Tasks::ParallelFor("Explicit", 8, 1, [&](uint64) { ++Count; });
		EXPECT_EQ(Before + 2, Accepted());
		Tasks::ParallelFor("AutoNested", 16384, [&](uint64) {
			Tasks::ParallelFor("Nested", 1, [&](uint64) { ++Count; });
		});
		EXPECT_EQ(Before + 4, Accepted());
		EXPECT_EQ(32776u, Count.load());
	}
	TEST(FTaskExecutorTests, IoExecutorRetainsHelpingAuthorityInsideCpuWork)
	{
		FEngineThreadPoolTestGuard Guard;
		ASSERT_TRUE(InitializeTaskScheduler({.NumWorkerThreads = 1, .NumBlockingIOThreads = 1}));
		FThreadEvent CpuBlocked, ReleaseCpu, Finished;
		auto Blocker = Durin::Tasks::FTask(Tasks::LaunchTask("HoldCpu", [&] { CpuBlocked.Trigger(); ReleaseCpu.Wait(); }));
		ASSERT_TRUE(CpuBlocked.WaitFor(1.0));
		auto Parent = Tasks::LaunchTask(DURIN_SOURCE_LOCATION, [&] {
			auto Child = Tasks::LaunchTask(DURIN_SOURCE_LOCATION, [] {
				auto IO = Tasks::LaunchTask(DURIN_SOURCE_LOCATION, [] {}, Tasks::ETaskThread::BlockingIO);
				Tasks::AddNested(IO);
				auto Task = std::move(IO);
				EXPECT_TRUE(Task.Wait());
			});
			Tasks::AddNested(Child);
			auto Task = std::move(Child);
			EXPECT_TRUE(Task.Wait());
			Finished.Trigger();
		}, Tasks::ETaskThread::BlockingIO);
		const bool CompletedWhileCpuBlocked = Finished.WaitFor(1.0);
		ReleaseCpu.Trigger();
		EXPECT_TRUE(CompletedWhileCpuBlocked);
		Blocker.Wait();
	}
	TEST(FTaskExecutorTests, StorageEstimateIncludesConcreteCapturesAndResultStorage)
	{
		FEngineThreadPoolTestGuard Guard;
		ASSERT_TRUE(InitializeTaskScheduler(1));
		using FLargeValue = std::array<std::byte, 8192>;
		struct alignas(64) FSmall { std::byte Bytes[64]; };
		struct alignas(64) FLarge { std::byte Bytes[1024]; };
		auto PendingBytes = [] {
			return GetTaskSchedulerDiagnostics().ExecutorStorage[static_cast<size_t>(Tasks::ETaskThread::Worker)].CurrentPendingBytes;
		};
		Tasks::FTaskEvent Ready("ResultStorageReady");
		const uint64 Baseline = PendingBytes();
		auto Small = Tasks::LaunchTask("SmallResult", [] { return FSmall{}; }, Ready);
		const uint64 WithSmall = PendingBytes();
		auto Large = Tasks::LaunchTask("LargeResult", [] { return FLarge{}; }, Ready);
		const uint64 WithBoth = PendingBytes();
		EXPECT_EQ((WithSmall - Baseline) + sizeof(FLarge) - sizeof(FSmall), WithBoth - WithSmall);

		Tasks::FTaskEvent Gate("StorageGate");
		const auto Prerequisites = Tasks::Prerequisites(Gate);
		auto SmallCapture = Tasks::LaunchTask(DURIN_SOURCE_LOCATION,
			[Value = std::array<std::byte, 16>{}] { EXPECT_EQ(std::byte{}, Value.front()); }, Prerequisites);
		const uint64 WithSmallCapture = PendingBytes();
		auto LargeCapture = Tasks::LaunchTask(DURIN_SOURCE_LOCATION,
			[Value = FLargeValue{}] { EXPECT_EQ(std::byte{}, Value.front()); }, Prerequisites);
		EXPECT_GT(PendingBytes() - WithSmallCapture, WithSmallCapture - WithBoth);
		Gate.Trigger();
		EXPECT_TRUE(LargeCapture.Wait());
		EXPECT_TRUE(SmallCapture.Wait());
		Ready.Trigger();
		EXPECT_TRUE(Small.Wait());
		EXPECT_TRUE(Large.Wait());
	}

	TEST(FTaskExecutorTests, CompletedValuePreservesAlignmentWithoutSchedulerCharge)
	{
		FEngineThreadPoolTestGuard Guard;
		ASSERT_TRUE(InitializeTaskScheduler(1));
		struct alignas(64) FLarge { std::byte Bytes[1024]; };
		auto Large = Tasks::MakeCompletedTask(FLarge{});
		const auto Snapshot = GetTaskSchedulerDiagnostics();
		for (const auto& Storage : Snapshot.ExecutorStorage) EXPECT_EQ(0u, Storage.CurrentBytes);
		EXPECT_EQ(0u, reinterpret_cast<uintptr_t>(std::addressof(Large.GetResult())) % alignof(FLarge));
	}

	TEST(FTaskExecutorTests, DeferredDependenciesDoNotChargeSharedInputStorageAgain)
	{
		FEngineThreadPoolTestGuard Guard;
		ASSERT_TRUE(InitializeTaskScheduler(1));
		ASSERT_TRUE(InitializeGameThreadDeferredExecutor());
		using FLargeValue = std::array<std::byte, 8192>;
		Tasks::FTaskEvent Ready("SharedLargeResult");
		auto Input = Tasks::LaunchTask("LargeResult", [] { return FLargeValue{}; }, Ready);
		auto Inspect = [Input] { return &Input.GetResult(); };
		const auto Attribution = RegisterTaskAttribution("CoreTests", "SharedInputObserver");
		auto Observer = Tasks::LaunchTask(DURIN_SOURCE_LOCATION, Inspect,
			Tasks::Prerequisites(Input, Input), Tasks::ETaskThread::GameThread, ETaskPriority::Normal, Attribution);
		const auto Snapshot = GetTaskSchedulerDiagnostics();
		const auto Category = std::ranges::find(Snapshot.OwnerCategoryDiagnostics,
			"SharedInputObserver", &FTaskOwnerCategoryDiagnostics::Category);
		EXPECT_NE(Category, Snapshot.OwnerCategoryDiagnostics.end());
		if (Category != Snapshot.OwnerCategoryDiagnostics.end())
			EXPECT_EQ(sizeof(Inspect), Category->CurrentPayloadBytes);
		Ready.Trigger();
		ASSERT_TRUE(Input.Wait());
		// Public completion can precede dependent dispatch by the producer's worker.
		FThreadEvent ProducerRetired;
		auto Probe = Tasks::LaunchTask("LargeProducerRetired", [&] { ProducerRetired.Trigger(); });
		ASSERT_TRUE(ProducerRetired.WaitFor(2)); Probe.Wait();
		PumpGameThreadDeferredWork({.bUnlimited = true});
		ASSERT_TRUE(Observer.IsCompleted());
		EXPECT_EQ(&Input.GetResult(), Observer.GetResult());

	}

	TEST(FTaskAcceptanceTests, QueuesAboveFormerDefaultsAndDrainsWithExecutorAffinity)
	{
		EnsureGameThreadForTaskTest();
		ShutdownTaskScheduler();
		FEngineThreadPoolTestGuard Guard;
		ASSERT_TRUE(InitializeTaskScheduler(1));
		ASSERT_TRUE(InitializeGameThreadDeferredExecutor());
		FThreadEvent Started, Release;
		std::atomic<uint32> WorkerCalls = 0, DeferredCalls = 0;
		auto Blocker = Tasks::LaunchTask(DURIN_SOURCE_LOCATION, [&] { Started.Trigger(); (void)Release.WaitFor(20.0); });
		ASSERT_TRUE(Started.WaitFor(1.0));
		std::vector<Tasks::TTask<void>> Workers, Deferred;
		for (uint32 Index = 0; Index < 17000; ++Index)
			Workers.push_back(Tasks::LaunchTask(DURIN_SOURCE_LOCATION, [&] {
				EXPECT_FALSE(IsInGameThread()); ++WorkerCalls;
			}));
		for (uint32 Index = 0; Index < 1100; ++Index)
			Deferred.push_back(Tasks::LaunchTask(DURIN_SOURCE_LOCATION, [&] {
				EXPECT_TRUE(IsInGameThread()); ++DeferredCalls;
			}, Tasks::ETaskThread::GameThread));
		const auto Peak = GetTaskSchedulerDiagnostics();
		EXPECT_GT(Peak.CurrentTrackedTaskCount, 16384u);
		EXPECT_EQ(1100u, GetGameThreadDeferredWorkQueueDiagnostics().QueueDepth);
		for (const auto& Storage : Peak.ExecutorStorage)
			std::cout << "Task storage nodes=" << Storage.CurrentNodes << " peak-bytes=" << Storage.PeakBytes
				<< " pending=" << Storage.CurrentPendingNodes << " pending-peak-bytes=" << Storage.PeakPendingBytes
				<< " running=" << Storage.CurrentRunningBodies << " running-peak=" << Storage.PeakRunningBodies << '\n';
		EXPECT_EQ(17000u, Peak.ExecutorStorage[0].CurrentPendingNodes);
		EXPECT_EQ(1u, Peak.ExecutorStorage[0].CurrentRunningBodies);
		EXPECT_EQ(1100u, Peak.ExecutorStorage[1].CurrentPendingNodes);
		EXPECT_GT(GetGameThreadDeferredWorkQueueDiagnostics().OverloadCrossings, 0u);
#ifdef _WIN32
		PROCESS_MEMORY_COUNTERS Memory{};
		Memory.cb = sizeof(Memory);
		if (K32GetProcessMemoryInfo(GetCurrentProcess(), &Memory, sizeof(Memory)))
			std::cout << "Saturation process peak working set bytes=" << Memory.PeakWorkingSetSize << '\n';
#endif
		Release.Trigger();
		ShutdownTaskSystem();
		EXPECT_EQ(17000u, WorkerCalls.load());
		EXPECT_EQ(1100u, DeferredCalls.load());
		for (auto& Task : Workers) EXPECT_TRUE(Task.IsCompleted());
		for (auto& Task : Deferred) EXPECT_TRUE(Task.IsCompleted());
		const auto Stopped = GetTaskSchedulerDiagnostics();
		EXPECT_FALSE(Stopped.bRunning);
		EXPECT_EQ(0u, Stopped.PeakTrackedTaskCount);
		EXPECT_EQ(0u, Stopped.CompletedTaskCount);
	}

	TEST(FTaskAcceptanceTests, SmallThresholdIncludesDependentTasksAndIoChildren)
	{
		ShutdownTaskScheduler();
		FEngineThreadPoolTestGuard Guard;
		ASSERT_TRUE(InitializeTaskScheduler({.NumWorkerThreads = 1, .TaskWarningThreshold = 1,
			.NumBlockingIOThreads = 1, .BlockingIOWarningThreshold = 1}));
		Tasks::FTaskEvent Gate("ThresholdReady");
		auto Shared = LaunchOutcome(Gate, 10);
		std::vector<Tasks::TTask<int>> Inputs;
		for (int Index = 0; Index < 32; ++Index)
			Inputs.push_back(Tasks::LaunchTask(DURIN_SOURCE_LOCATION, [Index, Shared]() {
			auto Value = Shared.GetResult(); return Value + Index; }, Shared));
		auto All = Tasks::LaunchTask("GatherThresholdResults", [Inputs] {
			std::vector<int> Values;
			for (const auto& Input : Inputs) Values.push_back(Input.GetResult());
			return Values;
		}, Inputs);
		auto Io = Tasks::LaunchTask(DURIN_SOURCE_LOCATION, [] {
			auto Child = Tasks::LaunchTask(DURIN_SOURCE_LOCATION, [] { return 9; }, Tasks::ETaskThread::BlockingIO);
			Tasks::AddNested(Child);
			return std::move(Child.GetResult());
		}, Tasks::ETaskThread::BlockingIO);
		Gate.Trigger();
		EXPECT_EQ(9, std::move(Io.GetResult()));
		auto Values = std::move(All.GetResult());
		ASSERT_EQ(32u, Values.size());
		EXPECT_EQ(41, Values.back());
	}

	TEST(FTaskAcceptanceTests, ExplicitCancellationBeforeShutdownExecutesQueuedBodiesAndRetiresCapturesOnce)
	{
		ShutdownTaskScheduler();
		FEngineThreadPoolTestGuard Guard;
		ASSERT_TRUE(InitializeTaskScheduler({.NumWorkerThreads = 1, .TaskWarningThreshold = 1}));
		Tasks::FCancellationToken GroupCancellation;
		FThreadEvent Started, Release;
		auto Blocker = Tasks::LaunchTask(DURIN_SOURCE_LOCATION, [&] { Started.Trigger(); (void)Release.WaitFor(5.0); });
		ASSERT_TRUE(Started.WaitFor(1.0));
		std::atomic<int> Destroyed = 0, Called = 0;
		struct FPayload { std::atomic<int>* Count; ~FPayload() { ++*Count; } };
		std::vector<Tasks::TTask<void>> Queued;
		for (int Index = 0; Index < 64; ++Index)
			Queued.push_back(Tasks::LaunchTask(DURIN_SOURCE_LOCATION,
				[Payload = std::make_unique<FPayload>(&Destroyed), &Called, &GroupCancellation] {
					EXPECT_TRUE(GroupCancellation.IsCanceled()); ++Called;
				}));
		GroupCancellation.Cancel();
		Release.Trigger();
		ShutdownTaskScheduler();
		EXPECT_EQ(64, Called.load());
		EXPECT_EQ(64, Destroyed.load());
		for (auto& Task : Queued) EXPECT_TRUE(Task.IsCompleted());
		EXPECT_EQ(0u, GetTaskSchedulerDiagnostics().CurrentTrackedTaskCount);
	}

	TEST(FTaskCompositionTests, DroppedAndObservedSharedResultsReleaseExactlyOnce)
	{
		ShutdownTaskScheduler();
		FEngineThreadPoolTestGuard Guard;
		ASSERT_TRUE(InitializeTaskScheduler(1));
		struct FValue { std::atomic<int>& Count; ~FValue() { ++Count; } };
		std::atomic<int> Destroyed = 0;
		{
			auto Dropped = Tasks::LaunchTask(DURIN_SOURCE_LOCATION, [&] {
				return std::unique_ptr<FValue>(new FValue{Destroyed});
			});
			ASSERT_TRUE(Dropped.Wait());
		}
		ShutdownTaskScheduler();
		EXPECT_EQ(1, Destroyed.load());
		ASSERT_TRUE(InitializeTaskScheduler(1));
		{
			auto Input = Tasks::LaunchTask(DURIN_SOURCE_LOCATION, [&] {
				return std::unique_ptr<FValue>(new FValue{Destroyed});
			});
			auto Sink = Tasks::LaunchTask(DURIN_SOURCE_LOCATION, [Input]() { return false; }, Input);
			ASSERT_TRUE(Sink.Wait());
			EXPECT_EQ(1, Destroyed.load()); // A failing observer does not discard its input.
		}
		ShutdownTaskScheduler();
		EXPECT_EQ(2, Destroyed.load());
	}

	TEST(FTaskCompositionTests, OrdinaryPrerequisitesWaitForAllInputs)
	{
		FEngineThreadPoolTestGuard Guard;
		ASSERT_TRUE(InitializeTaskScheduler(2));
		for (bool AlreadyComplete : {false, true})
		{
			Tasks::FTaskEvent Ready("PrimaryOutcome");
			auto Input = LaunchOutcome(Ready, 0);
			Tasks::FTaskEvent Gate("CompletionPrerequisiteGate");
			auto Complete = [&] { Ready.Trigger(); EXPECT_TRUE(Input.Wait()); };
			if (AlreadyComplete) Complete();
			const auto Dependencies = Tasks::Prerequisites(Input, Gate);
			std::atomic<uint32> Calls = 0;
			auto Task = Tasks::LaunchTask("CompletionPrerequisites", [&] { ++Calls; return 42; }, Dependencies);
			if (!AlreadyComplete) Complete();
			EXPECT_FALSE(Task.IsCompleted());
			EXPECT_EQ(Calls, 0u);
			Gate.Trigger();
			ASSERT_TRUE(Task.Wait());
			EXPECT_EQ(Task.GetResult(), 42);
			EXPECT_EQ(Calls, 1u);
		}
	}

	TEST(FTaskAcceptanceTests, ParallelForQueuesAllChunksBeyondWarningThreshold)
	{
		ShutdownTaskScheduler();
		FEngineThreadPoolTestGuard Guard;
		ASSERT_TRUE(InitializeTaskScheduler({.NumWorkerThreads = 2, .TaskWarningThreshold = 1}));
		std::atomic<int> Active = 0, Destroyed = 0;
		struct FCapture { std::atomic<int>& Count; ~FCapture() { ++Count; } };
		Tasks::ParallelFor("UnboundedChunks", 3, 1,
			[Capture = std::shared_ptr<FCapture>(new FCapture{Destroyed}), &Active]
			(uint64) { ++Active; --Active; });
		EXPECT_EQ(0, Active.load());
		EXPECT_EQ(1, Destroyed.load());
		const auto Diagnostics = GetTaskSchedulerDiagnostics();
		EXPECT_EQ(2u, Diagnostics.CompletedTaskCount);
		EXPECT_EQ(0u, Diagnostics.CurrentTrackedTaskCount);
	}


}

namespace Durin
{
	TEST(FTaskTests, CompletedValueRetainsMoveOnlyResultThroughErasedHandle)
	{
		const bool SchedulerWasRunning = IsTaskSchedulerRunning();
		int Destroyed = 0;
		auto Delete = [&Destroyed](int* Value) { delete Value; ++Destroyed; };
		auto Task = Tasks::MakeCompletedTask(std::unique_ptr<int, decltype(Delete)>(new int(42), Delete));
		ASSERT_TRUE(Task.IsCompleted());
		auto* Value = Task.GetResult().get();
		Tasks::FTask Erased = std::move(Task);
		EXPECT_FALSE(Task.IsValid());
		EXPECT_TRUE(Erased.IsCompleted());
		ASSERT_EQ(Destroyed, 0);
		EXPECT_EQ(*Value, 42);
		Erased = {};
		EXPECT_EQ(Destroyed, 1);
		EXPECT_EQ(IsTaskSchedulerRunning(), SchedulerWasRunning);
	}
}
