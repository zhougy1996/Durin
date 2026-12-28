#include "DirectionalShadowTestSupport.h"

static Durin::Testing::FSandboxSceneEnvironments Environments;

TEST(FGBufferQualificationTests, LitGeometryRespondsToVisibilityAndLightIntensity)
{
	using namespace Durin;
	Tests::WithBoxScene(640, 360, [](Tests::FBoxScene& Scene) {
		FByteBuffer Lit, Hidden, Dim, Restored;
		ASSERT_NO_FATAL_FAILURE(Scene.Capture(Lit));
		Scene.CenterBox.SetActorHiddenInGame(true);
		ASSERT_NO_FATAL_FAILURE(Scene.Capture(Hidden));
		EXPECT_NE(Lit, Hidden);
		Scene.CenterBox.SetActorHiddenInGame(false);
		Scene.Light.SetIntensity(0.0f);
		ASSERT_NO_FATAL_FAILURE(Scene.Capture(Dim));
		EXPECT_GT(Tests::SumRGB(Lit), Tests::SumRGB(Dim));
		Scene.Light.SetIntensity(3.0f);
		ASSERT_NO_FATAL_FAILURE(Scene.Capture(Restored));
		EXPECT_EQ(Restored, Lit);
	});
}
