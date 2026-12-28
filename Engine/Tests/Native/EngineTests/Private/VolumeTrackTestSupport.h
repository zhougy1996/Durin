#pragma once

#include "Engine/World.h"
#include "InspectionMaterialTestSupport.h"
#include "SceneViewStateReference.h"

namespace Durin::Tests
{
	inline void VerifyVolumeTrack(FRendererModule& Renderer, DWorld& World, const FPostProcessSettings& Camera)
	{
		auto* Scene = World.GetRenderScene();
		ASSERT_TRUE(Scene);
		auto View = Inspection::MakeView(64, 64);
		View.Settings.PostProcess.ExposureEV = 0.f;
		FSceneViewStateReference State;
		State.Allocate(Renderer);
		View.State = State.GetReference();
		const auto Capture = [&](double X, FByteBuffer& Pixels) {
			SCOPED_TRACE(X);
			View.ViewLocation.x = X;
			ASSERT_EQ(RenderPreparedGeometryView(Renderer, *Scene, View, Inspection::TargetDesc(64, 64), &Pixels),
				ERenderViewResult::Success);
			ASSERT_EQ(Pixels.size(), 64u * 64 * 4);
		};
		FByteBuffer Plain, CameraOnly, Near, Middle, Outside, Returned;
		ASSERT_NO_FATAL_FAILURE(Capture(0, Plain));
		View.CameraPostProcessSettings = &Camera;
		ASSERT_NO_FATAL_FAILURE(Capture(0, CameraOnly));
		View.CameraPostProcessSettings = nullptr;
		View.PostProcessWorld = &World;
		ASSERT_NO_FATAL_FAILURE(Capture(0, Near));
		ASSERT_NO_FATAL_FAILURE(Capture(51, Middle));
		ASSERT_NO_FATAL_FAILURE(Capture(102, Outside));
		ASSERT_NO_FATAL_FAILURE(Capture(0, Returned));
		State.Destroy();
		FlushRenderingCommands();

		constexpr size_t Center = (32 * 64 + 32) * 4;
		EXPECT_GT(CameraOnly[Center], Plain[Center]);
		EXPECT_GT(Near[Center + 1], Middle[Center + 1]);
		EXPECT_GT(Middle[Center + 1], Outside[Center + 1]);
		EXPECT_EQ(Outside, Plain);
		EXPECT_EQ(Returned, Near);
	}
}
