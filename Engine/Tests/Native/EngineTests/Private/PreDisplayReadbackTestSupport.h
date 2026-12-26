#pragma once

#include "CoreMinimal.h"
#include "IRendererModule.h"
#include "Renderers/ViewInfo.h"
#include "SceneViewExtension.h"
#include "RDG/RDG.h"
#include "RDG/RDGTextureTransfer.h"
#include "TextureCopyReadbackTestSupport.h"
#include "RHITextureReadback.h"

namespace Durin::Tests
{
	struct FPassCapture final : ISceneViewExtension
	{
		std::vector<FRDGTextureCaptureRequest> TextureCaptures;
		std::function<void(const FViewInfo&)> InspectView;
		std::function<void(FRDGBuilder&, const FGBufferGraphOutput&)> PostRenderBasePass;
		std::function<FRDGPassHandle(FRDGBuilder&, const FPreDisplayInputs&)> PreDisplay;

		void AttachTo(FSceneViewFamily& Family) const
		{
			if (InspectView || !TextureCaptures.empty() || PostRenderBasePass || PreDisplay) Family.AddViewExtension(std::make_shared<FPassCapture>(*this));
		}

		void PreRenderView_RenderThread(FRDGBuilder& Graph, const FSceneView& View) override
		{
			// FSceneRenderer invokes this extension with the prepared FViewInfo after draw admission.
			if (InspectView) InspectView(static_cast<const FViewInfo&>(View));
			for (const auto& Request : TextureCaptures) Graph.RequestTextureCapture(Request);
		}

		void PostRenderBasePass_RenderThread(FRDGBuilder& Graph, const FSceneView&, const FGBufferGraphOutput& Output) override
		{
			if (PostRenderBasePass) PostRenderBasePass(Graph, Output);
		}

		auto PreDisplay_RenderThread(FRDGBuilder& Graph, const FPreDisplayInputs& Inputs) -> FRDGPassHandle override
		{
			return PreDisplay ? PreDisplay(Graph, Inputs) : FRDGPassHandle{};
		}
	};

	inline void EnqueueAttachmentReadback(FRHICommandListImmediate& Commands, FRHITexture* Source,
		FRHITextureSubresourceRange Range, std::shared_ptr<FRHITextureReadback>& Readback)
	{
		auto Copy = GDynamicRHI->RHICreateTexture(Commands,
			FRHITextureCreateDesc::Create2D("SceneAttachment", Source->GetSizeX(), Source->GetSizeY(), Source->GetFormat())
			.SetFlags(ETextureCreateFlags::DestinationCopy | ETextureCreateFlags::CPUReadback));
		ASSERT_NE(Copy, nullptr);
		Commands.Transition({Copy, Range, ERHIAccess::Discard, ERHIAccess::TransferWrite});
		Commands.CopyTexture(Source, Copy, std::array{FRHITextureCopyRegion{
			.SourceAspect = Range.Aspects, .DestinationAspect = Range.Aspects,
			.Extent = {Source->GetSizeX(), Source->GetSizeY(), 1}}});
		Readback = Commands.EnqueueTextureReadback(Copy);
	}

	inline auto EnqueueSceneColor(FRDGBuilder& Graph, const FPreDisplayInputs& Inputs,
		std::shared_ptr<FRHITextureReadback>& Readback) -> FRDGPassHandle
	{
		const std::array<TRDGTextureAccess<ERHIAccess::TransferRead>, 1> Sources{{
			{Inputs.SceneColor, {ERHITextureAspect::Color, 0, 1, 0, 1}}}};
		return AddEnqueueCopyPass(Graph, RDG_EVENT_NAME("Test.ReadPreDisplay"), Sources,
			[&Readback](FRHICommandListImmediate& Commands, const auto& Resolved) {
				EnqueueAttachmentReadback(Commands, Resolved[0].Texture, Resolved[0].Range, Readback);
			});
	}

	inline auto AddPreDisplayReadbackPass(FRDGBuilder& Graph, const FPreDisplayInputs& Inputs,
		FByteBuffer* SceneColor, FByteBuffer* DisplayInput = nullptr) -> FRDGPassHandle
	{
		const std::array Destinations{SceneColor, DisplayInput};
		const std::array Textures{Inputs.SceneColor, Inputs.DisplayInput};
		const FRHITextureSubresourceRange Color{ERHITextureAspect::Color, 0, 1, 0, 1};
		std::array<TRDGTextureAccess<ERHIAccess::TransferRead>, 2> Sources{};
		for (size_t Index = 0; Index < Sources.size(); ++Index)
			if (Destinations[Index]) Sources[Index] = {Textures[Index], Color};
		if (std::ranges::none_of(Sources, [](const auto& Source) { return Source.Texture != nullptr; })) return {};
		return AddEnqueueCopyPass(Graph, RDG_EVENT_NAME("Test.ReadPreDisplay"), Sources,
			[Destinations](FRHICommandListImmediate& Commands, const auto& Resolved) {
				ASSERT_FALSE(Commands.IsInsideRenderPass());
				for (size_t Index = 0; Index < Resolved.size(); ++Index)
					if (Resolved[Index].Texture) ReadCopySourcePixels(Commands, Resolved[Index].Texture, *Destinations[Index]);
			});
	}
}
