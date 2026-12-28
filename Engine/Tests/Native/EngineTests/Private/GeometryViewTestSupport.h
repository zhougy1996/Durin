#pragma once

#include "CoreMinimal.h"
#include "DynamicRHI.h"
#include "Modules/ModuleTestSupport.h"
#include "RendererModule.h"
#include "Rendering/SceneInterface.h"
#include "RenderingThread.h"
#include "RHIGlobals.h"
#include "SceneView.h"
#include "StaticMesh/StaticMeshResources.h"
#include "TextureCopyReadbackTestSupport.h"

namespace
{
	// Every preparation pump owns a complete frame, including early Pending exits.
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

	auto ReadGeometryColor(Durin::FRHICommandListImmediate& Commands, Durin::FRHITexture* Target, Durin::FByteBuffer& Pixels) -> void
	{
		using namespace Durin;
		const FRHITextureSubresourceRange Color{ERHITextureAspect::Color, 0, 1, 0, 1};
		Commands.Transition({Target, Color, ERHIAccess::GraphicsShaderRead, ERHIAccess::TransferRead});
		Tests::ReadCopySourcePixels(Commands, Target, Pixels);
		Commands.Transition({Target, Color, ERHIAccess::TransferRead, ERHIAccess::GraphicsShaderRead});
	}

	auto RenderPreparedGeometryView(Durin::FRendererModule& Renderer, Durin::FSceneInterface& Scene,
		const Durin::FSceneViewInitOptions& View, const Durin::FRHITextureCreateDesc& TargetDesc,
		Durin::FByteBuffer* Pixels = nullptr) -> Durin::ERenderViewResult
	{
		using namespace Durin;
		FTextureRHIRef PendingTarget;
		auto Result = ERenderViewResult::RendererResourcesPending;
		const auto Deadline = std::chrono::steady_clock::now() + std::chrono::seconds(60);
		do
		{
			FSceneViewFamily Family(&Scene, View);
			for (auto& Submitted : Family.GetViews()) Submitted.ResolvePostProcessMaterials_GameThread();
			EnqueueRenderCommand("CapturePreparedStaticMeshView", [&](FRHICommandListImmediate& Commands) {
				auto Target = std::move(PendingTarget);
				FGeometryQualificationFrame Frame(Commands);
				if (!Target) Target = GDynamicRHI->RHICreateTexture(Commands, TargetDesc);
				if (!Target) { Result = ERenderViewResult::RendererResourcesUnavailable; return; }
				if (testing::Test::HasFatalFailure())
				{ Result = ERenderViewResult::RendererResourcesUnavailable; return; }
				Result = Renderer.RenderViewFamily_RenderThread(Commands, Family, Target).Result;
				if (Result == ERenderViewResult::RendererResourcesPending)
				{
					PendingTarget = std::move(Target);
					return;
				}
				if (Result == ERenderViewResult::Success && Pixels) ReadGeometryColor(Commands, Target, *Pixels);
			});
			FlushRenderingCommands();
			if (Result != ERenderViewResult::RendererResourcesPending || testing::Test::HasFatalFailure()) break;
			// Only the host yields between frames; the render thread never joins Shader work.
			std::this_thread::sleep_for(std::chrono::milliseconds(1));
		} while (std::chrono::steady_clock::now() < Deadline);
		if (Result == ERenderViewResult::RendererResourcesPending)
		{
			EnqueueRenderCommand("CancelPreparedStaticMeshView", [&](FRHICommandListImmediate&) {
				PendingTarget = {};
			});
			FlushRenderingCommands();
		}
		return Result;
	}
}
