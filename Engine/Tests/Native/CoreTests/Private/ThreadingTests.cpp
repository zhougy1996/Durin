#include "CoreMinimal.h"
#include <gtest/gtest.h>
#include "CoreGlobals.h"
#include "Templates/FunctionWithContext.h"
#include "HAL/PlatformLTS.h"
#include "Threading/QueuedThreadPool.h"
#include "Threading/Mutex.h"
#include "Threading/ParkingLot.h"
#include "Threading/Private/QueuedWorkNode.h"
#include "Threading/Runnable.h"
#include "Threading/RunnableThread.h"
#include "Threading/ThreadEvent.h"

#include <barrier>

namespace Durin
{
	namespace
	{
		class FSignalRunnable final : public FRunnable
		{
		public:
			explicit FSignalRunnable(FThreadEvent& InStartedEvent)
				: StartedEvent(InStartedEvent)
			{
			}

			auto Run() -> uint32 override
			{
				ObservedThreadName = GetCurrentThreadName();
				bObservedWorkerThread = IsInWorkerThread();
				bObservedTaskThread = IsInTaskThread();
				StartedEvent.Trigger();
				return 0;
			}

			FThreadEvent& StartedEvent;
			std::string ObservedThreadName;
			bool bObservedWorkerThread = false;
			bool bObservedTaskThread = false;
		};

		class FCooperativeStopRunnable final : public FRunnable
		{
		public:
			auto Run() -> uint32 override
			{
				StartedEvent.Trigger();
				StopEvent.Wait();
				return 0;
			}

			auto Stop() -> void override
			{
				bStopCalled.store(true, std::memory_order::release);
				StopEvent.Trigger();
			}

			FThreadEvent StartedEvent;
			FThreadEvent StopEvent;
			std::atomic<bool> bStopCalled = false;
		};

		auto EnsureGameThreadForTaskTest() -> void
		{
			if (!GIsGameThreadIdInitialized)
			{
				GGameThreadId = FPlatformLTS::GetCurrentThreadId();
				GIsGameThreadIdInitialized = true;
			}
		}
	} // namespace

	TEST(FFunctionWithContextTests, CopiesAndRawFunctionContextBorrowTheSameMutableTarget)
	{
		auto Counter = [Value = std::make_unique<int>(0)](int Step) mutable { return *Value += Step; };
		using FCallback = TFunctionWithContext<int(int)>;
		static_assert(std::is_trivially_copyable_v<FCallback>);
		FCallback Original = Counter;
		FCallback Copy = Original;
		Original = nullptr;
		EXPECT_FALSE(Original);
		EXPECT_EQ(Copy(2), 2);
		FCallback Rebound(Copy.GetFunction(), Copy.GetContext());
		EXPECT_EQ(Rebound(3), 5);
		EXPECT_EQ(Counter(1), 6);
	}

	TEST(FFunctionWithContextTests, RetainsFreeFunctionAddressWhenPointerVariableChanges)
	{
		auto Pointer = +[](int Value) { return Value + 1; };
		TFunctionWithContext<int(int)> Function = Pointer;
		Pointer = nullptr;
		EXPECT_EQ(Function(4), 5);
	}

	TEST(FParkingLotTests, BorrowsCallbackStateThroughRegistrationAndWake)
	{
		struct FRegister
		{
			FThreadEvent Registering;
			int Calls = 0;

			auto operator()() -> bool
			{
				++Calls;
				Registering.Trigger();
				return true;
			}
		} Register;

		int Key = 0;
		std::atomic<int> WakeCalls = 0;
		std::thread Waiter([&] {
			const auto State = ParkingLot::WaitUntil(&Key, Register,
				std::chrono::steady_clock::now() + std::chrono::seconds(5));
			EXPECT_TRUE(State.bDidWake);
			EXPECT_EQ(WakeCalls.load(), 1);
		});
		Register.Registering.Wait();
		// A temporary move-only visitor is valid for the whole synchronous wake.
		ParkingLot::WakeOne(&Key, [Count = std::make_unique<int>(1), &WakeCalls](ParkingLot::FWakeState Wake) {
			EXPECT_TRUE(Wake.bDidWake);
			WakeCalls.fetch_add(*Count);
		});
		Waiter.join();
		EXPECT_EQ(Register.Calls, 1);
	}

	TEST(FParkingLotTests, AcceptsFunctionCallbacksAndAnEmptyWakeVisitor)
	{
		int Key = 0;
		const auto Skip = +[] { return false; };
		EXPECT_FALSE(ParkingLot::Wait(&Key, *Skip).bDidWait);
		EXPECT_FALSE(ParkingLot::Wait(&Key, Skip).bDidWait);
		const std::function<void(ParkingLot::FWakeState)> Empty;
		ParkingLot::WakeOne(&Key, Empty);
		void (*NullVisitor)(ParkingLot::FWakeState) = nullptr;
		ParkingLot::WakeOne(&Key, NullVisitor);
	}

