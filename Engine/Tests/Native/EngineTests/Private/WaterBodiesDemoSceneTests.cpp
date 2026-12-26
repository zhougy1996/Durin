#include "SandboxSceneTestSupport.h"
#include "WaterBodiesDemoQualification.h"

static Durin::Testing::FSandboxSceneEnvironments Environments;

TEST(FWaterBodiesDemoSceneTests, LoadsAndDrawsTheSandboxWaterBodies)
{
	Durin::Testing::WithSandboxRenderer(true, [](Durin::FRendererModule& Renderer) {
		QualifyWaterBodiesDemo(Renderer, false);
	});
}
