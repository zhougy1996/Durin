#include "CoreMinimal.h"
#include "NativeTaskEnvironment.h"
#include "Renderers/DirectionalShadowView.h"
#include "Renderers/DirectionalShadowResources.h"
#include "Renderers/ViewRenderTelemetry.h"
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

	class FShadowGatherTests : public testing::Test
	{
	protected:
		std::shared_ptr<FShadowProvider> Proxy = std::make_shared<FShadowProvider>();
		FPrimitiveSceneInfo Info{FPrimitiveComponentId(1), Proxy, FMatrix(1.0)};
		std::array<const FPrimitiveSceneInfo*, 1> Primitives{&Info};
		std::array<FPrimitiveBounds, 1> Bounds{FPrimitiveBounds{FBoxSphereBounds(Info.GetWorldBounds())}};
		std::array<FPrimitiveFlagsCompact, 1> Flags{FPrimitiveFlagsCompact{.bVisible = true, .bCastShadow = true}};
		FPreparedDirectionalShadow Light;
		std::vector<FResolvedDirectionalShadow> Resolved;
		FDirectionalShadowRenderTelemetry Stats;

		void SetUp() override
		{
			auto& Fit = Light.View;
			Fit.CascadeCount = 1;
			Fit.Cascades[0].bEnabled = true;
			Fit.Cascades[0].CasterVolume = {{1, 0, 0}, {0, 1, 0}, {0, 0, 1}, {-2, -2}, {2, 2, 2}};
		}
	};

	TEST_F(FShadowGatherTests, FallsBackInlineWithoutScheduler)
	{
		ASSERT_FALSE(IsTaskSchedulerRunning());
		auto Gather = GatherShadowPrimitives(Primitives, Bounds, Flags, {&Light, 1}, Resolved, Stats, true);
		EXPECT_TRUE(Gather.IsCompleted());
		ASSERT_TRUE(Gather.GetResult());
		EXPECT_EQ(Proxy->Visits.load(), 1u);
	}

	TEST_F(FShadowGatherTests, ShutdownDrainsPendingGather)
	{
		ASSERT_FALSE(IsTaskSchedulerRunning());
		FThreadEvent Started;
		std::optional<Testing::FScopedTaskEnvironment> Scheduler(
			std::in_place, Testing::FTaskEnvironmentOptions{.Workers = 1});
		auto Blocker = Tasks::Launch("Hold worker until scheduler closes admission", [&] {
			Started.Trigger();
			while (IsTaskSchedulerRunning()) std::this_thread::yield();
		});
		Started.Wait();
		auto Gather = GatherShadowPrimitives(Primitives, Bounds, Flags, {&Light, 1}, Resolved, Stats, true, Blocker);
		EXPECT_TRUE(Gather.IsValid());
		EXPECT_FALSE(Gather.IsCompleted());
		Scheduler.reset();
		EXPECT_TRUE(Blocker.IsCompleted());
		EXPECT_TRUE(Gather.IsCompleted());
		EXPECT_TRUE(Gather.GetResult());
		EXPECT_EQ(Proxy->Visits.load(), 1u);
	}
}
