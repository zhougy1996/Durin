#include "DirectionalShadowTestSupport.h"

static Durin::Testing::FSandboxSceneEnvironments Environments;

TEST(FDirectionalShadowPerformanceVulkanTests, ProfilesFiveBoxesOnAReceiver)
{
	using namespace Durin;
	Testing::FScopedTaskEnvironment Workers({.Workers = 0, .bGameThreadExecutor = true});
	Tests::WithBoxScene(1920, 1080, [](Tests::FBoxScene& Scene) {
		FByteBuffer Preview;
		ASSERT_NO_FATAL_FAILURE(Scene.Capture(Preview));
		EnqueueRenderCommand("ProfileBoxScene", [&](FRHICommandListImmediate& Commands) {
			for (int Frame = 0; Frame < 30; ++Frame)
				ASSERT_EQ(Scene.Draw(Commands), ERenderViewResult::Success);
			Commands.BlockUntilGPUIdle();
			constexpr int Frames = 120;
			const auto Start = std::chrono::steady_clock::now();
			for (int Frame = 0; Frame < Frames; ++Frame)
				ASSERT_EQ(Scene.Draw(Commands), ERenderViewResult::Success);
			Commands.BlockUntilGPUIdle();
			const auto Elapsed = std::chrono::steady_clock::now() - Start;
			std::cout << "Five boxes, 1920x1080, " << Frames << " frames, mean render batch time per frame (ms)="
				<< std::chrono::duration<double, std::milli>(Elapsed).count() / Frames << '\n';
		});
		FlushRenderingCommands();
	});
}
