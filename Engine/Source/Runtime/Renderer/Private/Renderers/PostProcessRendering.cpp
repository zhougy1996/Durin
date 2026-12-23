#include "Renderers/PostProcessRendering.h"
#include "SceneViewExtension.h"
#include "Renderers/GBufferRendering.h"
#include "RDG/RDG.h"
#include "Renderers/PostProcessPasses.h"
#include "Renderers/PostProcessMaterial.h"
#include "Renderers/PostProcessVisualizeBuffer.h"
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
		auto AddDisplayIntermediate(FRDGBuilder& Graph, const FPostProcessFeatureInputs& Inputs,
			const FPreparedPostProcess& Source, FScreenPassTexture Color, FRDGTextureSRVRef Bloom, bool FXAA, bool Mapped,
			EPixelFormat Format = EPixelFormat::RGBA16_FLOAT)
			-> FScreenPassTexture
		{
			FPreparedPostProcess Pass;
			Pass.VertexDeclaration = Source.VertexDeclaration;
			Pass.SceneColorSampler = Source.SceneColorSampler;
			Pass.ExposureScale = Source.ExposureScale;
			Pass.bDisplayReferred = Mapped;
			if (!PostProcess::ConfigureDisplay(Pass, FXAA, Format, ERHIRenderTargetLoadAction::Clear))
				return {};
			const auto Extent = Color.Texture->Desc.Extent;
			const auto Output = Graph.CreateTexture({.Texture = FRHITextureCreateDesc::Create2D(
				"PostProcessIntermediate", Extent.x, Extent.y, Format)
				.SetFlags(ETextureCreateFlags::RenderTargetable | ETextureCreateFlags::ShaderResource | ETextureCreateFlags::SourceCopy)},
				"Material.DisplayInput");
			constexpr FRHITextureSubresourceRange Range{ERHITextureAspect::Color, 0, 1, 0, 1};
			auto Params = Graph.AllocParameters<FPostProcessPassResources>();
			Params->SceneColor = Graph.CreateSRV(Color.Texture, Range);
			Params->Bloom = Bloom;
			Params->RenderTargets[0] = {Output, Range, ERHIRenderTargetLoadAction::Clear};
			const auto& View = Inputs.View;
			const auto Rect = View.UnconstrainedViewRect.Width ? View.UnconstrainedViewRect : View.ViewRect;
			Graph.AddRasterPass(RDG_EVENT_NAME("Scene.PostProcessIntermediate"), Params,
				[Pass = std::move(Pass), &View, Rect, &Geometry = Inputs.FullscreenGeometry](FRHICommandListImmediate& Cmd,
					const FPostProcessPassResources& P) {
					PostProcess::Draw(Cmd, Geometry, P.SceneColor, Pass, Rect, View, P.Bloom);
				});
			return {Output, Color.ViewMin, Color.ViewSize};
		}

		auto GetPostProcessMaterialInputs(const FPostProcessFeatureInputs& Inputs) -> FPostProcessMaterialInputs
		{
			const auto& View = Inputs.View;
			const auto& SceneColor = Inputs.SceneColor;
			FPostProcessMaterialInputs Result;
			Result.SetInput(EPostProcessMaterialInput::SceneColor, SceneColor.Color);
			auto& Textures = Result.SceneTextures;
			const auto Screen = [&](FRDGTextureRef Texture) {
				return FScreenPassTexture{Texture, SceneColor.Color.ViewMin, SceneColor.Color.ViewSize};
			};
			Textures.SceneDepth = Screen(SceneColor.Depth);
			if (const auto& GBuffer = Inputs.GBuffer.Textures)
			{
				Textures.GBufferMaterial = Screen(GBuffer->Colors[0]);
				Textures.GBufferNormals = Screen(GBuffer->Colors[1]);
				Textures.GBufferSurface = Screen(GBuffer->Colors[2]);
			}
			if (const auto AO = Inputs.AmbientOcclusion)
				Textures.AmbientOcclusion = AO->Desc.Extent.x == 1 && AO->Desc.Extent.y == 1
					? FScreenPassTexture{AO, {0, 0}, {1, 1}} : Screen(AO);
			const auto Projection = Math::TransposeToFloat(View.ProjectionMatrix);
			for (uint32 Row = 0; Row < 4; ++Row) Textures.ProjectionRows[Row] = Projection[Row];
			return Result;
		}
	} // namespace

	auto AddPostProcessPasses(
		FRDGBuilder& Graph, FRHICommandListImmediate& Commands, const FPostProcessFeatureInputs& Inputs) -> void
	{
		auto& Draw = Inputs.Draw;
		const auto& View = Inputs.View;
		auto Parameters = Graph.AllocParameters<FPostProcessPassResources>();
		auto CurrentColor = Inputs.SceneColor.Color;
		FVisualizeBufferContext Visualization;
		const auto& Targets = View.GetBufferVisualizationSettings().Materials;
		if (!Targets.empty()) BeginVisualizeBuffer(Graph, Visualization, Inputs);
		using EStage = EBufferVisualizationStage;
		const auto Requested = [&](EStage Stage) {
			return std::ranges::contains(Targets, Stage, &FBufferVisualizationMaterial::Stage);
		};
		const bool bVisualizeAfterTone = Requested(EStage::AfterTonemap);
		const auto ApplyPostProcessMaterials = [&](EStage Stage, const FPostProcessMaterialInputs& MaterialInputs,
			const FPostProcessMaterialChain& Chain) {
			if (!Targets.empty())
				AddVisualizeBufferMaterialPass(Graph, Commands, Inputs, Stage, MaterialInputs, Visualization);
			return Chain.empty() ? MaterialInputs.GetSceneColorOutput() :
				AddPostProcessMaterialChain(Graph, Commands, Inputs.FullscreenGeometry, View, MaterialInputs, Chain);
		};
		if (Requested(EStage::BeforeBloom) || !Draw.BeforeBloom.empty())
			CurrentColor = ApplyPostProcessMaterials(EStage::BeforeBloom, GetPostProcessMaterialInputs(Inputs), Draw.BeforeBloom);
		if (Draw.Bloom)
			Parameters->Bloom = PostProcess::AddBloomPasses(
				Graph, Commands, Inputs.FullscreenGeometry, Draw, View, CurrentColor.Texture);
		constexpr FRHITextureSubresourceRange ColorRange{ERHITextureAspect::Color, 0, 1, 0, 1};
		const auto Attachment = Draw.PipelineInitializer.RenderTargetLayout.ColorAttachments[0].RenderTarget;
		Parameters->RenderTargets[0] = {Inputs.Output, ColorRange, Attachment.LoadAction, Attachment.StoreAction};
		const FPreDisplayInputs DisplayInputs{View, Inputs.GBuffer.Depth,
			Inputs.SceneColor.Color.Texture, CurrentColor.Texture};
		std::vector<FRDGPassHandle> BeforeDisplay;
		for (const auto& Extension : Inputs.Extensions)
			if (auto Pass = Extension->PreDisplay_RenderThread(Graph, DisplayInputs))
				BeforeDisplay.push_back(Pass);

		bool bAfterChainComplete = false;
		if (Draw.ReplacingTonemapper || bVisualizeAfterTone || !Draw.AfterTonemapping.empty())
		{
			auto MaterialInputs = GetPostProcessMaterialInputs(Inputs);
			MaterialInputs.SetInput(EPostProcessMaterialInput::SceneColor, CurrentColor);
			const auto BeforeTone = CurrentColor;
			if (Draw.ReplacingTonemapper)
			{
				MaterialInputs.Context = EPostProcessMaterialInputContext::ReplaceTonemap;
				if (Parameters->Bloom)
				{
					const auto Texture = Parameters->Bloom->Texture;
					MaterialInputs.SetInput(EPostProcessMaterialInput::CombinedBloom, {Texture, {0,0},
						{Texture->Desc.Extent.x, Texture->Desc.Extent.y}});
				}
				else if (const auto Black = FRHITextureReference::DefaultTexture)
				{
					auto Fallback = Graph.RegisterExternalTexture(FTextureRHIRef(Black), "Scene.Default.Black",
						ERHIAccess::GraphicsShaderRead, ERHIAccess::GraphicsShaderRead);
					MaterialInputs.SetInput(EPostProcessMaterialInput::CombinedBloom, {Fallback, {0,0}, {1,1}});
				}
				auto Replaced = AddPostProcessMaterialPass(Graph, Commands, Inputs.FullscreenGeometry, View,
					MaterialInputs, Draw.ReplacingTonemapper);
				if (Replaced)
				{
					CurrentColor = *Replaced;
					Draw.bDisplayReferred = true;
					Parameters->Bloom = nullptr;
				}
				else DURIN_WARN("Using default tonemapper: {}", Replaced.error());
			}
			if (bVisualizeAfterTone || !Draw.AfterTonemapping.empty())
			{
				const auto Mapped = Draw.bDisplayReferred ? CurrentColor :
					AddDisplayIntermediate(Graph, Inputs, Draw, CurrentColor, Parameters->Bloom, false, false);
				const auto Filtered = Mapped.Texture && View.Settings.PostProcess.bEnableFXAA
					? AddDisplayIntermediate(Graph, Inputs, Draw, Mapped, nullptr, true, true) : Mapped;
				if (Filtered.Texture && (Draw.AfterTonemapping.empty() ||
					PostProcess::ConfigureDisplay(Draw, false, Inputs.Output->Desc.Format, Attachment.LoadAction)))
				{
					MaterialInputs.Context = EPostProcessMaterialInputContext::AfterTonemap;
					MaterialInputs.SetInput(EPostProcessMaterialInput::SceneColor, Filtered);
					MaterialInputs.SetInput(EPostProcessMaterialInput::PreTonemapHDRColor, BeforeTone);
					MaterialInputs.SetInput(EPostProcessMaterialInput::PostTonemapHDRColor, Mapped);
					const auto Output = ApplyPostProcessMaterials(EStage::AfterTonemap, MaterialInputs, Draw.AfterTonemapping);
					if (!Draw.AfterTonemapping.empty())
					{
						bAfterChainComplete = true;
						CurrentColor = Output;
						Draw.bDisplayReferred = true;
						Parameters->Bloom = nullptr;
					}
				}
			}
		}
		if (Requested(EStage::FinalImage))
		{
			// Reuse the last production material. Otherwise finish the fused display pass
			// once at shader precision so capture cannot round the presented color to half.
			const auto Final = bAfterChainComplete ? CurrentColor : AddDisplayIntermediate(Graph, Inputs, Draw,
				CurrentColor, Parameters->Bloom, View.Settings.PostProcess.bEnableFXAA,
				Draw.bDisplayReferred, EPixelFormat::RGBA32_FLOAT);
			if (Final.Texture && (bAfterChainComplete ||
				PostProcess::ConfigureDisplay(Draw, false, Inputs.Output->Desc.Format, Attachment.LoadAction)))
			{
				CurrentColor = Final;
				Draw.bDisplayReferred = true;
				Parameters->Bloom = nullptr;
				auto MaterialInputs = GetPostProcessMaterialInputs(Inputs);
				MaterialInputs.Context = EPostProcessMaterialInputContext::AfterTonemap;
				MaterialInputs.SetInput(EPostProcessMaterialInput::SceneColor, Final);
				AddVisualizeBufferMaterialPass(Graph, Commands, Inputs, EStage::FinalImage, MaterialInputs, Visualization);
			}
		}
		// Pre-display extensions and the ordinary chain always see production inputs.
		const auto InputColor = AddVisualizeGBufferPass(Inputs, Draw, Visualization,
			CurrentColor.Texture, Parameters->Bloom);
		Parameters->SceneColor = Graph.CreateSRV(InputColor, ColorRange);
		const auto Extent = Inputs.Output->Desc.Extent;
		const auto OutputRect = View.UnconstrainedViewRect.Width ? View.UnconstrainedViewRect : FSceneViewRect{0, 0, static_cast<uint32>(Extent.x), static_cast<uint32>(Extent.y)};
		FRDGRasterPassOptions Raster;
		const auto& Clear = View.ClearColor;
		Raster.ColorClearValues[0] = Draw.bClearFamilyOutput ? FClearValueBinding(0.f, 0.f, 0.f, 1.f)
			: FClearValueBinding(Clear.r, Clear.g, Clear.b, Clear.a);
		const auto* Params = &Parameters.Get();
		const auto Display = Graph.AddRasterPass(RDG_EVENT_NAME(PostProcessPassName), Parameters,
			[Draw = std::move(Draw), &FullscreenGeometry = Inputs.FullscreenGeometry, &View, OutputRect, Params](FRHICommandListImmediate& Cmd) {
				TScopedRendererGPUTimingQuery Timing(Cmd, RendererSamples::PostProcess.Get());
				PostProcess::Draw(Cmd, FullscreenGeometry, Params->SceneColor, Draw, OutputRect, View, Params->Bloom);
				Timing.Commit();
			}, Raster);
		for (const auto Pass : BeforeDisplay) Graph.AddPassDependency(Pass, Display);
		if (View.GetBufferVisualizationSettings().OutputCount)
			FinalizeBufferCapture(View, Inputs.ViewIndex, Visualization);
		if (Visualization.Inputs && !Visualization.OverviewBuffers.empty())
			AddVisualizeBufferPass(Graph, Commands, OutputRect, Visualization);
	}
} // namespace Durin