	TEST(FParkingLotTests, EmptyCallbackViewStillWakesARegisteredThread)
	{
		int Key = 0;
		FThreadEvent Registered;
		std::thread Waiter([&] {
			const auto Result = ParkingLot::WaitUntil(&Key, [&] { Registered.Trigger(); return true; },
				std::chrono::steady_clock::now() + std::chrono::seconds(5));
			EXPECT_TRUE(Result.bDidWake);
		});
		Registered.Wait();
		const TFunctionWithContext<void(ParkingLot::FWakeState)> Empty;
		ParkingLot::WakeOne(&Key, Empty);
		Waiter.join();
	}

	TEST(FParkingLotTests, WakeOneAndWakeAllTakeOnlyRegisteredWaitersAtTheAddress)
	{
		int Keys[2]{};
		const auto Skipped = ParkingLot::Wait(&Keys[0], [] { return false; });
		EXPECT_FALSE(Skipped.bDidWait);
		EXPECT_FALSE(Skipped.bDidWake);
		std::atomic<int> Registered = 0;
		std::array<ParkingLot::FWaitState, 4> Results{};
		std::array<std::thread, 4> Waiters;
		const auto Deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
		for (size_t Index = 0; Index < Waiters.size(); ++Index)
			Waiters[Index] = std::thread([&, Index] {
				Results[Index] = ParkingLot::WaitUntil(&Keys[Index == 3], [&] { ++Registered; return true; }, Deadline);
			});
		while (Registered.load() != 4 && std::chrono::steady_clock::now() < Deadline)
			std::this_thread::yield();
		EXPECT_TRUE(ParkingLot::WakeOne(&Keys[0]).bDidWake);
		EXPECT_EQ(ParkingLot::WakeAll(&Keys[0]), 2u);
		bool CallbackSawEmpty = false;
		ParkingLot::WakeOne(&Keys[0], [&](ParkingLot::FWakeState Wake) { CallbackSawEmpty = !Wake.bDidWake; });
		EXPECT_TRUE(CallbackSawEmpty);
		EXPECT_EQ(ParkingLot::WakeAll(&Keys[1]), 1u);
		for (auto& Waiter : Waiters) Waiter.join();
		for (auto Result : Results) EXPECT_TRUE(Result.bDidWait && Result.bDidWake);
	}

	TEST(FParkingLotTests, WakeStateReportsRemainingWaitersAfterDequeue)
	{
		int Key = 0;
		std::array<FThreadEvent, 2> Registering;
		std::array<std::thread, 2> Threads;
		for (size_t Index = 0; Index < Threads.size(); ++Index)
		{
			Threads[Index] = std::thread([&, Index] {
				const auto Result = ParkingLot::WaitUntil(&Key, [&] { Registering[Index].Trigger(); return true; },
					std::chrono::steady_clock::now() + std::chrono::seconds(5));
				EXPECT_TRUE(Result.bDidWake);
			});
			Registering[Index].Wait();
		}
		static_assert(std::is_same_v<decltype(ParkingLot::WakeOne(&Key)), ParkingLot::FWakeState>);
		static_assert(std::is_void_v<decltype(ParkingLot::WakeOne(&Key, nullptr))>);
		auto Wake = ParkingLot::WakeOne(&Key);
		EXPECT_TRUE(Wake.bDidWake);
		EXPECT_TRUE(Wake.bHasWaitingThreads);
		Wake = ParkingLot::WakeOne(&Key);
		EXPECT_TRUE(Wake.bDidWake);
		EXPECT_FALSE(Wake.bHasWaitingThreads);
		Wake = ParkingLot::WakeOne(&Key);
		EXPECT_FALSE(Wake.bDidWake);
		EXPECT_FALSE(Wake.bHasWaitingThreads);
		for (auto& Thread : Threads) Thread.join();
	}

	TEST(FParkingLotTests, TimeoutAndWakeAgreeOnWhoRemovedTheWaiter)
	{
		using FClock = std::chrono::steady_clock;
		int Key = 0;
		for (int Round = 0; Round < 36; ++Round)
		{
			FThreadEvent Registering;
			ParkingLot::FWaitState Result;
			const auto Deadline = FClock::now() + std::chrono::milliseconds(3);
			std::thread Waiter([&] {
				Result = ParkingLot::WaitUntil(&Key, [&] { Registering.Trigger(); return true; }, Deadline);
			});
			Registering.Wait();
			if (Round % 3 == 1) std::this_thread::sleep_until(Deadline);
			if (Round % 3 == 2) Waiter.join(); // Timeout wins before this address is reused.
			const bool Woken = Round % 2 ? ParkingLot::WakeOne(&Key).bDidWake : ParkingLot::WakeAll(&Key) == 1;
			if (Waiter.joinable()) Waiter.join();
			EXPECT_TRUE(Result.bDidWait);
			EXPECT_EQ(Result.bDidWake, Woken);
			EXPECT_FALSE(ParkingLot::WakeOne(&Key).bDidWake);
		}
	}

