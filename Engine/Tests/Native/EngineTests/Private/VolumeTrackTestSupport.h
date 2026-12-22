#pragma once

#include "Actors/PostProcessVolume.h"
#include "SceneViewStateReference.h"
#include "Engine/World.h"
#include "InspectionMaterialTestSupport.h"

namespace Durin::Tests
{
	inline void VerifyVolumeTrack(FRendererModule& Renderer, Inspection::FFixture& Fixture,
		DWorld& World, const FPostProcessSettings& Camera, bool Independent = false)
	{
		auto View = Inspection::MakeView(64, 64);
		View.Settings.PostProcess.ExposureEV = 0.f;
		struct FSample
		{
			FByteBuffer Source, Output;
			FSceneViewStateReference State;
			std::optional<FSceneViewFamily> Family;
		};
		const auto Prepare = [&](FSample& Data, double X) {
			Data.State.Allocate(Renderer);
			View.State = Data.State.GetReference();
			ASSERT_TRUE(View.State && View.State->GetId().IsValid());
			View.ViewLocation.x = X;
			auto& Family = Data.Family.emplace(&*Fixture.Scene, View, FSceneViewRenderOptions{});
			for (auto& Submitted : Family.GetViews()) Submitted.ResolvePostProcessMaterials_GameThread();
			Family.bCaptureGraph = true;
			FPassCapture Reads;
			Reads.PreDisplay = [&](auto& Graph, const auto& Inputs) {
				return AddPreDisplayReadbackPass(Graph, Inputs, &Data.Source, &Data.Output);
			};
			Reads.AttachTo(Family);
		};
		const auto Draw = [&](FRHICommandListImmediate& Commands, FSample& Data, int PassCount) {
			auto Target = GDynamicRHI->RHICreateTexture(Commands, Inspection::TargetDesc(64, 64));
			const auto Result = Renderer.RenderViewFamily_RenderThread(Commands, *Data.Family, Target);
			ASSERT_EQ(Result.Result, ERenderViewResult::Success);
			ASSERT_TRUE(Result.GraphCapture);
			const auto& Passes = Result.GraphCapture->Passes;
			EXPECT_EQ(std::ranges::count(Passes, "Scene.GBuffer", &FRDGPassCapture::Name), 1);
			EXPECT_EQ(std::ranges::count(Passes, "Scene.PostProcessMaterial", &FRDGPassCapture::Name), PassCount);
		};
		const auto Check = [](const FSample& Data, float Red, float Green) {
			const auto& Source = Data.Source;
			const auto& Output = Data.Output;
			ASSERT_EQ(Source.size(), 64 * 64 * 8);
			ASSERT_EQ(Output.size(), Source.size());
			const auto Half = [](const FByteBuffer& Data, int Channel) {
				uint16 Bits;
				std::memcpy(&Bits, Data.data() + ((32 * 64 + 32) * 4 + Channel) * 2, 2);
				return glm::unpackHalf2x16(Bits).x;
			};
			const std::array Delta{Red, Green, 0.f, 0.f};
			for (int C = 0; C < 4; ++C)
				EXPECT_NEAR(Half(Output, C), Half(Source, C) + Delta[C], .002f) << C;
		};
		FSample Main;
		const auto Sample = [&](double X, float Red, float Green, int PassCount) {
			SCOPED_TRACE(X);
			Prepare(Main, X);
			EnqueueRenderCommand("VolumeTrack", [&](FRHICommandListImmediate& Commands) {
				Water::FGeometryQualificationFrame Frame(Commands);
				Draw(Commands, Main, PassCount);
			});
			FlushRenderingCommands();
			Check(Main, Red, Green);
		};
		if (Independent)
		{
			View.PostProcessWorld = &World;
			// Each independent pass fades both Amount and Tint from zero.
			Sample(0, .0625f, .25f, 2);
			Sample(51, .015625f, .0625f, 2);
			Sample(101, 0, 0, 0);
			return;
		}
		Sample(0, 0, 0, 0);
		View.CameraPostProcessSettings = &Camera;
		Sample(0, .0625f, 0, 1);
		View.CameraPostProcessSettings = nullptr;
		View.PostProcessWorld = &World;
		for (double X : {0., 1., 26., 51., 51., 76., 101., 102., 0.})
		{
			const float Falloff = std::clamp(float(101. - X) / 100.f, 0.f, 1.f);
			const float Green = .5f * Falloff;
			const float Red = .25f * Falloff * (1.f - Green);
			Sample(X, (Red + Green) * Red, (Red + Green) * Green, Falloff > 0);
		}
		FSample Second;
		Prepare(Main, 0.);
		Prepare(Second, 51.);
		EnqueueRenderCommand("TwoVolumeCameras", [&](FRHICommandListImmediate& Commands) {
			Water::FGeometryQualificationFrame Frame(Commands);
			Draw(Commands, Main, 1);
			Draw(Commands, Second, 1);
		});
		Main.State.Destroy();
		Second.State.Destroy();
		FlushRenderingCommands();
		Check(Main, .078125f, .3125f);
		Check(Second, .0322265625f, .0859375f);
	}
}
