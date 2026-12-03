#include "Renderers/PostProcessRendering.h"
#include "Renderers/GBufferRendering.h"
#include "RDG/RDG.h"
#include "Renderers/SceneRenderTelemetry.h"
#include "Renderers/GBufferDebugRenderer.h"
#include "Renderers/PostProcessRenderer.h"
#include "Renderers/MaterialSceneTextures.h"
#include "Materials/MaterialShaderMap.h"
#include "Renderers/RendererRDGAllocator.h"

#include "Renderers/SceneRendererProfiling.h"
#include "Profiling/Profiling.h"
#include "RHICommandList.h"
#include "RenderingThread.h"
#include "SceneView.h"

namespace Durin
{
	DURIN_DEFINE_RDG_PARAMETERS(FPostProcessMaterialOutput)
	DURIN_DEFINE_RDG_PARAMETERS(FPostProcessPassResources)
	DURIN_DEFINE_RDG_PARAMETERS(FPostProcessPassParameters)

	namespace
	{
		struct FMaterialEffectParameters
		{
			FMaterialSceneTexturePassParameters Scene;
			FRDGColorAttachmentBinding Output;
			TRDGValueRead<FSceneColorPassResult> Input;
			TRDGValueWrite<bool> Applied;
			static auto GetRDGParametersMetadata() -> const FRDGParametersMetadata*
			{
				using P = FMaterialEffectParameters;
				static const std::array Members{
					MakeRDGNestedParameterMemberMetadata<P, decltype(P::Scene)>("Scene", offsetof(P, Scene), FMaterialSceneTexturePassParameters::GetRDGParametersMetadata()),
					MakeRDGColorAttachmentBindingMetadata<P, decltype(P::Output)>("Output", offsetof(P, Output)),
					MakeRDGValueParameterMemberMetadata<P, decltype(P::Input), FSceneColorPassResult>("Input", offsetof(P, Input)),
					MakeRDGValueParameterMemberMetadata<P, decltype(P::Applied), bool>("Applied", offsetof(P, Applied))};
				static const auto Metadata = MakeInlineRDGParametersMetadata<P>("FMaterialEffectParameters", Members);
				return &Metadata;
			}
		};
		auto AddPostProcessMaterialPass(FRDGBuilder& Graph, FPostProcessRenderer& Renderer,
			const FSceneView& View, const FSceneColorGraphOutput& SceneColor,
			std::shared_ptr<const FPreparedPostProcessMaterial> Prepared) -> FPostProcessMaterialOutput
		{
			if (!Prepared) return {};
			FMaterialSceneTextureInputs Textures;
			Textures.PostProcessInput0 = SceneColor.Color;
			Textures.SceneDepth = FScreenPassTexture{SceneColor.Depth, Textures.PostProcessInput0->ViewMin, Textures.PostProcessInput0->ViewSize};
			const auto Projection = Math::TransposeToFloat(View.ProjectionMatrix);
			for (uint32 Row = 0; Row < 4; ++Row) Textures.ProjectionRows[Row] = Projection[Row];
			Textures.ClearDepth = View.DepthConvention == ESceneDepthConvention::ReversedZ ? 0.f : 1.f;
			auto Effect = Graph.AllocParameters<FMaterialEffectParameters>();
			if (!TryFillMaterialSceneTextureParameters(Graph,
				Prepared->Material.ShaderMap->GetCompilationOutput().Entries[0], Textures, Effect->Scene))
				return {};
			const auto Extent = Graph.GetTextureDesc(SceneColor.Color.Texture)->Extent;
			const FClearValueBinding ClearColor(View.ClearColor.r, View.ClearColor.g, View.ClearColor.b, View.ClearColor.a);
			const auto Output = Graph.CreateTexture({.Texture = FRHITextureCreateDesc::Create2D(
				"PostProcessMaterialOutput", Extent.x, Extent.y, EPixelFormat::RGBA16_FLOAT)
				.SetFlags(ETextureCreateFlags::RenderTargetable | ETextureCreateFlags::ShaderResource | ETextureCreateFlags::SourceCopy)
				.SetClearValue(ClearColor)}, "Material.PostProcessOutput");
			const auto Applied = Graph.CreateValue<bool>("Scene.PostProcessMaterial.Applied", "optional-material-result");
			Effect->Output = {Output, {ERHITextureAspect::Color, 0, 1, 0, 1}, ERHIRenderTargetLoadAction::Clear};
			Effect->Input = {SceneColor.Completion};
			Effect->Applied = {Applied};
			FRDGRasterPassOptions Raster;
			Raster.ColorClearValues[0] = ClearColor;
			Graph.AddRasterPass("Scene.PostProcessMaterial", std::move(Effect),
				[Prepared = std::move(Prepared), &View, &Renderer](FRHICommandListImmediate& Commands,
					const FMaterialEffectParameters& P, const FRDGParameterResolver& Resolver) {
					const auto& Result = Resolver.ReadValue(P.Input);
					auto* Input = Resolver.GetTexture(P.Scene.PostProcessInput0);
					Resolver.WriteValue(P.Applied) = Result.IsSuccess() && Renderer.DrawMaterial_RenderThread(
						Commands, *Prepared, View, Input, Resolver.GetTexture(P.Scene.SceneDepth), P.Scene.Uniform);
				}, Raster);
			return {.Color = FRDGTextureParameter{Output, {ERHITextureAspect::Color, 0, 1, 0, 1}},
				.Applied = TRDGValueRead<bool>{Applied}};
		}

