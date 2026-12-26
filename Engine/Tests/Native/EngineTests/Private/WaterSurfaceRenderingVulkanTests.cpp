#include "VulkanRenderingTest.h"
#include "WaterSurfaceRenderingQualification.h"

using FWaterRenderingPathVulkanTests = Durin::Testing::FVulkanRenderingTest;

TEST_F(FWaterRenderingPathVulkanTests, FiniteGerstnerGridMatchesCPUAndRemainsSelectable)
{
	FiniteGerstnerGridMatchesCPUAndRemainsSelectable(Rendering->GetRenderer());
}

TEST_F(FWaterRenderingPathVulkanTests, SingleLayerWaterSnapshotsAndKeepsNearestDepth)
{
	SingleLayerWaterSnapshotsAndKeepsNearestDepth(Rendering->GetRenderer());
}

TEST_F(FWaterRenderingPathVulkanTests, WaterVolumeMatchesThreeLinearHDRBedProbes)
{
	WaterVolumeMatchesThreeLinearHDRBedProbes(Rendering->GetRenderer());
}

TEST_F(FWaterRenderingPathVulkanTests, WaterSkyReflectionCompositesOnlyTheNearestCoveredSurface)
{
	WaterSkyReflectionCompositesOnlyTheNearestCoveredSurface(Rendering->GetRenderer());
}
