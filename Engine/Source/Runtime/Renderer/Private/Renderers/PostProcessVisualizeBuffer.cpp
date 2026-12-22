#include "Renderers/PostProcessVisualizeBuffer.h"

#include "Materials/MaterialShaderMap.h"
#include "Renderers/PostProcessPasses.h"
#include "Renderers/PostProcessRendering.h"
#include "RDG/RDG.h"
#include "CoreGlobals.h"
#include "RDG/RDGTextureTransfer.h"
#include "RHICommandList.h"
#include "BufferVisualizationLayout.h"
#include "Renderers/DisplayMapping.h"
#include "Renderers/ScreenPass.h"
#include "Resources/RenderTargetLayouts.h"
#include "RDG/RDGShaderParameterStruct.h"
#include "Shader/ShaderCompilerCore.h"

namespace Durin
{
	static auto DisplayRange(const FSceneView& View) -> FVector2f
	{
		const auto Range = View.Settings.BufferVisualizationRange;
		return std::isfinite(Range.x) && std::isfinite(Range.y) && Range.y > Range.x ? Range : FVector2f{0.f, 1.f};
	}

	auto AddVisualizeGBufferPass(const FPostProcessFeatureInputs& Inputs, FPreparedPostProcess& Draw,
		FVisualizeBufferContext& Context, FRDGTextureRef Production, FRDGTextureSRVRef& Bloom) -> FRDGTextureRef
	{
		if (!Context.Buffer.Texture) return Production;
		const auto Load = Draw.PipelineInitializer.RenderTargetLayout.ColorAttachments[0].RenderTarget.LoadAction;
		if (!PostProcess::ConfigureDisplay(Draw, false, Inputs.Output->Desc.Format, Load))
		{
			Context.Buffer = {};
			return Production;
		}
		Draw.bDisplayReferred = Context.bUnavailable || !Inputs.View.GetBufferVisualizationTargets().front().bApplyAutoExposure;
		if (!Context.bUnavailable) Draw.DisplayRange = DisplayRange(Inputs.View);
		Bloom = nullptr;
		return Context.Buffer.Texture;
	}

	class FVisualizeBufferPS final : public FGlobalShader
	{
	public:
		BEGIN_RDG_SHADER_PARAMETER_STRUCT(FVisualizeBufferPS, "FVisualizeBufferParameters", ERDGPassType::Graphics)
			RDG_SHADER_TEXTURE_SRV(TileInput, "Texture2D")
			RDG_SHADER_SAMPLER(TileSampler)
			RDG_SHADER_UNIFORM_BUFFER_DYNAMIC(Tile)
			RENDER_TARGET_BINDING_SLOTS()
		END_RDG_SHADER_PARAMETER_STRUCT()
		DURIN_DECLARE_GLOBAL_SHADER(FVisualizeBufferPS, FGlobalShader,
			"/Engine/PostProcess", EShaderFrequency::Fragment, "VisualizeBufferPS");
	};
	DURIN_IMPLEMENT_GLOBAL_SHADER(FVisualizeBufferPS);

	struct FVisualizeBufferInputs
	{
		std::span<const FBufferVisualizationTarget> Targets;
		FFullscreenGeometryResources& FullscreenGeometry;
		FSamplerRHIRef Sampler;
		FRDGTextureRef Output;
		RendererPrivate::TPreparedFullscreenPass<FVisualizeBufferPS> Draw;
	};

	void BeginVisualizeBuffer(FVisualizeBufferContext& Context, const FSceneView& View,
		const FPreparedPostProcess& Draw, FFullscreenGeometryResources& Geometry, FRDGTextureRef Output)
	{
		if (IsVisualizeGBufferOverviewEnabled(View)) Context.OverviewBuffers.resize(View.GetBufferDisplayCount());
		auto PS = GetGlobalShaderMap().GetShader<FVisualizeBufferPS>();
		auto* Fragment = PS.GetRHIShader(false);
		if (!Fragment) return;
		RendererPrivate::TPreparedFullscreenPass<FVisualizeBufferPS> TileDraw{
			Draw.VertexShader, PS, Draw.VertexDeclaration,
			RendererPrivate::CreateScreenPassPipeline(Draw.VertexShader.GetRHIShader(false), Fragment,
				Draw.VertexDeclaration, PS.GetPipelineLayout(), {})};
		Context.Inputs = std::make_shared<FVisualizeBufferInputs>(View.GetBufferVisualizationTargets(),
			Geometry, Draw.SceneColorSampler, Output, std::move(TileDraw));
	}

