#include "DirectionalShadowTestSupport.h"

static Durin::Testing::FSandboxSceneEnvironments Environments;

TEST(FDirectionalShadowBaselineVulkanTests, CastShadowsDarkensTheReceiverAndCanBeRestored)
{
	using namespace Durin;
	Tests::WithBoxScene(640, 360, [](Tests::FBoxScene& Scene) {
		FByteBuffer Shadowed, Unshadowed, Restored;
		ASSERT_NO_FATAL_FAILURE(Scene.Capture(Shadowed));
		Scene.Light.SetCastShadows(false);
		ASSERT_NO_FATAL_FAILURE(Scene.Capture(Unshadowed));
		EXPECT_LT(Tests::SumRGB(Shadowed), Tests::SumRGB(Unshadowed));
		Scene.Light.SetCastShadows(true);
		ASSERT_NO_FATAL_FAILURE(Scene.Capture(Restored));
		EXPECT_EQ(Restored, Shadowed);
	});
}