	TEST(FParkingLotTests, DequeuedWaiterPastItsDeadlineCanImmediatelyReuseItsNode)
	{
		using FClock = std::chrono::steady_clock;
		int Key = 0;
		FThreadEvent Registered;
		ParkingLot::FWaitState First, Next;
		auto Deadline = FClock::time_point{};
		std::thread Waiter([&] {
			Deadline = FClock::now() + std::chrono::milliseconds(100);
			First = ParkingLot::WaitUntil(&Key, [&] { Registered.Trigger(); return true; }, Deadline);
			Next = ParkingLot::WaitUntil(&Key, [] { return true; }, FClock::now());
		});
		Registered.Wait();
		ParkingLot::WakeOne(&Key, [&](ParkingLot::FWakeState Wake) {
			EXPECT_TRUE(Wake.bDidWake);
			std::this_thread::sleep_until(Deadline + std::chrono::milliseconds(5));
		});
		Waiter.join();
		EXPECT_TRUE(First.bDidWait && First.bDidWake);
		EXPECT_TRUE(Next.bDidWait);
		EXPECT_FALSE(Next.bDidWake);
		EXPECT_EQ(ParkingLot::WakeAll(&Key), 0u);
	}

	TEST(FParkingLotTests, ThrowingWakeCallbackStillSignalsTheDetachedThread)
	{
		int Key = 0;
		FThreadEvent Registered;
		ParkingLot::FWaitState Result;
		std::thread Waiter([&] {
			Result = ParkingLot::Wait(&Key, [&] { Registered.Trigger(); return true; });
		});
		Registered.Wait();
		EXPECT_THROW(ParkingLot::WakeOne(&Key, [](ParkingLot::FWakeState) { throw std::runtime_error("wake callback"); }),
			std::runtime_error);
		Waiter.join();
		EXPECT_TRUE(Result.bDidWake);
	}

	TEST(FParkingLotTests, ThreadExitCanParkAfterTheCachedWaiterIsDestroyed)
	{
		int Key = 0;
		FThreadEvent Exiting;
		ParkingLot::FWaitState Result;
		struct FParkOnExit
		{
			int& Key;
			FThreadEvent& Exiting;
			ParkingLot::FWaitState& Result;
			~FParkOnExit()
			{
				Result = ParkingLot::Wait(&Key, [&] { Exiting.Trigger(); return true; });
			}
		};
		std::thread Waiter([&] {
			// Construct first so this destructor runs after the ParkingLot TLS destructor.
			thread_local FParkOnExit OnExit{Key, Exiting, Result};
			auto TimedOut = ParkingLot::WaitUntil(&Key, [] { return true; }, std::chrono::steady_clock::now());
			EXPECT_TRUE(TimedOut.bDidWait && !TimedOut.bDidWake);
		});
		Exiting.Wait();
		EXPECT_EQ(ParkingLot::WakeAll(&Key), 1u);
		Waiter.join();
		EXPECT_TRUE(Result.bDidWake);
	}

	TEST(FMutexTests, SupportsInitialOwnershipTryLockAndStandardGuards)
	{
		static_assert(sizeof(FMutex) == 1);
		FMutex Mutex(AcquireLock);
		EXPECT_TRUE(Mutex.IsLocked());
		EXPECT_FALSE(Mutex.TryLock());
		Mutex.Unlock();
		EXPECT_FALSE(Mutex.IsLocked());
		{
			std::unique_lock Guard(Mutex, std::try_to_lock);
			EXPECT_TRUE(Guard.owns_lock());
		}
		EXPECT_TRUE(Mutex.TryLock());
		Mutex.Unlock();
	}

	TEST(FMutexTests, ContendingWaitersDrainAfterOneReleaseAcrossRepeatedWaves)
	{
		constexpr int WorkerCount = 8;
		constexpr int Waves = 64;
		FMutex Mutex;
		std::barrier Start(WorkerCount + 1), Attempted(WorkerCount + 1), Finished(WorkerCount + 1);
		int ProtectedCount = 0;
		std::array<std::thread, WorkerCount> Threads;
		for (auto& Thread : Threads)
		{
			Thread = std::thread([&] {
				for (int Wave = 0; Wave < Waves; ++Wave)
				{
					Start.arrive_and_wait();
					EXPECT_FALSE(Mutex.TryLock());
					Attempted.arrive_and_wait();
					{
						std::lock_guard Guard(Mutex);
						const int Before = ProtectedCount;
						std::this_thread::yield();
						ProtectedCount = Before + 1;
					}
					Finished.arrive_and_wait();
				}
			});
		}
		for (int Wave = 0; Wave < Waves; ++Wave)
		{
			Mutex.Lock();
			Start.arrive_and_wait();
			Attempted.arrive_and_wait();
			// Alternate release racing the park decision with time for waiters to queue.
			if (Wave % 2) std::this_thread::sleep_for(std::chrono::milliseconds(1));
			Mutex.Unlock();
			Finished.arrive_and_wait();
			EXPECT_EQ(ProtectedCount, (Wave + 1) * WorkerCount);
		}
		for (auto& Thread : Threads) Thread.join();
		EXPECT_FALSE(Mutex.IsLocked());
	}

