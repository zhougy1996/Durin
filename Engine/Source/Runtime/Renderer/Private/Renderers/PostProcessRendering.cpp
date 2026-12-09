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

	namespace
	{
		BEGIN_RDG_PARAMETERS(FMaterialEffectParameters)
			RDG_PARAMETER_FIELD(Scene, (FMaterialSceneTexturePassParameters), MakeRDGNestedFieldMetadata)
			RDG_PARAMETER_FIELD(RenderTargets, (FRenderTargetBindingSlots), MakeRDGNestedFieldMetadata)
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
			Effect->RenderTargets[0] = {Output, ColorRange, ERHIRenderTargetLoadAction::Clear};
			FRDGRasterPassOptions Raster;
			Raster.ColorClearValues[0] = FClearValueBinding(View.ClearColor.r, View.ClearColor.g, View.ClearColor.b, View.ClearColor.a);
			Graph.AddRasterPass(RDG_EVENT_NAME("Scene.PostProcessMaterial"), Effect,
				[Prepared = std::move(Prepared), Bindings = std::move(*Bindings), &View, &Renderer](FRHICommandListImmediate& Commands,
					const FMaterialEffectParameters& P) {
					Renderer.DrawMaterial_RenderThread(Commands, *Prepared, View, Bindings, P.Scene);
				}, Raster);
			return {Output, SceneColor.Color.ViewMin, SceneColor.Color.ViewSize};
		}

		BEGIN_RDG_PARAMETERS(FHDRSceneColorCaptureParameters)
			RDG_PARAMETER_FIELD(SceneColor, (FRDGTextureParameter), MakeRDGTextureReadMetadata)
			RDG_PARAMETER_FIELD(DisplayInput, (FRDGTextureParameter), MakeRDGTextureReadMetadata)
		END_RDG_PARAMETERS();
		DEFINE_RDG_PARAMETERS(FHDRSceneColorCaptureParameters)

	} // namespace

	auto AddPostProcessPasses(
		FRDGBuilder& Graph, FRHICommandListImmediate& Commands, const FPostProcessFeatureInputs& Inputs) -> void
	{
		auto Draw = std::move(Inputs.Draw);
		const auto& View = Inputs.View;
		const auto DebugMode = Inputs.GBufferDebugMode;
		auto Parameters = Graph.AllocParameters<FPostProcessPassResources>();
		const auto CurrentColor = AddPostProcessMaterialPass(Graph, Commands, Inputs.Renderer, View, Inputs.SceneColor,
			std::move(Draw.Material));
		if (Draw.Bloom)
			Parameters->Bloom = Inputs.Renderer.AddBloomPasses(
				Graph, Commands, Draw.Bloom, View, CurrentColor.Texture);
		constexpr FRHITextureSubresourceRange ColorRange{ERHITextureAspect::Color, 0, 1, 0, 1};
		const auto SceneColor = Inputs.GBuffer.BasePassDebug ? Inputs.GBuffer.BasePassDebug : Inputs.SceneColor.Color.Texture;
		auto InputColor = CurrentColor.Texture != Inputs.SceneColor.Color.Texture ? CurrentColor.Texture : SceneColor;
		const auto& Attachment = Draw.PipelineInitializer.RenderTargetLayout.ColorAttachments[0].RenderTarget;
		Parameters->RenderTargets[0] = {Inputs.Output, ColorRange, Attachment.LoadAction, Attachment.StoreAction};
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
				 .DebugColor = DebugColor, .Depth = Inputs.SceneColor.Depth, .bFailUniform = Inputs.bFailDebugUniform});
			if (Debug) InputColor = Debug;
		}
		else if (Inputs.IsolatedDisplayColor)
			InputColor = Inputs.IsolatedDisplayColor;
		Parameters->SceneColor = Graph.CreateSRV(InputColor, ColorRange);
		std::optional<FRDGPassHandle> CapturePass;
		if (const auto Capture = GetHDRSceneColorCaptureSink())
		{
			auto Reads = Graph.AllocParameters<FHDRSceneColorCaptureParameters>();
			Reads->SceneColor = {SceneColor, ColorRange};
			Reads->DisplayInput = {InputColor, ColorRange};
			const auto* Params = &Reads.Get();
			CapturePass = Graph.AddPass(RDG_EVENT_NAME("Scene.CaptureHDRSceneColor"), ERDGPassType::Graphics, Reads,
				[Params, Capture](FRHICommandListImmediate& Cmd) {
					Capture(Cmd, Params->SceneColor.Texture->GetRHI(), Params->DisplayInput.Texture->GetRHI());
				});
		}

		const auto Extent = Inputs.Output->Desc.Extent;
		const auto OutputRect = View.UnconstrainedViewRect.Width ? View.UnconstrainedViewRect : FSceneViewRect{0, 0, static_cast<uint32>(Extent.x), static_cast<uint32>(Extent.y)};
		FRDGRasterPassOptions Raster;
		const auto& Clear = View.ClearColor;
		Raster.ColorClearValues[0] = Draw.bClearFamilyOutput ? FClearValueBinding(0.f, 0.f, 0.f, 1.f)
			: FClearValueBinding(Clear.r, Clear.g, Clear.b, Clear.a);
		const auto* Params = &Parameters.Get();
		const auto Display = Graph.AddRasterPass(RDG_EVENT_NAME(PostProcessPassName), Parameters,
			[Draw = std::move(Draw), &Renderer = Inputs.Renderer, &Stats = Inputs.Telemetry.View.GBuffer, &View, OutputRect, Params,
			 bDebugRequested = bBaseDebugRequested || bLateDebugRequested, bDebugAvailable = Debug != nullptr](FRHICommandListImmediate& Cmd) {
				if (bDebugAvailable) ++Stats.GBufferDebugViews;
				else if (bDebugRequested) ++Stats.GBufferDebugFailures;
				TScopedRendererGPUTimingQuery Timing(Cmd, GetPostProcessTimingQuerySink());
				Renderer.Draw_RenderThread(Cmd, Params->SceneColor, Draw, OutputRect, View, Params->Bloom);
				Timing.Commit();
			}, Raster);
		if (CapturePass) Graph.AddPassDependency(*CapturePass, Display);
	}
} // namespace Durin
