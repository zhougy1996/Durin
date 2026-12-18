#include "NativeDerivedDataCacheEnvironment.h"
#include "NativeTestEnvironments.h"
#include "NativeAssetEnvironment.h"
#include "NativeAuthoredShaderEnvironment.h"
#include "NativeTestEnvironmentVariable.h"
#include "SceneRenderQualification.h"
#include "MetalShaderStatistics.h"

namespace Durin::Testing
{
	static TTestEnvironments<FDerivedDataCacheEnvironment, FAssetEnvironment, FAuthoredShaderEnvironment> Environments;
}

namespace Durin
{
	namespace
	{
		struct FSceneReplay
		{
			const char* Backend;
			const char* Mode;
		};
		class FMetalSceneQualificationTests : public ::testing::TestWithParam<FSceneReplay>
		{
			Testing::FScopedEnvironmentVariable Backend{"DURIN_RHI_BACKEND", GetParam().Backend};
			Testing::FScopedEnvironmentVariable Execution{"DURIN_RHI_EXECUTION", GetParam().Mode};
		};
	}

	TEST_P(FMetalSceneQualificationTests, GraphStagesPreserveOutputAndFailure)
	{
		// Both backends execute production RenderView without AppKit or a drawable.
		QualifySceneRenderRoutes(false);
	}

	TEST_P(FMetalSceneQualificationTests, GPUCullingPreservesAttachmentsCountsAndFallback)
	{
		QualifySceneRenderRoutes(false, true);
	}

	TEST_P(FMetalSceneQualificationTests, AliasingPolicyPreservesSceneAndUnsupportedCapabilityFallback)
	{
		QualifySceneRenderRoutes(false, false, true);
	}

	TEST_P(FMetalSceneQualificationTests, PreparedSceneFirstDrawReusesNativeShadersAndPipelines)
	{
		FMetalShaderCreationStatistics Before;
		QualifySceneRenderRoutes(false, false, false, [&](bool Starting) {
			if (std::string_view(GetParam().Backend) != "metal") return;
			if (Starting) { Before = GetMetalShaderCreationStatistics(); return; }
			const auto After = GetMetalShaderCreationStatistics();
			EXPECT_EQ(After.FunctionsCreated, Before.FunctionsCreated);
			EXPECT_EQ(After.SourceCompileAttempts, Before.SourceCompileAttempts);
			EXPECT_EQ(After.GraphicsPipelinesCreated, Before.GraphicsPipelinesCreated);
			EXPECT_EQ(After.ComputePipelinesCreated, Before.ComputePipelinesCreated);
		});
	}

	INSTANTIATE_TEST_SUITE_P(ReplayModes, FMetalSceneQualificationTests,
		::testing::Values(FSceneReplay{"metal", "inline"}, FSceneReplay{"metal", "threaded"},
			FSceneReplay{"vulkan", "inline"}, FSceneReplay{"vulkan", "threaded"}),
		[](const ::testing::TestParamInfo<FSceneReplay>& Info) {
			return std::string(Info.param.Backend) + "_" + Info.param.Mode;
		});
}