	TEST(FMutexTests, NewContenderRacesTheLastWaiterAcrossRepeatedReleases)
	{
		FMutex Mutex;
		std::barrier Start(3), Finish(3);
		int Acquisitions = 0;
		auto Compete = [&](bool ArriveLate) {
			for (int Round = 0; Round < 64; ++Round)
			{
				Start.arrive_and_wait();
				if (ArriveLate)
				{
					// Start contending as the owner unlocks or the first waiter takes over.
					while (Mutex.IsLocked()) std::this_thread::yield();
				}
				{
					std::lock_guard Guard(Mutex);
					++Acquisitions;
				}
				Finish.arrive_and_wait();
			}
		};
		std::thread First(Compete, false), Late(Compete, true);
		for (int Round = 0; Round < 64; ++Round)
		{
			Mutex.Lock();
			Start.arrive_and_wait();
			std::this_thread::sleep_for(std::chrono::milliseconds(1));
			Mutex.Unlock();
			Finish.arrive_and_wait();
		}
		First.join();
		Late.join();
		EXPECT_EQ(Acquisitions, 128);
	}

	TEST(FQueuedThreadPoolTests, ExecutionNodeHasOneShotMembershipAcrossPools)
	{
		EnsureGameThreadForTaskTest();
		struct FNode final : Private::FQueuedWorkNode
		{
			auto Execute() -> void override { ++Runs; }
			auto Discard() -> void override { ++Discards; }
			auto GetName() const -> const char* override { return "DirectExecutionNode"; }
			std::atomic<uint32> Runs = 0, Discards = 0;
		};
		FQueuedThreadPool Pool, Other;
		ASSERT_TRUE(Pool.Create(1)); ASSERT_TRUE(Other.Create(1));
		FThreadEvent Started, Release;
		ASSERT_TRUE(Pool.Enqueue("NodeMembershipBlocker", [&] { Started.Trigger(); Release.WaitFor(2); }));
		ASSERT_TRUE(Started.WaitFor(1));
		auto Node = MakeRefCount<FNode>();
		ASSERT_TRUE(Pool.EnqueueNode(Node, EQueuedWorkPriority::Normal));
		EXPECT_FALSE(Pool.EnqueueNode(Node, EQueuedWorkPriority::High));
		EXPECT_FALSE(Other.EnqueueNode(Node, EQueuedWorkPriority::Normal));
		EXPECT_FALSE(Other.TryExecuteNode(Node));
		EXPECT_TRUE(Pool.TryExecuteNode(Node));
		EXPECT_FALSE(Pool.TryExecuteNode(Node));
		EXPECT_FALSE(Pool.EnqueueNode(Node, EQueuedWorkPriority::Normal));
		Release.Trigger();
		EXPECT_TRUE(Pool.WaitForIdle());
		EXPECT_EQ(Node->Runs.load(), 1u);
		EXPECT_EQ(Node->Discards.load(), 0u);
	}

	TEST(FQueuedThreadPoolTests, CompetingClaimsExecuteLiveNodeOnceAndPreserveQueueOrder)
	{
		EnsureGameThreadForTaskTest();
		struct FNode final : Private::FQueuedWorkNode
		{
			FNode(std::vector<int>& InOrder, int InIndex) : Order(InOrder), Index(InIndex) {}
			auto Execute() -> void override { std::lock_guard Lock(Mutex); Order.push_back(Index); }
			auto Discard() -> void override { ADD_FAILURE() << "Unexpected discard"; }
			auto GetName() const -> const char* override { return "OrderedNode"; }
			std::mutex Mutex;
			std::vector<int>& Order;
			int Index;
		};
		FThreadEvent Started, Release, StartClaim;
		std::vector<int> Order;
		FQueuedThreadPool Pool;
		ASSERT_TRUE(Pool.Create(1));
		ASSERT_TRUE(Pool.Enqueue("Hold worker", [&] { Started.Trigger(); Release.Wait(); }));
		Started.Wait();
		std::array<TRefCountPtr<FNode>, 4> Nodes;
		for (int Index = 0; Index < 4; ++Index)
		{
			Nodes[Index] = MakeRefCount<FNode>(Order, Index);
			EXPECT_TRUE(Pool.EnqueueNode(Nodes[Index], EQueuedWorkPriority::Normal));
		}
		bool OtherClaimed = false;
		std::thread Other([&] { StartClaim.Wait(); OtherClaimed = Pool.TryExecuteNode(Nodes[1]); });
		StartClaim.Trigger();
		const bool Claimed = Pool.TryExecuteNode(Nodes[1]);
		Other.join();
		EXPECT_NE(Claimed, OtherClaimed);
		EXPECT_FALSE(Pool.TryExecuteNode(Nodes[1]));
		EXPECT_TRUE(Pool.TryExecuteNode(Nodes[3]));
		EXPECT_TRUE(Pool.TryExecuteNode(Nodes[0]));
		EXPECT_EQ(Pool.GetNumQueuedTasks(), 1u);
		Release.Trigger();
		EXPECT_TRUE(Pool.WaitForIdle());
		EXPECT_EQ(Order, (std::vector<int>{1, 3, 0, 2}));
	}

