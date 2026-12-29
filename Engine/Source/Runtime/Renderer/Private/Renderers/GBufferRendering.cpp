#include "Renderers/GBufferRendering.h"
#include "Renderers/InstanceCullingContext.h"
#include "Renderers/MeshDrawCommandSubmission.h"
#include "Renderers/SceneViewPreparation.h"
#include "Renderers/MeshPassProcessor.h"
#include "RDG/RDG.h"

#include "RHICommandList.h"
#include "SceneView.h"
#include "Renderers/MeshDrawCommandPassSet.h"

namespace Durin
{

	DEFINE_RDG_PARAMETERS(FGBufferPassParameters)

	auto CreateGBufferTextures(FRDGBuilder& Graph, FSceneTextureExtent Extent) -> FGBufferTextures
	{
		const auto [Width, Height] = Extent;
		const auto Create = [&](const char* Name) {
			return Graph.CreateTexture({.Texture = FRHITextureCreateDesc::Create2D(Name, Width, Height, EPixelFormat::RGBA8_UNORM)
				.SetFlags(ETextureCreateFlags::RenderTargetable | ETextureCreateFlags::ShaderResource | ETextureCreateFlags::SourceCopy)}, Name);
		};
		FGBufferTextures Textures{{Create("Scene.GBuffer.Material"),
			Create("Scene.GBuffer.Normals"), Create("Scene.GBuffer.Surface")}};
		Textures.ModelData = Create("Scene.GBuffer.ModelData");
		return Textures;
	}

	auto AddGBufferPasses(
		FRDGBuilder& Graph, const FGBufferFeatureInputs& Inputs) -> FGBufferGraphOutput
	{
		if (!Inputs.SceneTextures.GBuffer) return {.Depth = Inputs.SceneTextures.Depth, .BasePassColor = Inputs.SceneTextures.Color};
		const auto& GBuffer = *Inputs.SceneTextures.GBuffer;
		if (!Inputs.SceneTextures.Color || !Inputs.SceneTextures.Depth
			|| !std::ranges::all_of(GBuffer.Colors, [](auto Color) { return Color != nullptr; }))
		{
			return {.Depth = Inputs.SceneTextures.Depth, .BasePassColor = Inputs.SceneTextures.Color};
		}
		auto& MeshPass = Inputs.MeshPasses.Get(RendererPrivate::EMeshPipelinePass::GBuffer);

		auto Parameters = Graph.AllocParameters<FGBufferPassParameters>();
		const auto ColorBinding = [](FRDGTextureRef Texture, bool bLoad) {
			return FRDGColorAttachmentBinding{Texture, {ERHITextureAspect::Color, 0, 1, 0, 1},
				bLoad ? ERHIRenderTargetLoadAction::Load : ERHIRenderTargetLoadAction::Clear};
		};
		for (size_t Index = 0; Index < GBuffer.Colors.size(); ++Index)
			Parameters->RenderTargets[Index] = ColorBinding(GBuffer.Colors[Index], Inputs.bLoadColors);
		Parameters->RenderTargets[3] = ColorBinding(Inputs.SceneTextures.Color, Inputs.bLoadSceneTextures);
		Parameters->RenderTargets[4] = ColorBinding(GBuffer.ModelData, Inputs.bLoadColors);
		Parameters->RenderTargets.DepthStencil = {Inputs.SceneTextures.Depth, {ERHITextureAspect::Depth, 0, 1, 0, 1},
			Inputs.bLoadSceneTextures ? ERHIRenderTargetLoadAction::Load : ERHIRenderTargetLoadAction::Clear};
		Parameters->View = Inputs.ViewUniform;
		Parameters->InstanceCulling.Scene = Inputs.SceneUniform;
		const auto& Clear = Inputs.View.ClearColor;
		Parameters->RenderTargets[3].ClearValue = FClearValueBinding(Clear.r, Clear.g, Clear.b, Clear.a);
		Parameters->RenderTargets.DepthStencil.ClearValue = FClearValueBinding(SceneDepthFar, 0u);
		if (!RendererPrivate::AddMeshPass(Graph, RDG_EVENT_NAME(GBufferPassName), &MeshPass,
			Inputs.View.ViewRect, Parameters)) return {};
		return {.bHasDrawCommands = MeshPass.GetMaxNumDraws() != 0, .Textures = GBuffer, .Depth = Inputs.SceneTextures.Depth, .BasePassColor = Inputs.SceneTextures.Color};
	}
} // namespace Durin
