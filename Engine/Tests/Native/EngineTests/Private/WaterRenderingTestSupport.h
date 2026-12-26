#pragma once

#include "RHIGlobals.h"
#include "CoreMinimal.h"
#include "RHITransition.h"
#include "CoreGlobals.h"
#include "Asset/AssetCompilingManager.h"
#include "DynamicRHI.h"
#include "Modules/ModuleTestSupport.h"
#include "RendererModule.h"
#include "RDG/RDGDiagnostics.h"
#include "../../SceneViewWarmup.h"
#include "RenderingThread.h"
#include "RHICommandList.h"
#include "RHITextureReadback.h"
#include <gtest/gtest.h>

namespace Durin::Tests::Water
{
	inline void CheckWaterShadingInputs(const FRDGCapture& Graph)
	{
		const auto Shading = std::ranges::find(Graph.Passes, "Water.Shading", &FRDGPassCapture::Name);
		ASSERT_NE(Shading, Graph.Passes.end());
		const std::array ShadingInputs{
			std::pair{"Water.BackgroundColor", "WaterBackgroundColor"},
			std::pair{"Water.BackgroundDeviceZ", "WaterBackgroundDepth"},
			std::pair{"Water.Coverage", "WaterCoverage"}};
		for (const auto& [Name, Binding] : ShadingInputs)
		{
			const auto Texture = std::ranges::find(Graph.Resources, Name, &FRDGResourceCapture::Name);
			ASSERT_NE(Texture, Graph.Resources.end());
			auto Uses = Graph.Parameters | std::views::filter([&](const auto& Use) {
				return Use.PassDeclarationIndex == Shading->DeclarationIndex && Use.ResourceId == Texture->ResourceId;
			});
			ASSERT_EQ(std::ranges::distance(Uses), 1) << Name;
			const auto& Use = *Uses.begin();
			EXPECT_EQ(Use.ShaderBindingName, Binding);
			EXPECT_EQ(Use.ShaderBindingType, ERHIBindingType::Texture);
			EXPECT_EQ(Use.Use, ERDGUse::Read);
			EXPECT_EQ(Use.Access, ERHIAccess::GraphicsShaderRead);
			EXPECT_EQ(Use.TextureRange, (FRHITextureSubresourceRange{ERHITextureAspect::Color, 0, 1, 0, 1}));
		}
	}

	// RDG records the copy inside a submission. Consume it only after the frame ends.
	inline void TakeWaterReadback(const std::shared_ptr<FRHITextureReadback>& Readback, FByteBuffer& Pixels)
	{
		ASSERT_TRUE(Readback);
		EnqueueRenderCommand("FinishWaterReadback", [](FRHICommandListImmediate& Commands) {
			Commands.BlockUntilGPUIdle();
			Commands.PollTextureReadbacks();
			Commands.ImmediateFlush(EImmediateFlushType::FlushRHIThread);
		});
		FlushRenderingCommands();
		ASSERT_TRUE(Readback->TakePixels(Pixels));
	}

	inline auto ReadWaterPixels(Durin::FRHICommandListImmediate& Commands, Durin::FRHITexture* Source, Durin::FByteBuffer& Pixels) -> void
	{
		using namespace Durin;
		const auto Readback = GDynamicRHI->RHICreateTexture(Commands,
			FRHITextureCreateDesc::Create2D("WaterReadback", Source->GetSizeX(), Source->GetSizeY(), Source->GetFormat())
				.SetFlags(ETextureCreateFlags::DestinationCopy | ETextureCreateFlags::CPUReadback | ETextureCreateFlags::ShaderResource));
		const FRHITextureSubresourceRange Whole{ERHITextureAspect::Color, 0, 1, 0, 1};
		Commands.Transition(std::array{
			FRHITransitionInfo{Source, Whole, ERHIAccess::GraphicsShaderRead, ERHIAccess::TransferRead},
			FRHITransitionInfo{Readback, Whole, ERHIAccess::Discard, ERHIAccess::TransferWrite}});
		FRHITextureCopyRegion Region;
		Region.Extent = {Source->GetSizeX(), Source->GetSizeY(), 1};
		Commands.CopyTexture(Source, Readback, std::array{Region});
		Commands.Transition(std::array{
			FRHITransitionInfo{Source, Whole, ERHIAccess::TransferRead, ERHIAccess::GraphicsShaderRead},
			FRHITransitionInfo{Readback, Whole, ERHIAccess::TransferWrite, ERHIAccess::GraphicsShaderRead}});
		ASSERT_TRUE(GDynamicRHI->RHIReadTexture2D(Commands, Readback, 0, 0, Pixels));
	}

