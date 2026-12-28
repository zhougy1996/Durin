#include "Renderers/DeferredDirectionalLightingRendering.h"
#include "GBufferGraphOutput.h"
#include "Renderers/ViewInfo.h"
#include "Resources/RendererResources.h"
#include "RDG/RDG.h"

namespace Durin
{
	auto CreateDeferredEnvironmentParameters(FRDGBuilder& Graph, const FSceneEnvironmentInputs& Inputs) -> FDeferredEnvironmentParameters
	{
		const auto View = [&](const FRDGTextureParameter& Read) {
			return Read.Texture ? Graph.CreateSRV(Read.Texture, Read.Range) : nullptr;
		};
		return {Inputs.IrradianceSH, View(Inputs.Prefiltered), View(Inputs.BrdfLut), Inputs.Sampler};
	}

	auto CreateDeferredShadowParameters(FRDGBuilder& Graph, FRDGTextureRef Texture, FRHISampler* Sampler) -> FDeferredShadowParameters
	{
		const auto Desc = Graph.GetTextureDesc(Texture);
		if (!Desc || Desc->Dimension != ETextureDimension::Texture2D) return {};
		return {
			.DirectionalShadowTexture = Graph.CreateSRV(Texture, {ERHITextureAspect::Depth, 0, 1, 0, 1}),
			.DirectionalShadowSampler = Sampler};
	}

	auto CreateDeferredGBufferSRVs(FRDGBuilder& Graph, const FGBufferTextures& Textures, FRDGTextureRef Depth) -> FDeferredGBufferParameters
	{
		const auto ColorView = [&](FRDGTextureRef Texture) {
			return Texture ? Graph.CreateSRV(Texture, {ERHITextureAspect::Color, 0, 1, 0, 1}) : nullptr;
		};
		FDeferredGBufferParameters Views{};
		Views.GBufferMaterial = ColorView(Textures.Colors[0]);
		Views.GBufferNormals = ColorView(Textures.Colors[1]);
		Views.GBufferSurface = ColorView(Textures.Colors[2]);
		Views.GBufferModelData = ColorView(Textures.ModelData);
		Views.SceneDepth = Depth ? Graph.CreateSRV(Depth, {ERHITextureAspect::Depth, 0, 1, 0, 1}) : nullptr;
		return Views;
	}

	auto SetupDeferredLightingInputs(FRDGBuilder& Graph, const FViewInfo& View,
		const FAmbientOcclusionGraphOutput& AO, FRendererResources& Resources,
		FDeferredDirectionalLightingPassResources& Output) -> void
	{
		auto& Parameters = Output.Composition;
		const auto& GBuffer = View.GBufferOutput;
		if (!GBuffer.Textures) return;
		Parameters.GBuffer = CreateDeferredGBufferSRVs(Graph, *GBuffer.Textures, GBuffer.Depth);
		Output.FallbackShadow.DirectionalShadowSampler = Resources.DeferredLighting.FallbackShadowSampler.GetReference();
		if (auto* White = Resources.DefaultTextures.Get_RenderThread(EDefaultTexture::White))
		{
			const auto Texture = Graph.RegisterExternalTexture(FTextureRHIRef(White), "Scene.Default.White",
				ERHIAccess::GraphicsShaderRead, ERHIAccess::GraphicsShaderRead);
			Output.White = Graph.CreateSRV(Texture, {ERHITextureAspect::Color, 0, 1, 0, 1});
		}
		Parameters.bAmbientOcclusionEnabled = AO.Filtered != nullptr;
		Parameters.GroundTruthAmbientOcclusionResolved = AO.Filtered ? (AO.Resolved ? AO.Resolved : AO.Filtered) : Output.White;
	}
} // namespace Durin
