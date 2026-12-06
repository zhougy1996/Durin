#include "Renderers/DeferredDirectionalLightingRendering.h"
#include "Renderers/GBufferRendering.h"
#include "RDG/RDG.h"
#include "Renderers/SceneTextureGroupParameters.h"
#include "Renderers/VolumetricCloudRendering.h"
#include "Renderers/SceneRenderTelemetry.h"
#include "Renderers/DirectionalShadowRenderer.h"
#include "Renderers/RendererRDGAllocator.h"
#include "Resources/DefaultTextureResources.h"

#include "Renderers/SceneRendererProfiling.h"
#include "Profiling/Profiling.h"
#include "RHICommandList.h"
#include "RenderingThread.h"
#include "Resources/RenderTargetLayouts.h"
#include "SceneView.h"

namespace Durin
{
	DEFINE_RDG_PARAMETERS(FDeferredDirectionalLightingPassResources)
	DEFINE_RDG_PARAMETERS(FDeferredDirectionalLightingPassParameters)

	auto AddDeferredDirectionalLightingPasses(
		FRDGBuilder& Graph, FRHICommandListImmediate& Commands, const FDeferredLightingFeatureInputs& Inputs
	)
		-> FDeferredLightingGraphOutput
	{
		const auto& RecordView = Inputs.View;
		const auto& Options = Inputs.Options;
		auto* DirectionalShadowTexture =
			Inputs.DirectionalShadowRenderer.GetTexture_RenderThread();
		auto* EnvironmentSampler = Inputs.Environment.Sampler;
		const auto [Width, Height] = Inputs.Extent;
		const bool bIsolated = Inputs.Outputs.bIsolated;
		auto Parameters = Graph.AllocParameters<
			FDeferredDirectionalLightingPassParameters>();
		Parameters->Inputs.LocalLights = Inputs.Resolved.Lighting.LocalRead;
		if (Inputs.GBuffer.Textures)
		{
			SceneTextureGroups::FillGBuffer(Inputs.GBuffer.Textures, Parameters->Inputs.GBuffer);
			Parameters->Inputs.SceneDepth = {Inputs.GBuffer.Depth, {ERHITextureAspect::Depth, 0, 1, 0, 1}};
		}
		Parameters->Inputs.AmbientOcclusion = Inputs.AmbientOcclusion;
		if (Inputs.ContactShadow.Visibility)
			Parameters->Inputs.ContactVisibility = {
				Inputs.ContactShadow.Visibility, {ERHITextureAspect::Color, 0, 1, 0, 1}};
		if (Inputs.CloudShadow.Visibility)
			Parameters->Inputs.CloudShadowVisibility = {
				Inputs.CloudShadow.Visibility,
				{ERHITextureAspect::Color, 0, 1, 0, 1}
			};
		SceneTextureGroups::FPersistentTextureReads{Parameters->Inputs}.AssignLighting(
			{Inputs.DirectionalShadow, DirectionalShadowTexture},
			{Inputs.DefaultWhite, Inputs.DefaultTextures.Get_RenderThread(EDefaultTexture::White)},
			{Inputs.DirectionalShadow ? nullptr : Inputs.DefaultShadowArray, Inputs.DefaultTextures.GetArray_RenderThread()}, Inputs.Environment);
		const auto TextureHandle = [](const FRDGTextureParameter& Read) {
			return Read.Texture;
		};
		FDeferredLightingPolicy Policy{
			.PersistentAliases = {Inputs.DirectionalShadow, Inputs.DefaultWhite, Inputs.DefaultShadowArray,
				TextureHandle(Inputs.Environment.Irradiance), TextureHandle(Inputs.Environment.Prefiltered),
				TextureHandle(Inputs.Environment.BrdfLut)},
			.EnvironmentSampler = EnvironmentSampler,
			.DirectionalShadowSampler = Inputs.DirectionalShadowRenderer.GetSampler_RenderThread(),
			.bProduction = Inputs.Outputs.bSceneColor
		};
		if (Inputs.GBuffer.Textures && Inputs.GBuffer.Textures->ModelData)
			Parameters->Inputs.ModelData = FRDGTextureParameter{Inputs.GBuffer.Textures->ModelData, {ERHITextureAspect::Color, 0, 1, 0, 1}};
		FDeferredLightingGraphOutput Output{.Inputs = Parameters->Inputs, .Policy = Policy};
		if (!bIsolated) return Output;

		Parameters->Inputs.BasePassColor = {Inputs.GBuffer.BasePassColor, {ERHITextureAspect::Color, 0, 1, 0, 1}};
		Policy.bProduction = false;
		const auto Lighting = Inputs.bOmitIsolatedLightingUniform ? FRHIUniformBufferRange{} : Inputs.Resolved.Lighting.UniformBuffer;
		auto Selected = SelectDeferredLightingResources(Parameters->Inputs, Policy, RecordView, Options, Lighting);
		auto& Telemetry = Inputs.Telemetry.View.Deferred;
		if (!Selected)
		{
			++Telemetry.DeferredDirectionalUnavailableViews;
			return Output;
		}
		Selected->GroundTruthAmbientOcclusionDebugMode = static_cast<uint32>(Options.GroundTruthAmbientOcclusionDebugMode);
		auto Draw = Inputs.Renderer.PrepareIsolated_RenderThread(Commands, *Selected);
		if (!Draw)
		{
			++Telemetry.DeferredDirectionalPassFailures;
			return Output;
		}
		const auto Target = Graph.CreateTexture({
			.Texture = FDeferredDirectionalLightingRenderer::DescribeTarget(Width, Height),
			.ObservationTag = static_cast<uint32>(ERDGAllocationObservation::DeferredDirectional)},
			"Scene.DeferredDirectionalLighting.Isolated");
		Parameters->IsolatedDeferredOutput = {Target, {ERHITextureAspect::Color, 0, 1, 0, 1}};
		const auto IsolatedPass = Graph.AddPass(DeferredDirectionalLightingPassName, ERDGPassType::Graphics, Parameters,
			[Draw = std::move(Draw), &Renderer = Inputs.Renderer, &Telemetry, Width, Height,
			 bDebug = Options.DeferredDirectionalDebugMode != EDeferredDirectionalDebugMode::Disabled](
				FRHICommandListImmediate& Cmd, const FDeferredDirectionalLightingPassParameters& P, const FRDGParameterResolver& Resolver) {
				auto* Color = Resolver.GetColorAttachment(P.IsolatedDeferredOutput).Texture;
				TScopedRendererGPUTimingQuery Timing(Cmd, GetDeferredDirectionalTimingQuerySink());
				Renderer.DrawIsolated_RenderThread(Cmd, Color, *Draw);
				Timing.End();
				++Telemetry.DeferredDirectionalEnabledViews;
				Telemetry.DeferredDirectionalOutputBytes = FDeferredDirectionalLightingRenderer::CalculateTargetBytes(Width, Height);
				if (bDebug) ++Telemetry.DeferredDirectionalDebugViews;
				Timing.Commit();
				if (auto Capture = GetDeferredDirectionalCaptureSink()) Capture(Cmd, Color);
			});
		Graph.MarkPassRoot(IsolatedPass, "Requested isolated lighting diagnostic");
		if (Options.GroundTruthAmbientOcclusionDebugMode != EGroundTruthAmbientOcclusionDebugMode::Disabled)
			Output.DisplayColor = Target;
		return Output;
	}

