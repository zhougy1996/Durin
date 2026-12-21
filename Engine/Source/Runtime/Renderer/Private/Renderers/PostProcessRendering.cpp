#include "Renderers/PostProcessRendering.h"
#include "SceneViewExtension.h"
#include "Renderers/GBufferRendering.h"
#include "RDG/RDG.h"
#include "Renderers/SceneRenderTelemetry.h"
#include "Renderers/GBufferDebugRendering.h"
#include "Renderers/PostProcessPasses.h"
#include "Renderers/PostProcessMaterial.h"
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
			const FPreparedPostProcess& Source, FScreenPassTexture Color, FRDGTextureSRVRef Bloom, bool FXAA, bool Mapped)
			-> FScreenPassTexture
		{
			FPreparedPostProcess Pass;
			Pass.VertexDeclaration = Source.VertexDeclaration;
			Pass.SceneColorSampler = Source.SceneColorSampler;
			Pass.bDisplayReferred = Mapped;
			if (!PostProcess::ConfigureDisplay(Pass, FXAA, EPixelFormat::RGBA16_FLOAT, ERHIRenderTargetLoadAction::Clear))
				return {};
			const auto Extent = Color.Texture->Desc.Extent;
			const auto Output = Graph.CreateTexture({.Texture = FRHITextureCreateDesc::Create2D(
				"PostProcessIntermediate", Extent.x, Extent.y, EPixelFormat::RGBA16_FLOAT)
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
		auto Draw = std::move(Inputs.Draw);
		const auto& View = Inputs.View;
		const auto DebugMode = Inputs.GBufferDebugMode;
		auto Parameters = Graph.AllocParameters<FPostProcessPassResources>();
		auto CurrentColor = Inputs.SceneColor.Color;
		if (!Draw.BeforeBloom.empty())
			CurrentColor = AddPostProcessMaterialChain(Graph, Commands, Inputs.FullscreenGeometry, View,
				GetPostProcessMaterialInputs(Inputs), Draw.BeforeBloom);
		if (Draw.Bloom)
			Parameters->Bloom = PostProcess::AddBloomPasses(
				Graph, Commands, Inputs.FullscreenGeometry, Draw.Bloom, View, CurrentColor.Texture);
		constexpr FRHITextureSubresourceRange ColorRange{ERHITextureAspect::Color, 0, 1, 0, 1};
		const auto SceneColor = Inputs.GBuffer.BasePassDebug ? Inputs.GBuffer.BasePassDebug : Inputs.SceneColor.Color.Texture;
		auto InputColor = CurrentColor.Texture != Inputs.SceneColor.Color.Texture ? CurrentColor.Texture : SceneColor;
		const auto Attachment = Draw.PipelineInitializer.RenderTargetLayout.ColorAttachments[0].RenderTarget;
		Parameters->RenderTargets[0] = {Inputs.Output, ColorRange, Attachment.LoadAction, Attachment.StoreAction};
		const bool bBaseDebugRequested = Inputs.GBuffer.Textures && UsesBasePassDebugColor(DebugMode);
		const bool bLateDebugRequested = DebugMode != EGBufferDebugMode::Disabled && !bBaseDebugRequested;
		auto Debug = Inputs.GBuffer.BasePassDebug;
		if (bLateDebugRequested)
		{
			const auto* GBuffer = Inputs.GBuffer.Textures ? &*Inputs.GBuffer.Textures : nullptr;
			const auto DebugColor = DebugMode == EGBufferDebugMode::ModelData
				? (GBuffer ? GBuffer->ModelData : FRDGTextureRef{}) : Inputs.SceneColor.Color.Texture;
			Debug = AddVisualizeGBufferPass(Graph, Commands, Inputs.FullscreenGeometry, "Scene.GBuffer.Debug",
				{.View = View, .Mode = DebugMode, .Extent = Inputs.Extent, .GBuffer = GBuffer,
				 .DebugColor = DebugColor, .Depth = Inputs.SceneColor.Depth});
			if (Debug) InputColor = Debug;
		}
		else if (Inputs.bDisplayIsolatedLighting && Inputs.IsolatedLighting)
			InputColor = Inputs.IsolatedLighting;
		const FPreDisplayInputs DisplayInputs{View, Inputs.GBuffer.Depth, SceneColor, InputColor, Inputs.IsolatedLighting};
		std::vector<FRDGPassHandle> BeforeDisplay;
		for (const auto& Extension : Inputs.Extensions)
			if (auto Pass = Extension->PreDisplay_RenderThread(Graph, DisplayInputs))
				BeforeDisplay.push_back(Pass);

		if (Draw.ReplacingTonemapper || !Draw.AfterTonemapping.empty())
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
			if (!Draw.AfterTonemapping.empty())
			{
				const auto Mapped = Draw.bDisplayReferred ? CurrentColor :
					AddDisplayIntermediate(Graph, Inputs, Draw, CurrentColor, Parameters->Bloom, false, false);
				const auto Filtered = Mapped.Texture && View.Settings.PostProcess.bEnableFXAA
					? AddDisplayIntermediate(Graph, Inputs, Draw, Mapped, nullptr, true, true) : Mapped;
				if (Filtered.Texture && PostProcess::ConfigureDisplay(Draw, false, Inputs.Output->Desc.Format, Attachment.LoadAction))
				{
					MaterialInputs.Context = EPostProcessMaterialInputContext::AfterTonemap;
					MaterialInputs.SetInput(EPostProcessMaterialInput::SceneColor, Filtered);
					MaterialInputs.SetInput(EPostProcessMaterialInput::PreTonemapHDRColor, BeforeTone);
					MaterialInputs.SetInput(EPostProcessMaterialInput::PostTonemapHDRColor, Mapped);
					CurrentColor = AddPostProcessMaterialChain(Graph, Commands, Inputs.FullscreenGeometry, View,
						MaterialInputs, Draw.AfterTonemapping);
					Draw.bDisplayReferred = true;
					Parameters->Bloom = nullptr;
				}
			}
			InputColor = CurrentColor.Texture;
		}
		Parameters->SceneColor = Graph.CreateSRV(InputColor, ColorRange);
		const auto Extent = Inputs.Output->Desc.Extent;
		const auto OutputRect = View.UnconstrainedViewRect.Width ? View.UnconstrainedViewRect : FSceneViewRect{0, 0, static_cast<uint32>(Extent.x), static_cast<uint32>(Extent.y)};
		FRDGRasterPassOptions Raster;
		const auto& Clear = View.ClearColor;
		Raster.ColorClearValues[0] = Draw.bClearFamilyOutput ? FClearValueBinding(0.f, 0.f, 0.f, 1.f)
			: FClearValueBinding(Clear.r, Clear.g, Clear.b, Clear.a);
		const auto* Params = &Parameters.Get();
		const auto Display = Graph.AddRasterPass(RDG_EVENT_NAME(PostProcessPassName), Parameters,
			[Draw = std::move(Draw), &FullscreenGeometry = Inputs.FullscreenGeometry, &Stats = Inputs.Telemetry.View.GBuffer, &View, OutputRect, Params,
			 bDebugRequested = bBaseDebugRequested || bLateDebugRequested, bDebugAvailable = Debug != nullptr](FRHICommandListImmediate& Cmd) {
				if (bDebugAvailable) ++Stats.GBufferDebugViews;
				else if (bDebugRequested) ++Stats.GBufferDebugFailures;
				TScopedRendererGPUTimingQuery Timing(Cmd, RendererSamples::PostProcess.Get());
				PostProcess::Draw(Cmd, FullscreenGeometry, Params->SceneColor, Draw, OutputRect, View, Params->Bloom);
				Timing.Commit();
			}, Raster);
		for (const auto Pass : BeforeDisplay) Graph.AddPassDependency(Pass, Display);
	}
} // namespace Durin
