#include "Tasks/LocalTaskQueue.h"
#include "Tasks/Private/LowLevelTask.h"

#include <barrier>
#include <gtest/gtest.h>

namespace Durin::LowLevelTasks
{
	TEST(FLocalTaskQueueTests, FullLaneRecoversAcrossWrapsAndPreservesBothEnds)
	{
		FWorkStealingQueue Queue;
		constexpr size_t Capacity = FWorkStealingQueue::Capacity;
		auto Items = std::make_unique<FTask[]>(Capacity + 1);
		for (size_t Round = 0; Round < 4; ++Round)
		{
			for (size_t Index = 0; Index < Capacity; ++Index)
				ASSERT_TRUE(Queue.Push(&Items[Index]));
			EXPECT_FALSE(Queue.Push(&Items[Capacity]));
			ASSERT_EQ(&Items[0], Queue.Steal());
			ASSERT_TRUE(Queue.Push(&Items[Capacity]));
			ASSERT_EQ(&Items[Capacity], Queue.Pop());
			for (size_t Index = 1; Index < Capacity; ++Index)
				ASSERT_EQ(&Items[Index], Queue.Steal());
			EXPECT_EQ(nullptr, Queue.Pop());
			EXPECT_EQ(nullptr, Queue.Steal());
		}
	}

	TEST(FLocalTaskQueueTests, OwnerAndThiefClaimLastItemExactlyOnce)
	{
		FWorkStealingQueue Queue;
		FTask Item;
		FTask* Stolen = nullptr;
		constexpr int Rounds = 1024;
		std::barrier Phase(2);
		std::thread Thief([&] {
			for (int Round = 0; Round < Rounds; ++Round)
			{
				Phase.arrive_and_wait();
				Stolen = Queue.Steal();
				Phase.arrive_and_wait();
			}
		});
		for (int Round = 0; Round < Rounds; ++Round)
		{
			EXPECT_TRUE(Queue.Push(&Item));
			Phase.arrive_and_wait();
			auto* Owned = Queue.Pop();
			Phase.arrive_and_wait();
			EXPECT_TRUE((Owned == &Item && !Stolen) || (!Owned && Stolen == &Item));
		}
		Thief.join();
		EXPECT_EQ(nullptr, Queue.Steal());
	}

	TEST(FLocalTaskQueueTests, StealingRespectsPriorityAndBackgroundEligibility)
	{
		using enum Tasks::ETaskPriority;
		FLocalTaskQueue Queue;
		FTask HighTask, NormalTask, BackgroundTask, LowTask;
		ASSERT_TRUE(Queue.TryEnqueue(&LowTask, static_cast<size_t>(BackgroundLow)));
		ASSERT_TRUE(Queue.TryEnqueue(&NormalTask, static_cast<size_t>(Normal)));
		ASSERT_TRUE(Queue.TryEnqueue(&BackgroundTask, static_cast<size_t>(BackgroundHigh)));
		ASSERT_TRUE(Queue.TryEnqueue(&HighTask, static_cast<size_t>(High)));
		EXPECT_EQ(&HighTask, Queue.Steal(false));
		EXPECT_EQ(&NormalTask, Queue.Steal(false));
		EXPECT_EQ(nullptr, Queue.Steal(false));
		EXPECT_EQ(&BackgroundTask, Queue.Steal(true));
		EXPECT_EQ(&LowTask, Queue.Steal(true));
		EXPECT_EQ(nullptr, Queue.Steal(true));
	}
}
