#pragma once

#include "CoreMinimal.h"
#include "IRendererModule.h"
#include "Renderers/ViewInfo.h"
#include "SceneViewExtension.h"
#include "RDG/RDG.h"
#include "RDG/RDGTextureTransfer.h"
#include "TextureCopyReadbackTestSupport.h"

namespace Durin::Tests
{
	struct FPassCapture final : ISceneViewExtension
	{
		std::vector<FRDGTextureCaptureRequest> TextureCaptures;
		std::function<void(const FSceneRenderPlan&)> InspectPlan;
		std::function<void(FRDGBuilder&, const FGBufferGraphOutput&)> PostRenderBasePass;
		std::function<FRDGPassHandle(FRDGBuilder&, const FPreDisplayInputs&)> PreDisplay;

		void AttachTo(FSceneViewFamily& Family) const
		{
			if (InspectPlan || !TextureCaptures.empty() || PostRenderBasePass || PreDisplay) Family.AddViewExtension(std::make_shared<FPassCapture>(*this));
		}

		void PreRenderView_RenderThread(FRDGBuilder& Graph, const FSceneView& View) override
		{
			// FSceneRenderer invokes this extension with the prepared FViewInfo after draw admission.
			if (InspectPlan) InspectPlan(*static_cast<const FViewInfo&>(View).Logical.PreparedView);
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

	inline auto AddPreDisplayReadbackPass(FRDGBuilder& Graph, const FPreDisplayInputs& Inputs,
		FByteBuffer* SceneColor, FByteBuffer* DisplayInput = nullptr, FByteBuffer* IsolatedLighting = nullptr) -> FRDGPassHandle
	{
		const std::array Destinations{SceneColor, DisplayInput, IsolatedLighting};
		const std::array Textures{Inputs.SceneColor, Inputs.DisplayInput, Inputs.IsolatedLighting};
		const FRHITextureSubresourceRange Color{ERHITextureAspect::Color, 0, 1, 0, 1};
		std::array<TRDGTextureAccess<ERHIAccess::TransferRead>, 3> Sources{};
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
