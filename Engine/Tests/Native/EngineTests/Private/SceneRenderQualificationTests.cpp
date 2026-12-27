#include "NativeDerivedDataCacheEnvironment.h"
#include "NativeTestEnvironments.h"
#include "NativeAssetEnvironment.h"
#include "NativeAuthoredShaderEnvironment.h"
#include "NativeTestEnvironmentVariable.h"
#include "SceneRenderQualification.h"
#if defined(__APPLE__)
#include "MetalShaderStatistics.h"
#endif

namespace Durin::Testing
{
	static TTestEnvironments<FDerivedDataCacheEnvironment, FAssetEnvironment, FAuthoredShaderEnvironment> Environments;
}

namespace Durin
{
	class FSceneRenderQualificationTests : public ::testing::TestWithParam<const char*>
	{
		Testing::FScopedEnvironmentVariable Execution{"DURIN_RHI_EXECUTION", GetParam()};
	};

	TEST_P(FSceneRenderQualificationTests, GraphStagesPreserveOutputAndDirectFallback)
	{
		QualifySceneRenderRoutes(ESceneRoute::Graph);
	}

	TEST_P(FSceneRenderQualificationTests, IndirectDrawsPreserveAttachmentsAndVisibilityCounts)
	{
		QualifySceneRenderRoutes(ESceneRoute::Indirect);
	}

	TEST_P(FSceneRenderQualificationTests, AliasingPreservesSceneAndPlacement)
	{
		QualifySceneRenderRoutes(ESceneRoute::Aliasing);
	}

#if defined(__APPLE__)
	TEST_P(FSceneRenderQualificationTests, PreparedSceneFirstDrawReusesNativeShadersAndPipelines)
	{
		std::optional<FMetalShaderCreationScope> Draw;
		QualifySceneRenderRoutes(ESceneRoute::Graph, [&](bool Starting) {
			if (Starting) { Draw.emplace(); return; }
			ASSERT_TRUE(Draw);
			EXPECT_EQ(Draw->Take(), FMetalShaderCreationStatistics{});
			Draw.reset();
		});
	}
#endif

	INSTANTIATE_TEST_SUITE_P(ReplayModes, FSceneRenderQualificationTests,
		::testing::Values("inline", "threaded"), [](const auto& Info) { return std::string(Info.param); });
}
