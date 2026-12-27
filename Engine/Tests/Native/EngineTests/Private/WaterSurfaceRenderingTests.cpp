#include "RenderingTest.h"
#include "WaterSurfaceRenderingQualification.h"

using FWaterSurfaceRenderingTests = Durin::Testing::FRenderingTest;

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
