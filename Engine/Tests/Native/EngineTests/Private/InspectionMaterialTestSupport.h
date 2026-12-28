#pragma once

#include "BufferVisualizationData.h"
#include "BufferVisualizationCapture.h"
#include "GeometryViewTestSupport.h"
#include "Materials/Material.h"

namespace Durin::Tests::Inspection
{
	inline FSceneViewInitOptions MakeView(uint32 Width, uint32 Height)
	{
		FSceneViewInitOptions View;
		View.UnconstrainedViewRect = {0, 0, Width, Height};
		View.Settings.PostProcess.bEnableBloom = View.Settings.PostProcess.bEnableFXAA = false;
		View.Settings.AmbientOcclusion.bEnabled = false;
		View.ProjectionMatrix[2][2] = -1;
		View.ProjectionMatrix[3][2] = 1;
		return View;
	}

	inline auto TargetDesc(uint32 Width, uint32 Height)
	{
		return FRHITextureCreateDesc::Create2D("InspectionScene", Width, Height, EPixelFormat::SRGBA8_UNORM)
			.SetFlags(ETextureCreateFlags::RenderTargetable | ETextureCreateFlags::ShaderResource | ETextureCreateFlags::SourceCopy);
	}

	inline auto Wait(const std::shared_ptr<FBufferVisualizationCapture>& Capture)
	{
		for (int I = 0; I < 1000; ++I)
		{
			const auto State = Capture->GetState();
			if (State == EBufferCaptureState::Processing)
			{
				EnqueueRenderCommand("PollInspection", [](FRHICommandListImmediate& Commands) { Commands.PollReadbacks(); });
				FRenderCommandFence Fence;
				Fence.BeginFence(ERenderCommandFenceMode::RHIThread);
				Fence.Wait();
			}
			else return State;
			std::this_thread::sleep_for(std::chrono::milliseconds(1));
		}
		return Capture->GetState();
	}

	inline void VerifyProject(FRendererModule& Renderer, FSceneInterface& Scene)
	{
		auto& Data = GetBufferVisualizationData();
		ASSERT_TRUE(Data.Initialize());
		EXPECT_FALSE(Data.GetRecord("Hidden"));
		EXPECT_FALSE(Data.GetRecord("Missing"));
		const FName Slots[] = {"SurfaceMix", {}, "AfterMix", {}, "SurfaceMix"};
		ASSERT_TRUE(std::ranges::equal(Data.GetOverviewMaterials(), Slots));
		for (auto Name : {"SurfaceMix", "AfterMix", "FinalImage"})
		{
			auto* Material = Data.GetMaterial(Name);
			ASSERT_TRUE(Material);
			Material->CacheResourceShadersForRendering(Scene.GetFeatureLevel(), EMaterialQualityLevel::High,
				EMaterialShaderPrecompileMode::Synchronous);
		}
		const auto Capture = [&](const char* Name, FByteBuffer& Pixels) {
			SCOPED_TRACE(Name);
			auto View = MakeView(64, 64);
			if (*Name) { ASSERT_TRUE(Data.SetVisualizationTarget(View.Settings, Name)); }
			ASSERT_EQ(RenderPreparedGeometryView(Renderer, Scene, View, TargetDesc(64, 64), &Pixels), ERenderViewResult::Success);
			ASSERT_EQ(Pixels.size(), 64u * 64 * 4);
		};
		FByteBuffer Surface, Alias, After, Plain, Final;
		ASSERT_NO_FATAL_FAILURE(Capture("SurfaceMix", Surface));
		ASSERT_NO_FATAL_FAILURE(Capture("M_Mix", Alias));
		EXPECT_EQ(Surface, Alias);
		ASSERT_NO_FATAL_FAILURE(Capture("AfterMix", After));
		ASSERT_NO_FATAL_FAILURE(Capture("", Plain));
		ASSERT_NO_FATAL_FAILURE(Capture("FinalImage", Final));
		for (size_t I = 0; I < Plain.size(); ++I)
		{
			if (I % 4 == 3) continue;
			ASSERT_NEAR(std::to_integer<int>(Surface[I]), std::to_integer<int>(After[I]), 2);
			ASSERT_NEAR(std::to_integer<int>(Plain[I]), std::to_integer<int>(Final[I]), 2);
		}
	}
}
