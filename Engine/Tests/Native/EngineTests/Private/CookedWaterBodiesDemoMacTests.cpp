#include "CookedWaterBodiesDemoQualification.h"

TEST(FCookedWaterBodiesDemoMetalTests, LoadsAndDrawsTheSandboxWaterBodies)
{
	QualifyCookedWaterBodiesDemo(Durin::ERHIBackend::Metal, Durin::EShaderTargetPlatform::MacOS);
}
