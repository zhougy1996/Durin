#include "WaterZoneQualification.h"

TEST(FWaterZoneTests, SharedTilesMatchWorldQueriesAtFixedTime)
{
	const auto Backend = Durin::ResolveRHIBackend(std::getenv("DURIN_RHI_BACKEND"));
	ASSERT_TRUE(Backend);
	QualifyWaterZone(*Backend);
}
