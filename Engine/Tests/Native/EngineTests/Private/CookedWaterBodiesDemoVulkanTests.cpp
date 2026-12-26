#include "CookedWaterBodiesDemoQualification.h"

TEST(FCookedWaterBodiesDemoVulkanTests, LoadsAndDrawsTheSandboxWaterBodies)
{
	QualifyCookedWaterBodiesDemo(Durin::ERHIBackend::Vulkan, Durin::EShaderTargetPlatform::Win64);
}