	namespace
	{
		const FGlobalShaderSetRegistration GVisualizeBufferShaderSet(
			"Renderer", "PostProcess.VisualizeBuffer", EShaderRequestEligibility::GameAndEditor,
			{&FPostProcessVertexShader::StaticType(), &FVisualizeBufferPS::StaticType()});

		struct FTileUniform
		{
			FVector4f SourceRect;
			FVector4f OutputRect;
			FVector2f InvExtent;
			float ExposureScale;
			uint32 ShowBorder;
			FVector2f DisplayRange;
			FVector2f Padding;
		};

		void AddTilePass(FRDGBuilder& Graph, FRHICommandListImmediate& Commands,
			const FVisualizeBufferInputs& Inputs, const FScreenPassTexture& Source,
			FRDGTextureRef Output, FSceneViewRect Rect, std::string_view Name, float Exposure = 0,
			FVector2f Window = {0.f, 1.f})
		{
			const bool bTile = Output == Inputs.Output;
			const auto Load = bTile ? ERHIRenderTargetLoadAction::Load : ERHIRenderTargetLoadAction::Clear;
			const auto Extent = Source.Texture->Desc.Extent;
			const FTileUniform Uniform{
				{float(Source.ViewMin.x), float(Source.ViewMin.y), float(Source.ViewSize.x), float(Source.ViewSize.y)},
				{float(Rect.X), float(Rect.Y), float(Rect.Width), float(Rect.Height)},
				{1.f / Extent.x, 1.f / Extent.y}, Exposure, bTile, Window, {}};
			constexpr FRHITextureSubresourceRange Range{ERHITextureAspect::Color, 0, 1, 0, 1};
			auto Params = Graph.AllocParameters<FVisualizeBufferPS::FParameters>();
			Params->TileInput = Graph.CreateSRV(Source.Texture, Range);
			Params->TileSampler = Inputs.Sampler;
			Params->Tile = Commands.CreateUniformBufferRange(&Uniform, sizeof(Uniform));
			Params->RenderTargets[0] = {Output, Range, Load};
			auto Draw = Inputs.Draw;
			Draw.Pipeline.RenderTargetLayout = RenderTargetLayouts::MakeScenePostProcessOutput(Output->Desc.Format, Load);
			RendererPrivate::AddFullscreenPass(Graph, Name, Params, Inputs.FullscreenGeometry, Draw, Rect);
		}

		auto Downsample(FRDGBuilder& Graph, FRHICommandListImmediate& Commands,
			const FVisualizeBufferInputs& Inputs, FScreenPassTexture Source, std::string_view Name, float Exposure = 0, FVector2f Window = {0.f, 1.f})
			-> FScreenPassTexture
		{
			const FIntPoint Size{(Source.ViewSize.x + 1) / 2, (Source.ViewSize.y + 1) / 2};
			auto Output = Graph.CreateTexture({.Texture = FRHITextureCreateDesc::Create2D(
				"Visualization", Size.x, Size.y, EPixelFormat::RGBA16_FLOAT)
				.SetFlags(ETextureCreateFlags::RenderTargetable | ETextureCreateFlags::ShaderResource)}, Name);
			AddTilePass(Graph, Commands, Inputs, Source, Output, {0, 0, uint32(Size.x), uint32(Size.y)}, Name, Exposure, Window);
			return {Output, {0, 0}, Size};
		}
	}