	auto SelectDeferredLightingResources(const FDeferredDirectionalLightingPassResources& Resources, const FDeferredLightingPolicy& Policy, const FSceneView& RenderView, const FSceneViewRenderOptions& Options, const FRHIUniformBufferRange& Lighting)
		-> std::optional<FDeferredDirectionalLightingRenderer::FRenderParameters>
	{
		if (!Resources.SceneDepth.Texture || (!Policy.bProduction && !Resources.BasePassColor.Texture)
			|| std::ranges::any_of(Resources.GBuffer, [](const auto& Read) { return !Read.Texture; }))
			return std::nullopt;
		const auto Persistent = [&](FRDGTextureRef Texture) {
			return SceneTextureGroups::FindPersistentTextureRead(Resources, Texture);
		};
		const auto Field = [](const FRDGTextureParameter& Input) { return Input.Texture ? &Input : nullptr; };
		const auto* DirectionalShadowTexture = Persistent(Policy.PersistentAliases.DirectionalShadow);
		const auto* White = Persistent(Policy.PersistentAliases.White);
		const auto* ContactVisibility = Field(Resources.ContactVisibility);
		const auto* CloudShadowVisibility = Field(Resources.CloudShadowVisibility);
		const auto AO = Resources.AmbientOcclusion.Select(White);
		FDeferredDirectionalLightingRenderer::FRenderParameters Result;
		auto& Shader = Result.Shader;
		Shader.BasePassColor.Field = Field(Resources.BasePassColor);
		Shader.GBufferMaterial.Field = &Resources.GBuffer[0];
		Shader.GBufferNormals.Field = Field(Resources.GBuffer[1]);
		Shader.GBufferSurface.Field = Field(Resources.GBuffer[2]);
		Shader.GBufferModelData.Field = Resources.ModelData.Texture ? &Resources.ModelData : &Resources.GBuffer[0];
		Shader.SceneDepth.Field = Field(Resources.SceneDepth);
		Shader.EnvironmentIrradiance.Field = Persistent(Policy.PersistentAliases.Irradiance);
		Shader.EnvironmentPrefiltered.Field = Persistent(Policy.PersistentAliases.Prefiltered);
		Shader.EnvironmentBrdfLut.Field = Persistent(Policy.PersistentAliases.BrdfLut);
		Shader.EnvironmentSampler = Policy.EnvironmentSampler;
		Result.bDirectionalShadowEnabled = DirectionalShadowTexture != nullptr;
		Shader.DirectionalShadowTexture.Field = DirectionalShadowTexture
			? DirectionalShadowTexture : Persistent(Policy.PersistentAliases.ShadowArray);
		Shader.DirectionalShadowSampler = DirectionalShadowTexture ? Policy.DirectionalShadowSampler : nullptr;
		Shader.GroundTruthAmbientOcclusionRaw.Field = AO.Raw;
		Shader.GroundTruthAmbientOcclusionFiltered.Field = AO.Filtered;
		Shader.GroundTruthAmbientOcclusionResolved.Field = AO.Resolved;
		Shader.GroundTruthAmbientOcclusionSelector.Field = AO.Selector;
		Shader.ContactVisibility.Field = ContactVisibility ? ContactVisibility : White;
		Shader.VolumetricCloudVisibility.Field = CloudShadowVisibility ? CloudShadowVisibility : White;
		Shader.LocalLights = Resources.LocalLights.Buffer ? &Resources.LocalLights : nullptr;
		Shader.Lighting = Lighting;
		Result.bAmbientOcclusionEnabled = AO.bEnabled;
		Result.bHalfResolution = AO.bHalfResolution;
		Result.View = &RenderView;
		Result.DiagnosticMode = static_cast<uint32>(Policy.bProduction ? EDeferredDirectionalDebugMode::Disabled : Options.DeferredDirectionalDebugMode);
		Result.bContactVisibilityEnabled = ContactVisibility != nullptr;
		Result.bContactVisibilityDebug = ContactVisibility && RenderView.Settings.DirectionalShadow.bShowContactDebug;
		Result.bVolumetricCloudVisibilityEnabled = CloudShadowVisibility != nullptr;
		return Result;
	}

} // namespace Durin
