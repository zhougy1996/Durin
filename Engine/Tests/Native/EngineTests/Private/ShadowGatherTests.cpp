#include "CoreMinimal.h"
#include "NativeTaskEnvironment.h"
#include "Renderers/SceneVisibility.h"
#include "Rendering/ParallelMeshBatchProvider.h"
#include "SceneInfo.h"
#include "Tasks/TaskScheduler.h"
#include "Threading/ThreadEvent.h"
#include <gtest/gtest.h>

namespace Durin
{
	namespace
	{
		struct FShadowProvider final : FParallelMeshBatchProvider
		{
			mutable std::atomic<uint32> Visits = 0;
			auto GetLocalBounds() const -> FBox override { return FBox(FVector3(-1.0), FVector3(1.0)); }
			void CollectMeshBatches(const FMeshCollectionContext&, FMeshBatchCollector&) const override { ++Visits; }
		};
	}

	TEST(FShadowGatherTests, FallsBackInlineWithoutScheduler)
	{
		ASSERT_FALSE(IsTaskSchedulerRunning());
		auto Proxy = std::make_shared<FShadowProvider>();
		FPrimitiveSceneInfo Info(FPrimitiveComponentId(1), Proxy, FMatrix(1.0));
		FSceneView View;
		FShadowCasterPacket Packet(View, {&Info}, EShadowGatherPolicy::Tasks);
		EXPECT_FALSE(Packet.Ready.IsValid());
		EXPECT_TRUE(Packet.bSucceeded);
		EXPECT_EQ(Packet.Selection.BuildRequests.size(), 1u);
		EXPECT_EQ(Proxy->Visits.load(), 1u);
	}

	TEST(FShadowGatherTests, ShutdownDrainsPendingCascade)
	{
		ASSERT_FALSE(IsTaskSchedulerRunning());
		auto Proxy = std::make_shared<FShadowProvider>();
		FPrimitiveSceneInfo Info(FPrimitiveComponentId(1), Proxy, FMatrix(1.0));
		FSceneView View;
		FThreadEvent Started;
		std::optional<Testing::FScopedTaskEnvironment> Scheduler(
			std::in_place, Testing::FTaskEnvironmentOptions{.Workers = 1});
		auto Blocker = Tasks::Launch("Hold worker until scheduler closes admission", [&] {
			Started.Trigger();
			while (IsTaskSchedulerRunning()) std::this_thread::yield();
		});
		Started.Wait();
		FShadowCasterPacket Packet(View, {&Info}, EShadowGatherPolicy::Tasks);
		EXPECT_TRUE(Packet.Ready.IsValid());
		EXPECT_FALSE(Packet.Ready.IsCompleted());
		Scheduler.reset();
		EXPECT_TRUE(Blocker.IsCompleted());
		EXPECT_TRUE(Packet.Ready.IsCompleted());
		EXPECT_TRUE(Packet.bSucceeded);
		EXPECT_EQ(Proxy->Visits.load(), 1u);
	}
}
