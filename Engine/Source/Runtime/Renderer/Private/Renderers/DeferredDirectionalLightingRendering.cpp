#include "Renderers/DeferredDirectionalLightingRendering.h"
#include "Renderers/GBufferRendering.h"
#include "Renderers/ViewInfo.h"
#include "Resources/DeferredLightingResources.h"
#include "RDG/RDG.h"

namespace Durin
{
	auto CreateDeferredEnvironmentParameters(FRDGBuilder& Graph, const FSceneEnvironmentInputs& Inputs) -> FDeferredEnvironmentParameters
	{
		const auto View = [&](const FRDGTextureParameter& Read) {
			return Read.Texture ? Graph.CreateSRV(Read.Texture, Read.Range) : nullptr;
		};
		return {View(Inputs.Irradiance), View(Inputs.Prefiltered), View(Inputs.BrdfLut), Inputs.Sampler};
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

	auto CreateDeferredLightingInputs(FRDGBuilder& Graph, const FViewInfo& View,
		const FAmbientOcclusionGraphOutput& AO, const FDeferredLightingResources& Resources)
		-> FDeferredDirectionalLightingPassResources
	{
		FDeferredDirectionalLightingPassResources Output{};
		auto& Parameters = Output.Composition;
		const auto& Shared = View.GraphResources;
		const auto& GBuffer = View.GBufferOutput;
		if (!GBuffer.Textures) return Output;
		Parameters.Lighting = Shared.FullscreenLighting;
		Parameters.LocalLighting.LocalLights = Shared.LocalLights;
		Parameters.GBuffer = CreateDeferredGBufferSRVs(Graph, *GBuffer.Textures, GBuffer.Depth);
		Output.FallbackShadow = Shared.FallbackShadow;
		Output.FallbackShadow.DirectionalShadowSampler = Resources.FallbackShadowSampler.GetReference();
		Parameters.Environment = Shared.Environment;
		if (!Parameters.Environment.EnvironmentSampler)
			Parameters.Environment.EnvironmentSampler = Resources.FallbackEnvironmentSampler.GetReference();
		const auto WhiteView = Shared.DefaultWhite ? Graph.CreateSRV(Shared.DefaultWhite, {ERHITextureAspect::Color, 0, 1, 0, 1}) : nullptr;
		Output.White = WhiteView;
		Parameters.bAmbientOcclusionEnabled = View.Settings.AmbientOcclusion.bEnabled && AO.Filtered;
		Parameters.GroundTruthAmbientOcclusionResolved = Parameters.bAmbientOcclusionEnabled
			? (AO.Resolved ? AO.Resolved : AO.Filtered) : WhiteView;
		return Output;
	}
} // namespace Durin
