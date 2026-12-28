#include "CoreMinimal.h"
#include "Renderers/DirectionalShadowView.h"
#include "Renderers/ViewRenderTelemetry.h"
#include "Rendering/ParallelMeshBatchProvider.h"
#include "SceneInfo.h"
#include "Tasks/TaskScheduler.h"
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
		FDirectionalShadow Light;
		FDirectionalShadowRenderTelemetry Stats;

		void SetUp() override
		{
			Light.Cascades.emplace_back().CasterVolume = {{1, 0, 0}, {0, 1, 0}, {0, 0, 1}, {-2, -2}, {2, 2, 2}};
		}
	};

	TEST_F(FShadowGatherTests, GathersWithoutScheduler)
	{
		ASSERT_FALSE(IsTaskSchedulerRunning());
		auto Gather = GatherShadowPrimitives(Primitives, Bounds, Flags, {&Light, 1}, Stats, true);
		ASSERT_TRUE(Gather.GetResult());
		EXPECT_EQ(Proxy->Visits.load(), 1u);
	}
}