	TEST(FQueuedThreadPoolTests, QueueOwnsDetachedNodeThroughExecutionAndFinalRelease)
	{
		struct FDetachedNode final : Private::FQueuedWorkNode
		{
			explicit FDetachedNode(std::vector<int>& InOrder) : Order(InOrder) {}
			~FDetachedNode() override { Order.push_back(2); }
			auto Execute() -> void override { Order.push_back(1); }
			auto Discard() -> void override { ADD_FAILURE() << "Unexpected discard"; }
			auto GetName() const -> const char* override { return "DetachedNode"; }
			std::vector<int>& Order;
		};
		std::vector<int> Order;
		FThreadEvent Release;
		FQueuedThreadPool Pool;
		ASSERT_TRUE(Pool.Create(1));
		ASSERT_TRUE(Pool.Enqueue("Hold worker", [&] { Release.Wait(); }));
		{
			auto Node = MakeRefCount<FDetachedNode>(Order);
			EXPECT_TRUE(Pool.EnqueueNode(Node, EQueuedWorkPriority::Normal));
		}
		EXPECT_TRUE(Order.empty());
		Release.Trigger();
		Pool.Destroy(true);
		EXPECT_EQ(Order, (std::vector<int>{1, 2}));
	}

	TEST(FQueuedThreadPoolTests, ShutdownDiscardsCallbackAndReleasesCaptureOutsideQueueLock)
	{
		EnsureGameThreadForTaskTest();
		FQueuedThreadPool Pool;
		ASSERT_TRUE(Pool.Create(1));
		FThreadEvent Started, Release, DiscardEntered;
		ASSERT_TRUE(Pool.Enqueue("ShutdownBlocker", [&] { Started.Trigger(); Release.WaitFor(2); }));
		ASSERT_TRUE(Started.WaitFor(1));
		std::atomic<uint32> Runs = 0, Discards = 0, Destructions = 0;
		auto Owner = std::shared_ptr<int>(new int(5), [&](int* Value) {
			EXPECT_EQ(Pool.GetNumQueuedTasks(), 0u);
			++Destructions; delete Value;
		});
		std::weak_ptr<int> WeakOwner = Owner;
		EXPECT_TRUE(Pool.Enqueue("ShutdownQueueNode", [&, Capture = std::move(Owner)] { ++Runs; },
			[&] { ++Discards; DiscardEntered.Trigger(); }));
		std::thread Shutdown([&] { Pool.Destroy(false); });
		EXPECT_TRUE(DiscardEntered.WaitFor(1));
		Release.Trigger(); Shutdown.join();
		EXPECT_EQ(Runs.load(), 0u);
		EXPECT_EQ(Discards.load(), 1u);
		EXPECT_EQ(Destructions.load(), 1u);
		EXPECT_TRUE(WeakOwner.expired());
	}

	TEST(FThreadEventTests, StartsUnsignaledAndWakesAfterTrigger)
	{
		FThreadEvent Event;

		EXPECT_FALSE(Event.IsTriggered());
		EXPECT_FALSE(Event.WaitFor(0.001));

		Event.Trigger();

		EXPECT_TRUE(Event.IsTriggered());
		EXPECT_TRUE(Event.WaitFor(0.001));
	}

	TEST(FThreadEventTests, ResetReturnsEventToUnsignaledState)
	{
		FThreadEvent Event;
		Event.Trigger();

		ASSERT_TRUE(Event.IsTriggered());

		Event.Reset();

		EXPECT_FALSE(Event.IsTriggered());
		EXPECT_FALSE(Event.WaitFor(0.001));
	}

	TEST(FRunnableThreadTests, UnregisteredThreadsHaveNamesBeforeGameThreadRegistration)
	{
		const bool WasInitialized = GIsGameThreadIdInitialized;
		GIsGameThreadIdInitialized = false;
		std::thread Caller([] {
			EXPECT_STREQ(GetCurrentThreadName(), "Unknown");
			EXPECT_EQ(GetCurrentThreadRole(), EThreadRole::Unknown);
		});
		Caller.join();
		GIsGameThreadIdInitialized = WasInitialized;
	}

