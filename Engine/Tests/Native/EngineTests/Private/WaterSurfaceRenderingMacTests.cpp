#include "WaterSurfaceRenderingQualification.h"

namespace
{
	class FWaterSurfaceRenderingTests : public testing::Test
	{
	protected:
		static void SetUpTestSuite()
		{
			Durin::FModuleManager::Get().LoadModuleChecked("RenderCore");
			Rendering.emplace();
		}
		void TearDown() override { Durin::FlushRenderingCommands(); }
		static void TearDownTestSuite() { Rendering.reset(); }
		inline static std::optional<Durin::Testing::FScopedRenderingEnvironment> Rendering;
	};
}

TEST_F(FWaterSurfaceRenderingTests, FiniteGerstnerGridMatchesCPUAndRemainsSelectable)
{
	FiniteGerstnerGridMatchesCPUAndRemainsSelectable(Rendering->GetRenderer());
}

TEST_F(FWaterSurfaceRenderingTests, SingleLayerWaterSnapshotsAndKeepsNearestDepth)
{
	SingleLayerWaterSnapshotsAndKeepsNearestDepth(Rendering->GetRenderer());
}

TEST_F(FWaterSurfaceRenderingTests, WaterVolumeMatchesThreeLinearHDRBedProbes)
{
	WaterVolumeMatchesThreeLinearHDRBedProbes(Rendering->GetRenderer());
}

TEST_F(FWaterSurfaceRenderingTests, WaterSkyReflectionCompositesOnlyTheNearestCoveredSurface)
{
	WaterSkyReflectionCompositesOnlyTheNearestCoveredSurface(Rendering->GetRenderer());
}
