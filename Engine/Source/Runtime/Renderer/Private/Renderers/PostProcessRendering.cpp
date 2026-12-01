#include "Renderers/PostProcessRendering.h"
#include "RDG/RDG.h"
#include "Renderers/SceneTextureGroupParameters.h"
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
	#define DURIN_TEXTURE(Field) \
		MakeRDGTextureReadMetadata<FParameters, decltype(FParameters::Field)>( \
			#Field, offsetof(FParameters, Field))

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
				Prepared->Material.CompiledProgram->GetShaderMap().Entries[0], Textures, Effect->Scene))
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

		bool UsesBasePassDebugOutput(EGBufferDebugMode Mode)
		{
			return Mode == EGBufferDebugMode::Emissive || Mode == EGBufferDebugMode::MaterialInputs;
		}

		struct FPostProcessRecorder final
		{
			FGBufferDebugRenderer& GBufferDebugRenderer;
			FPostProcessRenderer& PostProcessRenderer;
			FPreparedPostProcess Draw;
			FSceneRenderTelemetry& Telemetry;

			auto RenderPostProcess_RenderThread(FRHICommandListImmediate& Commands, const FSceneView& View,
				EGBufferDebugMode DebugMode, bool bPresentOutput, const FPostProcessPassParameters& Pass,
				const FRDGParameterResolver& Resolver) -> FPostProcessPassResult;
		};

		struct FBloomPassParameters
		{
			FRDGTextureParameter Source;
			std::optional<FRDGTextureParameter> Detail;
			FPostProcessMaterialOutput Material;
			std::optional<TRDGValueRead<FSceneColorPassResult>> SceneColor;
			FRDGColorAttachmentBinding Output;

			static auto GetRDGParametersMetadata() -> const FRDGParametersMetadata*
			{
				using FParameters = FBloomPassParameters;
				static const std::array Members{
					DURIN_TEXTURE(Source), DURIN_TEXTURE(Detail),
					MakeRDGNestedFieldMetadata<FParameters, decltype(Material)>("Material", offsetof(FParameters, Material)),
					MakeRDGValueParameterMemberMetadata<FParameters, decltype(SceneColor), FSceneColorPassResult>(
						"SceneColor", offsetof(FParameters, SceneColor)),
					MakeRDGColorAttachmentBindingMetadata<FParameters, decltype(Output)>(
						"Output", offsetof(FParameters, Output))};
				static const auto Metadata = MakeInlineRDGParametersMetadata<FParameters>("FBloomPassParameters", Members);
				return &Metadata;
			}
		};

		auto AddBloomPasses(FRDGBuilder& Graph, FPostProcessRenderer& Renderer, const std::shared_ptr<const FPreparedBloom>& Draw,
			const FSceneView& View, const FPostProcessPassParameters& PostProcess) -> FRDGTextureParameter
		{
			constexpr uint32 MaxLevels = 5;
			const bool bQuarter = View.Settings.PostProcess.BloomResolution == EBloomResolution::Quarter;
			const uint32 LevelLimit = bQuarter ? MaxLevels - 1 : MaxLevels;
			const EBloomStage ExtractStage = bQuarter ? EBloomStage::ExtractQuarter : EBloomStage::Extract;
			constexpr FRHITextureSubresourceRange ColorRange{ERHITextureAspect::Color, 0, 1, 0, 1};
			const auto AddPass = [&](std::string Name, EBloomStage Stage, FIntPoint Extent,
				FRDGTextureParameter Source, std::optional<FRDGTextureParameter> Detail = std::nullopt)
				-> FRDGTextureParameter
			{
				const auto Output = Graph.CreateTexture({.Texture = FRHITextureCreateDesc::Create2D(
					"Bloom", Extent.x, Extent.y, EPixelFormat::RGBA16_FLOAT)
					.SetFlags(ETextureCreateFlags::RenderTargetable | ETextureCreateFlags::ShaderResource)
					.SetClearValue(FClearValueBinding(0, 0, 0, 0))}, Name + ".Color");
				auto Parameters = Graph.AllocParameters<FBloomPassParameters>();
				Parameters->Source = Source;
				Parameters->Detail = Detail;
				Parameters->Output = {Output, ColorRange, ERHIRenderTargetLoadAction::Clear};
				if (IsBloomExtractStage(Stage))
				{
					Parameters->SceneColor = PostProcess.SceneColor;
					Parameters->Material = PostProcess.Material;
				}
				(void)Graph.AddRasterPass(Name, std::move(Parameters),
					[&Renderer, Draw, Stage, &View](FRHICommandListImmediate& Commands,
						const FBloomPassParameters& Pass, const FRDGParameterResolver& Resolver) {
						const auto* SceneColor = Resolver.ReadValue(Pass.SceneColor);
						if (SceneColor && !SceneColor->IsSuccess()) return;
						auto* Input = ResolveMaterialOutput(Resolver, Pass.Material, Resolver.GetTexture(Pass.Source));
						Renderer.DrawBloom_RenderThread(Commands, *Draw, Stage, Input,
							Resolver.GetTexture(Pass.Detail), Resolver.GetColorAttachment(Pass.Output).Texture, View);
					});
				return {Output, ColorRange};
			};

			std::array<FIntPoint, MaxLevels> Extents;
			std::array<FRDGTextureParameter, MaxLevels> Levels;
			FIntPoint Extent(static_cast<int32>(View.ViewRect.Width), static_cast<int32>(View.ViewRect.Height));
			FRDGTextureParameter Result = *PostProcess.Resources.SceneColor;
			uint32 NumLevels = 0;
			for (; NumLevels < LevelLimit; ++NumLevels)
			{
				const int32 Divisor = NumLevels == 0 && bQuarter ? 4 : 2;
				Extent = {(Extent.x + Divisor - 1) / Divisor, (Extent.y + Divisor - 1) / Divisor};
				Extents[NumLevels] = Extent;
				const bool bExtract = NumLevels == 0;
				Result = AddPass(bExtract ? "Scene.Bloom.Extract" : "Scene.Bloom.Downsample." + std::to_string(NumLevels),
					bExtract ? ExtractStage : EBloomStage::Downsample, Extent, Result);
				Levels[NumLevels] = Result;
				if (Extent.x == 1 && Extent.y == 1)
				{
					++NumLevels;
					break;
				}
			}
			for (uint32 Level = NumLevels - 1; Level > 0; --Level)
				Result = AddPass("Scene.Bloom.Upsample." + std::to_string(Level - 1),
					EBloomStage::Upsample, Extents[Level - 1], Result, Levels[Level - 1]);
			return Result;
		}

	} // namespace

	#undef DURIN_TEXTURE

	auto AddPostProcessPasses(
		FRDGBuilder& Graph, const FPostProcessFeatureInputs& Inputs) -> FPostProcessGraphOutput
	{
		FPostProcessRecorder Recorder{
			Inputs.GBufferDebug, Inputs.Renderer, std::move(Inputs.Draw), Inputs.Telemetry};
		const auto& View = Inputs.View;
		const auto DebugMode = Inputs.GBufferDebugMode;
		const auto [Width, Height] = Inputs.Extent;
		const bool bPresentOutput = Inputs.bPresentOutput;
		const bool bGBufferDebug = Inputs.bGBufferDebug && !UsesBasePassDebugOutput(DebugMode);
		std::optional<FRDGTextureHandle> GBufferDebug;
		const auto PostProcessCompletion = Graph.CreateValue<FPostProcessPassResult>(
			"Scene.PostProcessValue", "post-process-result");
		if (bGBufferDebug)
			GBufferDebug = Graph.CreateTexture(
				FRDGTextureDesc{.Texture = FRHITextureCreateDesc::Create2D(
					"GBufferDebugColor", Width, Height,
					EPixelFormat::RGBA16_FLOAT)
					.SetFlags(ETextureCreateFlags::RenderTargetable
						| ETextureCreateFlags::ShaderResource
						| ETextureCreateFlags::SourceCopy),
					.ObservationTag = static_cast<uint32>(
						ERDGAllocationObservation::GBufferDebug)},
				"Scene.GBuffer.Debug");
		auto Parameters = Graph.AllocParameters<FPostProcessPassParameters>();
		Parameters->SceneColor = {.Value = Inputs.SceneColor.Completion};
		Parameters->Material = AddPostProcessMaterialPass(Graph, Inputs.Renderer, View, Inputs.SceneColor,
			std::move(Recorder.Draw.Material));
		if (Inputs.Deferred.Completion)
			Parameters->DeferredLighting = TRDGValueRead<FIsolatedDeferredPassResult>{*Inputs.Deferred.Completion};
		Parameters->Completion = {.Value = PostProcessCompletion};
		if (Inputs.GBuffer.BasePassDebug) Parameters->Resources.BasePassDebug = FRDGTextureParameter{*Inputs.GBuffer.BasePassDebug, {ERHITextureAspect::Color, 0, 1, 0, 1}};
		if (Inputs.GBuffer.BasePassDebugCompletion) Parameters->BasePassDebugCompletion = TRDGValueRead<FGBufferPassResult>{*Inputs.GBuffer.BasePassDebugCompletion};
		Parameters->Resources.SceneColor = {Inputs.SceneColor.Color.Texture,
			{ERHITextureAspect::Color, 0, 1, 0, 1}};
		if (Recorder.Draw.Bloom)
			Parameters->Resources.Bloom = AddBloomPasses(Graph, Recorder.PostProcessRenderer,
				Recorder.Draw.Bloom, View, Parameters.Get());
		if (bGBufferDebug)
			Parameters->Resources.SceneDepth = {Inputs.SceneColor.Depth,
				{ERHITextureAspect::Depth, 0, 1, 0, 1}};
		const auto& Attachment = Recorder.Draw.PipelineInitializer.RenderTargetLayout.ColorAttachments[0].RenderTarget;
		Parameters->Resources.Output = {Inputs.Output,
			{ERHITextureAspect::Color, 0, 1, 0, 1}, Attachment.LoadAction, Attachment.StoreAction};
		if (Inputs.FamilyReady) Parameters->FamilyReady = {*Inputs.FamilyReady};
		if (GBufferDebug)
			Parameters->Resources.GBufferDebugOutput = {
				*GBufferDebug,
				{ERHITextureAspect::Color, 0, 1, 0, 1}};
		if (Inputs.GBuffer.Textures && bGBufferDebug)
			SceneTextureGroups::FillGBuffer(Inputs.GBuffer.Textures,
				Parameters->Resources.GBuffer);
		if (Inputs.Deferred.Isolated)
			Parameters->Resources.IsolatedDeferred = {
				*Inputs.Deferred.Isolated,
				{ERHITextureAspect::Color, 0, 1, 0, 1}};
		const auto PostProcessPass =
			Graph.AddPass(PostProcessPassName, ERDGPassType::Graphics, std::move(Parameters),
			[Recorder = std::move(Recorder), &View, DebugMode, bPresentOutput](
				FRHICommandListImmediate& Commands,
				const FPostProcessPassParameters& PassParameters,
				const FRDGParameterResolver& Resolver) mutable {
				const auto& SceneColorResult = Resolver.ReadValue(
					PassParameters.SceneColor);
				auto& PostProcessResult = Resolver.WriteValue(
					PassParameters.Completion);
				if (const auto* Ready = Resolver.ReadValue(PassParameters.FamilyReady); Ready && !Ready->IsSuccess())
				{
					PostProcessResult.Result = Ready->Result;
					return;
				}
				if (!SceneColorResult.IsSuccess())
				{
					PostProcessResult.Result = SceneColorResult.Result;
					return;
				}
				PostProcessResult = Recorder.RenderPostProcess_RenderThread(
					Commands, View, DebugMode, bPresentOutput, PassParameters, Resolver);
			});
		if (!Inputs.bHasEditorAssistance)
		{
			Graph.MarkPassRoot(PostProcessPass,
				bPresentOutput ? "present" : "offscreen-output");
		}
		return {.Completion = PostProcessCompletion, .Output = Inputs.Output};
	}

	auto FPostProcessRecorder::RenderPostProcess_RenderThread(FRHICommandListImmediate& CommandList,
		const FSceneView& View, EGBufferDebugMode DebugMode, bool bPresentOutput,
		const FPostProcessPassParameters& Pass, const FRDGParameterResolver& Resolver) -> FPostProcessPassResult
	{
		const auto& Resources = Pass.Resources;
		auto* SceneColor = Resolver.GetTexture(Resources.SceneColor);
		if (UsesBasePassDebugOutput(DebugMode))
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

		const auto GBuffer = SceneTextureGroups::ResolveGBuffer(Resolver, Resources.GBuffer);
		if (DebugMode != EGBufferDebugMode::Disabled && GBuffer)
		{
			auto* DebugOutput = Resolver.GetColorAttachment(Resources.GBufferDebugOutput).Texture;
			if (DebugOutput && GBufferDebugRenderer.Render_RenderThread(CommandList, GBuffer->Material,
				GBuffer->Normals, GBuffer->Surface, GBuffer->Material, Resolver.GetTexture(Resources.SceneDepth),
				DebugOutput, View, DebugMode, SceneColor->GetSizeX(), SceneColor->GetSizeY()))
			{
				PostProcessInput = DebugOutput;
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
		return {.Result = ERenderViewResult::Success};
	}
} // namespace Durin