		auto ResolveMaterialOutput(const FRDGParameterResolver& Resolver,
			const FPostProcessMaterialOutput& Material, FRHITexture* Fallback) -> FRHITexture*
		{
			const auto* Applied = Resolver.ReadValue(Material.Applied);
			return Applied && *Applied ? Resolver.GetTexture(Material.Color) : Fallback;
		}

		struct FPostProcessRecorder final
		{
			FPostProcessRenderer& PostProcessRenderer;
			FPreparedPostProcess Draw;
			FSceneRenderTelemetry& Telemetry;

			auto RenderPostProcess_RenderThread(FRHICommandListImmediate& Commands, const FSceneView& View,
				bool bPresentOutput, const FPostProcessPassParameters& Pass,
				const FRDGParameterResolver& Resolver) -> void;
		};

	} // namespace

	auto AddPostProcessPasses(
		FRDGBuilder& Graph, FRHICommandListImmediate& Commands, const FPostProcessFeatureInputs& Inputs) -> void
	{
		FPostProcessRecorder Recorder{
			Inputs.Renderer, std::move(Inputs.Draw), Inputs.Telemetry};
		const auto& View = Inputs.View;
		const auto DebugMode = Inputs.GBufferDebugMode;
		const auto [Width, Height] = Inputs.Extent;
		const bool bPresentOutput = Inputs.bPresentOutput;
		auto Parameters = Graph.AllocParameters<FPostProcessPassParameters>();
		Parameters->OutputReady = {Inputs.OutputReady};
		Parameters->Material = AddPostProcessMaterialPass(Graph, Inputs.Renderer, View, Inputs.SceneColor,
			std::move(Recorder.Draw.Material));
		if (Inputs.Deferred.Completion)
			Parameters->DeferredLighting = TRDGValueRead<FIsolatedDeferredPassResult>{Inputs.Deferred.Completion};
		if (Inputs.GBuffer.BasePassDebug) Parameters->Resources.BasePassDebug = FRDGTextureParameter{Inputs.GBuffer.BasePassDebug, {ERHITextureAspect::Color, 0, 1, 0, 1}};
		if (Inputs.GBuffer.BasePassDebugCompletion) Parameters->BasePassDebugCompletion = TRDGValueRead<FGBufferPassResult>{Inputs.GBuffer.BasePassDebugCompletion};
		Parameters->Resources.SceneColor = {Inputs.SceneColor.Color.Texture,
			{ERHITextureAspect::Color, 0, 1, 0, 1}};
		if (Recorder.Draw.Bloom)
			Parameters->Resources.Bloom = Recorder.PostProcessRenderer.AddBloomPasses(
				Graph, Commands, Recorder.Draw.Bloom, View, Inputs.SceneColor, Parameters->Material);
		const auto& Attachment = Recorder.Draw.PipelineInitializer.RenderTargetLayout.ColorAttachments[0].RenderTarget;
		constexpr FRHITextureSubresourceRange ColorRange{ERHITextureAspect::Color, 0, 1, 0, 1};
		Parameters->Resources.Output = {Inputs.Output, ColorRange, Attachment.LoadAction, Attachment.StoreAction};
		if (Inputs.bGBufferDebug && !Inputs.GBuffer.BasePassDebug)
		{
			const auto Debug = Graph.CreateTexture(
				{.Texture = FGBufferDebugRenderer::DescribeTarget(Width, Height),
				 .ObservationTag = static_cast<uint32>(ERDGAllocationObservation::GBufferDebug)}, "Scene.GBuffer.Debug");
			const auto* GBuffer = Inputs.GBuffer.Textures ? &*Inputs.GBuffer.Textures : nullptr;
			const auto DebugColor = DebugMode == EGBufferDebugMode::ModelData
				? (GBuffer ? GBuffer->ModelData : FRDGTextureHandle{}) : Inputs.SceneColor.Color.Texture;
			const auto Complete = Inputs.GBufferDebug.AddPass(Graph, Commands, "Scene.GBuffer.Debug",
				{.View = View, .Mode = DebugMode, .Extent = Inputs.Extent, .GBuffer = GBuffer,
				 .DebugColor = DebugColor, .Depth = Inputs.SceneColor.Depth, .Output = Debug,
				 .SceneReady = Inputs.OutputReady});
			Parameters->Resources.GBufferDebug = FRDGTextureParameter{Debug, ColorRange};
			Parameters->GBufferDebugCompletion = TRDGValueRead<FGBufferPassResult>{Complete};
		}
		if (Inputs.Deferred.Isolated)
			Parameters->Resources.IsolatedDeferred = {
				Inputs.Deferred.Isolated,
				{ERHITextureAspect::Color, 0, 1, 0, 1}};
		const auto PostProcessPass =
			Graph.AddPass(PostProcessPassName, ERDGPassType::Graphics, std::move(Parameters),
			[Recorder = std::move(Recorder), &View, bPresentOutput](
				FRHICommandListImmediate& Commands,
				const FPostProcessPassParameters& PassParameters,
				const FRDGParameterResolver& Resolver) mutable {
				if (!Resolver.ReadValue(PassParameters.OutputReady).IsSuccess()) return;
				Recorder.RenderPostProcess_RenderThread(
					Commands, View, bPresentOutput, PassParameters, Resolver);
			});
		if (!Inputs.bHasEditorAssistance)
		{
			Graph.MarkPassRoot(PostProcessPass,
				bPresentOutput ? "present" : "offscreen-output");
		}
	}