	// Snapshot each unique output at its last full-resolution use, before tile reduction.
	static void AddDumpPass(FRDGBuilder& Graph, FRHICommandListImmediate& Commands,
		const FSceneView& View, FVisualizeBufferContext& Context, const FBufferVisualizationTarget& Target,
		FScreenPassTexture Source)
	{
		const auto& Capture = View.Settings.BufferCapture;
		if (!Capture || Capture->GetState() != EBufferCaptureState::Requested) return;
		if (Source.ViewSize != FIntPoint(View.ViewRect.Width, View.ViewRect.Height))
			return Capture->Fail("Incompatible capture rectangles.");
		if (const auto Pixel = Capture->Request.Pixel)
		{
			if (uint32(Pixel->x) >= View.ViewRect.Width || uint32(Pixel->y) >= View.ViewRect.Height)
				return Capture->Fail("Pixel outside view.");
			Source.ViewMin += *Pixel;
			Source.ViewSize = {1, 1};
		}
		const uint32 Width = Source.ViewSize.x, Height = Source.ViewSize.y;
		if (Capture->Request.Output == EBufferCaptureOutput::PNG)
		{
			if (!Context.Inputs) return Capture->Fail("Display shader unavailable.");
			auto Output = Graph.CreateTexture({.Texture = FRHITextureCreateDesc::Create2D(
				"BufferPNG", Width, Height, EPixelFormat::SRGBA8_UNORM)
				.SetFlags(ETextureCreateFlags::RenderTargetable | ETextureCreateFlags::SourceCopy)}, "Scene.BufferPNG");
			const float Exposure = Target.bApplyAutoExposure
				? DisplayMapping::CalculateExposureScale(View.Settings.PostProcess.ExposureEV) : 0.f;
			AddTilePass(Graph, Commands, *Context.Inputs, Source, Output, {0, 0, Width, Height},
				"Scene.BufferPNG", Exposure, DisplayRange(View));
			Source = {Output, {0, 0}, Source.ViewSize};
		}
		AddReadbackTexturePass(Graph, RDG_EVENT_NAME("Scene.BufferReadback"), Source.Texture,
			{Source.ViewMin.x, Source.ViewMin.y, 0}, {Width, Height, 1},
			[Capture, Name = Target.Name](FByteBuffer Data) { Capture->Receive(Name, std::move(Data)); });
		++Context.DumpCount;
	}

	void FinalizeBufferCapture(const FSceneView& View, uint32 ViewIndex, const FVisualizeBufferContext& Context)
	{
		const auto& Capture = View.Settings.BufferCapture;
		if (!Capture || Capture->GetState() != EBufferCaptureState::Requested) return;
		const auto Targets = View.GetBufferVisualizationTargets();
		if (Context.DumpCount != std::ranges::count(Targets, true, &FBufferVisualizationTarget::bCapture))
			return Capture->Fail("One or more requested buffers are unavailable.");
		const bool Pixel = Capture->Request.Pixel.has_value();
		FBufferCaptureResult Result{.Frame = GRenderFrameCounterRenderThread, .ViewIndex = ViewIndex,
			.Width = Pixel ? 1u : View.ViewRect.Width, .Height = Pixel ? 1u : View.ViewRect.Height};
		for (auto Slot : View.GetBufferCaptureSlots()) Result.Images.push_back({Targets[Slot].Name});
		Capture->Begin(std::move(Result));
	}

	void AddVisualizeBufferPass(FRDGBuilder& Graph, FRHICommandListImmediate& Commands,
		FSceneViewRect OutputRect, const FVisualizeBufferContext& Context)
	{
		for (size_t Slot = 0; Slot < Context.OverviewBuffers.size(); ++Slot)
		{
			const auto& Tile = Context.OverviewBuffers[Context.Inputs->Targets[Slot].SourceSlot];
			const auto Rect = GetBufferVisualizationTileRect(OutputRect, Slot);
			if (Tile.Texture && Rect.Width && Rect.Height)
				AddTilePass(Graph, Commands, *Context.Inputs, Tile, Context.Inputs->Output, Rect, "Scene.VisualizeBuffer");
		}
	}