	TEST(FRunnableThreadTests, ReportsThreadNameAndWorkerRole)
	{
		FThreadEvent StartedEvent;
		FSignalRunnable Runnable(StartedEvent);
		std::unique_ptr<FRunnableThread> Thread(FRunnableThread::Create(&Runnable, "ThreadingTestWorker", 0, EThreadPriority::Normal, EThreadRole::WorkerThread));

		ASSERT_NE(Thread, nullptr);
		ASSERT_TRUE(StartedEvent.WaitFor(1.0));
		Thread->WaitForCompletion();

		EXPECT_STREQ("ThreadingTestWorker", Runnable.ObservedThreadName.c_str());
		EXPECT_TRUE(Runnable.bObservedWorkerThread);
		EXPECT_TRUE(Runnable.bObservedTaskThread);
		EXPECT_EQ(EThreadRole::WorkerThread, Thread->GetThreadRole());
		EXPECT_NE(0u, Thread->GetThreadId());
	}

	TEST(FRunnableThreadTests, KillRequestsCooperativeStopAndWaits)
	{
		FCooperativeStopRunnable Runnable;
		std::unique_ptr<FRunnableThread> Thread(FRunnableThread::Create(&Runnable, "ThreadingTestStop", 0, EThreadPriority::Normal, EThreadRole::WorkerThread));

		ASSERT_NE(Thread, nullptr);
		ASSERT_TRUE(Runnable.StartedEvent.WaitFor(1.0));

		Thread->Kill(true);

		EXPECT_TRUE(Runnable.bStopCalled.load(std::memory_order::acquire));
	}

	TEST(FRunnableThreadTests, WaitForCompletionJoinsNaturallyFinishedThread)
	{
		FThreadEvent StartedEvent;
		FSignalRunnable Runnable(StartedEvent);
		std::unique_ptr<FRunnableThread> Thread(FRunnableThread::Create(&Runnable, "ThreadingTestJoin", 0, EThreadPriority::Normal, EThreadRole::WorkerThread));

		ASSERT_NE(Thread, nullptr);
		ASSERT_TRUE(StartedEvent.WaitFor(1.0));

		Thread->WaitForCompletion();
		Thread->WaitForCompletion();

		EXPECT_TRUE(Runnable.bObservedWorkerThread);
	}

	TEST(FRunnableThreadTests, DestructionCooperativelyStopsJoinableThread)
	{
		FCooperativeStopRunnable Runnable;
		std::unique_ptr<FRunnableThread> Thread(FRunnableThread::Create(&Runnable, "ThreadingTestDestructor", 0, EThreadPriority::Normal, EThreadRole::WorkerThread));

		ASSERT_NE(Thread, nullptr);
		ASSERT_TRUE(Runnable.StartedEvent.WaitFor(1.0));

		Thread.reset();

		EXPECT_TRUE(Runnable.bStopCalled.load(std::memory_order::acquire));
	}

	TEST(FRunnableThreadTests, RejectsUnsupportedStackSizeAndPriority)
	{
		FThreadEvent StartedEvent;
		FSignalRunnable Runnable(StartedEvent);

		std::unique_ptr<FRunnableThread> StackThread(FRunnableThread::Create(&Runnable, "UnsupportedStack", 64 * 1024, EThreadPriority::Normal, EThreadRole::WorkerThread));
		std::unique_ptr<FRunnableThread> PriorityThread(FRunnableThread::Create(&Runnable, "UnsupportedPriority", 0, EThreadPriority::AboveNormal, EThreadRole::WorkerThread));

		EXPECT_EQ(nullptr, StackThread);
		EXPECT_EQ(nullptr, PriorityThread);
		EXPECT_FALSE(StartedEvent.IsTriggered());
	}

	TEST(FQueuedThreadPoolTests, StartsFixedWorkersAndShutsDownEmpty)
	{
		FQueuedThreadPool Pool;

		ASSERT_TRUE(Pool.Create(2, "QueuedPoolEmpty"));
		EXPECT_TRUE(Pool.IsRunning());
		EXPECT_EQ(2u, Pool.GetNumThreads());
		EXPECT_EQ(0u, Pool.GetNumQueuedTasks());

		Pool.Destroy(true);

		EXPECT_FALSE(Pool.IsRunning());
		EXPECT_EQ(0u, Pool.GetNumThreads());
	}

	TEST(FQueuedThreadPoolTests, PartialWorkerCreationFailureCleansUpAndAllowsReuse)
	{
		FQueuedThreadPool Pool;

		EXPECT_FALSE(Pool.Create(3, "QueuedPoolPartialFailure", 1));
		EXPECT_FALSE(Pool.IsRunning());
		EXPECT_EQ(0u, Pool.GetNumThreads());

		ASSERT_TRUE(Pool.Create(1, "QueuedPoolRecovered"));
		Pool.Destroy(true);
	}