	class FGeometryQualificationFrame final
	{
	public:
		explicit FGeometryQualificationFrame(Durin::FRHICommandListImmediate& InCommands) : Commands(InCommands)
		{
			++Durin::GRenderFrameCounterRenderThread;
			Commands.GetExecutor().SubmitBeginFrame();
		}
		~FGeometryQualificationFrame()
		{
			Commands.GetExecutor().SubmitEndFrame();
		}
	private:
		Durin::FRHICommandListImmediate& Commands;
	};

	inline auto RenderPreparedGeometryView(Durin::FRendererModule& Renderer, Durin::FSceneInterface& Scene,
		const Durin::FSceneViewInitOptions& View, const Durin::FRHITextureCreateDesc& TargetDesc,
		const std::function<void()>& BeforeDraw = {},
		const std::function<void(Durin::FRHICommandListImmediate&, Durin::FRHITexture*)>& AfterDraw = {},
		const Durin::FSceneViewRenderOptions& Options = {},
		Durin::FRDGCapture* OutGraph = nullptr, Durin::FSceneViewExtensionRef Extension = {}) -> Durin::ERenderViewResult
	{
		using namespace Durin;
		FTextureRHIRef Target;
		auto Result = ERenderViewResult::RendererResourcesPending;
		const auto Deadline = std::chrono::steady_clock::now() + std::chrono::seconds(60);
		do
		{
			// Ordinary assets publish completed material preparations on the host
			// tick; rendering alone cannot advance their async Cooked payloads.
			FAssetCompilingManager::Get().ProcessAsyncTasks();
			EnqueueRenderCommand("WaterCapture", [&](FRHICommandListImmediate& Commands) {
				FGeometryQualificationFrame Frame(Commands);
				if (!Target) Target = GDynamicRHI->RHICreateTexture(Commands, TargetDesc);
				if (!Target) { Result = ERenderViewResult::RendererResourcesUnavailable; return; }
				const auto State = Durin::Tests::WarmupView(Renderer, Commands, FSceneViewFamily(&Scene, View, Options), Target);
				if (State == ERenderViewResult::RendererResourcesPending) return;
				if (State != ERenderViewResult::Success)
				{ Result = ERenderViewResult::RendererResourcesUnavailable; return; }
				if (BeforeDraw) BeforeDraw();
				if (testing::Test::HasFatalFailure())
				{ Result = ERenderViewResult::RendererResourcesUnavailable; return; }
				FSceneViewFamily Family(&Scene, View, Options);
				if (Extension) Family.AddViewExtension(Extension);
				Family.bCaptureGraph = OutGraph != nullptr;
				const auto Outcome = Renderer.RenderViewFamily_RenderThread(Commands, Family, Target);
				Result = Outcome.Result;
				if (OutGraph && Result == ERenderViewResult::Success)
				{
					ASSERT_TRUE(Outcome.GraphCapture);
					*OutGraph = *Outcome.GraphCapture;
				}
				if (Result == ERenderViewResult::Success && AfterDraw) AfterDraw(Commands, Target);
			});
			FlushRenderingCommands();
			if (Result != ERenderViewResult::RendererResourcesPending || testing::Test::HasFatalFailure()) break;
			// Only the host yields between frames; the render thread never joins Shader work.
			std::this_thread::sleep_for(std::chrono::milliseconds(1));
		} while (std::chrono::steady_clock::now() < Deadline);
		EnqueueRenderCommand("WaterCapture", [&](FRHICommandListImmediate&) {
			Target = {};
		});
		FlushRenderingCommands();
		return Result;
	}
}