	void AddVisualizeBufferMaterialPass(FRDGBuilder& Graph, FRHICommandListImmediate& Commands,
		const FPostProcessFeatureInputs& Inputs, FPostProcessMaterialInputs MaterialInputs,
		FVisualizeBufferContext& Context)
	{
		const auto& View = Inputs.View;
		const auto Targets = View.GetBufferVisualizationTargets();
		MaterialInputs.OverrideOutput = {};
		MaterialInputs.bAllowSceneColorInputAsOutput = false;
		for (size_t Slot = 0; Slot < Targets.size(); ++Slot)
		{
			const auto& Target = Targets[Slot];
			if (Target.SourceSlot != Slot || Target.Name.IsNone() ||
				(Target.Location == EBlendableLocation::BL_SceneColorAfterTonemapping)
				!= (MaterialInputs.Context == EPostProcessMaterialInputContext::AfterTonemap)) continue;
			if (Slot >= View.GetBufferDisplayCount() && !IsVisualizeGBufferDumpToFileEnabled(View) &&
				!IsVisualizeGBufferDumpToPipeEnabled(View)) continue;
			auto& Material = Inputs.Draw.Visualization[Slot];
			const bool bNative = Target.Occlusion != EGroundTruthAmbientOcclusionDebugMode::Disabled;
			if (bNative && View.Settings.Mode.UsesDeferredSceneColor()) continue;
			if (!bNative && !Material) continue;
			FScreenPassTexture Buffer;
			const bool bUnavailable = bNative || (!View.Settings.Mode.UsesDeferredSceneColor() &&
				Material->ShaderMap->GetCompilationOutput().Entries.front().Requirements.RequiresDeferredSceneTextures());
			if (bUnavailable)
			{
				Buffer = MaterialInputs.GetSceneColorOutput();
				const auto Extent = Buffer.Texture->Desc.Extent;
				Buffer.Texture = Graph.CreateTexture({.Texture = FRHITextureCreateDesc::Create2D(
					"BufferUnavailable", Extent.x, Extent.y, EPixelFormat::RGBA16_FLOAT)
					.SetFlags(ETextureCreateFlags::RenderTargetable | ETextureCreateFlags::ShaderResource)}, "Scene.BufferUnavailable");
				auto Clear = Graph.AllocParameters<FPostProcessPassResources>();
				Clear->RenderTargets[0] = {Buffer.Texture, {ERHITextureAspect::Color, 0, 1, 0, 1}, ERHIRenderTargetLoadAction::Clear};
				FRDGRasterPassOptions Raster;
				Raster.ColorClearValues[0] = FClearValueBinding(1.f, 0.f, 1.f, 1.f);
				(void)Graph.AddRasterPass(RDG_EVENT_NAME("Scene.BufferUnavailable"), Clear, [](FRHICommandListImmediate&) {}, Raster);
			}
			else
			{
				MaterialInputs.OutputFormat = GetVisualizationOutputFormat(View, Target);
				auto Result = AddPostProcessMaterialPass(Graph, Commands, Inputs.FullscreenGeometry,
					View, MaterialInputs, std::move(Material));
				if (!Result)
				{
					DURIN_WARN("Cannot visualize buffer '{}': {}", Target.Name.ToString(), Result.error());
					continue;
				}
				Buffer = *Result;
			}
			AddVisualizeBufferResult(Graph, Commands, View, Context, Slot, Buffer, bUnavailable);
		}
	}

	void AddVisualizeBufferResult(FRDGBuilder& Graph, FRHICommandListImmediate& Commands,
		const FSceneView& View, FVisualizeBufferContext& Context, size_t Slot, FScreenPassTexture Buffer, bool bUnavailable)
	{
		if (!Buffer.Texture) return;
		const auto& Target = View.GetBufferVisualizationTargets()[Slot];
		if (!bUnavailable && Target.bCapture)
			AddDumpPass(Graph, Commands, View, Context, Target, Buffer);
		if (Slot >= View.GetBufferDisplayCount()) return;
		Context.bUnavailable |= bUnavailable;
		if (!IsVisualizeGBufferOverviewEnabled(View))
		{
			Context.Buffer = Buffer;
			return;
		}
		if (!Context.Inputs) return;
		const float Exposure = Target.bApplyAutoExposure && !bUnavailable
			? DisplayMapping::CalculateExposureScale(View.Settings.PostProcess.ExposureEV) : 0.f;
		auto Half = Downsample(Graph, Commands, *Context.Inputs, Buffer, "Scene.MaterialHalfSize", Exposure,
			bUnavailable ? FVector2f{0.f, 1.f} : DisplayRange(View));
		Context.OverviewBuffers[Slot] = Downsample(Graph, Commands, *Context.Inputs, Half, "Scene.MaterialQuarterSize");
	}
}