	TEST(FQueuedThreadPoolTests, SubmittedTasksRunOnWorkerThreads)
	{
		FQueuedThreadPool Pool;
		ASSERT_TRUE(Pool.Create(1, "QueuedPoolRoles"));

		FThreadEvent TaskFinished;
		std::atomic<bool> bObservedWorkerThread = false;
		std::atomic<bool> bObservedTaskThread = false;
		std::string ObservedThreadName;
		std::mutex ObservedThreadNameMutex;

		ASSERT_TRUE(Pool.Enqueue("ObserveWorkerRole", [&]() {
			bObservedWorkerThread.store(IsInWorkerThread(), std::memory_order::release);
			bObservedTaskThread.store(IsInTaskThread(), std::memory_order::release);
			{
				std::lock_guard Lock(ObservedThreadNameMutex);
				ObservedThreadName = GetCurrentThreadName();
			}
			TaskFinished.Trigger();
		}));

		ASSERT_TRUE(TaskFinished.WaitFor(1.0));
		Pool.WaitForIdle();
		Pool.Destroy(true);

		EXPECT_TRUE(bObservedWorkerThread.load(std::memory_order::acquire));
		EXPECT_TRUE(bObservedTaskThread.load(std::memory_order::acquire));
		std::lock_guard Lock(ObservedThreadNameMutex);
		EXPECT_EQ("QueuedPoolRoles-0", ObservedThreadName);
	}

	TEST(FQueuedThreadPoolTests, ManyTasksCompleteAfterWaitForIdle)
	{
		FQueuedThreadPool Pool;
		ASSERT_TRUE(Pool.Create(4, "QueuedPoolMany"));

		constexpr uint32 TaskCount = 128;
		std::atomic<uint32> CompletedTaskCount = 0;

		for (uint32 TaskIndex = 0; TaskIndex < TaskCount; ++TaskIndex)
		{
			ASSERT_TRUE(Pool.Enqueue("CountTask", [&]() {
				CompletedTaskCount.fetch_add(1, std::memory_order::acq_rel);
			}));
		}

		Pool.WaitForIdle();
		Pool.Destroy(true);

		EXPECT_EQ(TaskCount, CompletedTaskCount.load(std::memory_order::acquire));
	}

	TEST(FQueuedThreadPoolTests, MultipleProducerThreadsCanEnqueueConcurrently)
	{
		FQueuedThreadPool Pool;
		ASSERT_TRUE(Pool.Create(4, "QueuedPoolProducers"));

		constexpr uint32 ProducerCount = 4;
		constexpr uint32 TasksPerProducer = 32;
		std::atomic<uint32> AcceptedTaskCount = 0;
		std::atomic<uint32> CompletedTaskCount = 0;
		std::vector<std::thread> Producers;

		for (uint32 ProducerIndex = 0; ProducerIndex < ProducerCount; ++ProducerIndex)
		{
			Producers.emplace_back([&]() {
				for (uint32 TaskIndex = 0; TaskIndex < TasksPerProducer; ++TaskIndex)
				{
					if (Pool.Enqueue("ConcurrentTask", [&]() {
							CompletedTaskCount.fetch_add(1, std::memory_order::acq_rel);
						}))
					{
						AcceptedTaskCount.fetch_add(1, std::memory_order::acq_rel);
					}
				}
			});
		}

		for (std::thread& Producer : Producers)
		{
			Producer.join();
		}

		Pool.WaitForIdle();
		Pool.Destroy(true);

		EXPECT_EQ(ProducerCount * TasksPerProducer, AcceptedTaskCount.load(std::memory_order::acquire));
		EXPECT_EQ(AcceptedTaskCount.load(std::memory_order::acquire), CompletedTaskCount.load(std::memory_order::acquire));
	}

	TEST(FQueuedThreadPoolTests, DestroyTrueDrainsPendingWork)
	{
		FQueuedThreadPool Pool;
		ASSERT_TRUE(Pool.Create(1, "QueuedPoolDrain"));

		constexpr uint32 TaskCount = 16;
		std::atomic<uint32> CompletedTaskCount = 0;

		for (uint32 TaskIndex = 0; TaskIndex < TaskCount; ++TaskIndex)
		{
			ASSERT_TRUE(Pool.Enqueue("DrainTask", [&]() {
				CompletedTaskCount.fetch_add(1, std::memory_order::acq_rel);
			}));
		}

		Pool.Destroy(true);

		EXPECT_FALSE(Pool.IsRunning());
		EXPECT_EQ(TaskCount, CompletedTaskCount.load(std::memory_order::acquire));
		EXPECT_FALSE(Pool.Enqueue("RejectedAfterDrain", []() {}));
	}

	TEST(FQueuedThreadPoolTests, StopAcceptingWorkRejectsNewTasksAndDrainsAcceptedTasks)
	{
		FQueuedThreadPool Pool;
		ASSERT_TRUE(Pool.Create(1, "QueuedPoolQuiesce"));

		std::atomic<uint32> CompletedTaskCount = 0;
		for (uint32 TaskIndex = 0; TaskIndex < 8; ++TaskIndex)
		{
			ASSERT_TRUE(Pool.Enqueue("AcceptedBeforeQuiesce", [&]() {
				CompletedTaskCount.fetch_add(1, std::memory_order_acq_rel);
			}));
		}

		Pool.StopAcceptingWork();
		EXPECT_FALSE(Pool.IsRunning());
		EXPECT_FALSE(Pool.Enqueue("RejectedAfterQuiesce", []() {}));
		Pool.WaitForIdle();
		EXPECT_EQ(8u, CompletedTaskCount.load(std::memory_order_acquire));
		Pool.Destroy(true);
	}

