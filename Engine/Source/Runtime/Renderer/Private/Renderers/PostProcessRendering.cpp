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
	DEFINE_RDG_PARAMETERS(FPostProcessPassResources)
	DEFINE_RDG_PARAMETERS(FPostProcessPassParameters)

	namespace
	{
		BEGIN_RDG_PARAMETERS(FMaterialEffectParameters)
			RDG_PARAMETER_FIELD(Scene, (FMaterialSceneTexturePassParameters), MakeRDGNestedFieldMetadata)
			RDG_PARAMETER_FIELD(Output, (FRDGColorAttachmentBinding), MakeRDGColorAttachmentBindingMetadata)
			RDG_PARAMETER_FIELD(Input, (TRDGValueRead<FSceneColorPassResult>), MakeRDGValueFieldMetadata)
		END_RDG_PARAMETERS();
		DEFINE_RDG_PARAMETERS(FMaterialEffectParameters)
		#undef MATERIAL_EFFECT_FIELDS

		auto AddPostProcessMaterialPass(FRDGBuilder& Graph, FRHICommandListImmediate& Commands, FPostProcessRenderer& Renderer,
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
			auto Bindings = PrepareMaterialSceneTextureBindings(Commands,
				Prepared->Material.ShaderMap->GetCompilationOutput().Entries[0].Bindings, Effect->Scene);
			if (!Bindings) return SceneColor.Color;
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
			Graph.AddRasterPass("Scene.PostProcessMaterial", Effect,
				[Prepared = std::move(Prepared), Bindings = std::move(*Bindings), &View, &Renderer](FRHICommandListImmediate& Commands,
					const FMaterialEffectParameters& P, const FRDGParameterResolver& Resolver) {
					if (Resolver.ReadValue(P.Input).IsSuccess())
						Renderer.DrawMaterial_RenderThread(Commands, *Prepared, View, Bindings, P.Scene, Resolver);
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
		const bool bPresentOutput = Inputs.bPresentOutput;
		auto Parameters = Graph.AllocParameters<FPostProcessPassParameters>();
		Parameters->OutputReady = {Inputs.OutputReady};
		auto CurrentColor = Inputs.SceneColor;
		CurrentColor.Color = AddPostProcessMaterialPass(Graph, Commands, Inputs.Renderer, View, Inputs.SceneColor,
			std::move(Recorder.Draw.Material));
		constexpr FRHITextureSubresourceRange ColorRange{ERHITextureAspect::Color, 0, 1, 0, 1};
		const auto SceneColor = Inputs.GBuffer.BasePassDebug ? Inputs.GBuffer.BasePassDebug : Inputs.SceneColor.Color.Texture;
		Parameters->Resources.SceneColor = Graph.CreateSRV(SceneColor, ColorRange);
		auto InputColor = CurrentColor.Color.Texture != Inputs.SceneColor.Color.Texture ? CurrentColor.Color.Texture : SceneColor;
		if (Recorder.Draw.Bloom)
			Parameters->Resources.Bloom = Recorder.PostProcessRenderer.AddBloomPasses(
				Graph, Commands, Recorder.Draw.Bloom, View, CurrentColor);
		const auto& Attachment = Recorder.Draw.PipelineInitializer.RenderTargetLayout.ColorAttachments[0].RenderTarget;
		Parameters->Resources.Output = {Inputs.Output, ColorRange, Attachment.LoadAction, Attachment.StoreAction};
		const bool bBaseDebugRequested = Inputs.GBuffer.Textures && FGBufferDebugRenderer::UsesBasePassColor(DebugMode);
		const bool bLateDebugRequested = Inputs.bGBufferDebug && !bBaseDebugRequested;
		auto Debug = Inputs.GBuffer.BasePassDebug;
		if (bLateDebugRequested)
		{
			const auto* GBuffer = Inputs.GBuffer.Textures ? &*Inputs.GBuffer.Textures : nullptr;
			const auto DebugColor = DebugMode == EGBufferDebugMode::ModelData
				? (GBuffer ? GBuffer->ModelData : FRDGTextureRef{}) : Inputs.SceneColor.Color.Texture;
			Debug = Inputs.GBufferDebug.AddPass(Graph, Commands, "Scene.GBuffer.Debug",
				{.View = View, .Mode = DebugMode, .Extent = Inputs.Extent, .GBuffer = GBuffer,
				 .DebugColor = DebugColor, .Depth = Inputs.SceneColor.Depth, .bFailUniform = Inputs.bFailDebugUniform,
				 .SceneReady = Inputs.OutputReady});
			if (Debug) InputColor = Debug;
		}
		else if (Inputs.IsolatedDisplayColor)
			InputColor = Inputs.IsolatedDisplayColor;
		if (InputColor != SceneColor) Parameters->Resources.InputColor = Graph.CreateSRV(InputColor, ColorRange);
		Graph.AddPass(PostProcessPassName, ERDGPassType::Graphics, Parameters,
			[Recorder = std::move(Recorder), &View, bPresentOutput, bDebugRequested = bBaseDebugRequested || bLateDebugRequested, bDebugAvailable = Debug != nullptr](
				FRHICommandListImmediate& Commands,
				const FPostProcessPassParameters& PassParameters,
				const FRDGParameterResolver& Resolver) mutable {
				if (!Resolver.ReadValue(PassParameters.OutputReady).IsSuccess()) return;
				if (bDebugAvailable) ++Recorder.Telemetry.View.GBuffer.GBufferDebugViews;
				else if (bDebugRequested) ++Recorder.Telemetry.View.GBuffer.GBufferDebugFailures;
				Recorder.RenderPostProcess_RenderThread(
					Commands, View, bPresentOutput, PassParameters, Resolver);
			});
	}

	auto FPostProcessRecorder::RenderPostProcess_RenderThread(FRHICommandListImmediate& CommandList,
		const FSceneView& View, bool bPresentOutput,
		const FPostProcessPassParameters& Pass, const FRDGParameterResolver& Resolver) -> void
	{
		const auto& Resources = Pass.Resources;
		const auto* SceneColor = &Resources.SceneColor;
		const auto* PostProcessInput = Resources.InputColor ? &Resources.InputColor : SceneColor;
		const FHDRSceneColorCaptureSink HDRCaptureSink =
			GetHDRSceneColorCaptureSink();
		if (HDRCaptureSink != nullptr)
		{
			HDRCaptureSink(CommandList, Resolver.GetTexture(*SceneColor), Resolver.GetTexture(*PostProcessInput));
		}

		const FPostProcessTimingQuerySink PostProcessTimingSink =
			GetPostProcessTimingQuerySink();
		TScopedRendererGPUTimingQuery PostProcessTiming(
			CommandList, PostProcessTimingSink
		);
		PostProcessRenderer.Draw_RenderThread(CommandList, *PostProcessInput, Resolver.GetColorAttachment(Resources.Output).Texture, Draw,
			FClearValueBinding(View.ClearColor.r, View.ClearColor.g, View.ClearColor.b, View.ClearColor.a),
			bPresentOutput, View, Resources.Bloom);
		PostProcessTiming.Commit();
	}
} // namespace Durin
