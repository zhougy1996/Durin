#include "WaterProjectTestSupport.h"
#include "SandboxSceneTestSupport.h"
#include "WaterBodiesDemoQualification.h"

namespace Durin::Testing
{
	static TTestEnvironments<FDerivedDataCacheEnvironment, FWaterProjectEnvironment, FAssetEnvironment,
		FAuthoredShaderEnvironment, FAssetForgeBuiltinsEnvironment> Environments;
}

TEST(FWaterBodiesDemoSceneTests, LoadsAndDrawsTheSandboxWaterBodies)
{
	Durin::FWorldSubsystemRegistration WaterRegistration({.Type = Durin::DWaterSubsystem::StaticClass()});
	Durin::Testing::WithSandboxRenderer(true, [](Durin::FRendererModule& Renderer) {
		QualifyWaterBodiesDemo(Renderer, false);
	});
}
