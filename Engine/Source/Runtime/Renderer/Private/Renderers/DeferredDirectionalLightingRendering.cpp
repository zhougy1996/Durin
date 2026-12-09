#include "Renderers/DeferredDirectionalLightingRendering.h"
#include "Renderers/GBufferRendering.h"
#include "RDG/RDG.h"
#include "Renderers/VolumetricCloudRendering.h"
#include "Renderers/SceneRenderTelemetry.h"
#include "Renderers/DirectionalShadowRenderer.h"
#include "Renderers/RendererRDGAllocator.h"

#include "Renderers/SceneRendererProfiling.h"
#include "Profiling/Profiling.h"
#include "RHICommandList.h"
#include "RenderingThread.h"
#include "SceneView.h"

namespace Durin
{
	DEFINE_RDG_PARAMETERS(FDeferredShadowParameters)
	DEFINE_RDG_PARAMETERS(FDeferredVisibilityParameters)
	DEFINE_RDG_PARAMETERS(FDeferredAOParameters)
	DEFINE_RDG_PARAMETERS(FDeferredDirectionalLightingPassResources)
	DEFINE_RDG_PARAMETERS(FDeferredDirectionalLightingPassParameters)

	BEGIN_RDG_PARAMETERS(FDeferredLightingCaptureParameters)
		RDG_PARAMETER_FIELD(Color, (FRDGTextureParameter), MakeRDGTextureReadMetadata)
	END_RDG_PARAMETERS();
	DEFINE_RDG_PARAMETERS(FDeferredLightingCaptureParameters)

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
			.Bindings = {.DirectionalShadowTexture = Graph.CreateSRV(Texture, {ERHITextureAspect::Depth, 0, Desc->NumMips, 0, Desc->ArraySize}),
			.DirectionalShadowSampler = Cascades && ShadowSampler ? ShadowSampler : FallbackSampler},
			.bEnabled = Cascades != nullptr};
	}

	auto CreateDeferredAOParameters(const FAmbientOcclusionGraphOutput& Output, FRDGTextureSRVRef WhiteView) -> FDeferredAOParameters
	{
		const bool bEnabled = Output.Filtered != nullptr;
		if (!bEnabled) return {{WhiteView, WhiteView, WhiteView, WhiteView}};
		return {
			.Bindings = {.GroundTruthAmbientOcclusionRaw = Output.RawDiagnostic ? Output.RawDiagnostic : Output.Filtered,
			.GroundTruthAmbientOcclusionFiltered = Output.Filtered,
			.GroundTruthAmbientOcclusionResolved = Output.Resolved ? Output.Resolved : Output.Filtered,
			.GroundTruthAmbientOcclusionSelector = Output.Selector ? Output.Selector : WhiteView},
			.bEnabled = true, .bHalfResolution = Output.Resolved != nullptr};
	}

	auto CreateDeferredVisibilityParameters(FRDGBuilder& Graph, FRDGTextureRef Contact,
		FRDGTextureRef Cloud, FRDGTextureSRVRef WhiteView) -> FDeferredVisibilityParameters
	{
		const auto Select = [&](FRDGTextureRef Texture) {
			return Texture ? Graph.CreateSRV(Texture, {ERHITextureAspect::Color, 0, 1, 0, 1}) : WhiteView;
		};
		return {{Select(Contact), Select(Cloud)}, Contact != nullptr, Cloud != nullptr};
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
		const auto& RecordView = Inputs.View;
		const auto& Options = Inputs.Options;
		const auto [Width, Height] = Inputs.Extent;
		auto Parameters = Graph.AllocParameters<
			FDeferredDirectionalLightingPassParameters>();
		Parameters->Inputs.LocalLighting.LocalLights = Inputs.Resolved.Lighting.LocalLights;
		if (Inputs.GBuffer.Textures)
			Parameters->Inputs.GBuffer = CreateDeferredGBufferSRVs(Graph, *Inputs.GBuffer.Textures, Inputs.GBuffer.Depth);
		Parameters->Inputs.Shadow = CreateDeferredShadowParameters(Graph, Inputs.DirectionalShadow, Inputs.DefaultShadowArray,
			Inputs.DirectionalShadowRenderer.GetSampler_RenderThread(), Inputs.Renderer.GetFallbackShadowSampler_RenderThread());
		Parameters->Inputs.Environment = CreateDeferredEnvironmentParameters(Graph, Inputs.Environment);
		const auto WhiteView = Inputs.DefaultWhite ? Graph.CreateSRV(Inputs.DefaultWhite, {ERHITextureAspect::Color, 0, 1, 0, 1}) : nullptr;
		Parameters->Inputs.AmbientOcclusion = CreateDeferredAOParameters(Inputs.AmbientOcclusion, WhiteView);
		Parameters->Inputs.Visibility = CreateDeferredVisibilityParameters(Graph, Inputs.ContactShadow.Visibility,
			Inputs.CloudShadow.Visibility, WhiteView);
		FDeferredLightingGraphOutput Output{.Inputs = Parameters->Inputs};
		if (!Inputs.bIsolated) return Output;

		if (Inputs.GBuffer.BasePassColor)
			Parameters->BasePass.BasePassColor = Graph.CreateSRV(Inputs.GBuffer.BasePassColor, {ERHITextureAspect::Color, 0, 1, 0, 1});
		const auto Lighting = Inputs.bOmitIsolatedLightingUniform ? FRHIUniformBufferRange{} : Inputs.Resolved.Lighting.UniformBuffer;
		auto Selected = SelectDeferredLightingResources(Parameters.Get(), RecordView, Options, Lighting);
		auto& Telemetry = Inputs.Telemetry.View.Deferred;
		if (!Selected)
		{
			++Telemetry.DeferredDirectionalUnavailableViews;
			return Output;
		}
		Selected->GroundTruthAmbientOcclusionDebugMode = static_cast<uint32>(Options.GroundTruthAmbientOcclusionDebugMode);
		auto Draw = Parameters->Inputs.LocalLighting.LocalLights ? Inputs.Renderer.PrepareIsolated_RenderThread(Commands, *Selected) : nullptr;
		if (!Draw)
		{
			++Telemetry.DeferredDirectionalPassFailures;
			return Output;
		}
		const auto Target = Graph.CreateTexture({
			.Texture = FDeferredDirectionalLightingRenderer::DescribeTarget(Width, Height),
			.ObservationTag = static_cast<uint32>(ERDGAllocationObservation::DeferredDirectional)},
			"Scene.DeferredDirectionalLighting.Isolated");
		const FRHITextureSubresourceRange ColorRange{ERHITextureAspect::Color, 0, 1, 0, 1};
		Parameters->RenderTargets[0] = {Target, ColorRange, ERHIRenderTargetLoadAction::Clear, ERHIRenderTargetStoreAction::Store};
		const auto& Clear = RecordView.ClearColor;
		FRDGRasterPassOptions Raster;
		Raster.ColorClearValues[0] = FClearValueBinding(Clear.r, Clear.g, Clear.b, Clear.a);
		const auto* Params = &Parameters.Get();
		const auto IsolatedPass = Graph.AddRasterPass(RDG_EVENT_NAME(DeferredDirectionalLightingPassName), Parameters,
			[Draw = std::move(Draw), &Renderer = Inputs.Renderer, &Telemetry, OutputBytes = FDeferredDirectionalLightingRenderer::CalculateTargetBytes(Width, Height), Params,
			 bDebug = Options.DeferredDirectionalDebugMode != EDeferredDirectionalDebugMode::Disabled](
				FRHICommandListImmediate& Cmd) {
				TScopedRendererGPUTimingQuery Timing(Cmd, GetDeferredDirectionalTimingQuerySink());
				Renderer.DrawIsolated_RenderThread(Cmd, *Params, *Draw);
				Timing.End();
				++Telemetry.DeferredDirectionalEnabledViews;
				Telemetry.DeferredDirectionalOutputBytes = OutputBytes;
				if (bDebug) ++Telemetry.DeferredDirectionalDebugViews;
				Timing.Commit();
			}, Raster);
		Graph.MarkPassRoot(IsolatedPass, "Requested isolated lighting diagnostic");
		if (const auto Capture = GetDeferredDirectionalCaptureSink())
		{
			auto Reads = Graph.AllocParameters<FDeferredLightingCaptureParameters>();
			Reads->Color = {Target, ColorRange};
			const auto* CaptureParams = &Reads.Get();
			const auto Pass = Graph.AddPass(RDG_EVENT_NAME("Scene.CaptureDeferredDirectionalLighting"), ERDGPassType::Graphics, Reads,
				[Capture, CaptureParams](FRHICommandListImmediate& Cmd) { Capture(Cmd, CaptureParams->Color.Texture->GetRHI()); });
			Graph.MarkPassRoot(Pass, "Isolated lighting capture");
		}
		if (Options.GroundTruthAmbientOcclusionDebugMode != EGroundTruthAmbientOcclusionDebugMode::Disabled)
			Output.DisplayColor = Target;
		return Output;
	}

	auto SelectDeferredLightingResources(const FDeferredDirectionalLightingPassResources& Resources, const FSceneView& RenderView, const FRHIUniformBufferRange& Lighting)
		-> std::optional<FDeferredDirectionalLightingRenderer::FRenderParameters>
	{
		if (!Resources.GBuffer.IsComplete())
			return std::nullopt;
		FDeferredDirectionalLightingRenderer::FRenderParameters Result;
		auto& Shader = Result.Shader;
		Result.GBuffer = Resources.GBuffer;
		Result.Environment = Resources.Environment;
		Result.Shadow = Resources.Shadow;
		Shader.Lighting = Lighting;
		Result.AmbientOcclusion = Resources.AmbientOcclusion;
		Result.View = &RenderView;
		Result.Visibility = Resources.Visibility;
		Result.bContactVisibilityDebug = Resources.Visibility.bContactEnabled && RenderView.Settings.DirectionalShadow.bShowContactDebug;
		return Result;
	}

	auto SelectDeferredLightingResources(const FDeferredDirectionalLightingPassParameters& Pass, const FSceneView& View, const FSceneViewRenderOptions& Options, const FRHIUniformBufferRange& Lighting)
		-> std::optional<FDeferredDirectionalLightingRenderer::FRenderParameters>
	{
		if (!Pass.BasePass.BasePassColor) return std::nullopt;
		auto Result = SelectDeferredLightingResources(Pass.Inputs, View, Lighting);
		if (Result) Result->DiagnosticMode = static_cast<uint32>(Options.DeferredDirectionalDebugMode);
		return Result;
	}

} // namespace Durin
