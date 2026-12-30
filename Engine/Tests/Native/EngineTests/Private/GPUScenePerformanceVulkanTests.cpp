#include "InstanceSceneTestSupport.h"
#include "AssetSceneTest.h"
#include "AssetForgeBuiltinsEnvironment.h"
#include "MeshShaderEnvironment.h"
#include "NativeDerivedDataCacheEnvironment.h"

namespace Durin::Tests
{
	[[maybe_unused]] auto* Cache = testing::AddGlobalTestEnvironment(new Testing::FDerivedDataCacheEnvironment);
	[[maybe_unused]] auto* Environment = testing::AddGlobalTestEnvironment(
		new FMeshShaderEnvironment(Testing::FTaskEnvironmentOptions{.Workers = 0}));
	[[maybe_unused]] auto* Builtins = testing::AddGlobalTestEnvironment(new Testing::FAssetForgeBuiltinsEnvironment);
}

using FMaterialCustomDataVulkanTests = Durin::Testing::FAssetSceneTest;

TEST_F(FMaterialCustomDataVulkanTests, MeasuresInstanceGrid)
{
	using namespace Durin;
	Tests::FInstanceScene Grid(Rendering->GetRenderer());
	ASSERT_NO_FATAL_FAILURE(Grid.Initialize());
	FByteBuffer Preview;
	ASSERT_NO_FATAL_FAILURE(Grid.Capture(Preview));
	EnqueueRenderCommand("ProfileInstanceGrid", [&](FRHICommandListImmediate& Commands) {
		for (int Frame = 0; Frame < 30; ++Frame)
			ASSERT_EQ(Grid.Draw(Commands), ERenderViewResult::Success);
		Commands.BlockUntilGPUIdle();
		constexpr int Frames = 120;
		const auto Start = std::chrono::steady_clock::now();
		for (int Frame = 0; Frame < Frames; ++Frame)
			ASSERT_EQ(Grid.Draw(Commands), ERenderViewResult::Success);
		Commands.BlockUntilGPUIdle();
		const auto Elapsed = std::chrono::steady_clock::now() - Start;
		std::cout << "Instance grid, 256x256, " << Frames << " frames, mean render batch time per frame (ms)="
			<< std::chrono::duration<double, std::milli>(Elapsed).count() / Frames << '\n';
	});
	FlushRenderingCommands();
}
