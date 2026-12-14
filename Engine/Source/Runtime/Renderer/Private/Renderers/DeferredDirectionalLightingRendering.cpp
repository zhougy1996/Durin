#include "Renderers/DeferredDirectionalLightingRendering.h"
#include "Renderers/GBufferRendering.h"
#include "Renderers/VolumetricCloudRendering.h"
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

	auto CreateDeferredShadowParameters(FRDGBuilder& Graph, FRDGTextureRef Cascades, FRDGTextureRef Fallback,
		FRHISampler* ShadowSampler, FRHISampler* FallbackSampler) -> FDeferredShadowParameters
	{
		const auto Texture = Cascades ? Cascades : Fallback;
		const auto Desc = Graph.GetTextureDesc(Texture);
		if (!Desc) return {};
		return {
			.DirectionalShadowTexture = Graph.CreateSRV(Texture, {ERHITextureAspect::Depth, 0, Desc->NumMips, 0, Desc->ArraySize}),
			.DirectionalShadowSampler = Cascades && ShadowSampler ? ShadowSampler : FallbackSampler,
			.bEnabled = Cascades != nullptr};
	}

	auto CreateDeferredAOParameters(const FAmbientOcclusionGraphOutput& Output, FRDGTextureSRVRef WhiteView) -> FDeferredAOParameters
	{
		const bool bEnabled = Output.Filtered != nullptr;
		if (!bEnabled) return {WhiteView, WhiteView, WhiteView, WhiteView};
		return {
			.GroundTruthAmbientOcclusionRaw = Output.RawDiagnostic ? Output.RawDiagnostic : Output.Filtered,
			.GroundTruthAmbientOcclusionFiltered = Output.Filtered,
			.GroundTruthAmbientOcclusionResolved = Output.Resolved ? Output.Resolved : Output.Filtered,
			.GroundTruthAmbientOcclusionSelector = Output.Selector ? Output.Selector : WhiteView,
			.bEnabled = true, .bHalfResolution = Output.Resolved != nullptr};
	}

	auto CreateDeferredVisibilityParameters(FRDGBuilder& Graph, FRDGTextureRef Contact,
		FRDGTextureRef Cloud, FRDGTextureSRVRef WhiteView) -> FDeferredVisibilityParameters
	{
		const auto Select = [&](FRDGTextureRef Texture) {
			return Texture ? Graph.CreateSRV(Texture, {ERHITextureAspect::Color, 0, 1, 0, 1}) : WhiteView;
		};
		return {Select(Contact), Select(Cloud), Contact != nullptr, Cloud != nullptr};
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
		Views.GBufferModelData = Textures.ModelData ? ColorView(Textures.ModelData) : Views.GBufferMaterial;
		Views.SceneDepth = Depth ? Graph.CreateSRV(Depth, {ERHITextureAspect::Depth, 0, 1, 0, 1}) : nullptr;
		return Views;
	}

	auto AddDeferredDirectionalLightingPasses(
		FRDGBuilder& Graph, FRHICommandListImmediate& Commands, const FDeferredLightingFeatureInputs& Inputs
	)
		-> FDeferredLightingGraphOutput
	{
		const auto& View = Inputs.View;
		FDeferredLightingGraphOutput Output{};
		auto& Parameters = Output.Inputs.Composition;
		const auto& Shared = View.GraphResources;
		const auto& GBuffer = View.GBufferOutput;
		if (!GBuffer.Textures) return Output;
		Parameters.Lighting = Shared.FullscreenLighting;
		Parameters.LocalLighting.LocalLights = Shared.LocalLights;
		Parameters.GBuffer = CreateDeferredGBufferSRVs(Graph, *GBuffer.Textures, GBuffer.Depth);
		Output.Inputs.Shadow = Shared.Shadow;
		auto& Shadow = Output.Inputs.Shadow;
		if (Shadow.DirectionalShadowTexture && !Shadow.DirectionalShadowSampler)
			Shadow.DirectionalShadowSampler = Inputs.LightingResources.FallbackShadowSampler.GetReference();
		Parameters.Environment = Shared.Environment;
		if (!Parameters.Environment.EnvironmentSampler)
			Parameters.Environment.EnvironmentSampler = Inputs.LightingResources.FallbackEnvironmentSampler.GetReference();
		const auto WhiteView = Shared.DefaultWhite ? Graph.CreateSRV(Shared.DefaultWhite, {ERHITextureAspect::Color, 0, 1, 0, 1}) : nullptr;
		Parameters.AmbientOcclusion = CreateDeferredAOParameters(Inputs.AmbientOcclusion, WhiteView);
		Output.Inputs.Visibility = CreateDeferredVisibilityParameters(Graph, Inputs.ContactShadow.Visibility,
			Inputs.CloudShadow.Visibility, WhiteView);
		if (View.Logical.Requirements.bIsolatedDeferred)
			Output.IsolatedLighting = DeferredLighting::AddIsolatedLightingPass(Graph, Commands, Inputs, Output.Inputs);
		return Output;
	}
} // namespace Durin