	TEST(FQueuedThreadPoolTests, DestroyFalseDiscardsQueuedWorkAndRejectsLaterWork)
	{
		FQueuedThreadPool Pool;
		ASSERT_TRUE(Pool.Create(1, "QueuedPoolDiscard"));

		FThreadEvent BlockingTaskStarted;
		FThreadEvent ReleaseBlockingTask;
		std::atomic<uint32> ExecutedTaskCount = 0;

		ASSERT_TRUE(Pool.Enqueue("BlockingTask", [&]() {
			ExecutedTaskCount.fetch_add(1, std::memory_order::acq_rel);
			BlockingTaskStarted.Trigger();
			ReleaseBlockingTask.Wait();
		}));

		ASSERT_TRUE(BlockingTaskStarted.WaitFor(1.0));

		constexpr uint32 QueuedTaskCount = 8;
		for (uint32 TaskIndex = 0; TaskIndex < QueuedTaskCount; ++TaskIndex)
		{
			ASSERT_TRUE(Pool.Enqueue("DiscardedTask", [&]() {
				ExecutedTaskCount.fetch_add(1, std::memory_order::acq_rel);
			}));
		}

		std::thread DestroyThread([&]() {
			Pool.Destroy(false);
		});

		while (Pool.IsRunning())
		{
			std::this_thread::yield();
		}

		EXPECT_FALSE(Pool.Enqueue("RejectedDuringDestroy", []() {}));
		ReleaseBlockingTask.Trigger();
		DestroyThread.join();

		EXPECT_FALSE(Pool.IsRunning());
		EXPECT_EQ(1u, ExecutedTaskCount.load(std::memory_order::acquire));
		EXPECT_FALSE(Pool.Enqueue("RejectedAfterDestroy", []() {}));
	}

	TEST(FQueuedThreadPoolTests, DestroyFalseInvokesDiscardCallbackExactlyOnce)
	{
		FQueuedThreadPool Pool;
		ASSERT_TRUE(Pool.Create(1, "QueuedPoolDiscardCallback"));

		FThreadEvent BlockingTaskStarted;
		FThreadEvent ReleaseBlockingTask;
		std::atomic<uint32> DiscardCount = 0;
		ASSERT_TRUE(Pool.Enqueue("BlockingTask", [&]() {
			BlockingTaskStarted.Trigger();
			ReleaseBlockingTask.Wait();
		}));
		ASSERT_TRUE(BlockingTaskStarted.WaitFor(1.0));

		ASSERT_TRUE(Pool.Enqueue("DiscardedTask", []() {}, [Count = std::make_unique<uint32>(1), &DiscardCount]() {
			DiscardCount.fetch_add(*Count, std::memory_order::acq_rel);
		}));

		std::thread DestroyThread([&]() {
			Pool.Destroy(false);
		});
		while (Pool.IsRunning())
		{
			std::this_thread::yield();
		}

		ReleaseBlockingTask.Trigger();
		DestroyThread.join();

		EXPECT_EQ(1u, DiscardCount.load(std::memory_order::acquire));
	}

	TEST(FQueuedThreadPoolTests, CallableExceptionRestoresIdleBookkeeping)
	{
		FQueuedThreadPool Pool;
		ASSERT_TRUE(Pool.Create(1, "QueuedPoolException"));

		ASSERT_TRUE(Pool.Enqueue("ThrowingWork", []() {
			throw std::runtime_error("queued failure");
		}));

		EXPECT_TRUE(Pool.WaitForIdle());
		Pool.Destroy(true);
	}

	TEST(FQueuedThreadPoolTests, WorkerIdleWaitOnSamePoolIsRejected)
	{
		FQueuedThreadPool Pool;
		ASSERT_TRUE(Pool.Create(1, "QueuedPoolWorkerIdleWait"));

		FThreadEvent TaskFinished;
		std::atomic<bool> bWaitResult = true;
		ASSERT_TRUE(Pool.Enqueue("WorkerIdleWait", [&]() {
			bWaitResult.store(Pool.WaitForIdle(), std::memory_order::release);
			TaskFinished.Trigger();
		}));

		ASSERT_TRUE(TaskFinished.WaitFor(1.0));
		EXPECT_FALSE(bWaitResult.load(std::memory_order::acquire));
		Pool.Destroy(true);
	}

	TEST(FQueuedThreadPoolTests, WaitForIdleReturnsForIdleRunningPool)
	{
		FQueuedThreadPool Pool;
		ASSERT_TRUE(Pool.Create(2, "QueuedPoolIdle"));

		EXPECT_TRUE(Pool.WaitForIdle());
		EXPECT_TRUE(Pool.IsRunning());

		Pool.Destroy(true);
	}

}
