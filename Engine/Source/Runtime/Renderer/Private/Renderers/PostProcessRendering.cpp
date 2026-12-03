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
	DURIN_DEFINE_RDG_PARAMETERS(FPostProcessPassResources)
	DURIN_DEFINE_RDG_PARAMETERS(FPostProcessPassParameters)

	namespace
	{
		#define MATERIAL_EFFECT_FIELDS(Field) \
			Field(Scene, (FMaterialSceneTexturePassParameters), MakeRDGNestedFieldMetadata) \
			Field(Output, (FRDGColorAttachmentBinding), MakeRDGColorAttachmentBindingMetadata) \
			Field(Input, (TRDGValueRead<FSceneColorPassResult>), MakeRDGValueFieldMetadata)
		DURIN_DECLARE_RDG_PARAMETERS(FMaterialEffectParameters, , MATERIAL_EFFECT_FIELDS);
		DURIN_DEFINE_RDG_PARAMETERS(FMaterialEffectParameters)
		#undef MATERIAL_EFFECT_FIELDS

		auto AddPostProcessMaterialPass(FRDGBuilder& Graph, FPostProcessRenderer& Renderer,
			const FSceneView& View, const FSceneColorGraphOutput& SceneColor,
			std::shared_ptr<const FPreparedPostProcessMaterial> Prepared) -> FScreenPassTexture
		{
			if (!Prepared) return SceneColor.Color;
			FMaterialSceneTextureInputs Textures;
			Textures.PostProcessInput0 = SceneColor.Color;
			Textures.SceneDepth = FScreenPassTexture{SceneColor.Depth, Textures.PostProcessInput0->ViewMin, Textures.PostProcessInput0->ViewSize};
			const auto Projection = Math::TransposeToFloat(View.ProjectionMatrix);
			for (uint32 Row = 0; Row < 4; ++Row) Textures.ProjectionRows[Row] = Projection[Row];
			Textures.ClearDepth = View.DepthConvention == ESceneDepthConvention::ReversedZ ? 0.f : 1.f;
			auto Effect = Graph.AllocParameters<FMaterialEffectParameters>();
			if (!TryFillMaterialSceneTextureParameters(Graph,
				Prepared->Material.ShaderMap->GetCompilationOutput().Entries[0], Textures, Effect->Scene))
				return SceneColor.Color;
			const auto Extent = Graph.GetTextureDesc(SceneColor.Color.Texture)->Extent;
			const auto Output = Graph.CreateTexture({.Texture = FRHITextureCreateDesc::Create2D(
				"PostProcessMaterialOutput", Extent.x, Extent.y, EPixelFormat::RGBA16_FLOAT)
				.SetFlags(ETextureCreateFlags::RenderTargetable | ETextureCreateFlags::ShaderResource
					| ETextureCreateFlags::SourceCopy)}, "Material.PostProcessOutput");
			constexpr FRHITextureSubresourceRange ColorRange{ERHITextureAspect::Color, 0, 1, 0, 1};
			Effect->Output = {Output, ColorRange, ERHIRenderTargetLoadAction::Clear};
			FRDGRasterPassOptions Raster;
			Raster.ColorClearValues[0] = FClearValueBinding(View.ClearColor.r, View.ClearColor.g, View.ClearColor.b, View.ClearColor.a);
			Effect->Input = {SceneColor.Completion};
			Graph.AddRasterPass("Scene.PostProcessMaterial", std::move(Effect),
				[Prepared = std::move(Prepared), &View, &Renderer](FRHICommandListImmediate& Commands,
					const FMaterialEffectParameters& P, const FRDGParameterResolver& Resolver) {
					if (Resolver.ReadValue(P.Input).IsSuccess())
						Renderer.DrawMaterial_RenderThread(Commands, *Prepared, View, Resolver.GetTexture(P.Scene.PostProcessInput0),
							Resolver.GetTexture(P.Scene.SceneDepth), P.Scene.Uniform);
				}, Raster);
			return {Output, SceneColor.Color.ViewMin, SceneColor.Color.ViewSize};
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
		auto CurrentColor = Inputs.SceneColor;
		CurrentColor.Color = AddPostProcessMaterialPass(Graph, Inputs.Renderer, View, Inputs.SceneColor,
			std::move(Recorder.Draw.Material));
		if (CurrentColor.Color.Texture != Inputs.SceneColor.Color.Texture)
			Parameters->MaterialColor = {CurrentColor.Color.Texture, {ERHITextureAspect::Color, 0, 1, 0, 1}};
		if (Inputs.Deferred.Completion)
			Parameters->DeferredLighting = TRDGValueRead<FIsolatedDeferredPassResult>{Inputs.Deferred.Completion};
		if (Inputs.GBuffer.BasePassDebug) Parameters->Resources.BasePassDebug = FRDGTextureParameter{Inputs.GBuffer.BasePassDebug, {ERHITextureAspect::Color, 0, 1, 0, 1}};
		if (Inputs.GBuffer.BasePassDebugCompletion) Parameters->BasePassDebugCompletion = TRDGValueRead<FGBufferPassResult>{Inputs.GBuffer.BasePassDebugCompletion};
		Parameters->Resources.SceneColor = {Inputs.SceneColor.Color.Texture,
			{ERHITextureAspect::Color, 0, 1, 0, 1}};
		if (Recorder.Draw.Bloom)
			Parameters->Resources.Bloom = Recorder.PostProcessRenderer.AddBloomPasses(
				Graph, Commands, Recorder.Draw.Bloom, View, CurrentColor);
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

		auto* PostProcessInput = Pass.MaterialColor ? Resolver.GetTexture(Pass.MaterialColor) : SceneColor;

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