	auto FPostProcessRecorder::RenderPostProcess_RenderThread(FRHICommandListImmediate& CommandList,
		const FSceneView& View, bool bPresentOutput,
		const FPostProcessPassParameters& Pass, const FRDGParameterResolver& Resolver) -> void
	{
		const auto& Resources = Pass.Resources;
		auto* SceneColor = Resolver.GetTexture(Resources.SceneColor);
		if (Resources.BasePassDebug)
		{
			const auto* Debug = Resolver.ReadValue(Pass.BasePassDebugCompletion);
			if (Debug && Debug->IsComplete() && Resources.BasePassDebug)
			{
				SceneColor = Resolver.GetTexture(Resources.BasePassDebug);
				++Telemetry.View.GBuffer.GBufferDebugViews;
			}
			else
				++Telemetry.View.GBuffer.GBufferDebugFailures;
		}

		auto* PostProcessInput = ResolveMaterialOutput(Resolver, Pass.Material, SceneColor);

		if (Resources.GBufferDebug)
		{
			const auto* Debug = Resolver.ReadValue(Pass.GBufferDebugCompletion);
			if (Debug && Debug->IsComplete())
			{
				PostProcessInput = Resolver.GetTexture(Resources.GBufferDebug);
				++Telemetry.View.GBuffer.GBufferDebugViews;
			}
			else
				++Telemetry.View.GBuffer.GBufferDebugFailures;
		}
		else if (const auto* Deferred = Resolver.ReadValue(Pass.DeferredLighting);
			Deferred && Deferred->bOutputValid && Resources.IsolatedDeferred)
		{
			PostProcessInput = Resolver.GetTexture(Resources.IsolatedDeferred);
		}

		const FHDRSceneColorCaptureSink HDRCaptureSink =
			GetHDRSceneColorCaptureSink();
		if (HDRCaptureSink != nullptr)
		{
			HDRCaptureSink(CommandList, SceneColor, PostProcessInput);
		}

		const FPostProcessTimingQuerySink PostProcessTimingSink =
			GetPostProcessTimingQuerySink();
		TScopedRendererGPUTimingQuery PostProcessTiming(
			CommandList, PostProcessTimingSink
		);
		PostProcessRenderer.Draw_RenderThread(CommandList, PostProcessInput, Resolver.GetColorAttachment(Resources.Output).Texture, Draw,
			FClearValueBinding(View.ClearColor.r, View.ClearColor.g, View.ClearColor.b, View.ClearColor.a),
			bPresentOutput, View, Resolver.GetTexture(Resources.Bloom));
		PostProcessTiming.Commit();
	}
} // namespace Durin
