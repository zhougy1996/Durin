#include "Renderers/DeferredLighting.h"
#include "RDG/RDG.h"
#include "RDG/RDGShaderParameters.h"
#include "Renderers/SceneTextures.h"
#include "Renderers/DeferredDirectionalLightingRendering.h"
#include "Renderers/DirectionalLightParameters.h"
#include "Renderers/ForwardLighting.h"
#include "Renderers/SceneRendererProfiling.h"
#include "Renderers/SceneRenderTelemetry.h"
#include "Renderers/RendererRDGAllocator.h"
#include "Renderers/ViewInfo.h"
#include "Renderers/ViewUniformBuffer.h"
#include "Renderers/ScreenPass.h"

#include "Resources/FullscreenGeometryResources.h"
#include "Resources/DeferredLightingResources.h"
#include "Resources/RenderTargetLayouts.h"
#include "RHI.h"
#include "RHICommandList.h"
#include "RenderingThread.h"
#include "SceneInfo.h"
#include "SceneView.h"
#include "Shader/GlobalShader.h"
#include "Shader/ShaderCompilerCore.h"

namespace Durin
{
	namespace
	{
		BEGIN_RDG_PARAMETERS(FDeferredLightVolumePassParameters)
			RDG_PARAMETER_FIELD(View, (FViewUniformBufferRef), MakeViewUniformMetadata)
			RDG_PARAMETER_FIELD(GBuffer, (FDeferredGBufferParameters), MakeRDGNestedFieldMetadata)
			RDG_PARAMETER_FIELD(RenderTargets, (FRenderTargetBindingSlots), MakeRDGNestedFieldMetadata)
		END_RDG_PARAMETERS();
		DEFINE_RDG_PARAMETERS(FDeferredLightVolumePassParameters)

		class FLightVolumeVS final : public FGlobalShader
		{
		public:
			BEGIN_SHADER_PARAMETERS(FLightVolumeVS)
				SHADER_PARAMETER_UNIFORM_BUFFER_DYNAMIC(Volume);
			END_SHADER_PARAMETERS();
			DURIN_DECLARE_GLOBAL_SHADER(FLightVolumeVS, FGlobalShader, "/Engine/DeferredLocalLight", EShaderFrequency::Vertex, "VolumeVS");
		};
		class FLightVolumePS final : public FGlobalShader
		{
		public:
			BEGIN_SHADER_PARAMETERS(FLightVolumePS)
				SHADER_PARAMETER_STRUCT_INCLUDE(FDeferredGBufferShaderParameters, GBuffer);
				SHADER_PARAMETER_UNIFORM_BUFFER_DYNAMIC(Volume);
				SHADER_PARAMETER_RDG_UNIFORM_BUFFER(FViewUniformShaderParameters, View);
			END_SHADER_PARAMETERS();
			DURIN_DECLARE_GLOBAL_SHADER(FLightVolumePS, FGlobalShader, "/Engine/DeferredLocalLight", EShaderFrequency::Fragment, "VolumePS");
		};
		DURIN_IMPLEMENT_GLOBAL_SHADER(FLightVolumeVS);
		DURIN_IMPLEMENT_GLOBAL_SHADER(FLightVolumePS);
		const FGlobalShaderSetRegistration GLightVolumeShaders("Renderer", "DeferredLocalLight",
			EShaderRequestEligibility::GameAndEditor, {&FLightVolumeVS::StaticType(), &FLightVolumePS::StaticType()});
	} // namespace

	class FDeferredDirectionalVertexShader final : public FGlobalShader
	{
	public:
		DURIN_DECLARE_GLOBAL_SHADER(FDeferredDirectionalVertexShader, FGlobalShader, "/Engine/DeferredDirectionalLighting", EShaderFrequency::Vertex, "VertexMain");
	};

	class FDeferredIsolatedCompositionVS final : public FGlobalShader
	{
	public:
		DURIN_DECLARE_GLOBAL_SHADER(FDeferredIsolatedCompositionVS, FGlobalShader, "/Engine/DeferredComposition", EShaderFrequency::Vertex, "VertexMain");
	};

	class FDeferredProductionVertexShader final : public FGlobalShader
	{
	public:
		DURIN_DECLARE_GLOBAL_SHADER(FDeferredProductionVertexShader, FGlobalShader, "/Engine/DeferredProductionLighting", EShaderFrequency::Vertex, "VertexMain");
	};

	DURIN_IMPLEMENT_GLOBAL_SHADER(FDeferredDirectionalVertexShader);
	DURIN_IMPLEMENT_GLOBAL_SHADER(FDeferredProductionVertexShader);
	DURIN_IMPLEMENT_GLOBAL_SHADER(FDeferredIsolatedCompositionVS);
	DURIN_IMPLEMENT_GLOBAL_SHADER(FDeferredIsolatedCompositionPS);
	DURIN_IMPLEMENT_GLOBAL_SHADER(FDeferredDirectionalLightPS);
	DURIN_IMPLEMENT_GLOBAL_SHADER(FDeferredProductionFragmentShader);
	const FGlobalShaderSetRegistration GDeferredDirectionalShaderSet(
		"Renderer", "DeferredDirectionalLighting.LocalBuffer",
		EShaderRequestEligibility::GameAndEditor,
		{&FDeferredDirectionalVertexShader::StaticType(),
		 &FDeferredDirectionalLightPS::StaticType()});
	const FGlobalShaderSetRegistration GDeferredIsolatedCompositionShaderSet(
		"Renderer", "DeferredComposition",
		EShaderRequestEligibility::GameAndEditor,
		{&FDeferredIsolatedCompositionVS::StaticType(), &FDeferredIsolatedCompositionPS::StaticType()});
	const FGlobalShaderSetRegistration GDeferredProductionShaderSet(
		"Renderer", "DeferredProductionLighting.LocalBuffer",
		EShaderRequestEligibility::GameAndEditor,
		{&FDeferredProductionVertexShader::StaticType(),
		 &FDeferredProductionFragmentShader::StaticType()});

} // namespace Durin

namespace Durin::DeferredLighting
{
	template<typename TVertexShader, typename TPixelShader>
	static auto MakePipeline(const FDeferredLightingResources& Resources, const FRasterizerStateRHIRef& Rasterizer,
		const TShaderMapRef<TVertexShader>& Vertex, const TShaderMapRef<TPixelShader>& Pixel,
		const FVertexDeclarationRHIRef& Declaration, bool bAdditive,
		FGraphicsPipelineStateInitializer& Pipeline) -> bool
	{
		Pipeline.BoundShaders.VertexShader = Vertex.GetRHIShader(false);
		Pipeline.BoundShaders.FragmentShader = Pixel.GetRHIShader(false);
		if (!Pipeline.BoundShaders.VertexShader || !Pipeline.BoundShaders.FragmentShader) return false;
		Pipeline.VertexDeclaration = Declaration;
		Pipeline.RasterizerState = Rasterizer;
		if (bAdditive) Pipeline.BlendState = Resources.AdditiveBlend;
		Pipeline.PipelineLayout = Pixel.GetPipelineLayout();
		return true;
	}

	static void SetVolumeState(FGraphicsPipelineStateInitializer& Pipeline, const FDeferredLightingResources& Resources,
		const FDepthStencilStateRHIRef& ExitDepth, bool bEntry, bool bReversed)
	{
		Pipeline.RasterizerState = bEntry ? Resources.EntryRasterizer : Resources.ExitRasterizer;
		Pipeline.DepthStencilState = bEntry ? Resources.NearOrEqual[bReversed] : ExitDepth;
	}

	auto PrepareResources(FRHICommandListImmediate& CommandList, FFullscreenGeometryResources& FullscreenGeometry,
		FDeferredLightingResources& Resources, FViewResourcePreparation::FBatch& Preparation, bool bProduction, bool bIsolated, bool bLightVolumes) -> bool
	{
		FullscreenGeometry.EnsureResources_RenderThread(CommandList);
		if (!Preparation.Observe(FullscreenGeometry.GetVertexBuffer_RenderThread()
			&& FullscreenGeometry.GetIndexBuffer_RenderThread() && FullscreenGeometry.GetRasterizerState_RenderThread()
			&& Resources.EnsureCommonResources())) return false;
		const auto& Map = GetGlobalShaderMap();
		const auto Check = [&]<typename PixelShader>(const auto& Vertex, const TShaderMapRef<PixelShader>& Pixel,
			bool bAdditive, const char* Name, bool bClear = false) {
			if (!Preparation.IsPrecaching())
				return Vertex.GetRHIShader(false) && Pixel.GetRHIShader(false);
			FGraphicsPipelineStateInitializer Pipeline;
			if (!MakePipeline(Resources, FullscreenGeometry.GetRasterizerState_RenderThread(),
				Vertex, Pixel, FullscreenGeometry.GetVertexDeclaration_RenderThread(),
				bAdditive, Pipeline)) return false;
			if (bClear)
				Pipeline.RenderTargetLayout = RenderTargetLayouts::MakeDeferredDirectionalOutput();
			else
				Pipeline.RenderTargetLayout = RenderTargetLayouts::MakeGraphHybridDeferredOutput();
			return Preparation.PrecacheGraphicsPipeline(Pipeline, Name);
		};
		const bool bIsolatedReady = Preparation.PrepareVariant(bIsolated, [&] {
			return Check(Map.GetShader<FDeferredIsolatedCompositionVS>(), Map.GetShader<FDeferredIsolatedCompositionPS>(),
				false, "DeferredIsolatedComposition", true);
		});
		const bool bProductionReady = Preparation.PrepareVariant(bProduction, [&] {
			return Check(Map.GetShader<FDeferredProductionVertexShader>(), Map.GetShader<FDeferredProductionFragmentShader>(),
				true, "DeferredProductionLightingPipeline");
		});
		const auto Light = Map.GetShader<FDeferredDirectionalLightPS>();
		const auto LightVertex = Map.GetShader<FDeferredDirectionalVertexShader>();
		const bool bLightReady = Preparation.PrepareVariant(bIsolated || bProduction, [&] {
			return Check(LightVertex, Light, true, "DeferredDirectionalLight");
		});
		Preparation.PrepareVariant(false, [&] { return Check(LightVertex, Light, false, "DeferredLightDiagnostic"); });
		Preparation.PrepareVariant(false, [&] { return Check(LightVertex, Light, false, "IsolatedLightDiagnostic", true); });
		if (bLightVolumes)
		{
			if (!Resources.EnsureVolumeMesh(CommandList)) return false;
			const auto Vertex = Map.GetShader<FLightVolumeVS>();
			const auto Pixel = Map.GetShader<FLightVolumePS>();
			if (!Vertex.GetRHIShader(false) || !Pixel.GetRHIShader(false)) return false;
			if (Preparation.IsPrecaching())
			{
				FGraphicsPipelineStateInitializer Pipeline;
				if (!MakePipeline(Resources, Resources.ExitRasterizer, Vertex, Pixel, Resources.VolumeDeclaration, true, Pipeline))
					return false;
				Pipeline.RenderTargetLayout = RenderTargetLayouts::MakeGraphHybridDeferredOutput(true);
				if (!Preparation.PrecacheGraphicsPipeline(Pipeline, "DeferredLocalLight")) return false;
				const auto ExitDepth = Pipeline.DepthStencilState;
				for (const bool Reversed : {false, true})
				{
					SetVolumeState(Pipeline, Resources, ExitDepth, true, Reversed);
					if (!Preparation.PrecacheGraphicsPipeline(Pipeline, "DeferredLocalLight.Entry")) return false;
				}
			}
		}
		return bIsolatedReady && bLightReady && bProductionReady;
	}

	static bool IsDirectionalDiagnosticEnabled(const FViewInfo& View)
	{
		const auto& Main = View.GraphResources.GetDirectionalVisibility(View.GetMainDirectionalLight());
		const auto& Settings = View.Settings.DirectionalShadow;
		return (Main.HasShadow() && Settings.DiagnosticMode != EDirectionalShadowDiagnosticMode::Lit)
			|| (Main.Contact && Settings.bShowContactDebug);
	}

	static auto MakeDirectionalUniform(const FViewInfo& View, const FDirectionalLightSceneProxy& Light,
		const FViewInfo::FGraphResources::FDirectionalVisibility& Visibility) -> FDirectionalLightUniform
	{
		FDirectionalLightUniform Uniform;
		Uniform.Light = PackDirectionalLight(Light);
		Uniform.DirectionalShadowEnabled = Visibility.HasShadow();
		Uniform.ContactVisibilityEnabled = Visibility.Contact != nullptr;
		Uniform.ContactVisibilityDebug = &Light == View.GetMainDirectionalLight() && Uniform.ContactVisibilityEnabled
			&& View.Settings.DirectionalShadow.bShowContactDebug;
		if (Visibility.Cloud)
		{
			Uniform.CloudProjection = Visibility.CloudProjection;
			const auto& Data = Light.GetData();
			Uniform.CloudShadowStrength = std::clamp(Data.CloudShadowStrength * Data.CloudShadowOnSurfaceStrength, 0.0f, 1.0f);
		}

		return Uniform;
	}

	static auto CreateCompositionUniform(FRHICommandListImmediate& CommandList, const FViewInfo& View,
		const FDeferredCompositionShaderParameters::FParameters& Parameters, const FSceneViewRenderOptions* IsolatedOptions = nullptr)
		-> FRHIUniformBufferRange
	{
		check(IsInRenderingThread());
		check(!CommandList.IsInsideRenderPass());
		if (!View.ViewRect.Width || !View.ViewRect.Height) return {};

		FDeferredLightingUniform Uniform;
		if (IsolatedOptions)
		{
			Uniform.DiagnosticMode = static_cast<uint32>(IsolatedOptions->DeferredDirectionalDebugMode);
			Uniform.AmbientOcclusionDebugMode = static_cast<uint32>(IsolatedOptions->GroundTruthAmbientOcclusionDebugMode);
		}
		else
		{
			Uniform.StandardDeferredStart = static_cast<uint32>(View.StandardDeferredStart);
		}
		if (Parameters.AmbientOcclusion.bEnabled)
			Uniform.AmbientOcclusionDownsampleFactor = Parameters.AmbientOcclusion.bHalfResolution ? 2u : 1u;
		return CommandList.CreateUniformBufferRange(&Uniform, sizeof(Uniform));
	}

	static bool HasValidInputs(const FDeferredDirectionalLightingPassResources& Parameters)
	{
		const auto& Composition = Parameters.Composition;
		return Composition.GBuffer.IsComplete()
			&& Composition.Environment.EnvironmentIrradiance
			&& Composition.Environment.EnvironmentPrefiltered
			&& Composition.Environment.EnvironmentBrdfLut
			&& Parameters.FallbackShadow.DirectionalShadowTexture && Parameters.FallbackShadow.DirectionalShadowSampler
			&& Composition.AmbientOcclusion.GroundTruthAmbientOcclusionRaw
			&& Composition.AmbientOcclusion.GroundTruthAmbientOcclusionFiltered
			&& Composition.AmbientOcclusion.GroundTruthAmbientOcclusionResolved
			&& Composition.AmbientOcclusion.GroundTruthAmbientOcclusionSelector
			&& Parameters.White
			&& Composition.LocalLighting.LocalLights && Composition.Lighting.Buffer;
	}

	auto HasValidLightingInputs(const FViewInfo& View, const FSceneTextures& SceneTextures) -> bool
	{
		return SceneTextures.Color && SceneTextures.Depth && View.ViewRect.Width && View.ViewRect.Height
			&& HasValidInputs(View.DeferredOutput.Inputs);
	}

	template<typename VertexShader, typename PixelShader>
	static void DrawFullscreen(FRHICommandListImmediate& Cmd, FFullscreenGeometryResources& Geometry,
		const FSceneViewRect& Rect, const FDeferredLightingResources& Resources, const TShaderMapRef<VertexShader>& Vertex,
		const TShaderMapRef<PixelShader>& Pixel, bool bAdditive, const typename PixelShader::FParameters& Parameters)
	{
		FGraphicsPipelineStateInitializer Pipeline;
		Cmd.ApplyCachedRenderTargets(Pipeline);
		require(MakePipeline(Resources, Geometry.GetRasterizerState_RenderThread(), Vertex, Pixel,
			Geometry.GetVertexDeclaration_RenderThread(), bAdditive, Pipeline));
		RendererPrivate::DrawScreenPass(Cmd, Geometry, Rect, Pipeline,
			[&] { SetShaderParameters(Cmd, Pixel, Parameters); });
	}

	template<typename ParametersType, typename VS, typename PS, typename BeginDraw, typename EndDraw>
	static void AddCompositionAndDirectionalPasses(FRDGBuilder& Graph, FRHICommandListImmediate& Commands,
		const FViewInfo& View, const FDeferredDirectionalLightingPassResources& Inputs,
		const ParametersType& Base, FRDGEventName CompositionName, const FRDGRasterPassOptions& Raster,
		bool bAccumulate, FFullscreenGeometryResources& Geometry, const FDeferredLightingResources& Resources,
		TShaderMapRef<VS> Vertex, TShaderMapRef<PS> Pixel, BeginDraw Begin, EndDraw End)
	{
		constexpr bool bIsolated = std::same_as<ParametersType, FDeferredIsolatedCompositionParameters>;
		constexpr auto LightPass = bIsolated ? RDG_EVENT_NAME("Scene.IsolatedDirectionalLight")
			: RDG_EVENT_NAME("Scene.DeferredDirectionalLight");
		const auto Rect = View.ViewRect;
		const bool bDiagnostic = IsDirectionalDiagnosticEnabled(View);
		const auto* MainLight = View.GetMainDirectionalLight();
		std::span<const FDirectionalLightSceneProxy* const> Lights;
		if (bDiagnostic)
		{
			check(MainLight);
			Lights = {&MainLight, 1};
		}
		else if (bAccumulate)
			Lights = View.VisibleDirectionalLights;
		const bool bHasLights = !Lights.empty();

		if (!bDiagnostic)
		{
			auto Composition = Graph.AllocParameters<ParametersType>();
			Composition.Get() = Base;
			const auto Pass = Graph.AddRasterPass(CompositionName, Composition,
				[&Geometry, &Resources, Rect, Vertex, Pixel, Begin, End, bHasLights](FRHICommandListImmediate& Cmd, const ParametersType& Params) {
					Begin(Cmd);
					DrawFullscreen(Cmd, Geometry, Rect, Resources, Vertex, Pixel, !bIsolated, Params);
					if (!bHasLights) End(Cmd);
				}, Raster);
			if (bIsolated && !bHasLights) Graph.MarkPassRoot(Pass, "Requested isolated composition");
		}

		if (!bHasLights) return;
		const auto& Map = GetGlobalShaderMap();
		const auto LightVertex = Map.GetShader<FDeferredDirectionalVertexShader>();
		const auto LightPixel = Map.GetShader<FDeferredDirectionalLightPS>();
		for (const auto* Light : Lights)
		{
			auto Parameters = Graph.AllocParameters<FDeferredDirectionalLightPS::FParameters>();
			Parameters->View = Base.View;
			const auto& Visibility = View.GraphResources.GetDirectionalVisibility(Light);
			Parameters->Lighting = Visibility.HasShadow() ? Visibility.Lighting : Base.Inputs.Lighting;
			Parameters->GBuffer = Base.Inputs.GBuffer;
			Parameters->Shadow = Visibility.HasShadow() ? Visibility.Shadow : Inputs.FallbackShadow;
			Parameters->Visibility.ContactVisibility = Visibility.Contact ? Visibility.Contact : Inputs.White;
			Parameters->Visibility.VolumetricCloudVisibility = Visibility.Cloud ? Visibility.Cloud : Inputs.White;
			const auto Uniform = MakeDirectionalUniform(View, *Light, Visibility);
			Parameters->Directional = Commands.CreateUniformBufferRange(&Uniform, sizeof(Uniform));
			Parameters->RenderTargets = Base.RenderTargets;
			if (!bDiagnostic) Parameters->RenderTargets[0].LoadAction = ERHIRenderTargetLoadAction::Load;
			const bool bLast = Light == Lights.back();
			const auto Pass = Graph.AddRasterPass(LightPass, Parameters,
				[&Geometry, &Resources, Rect, LightVertex, LightPixel, Begin, End, bDiagnostic, bLast](
					FRHICommandListImmediate& Cmd, const FDeferredDirectionalLightPS::FParameters& Params) {
					if (bDiagnostic) Begin(Cmd);
					DrawFullscreen(Cmd, Geometry, Rect, Resources, LightVertex, LightPixel, !bDiagnostic, Params);
					if (bLast) End(Cmd);
				}, bDiagnostic ? Raster : FRDGRasterPassOptions{});
			if (bIsolated && bLast) Graph.MarkPassRoot(Pass, "Requested isolated directional lighting");
		}
	}

	auto AddIsolatedLightingPass(FRDGBuilder& Graph, FRHICommandListImmediate& Commands,
		const FDeferredLightingFeatureInputs& Inputs, const FDeferredDirectionalLightingPassResources& Lighting) -> FRDGTextureRef
	{
		const auto& View = Inputs.View;
		const auto& GBuffer = View.GBufferOutput;
		const auto& Options = Inputs.Options;
		const auto [Width, Height] = Inputs.Extent;
		FDeferredIsolatedCompositionParameters Parameters{};
		Parameters.Inputs = Lighting.Composition;
		if (GBuffer.BasePassColor)
			Parameters.BasePass.BasePassColor = Graph.CreateSRV(GBuffer.BasePassColor, {ERHITextureAspect::Color, 0, 1, 0, 1});
		auto& Telemetry = Inputs.Telemetry.View.Deferred;
		if (!Parameters.BasePass.BasePassColor || !Parameters.Inputs.GBuffer.IsComplete())
		{
			++Telemetry.DeferredDirectionalUnavailableViews;
			return nullptr;
		}
		Parameters.View = View.GetShaderParameters();
		Parameters.Deferred = CreateCompositionUniform(Commands, View, Parameters.Inputs, &Options);
		const auto& Map = GetGlobalShaderMap();
		const auto Vertex = Map.GetShader<FDeferredIsolatedCompositionVS>();
		const auto Pixel = Map.GetShader<FDeferredIsolatedCompositionPS>();
		if (!Parameters.Deferred.Buffer || !HasValidInputs(Lighting) || !Vertex.GetRHIShader(false) || !Pixel.GetRHIShader(false))
		{
			++Telemetry.DeferredDirectionalPassFailures;
			return nullptr;
		}
		const auto Target = Graph.CreateTexture({
			.Texture = FRHITextureCreateDesc::Create2D("DeferredDirectionalColor", Width, Height, EPixelFormat::RGBA16_FLOAT)
				.SetFlags(ETextureCreateFlags::RenderTargetable | ETextureCreateFlags::ShaderResource | ETextureCreateFlags::SourceCopy)
				.SetClearValue(FClearValueBinding(0.0f, 0.0f, 0.0f, 0.0f)),
			.ObservationTag = static_cast<uint32>(ERDGAllocationObservation::DeferredDirectional)},
			"Scene.DeferredDirectionalLighting.Isolated");
		const FRHITextureSubresourceRange ColorRange{ERHITextureAspect::Color, 0, 1, 0, 1};
		Parameters.RenderTargets[0] = {Target, ColorRange, ERHIRenderTargetLoadAction::Clear, ERHIRenderTargetStoreAction::Store};
		const auto& Clear = View.ClearColor;
		FRDGRasterPassOptions Raster;
		Raster.ColorClearValues[0] = FClearValueBinding(Clear.r, Clear.g, Clear.b, Clear.a);
		const auto Mode = Options.DeferredDirectionalDebugMode;
		const bool bAccumulate = Options.GroundTruthAmbientOcclusionDebugMode == EGroundTruthAmbientOcclusionDebugMode::Disabled
			&& (Mode == EDeferredDirectionalDebugMode::Disabled || Mode == EDeferredDirectionalDebugMode::Final
				|| Mode == EDeferredDirectionalDebugMode::Directional);
		const auto Sink = RendererSamples::DeferredDirectional.Get();
		const auto Query = Sink && ShouldSampleRHIGPUTiming() ? GDynamicRHI->RHICreateGPUTimingQuery() : FGPUTimingQueryRHIRef{};
		AddCompositionAndDirectionalPasses(Graph, Commands, View, Lighting, Parameters, RDG_EVENT_NAME(DeferredDirectionalLightingPassName), Raster, bAccumulate,
			Inputs.FullscreenGeometry, Inputs.LightingResources, Vertex, Pixel,
			[Query](FRHICommandListImmediate& Cmd) { if (Query) Cmd.BeginGPUTimingQuery(Query); },
			[&Telemetry, OutputBytes = CalculateTargetBytes(Width, Height), Query, Sink,
			 bDebug = Mode != EDeferredDirectionalDebugMode::Disabled](FRHICommandListImmediate& Cmd) {
				if (Query)
				{
					Cmd.EndGPUTimingQuery(Query);
					Sink(Query);
				}
				++Telemetry.DeferredDirectionalEnabledViews;
				Telemetry.DeferredDirectionalOutputBytes = OutputBytes;
				if (bDebug) ++Telemetry.DeferredDirectionalDebugViews;
			});
		return Target;
	}

	static auto LoadSceneColor(const FSceneTextures& SceneTextures) -> FRDGColorAttachmentBinding
	{
		return {SceneTextures.Color, {ERHITextureAspect::Color, 0, 1, 0, 1},
			ERHIRenderTargetLoadAction::Load, ERHIRenderTargetStoreAction::Store};
	}

	void AddFullscreenLightingPass(FRDGBuilder& Graph, FRHICommandListImmediate& Commands,
		const FViewInfo& View, const FSceneTextures& SceneTextures, FFullscreenGeometryResources& Geometry,
		const FDeferredLightingResources& Resources)
	{
		FProductionDeferredPassParameters Parameters{};
		Parameters.View = View.GetShaderParameters();
		const auto& Lighting = View.DeferredOutput.Inputs;
		Parameters.Inputs = Lighting.Composition;
		Parameters.Deferred = CreateCompositionUniform(Commands, View, Parameters.Inputs);
		Parameters.RenderTargets[0] = LoadSceneColor(SceneTextures);
		const auto& Map = GetGlobalShaderMap();
		const auto Vertex = Map.GetShader<FDeferredProductionVertexShader>();
		const auto Pixel = Map.GetShader<FDeferredProductionFragmentShader>();
		AddCompositionAndDirectionalPasses(Graph, Commands, View, Lighting, Parameters, RDG_EVENT_NAME("Scene.ProductionDeferred"), {}, true,
			Geometry, Resources, Vertex, Pixel,
			[&Timing = View.Observation.SceneColorTiming](FRHICommandListImmediate& Cmd) { Timing.BeginLighting(Cmd); },
			[&Timing = View.Observation.SceneColorTiming, bLastPass = View.NumStandardDeferredLights() == 0](FRHICommandListImmediate& Cmd) {
				if (bLastPass) Timing.Finish(Cmd);
			});
	}

	void AddLightVolumePass(FRDGBuilder& Graph, FRHICommandListImmediate& CommandList,
		const FViewInfo& View, const FSceneTextures& SceneTextures, const FSortedLightSetSceneInfo& SortedLightSet,
		const FDeferredLightingResources& Resources)
	{
		if (!View.NumStandardDeferredLights()) return;
		auto Parameters = Graph.AllocParameters<FDeferredLightVolumePassParameters>();
		Parameters->View = View.GetShaderParameters();
		Parameters->GBuffer = View.DeferredOutput.Inputs.Composition.GBuffer;
		Parameters->RenderTargets[0] = LoadSceneColor(SceneTextures);
		Parameters->RenderTargets.DepthStencil = {.Texture = SceneTextures.Depth,
			.Range = {ERHITextureAspect::Depth, 0, 1, 0, 1}, .LoadAction = ERHIRenderTargetLoadAction::Load,
			.Access = SampledDepthRead};
		const auto& Map = GetGlobalShaderMap();
		const auto VolumeVS = Map.GetShader<FLightVolumeVS>();
		const auto VolumePS = Map.GetShader<FLightVolumePS>();
		const bool Reversed = View.DepthConvention == ESceneDepthConvention::ReversedZ;

		struct FLightDraw { FRHIUniformBufferRange Uniform; bool bEntry; };
		std::vector<FLightDraw> LightDraws;
		const auto M = View.GetTranslatedWorldToClip();
		const auto Row = [&](uint32 I) { return FVector3(M[0][I], M[1][I], M[2][I]); };
		// A reflected camera reverses the winding of the exit surface.
		const double Winding = glm::dot(glm::cross(Row(0), Row(1)), Row(3)) > 0 ? -1.0 : 1.0;
		const bool Perspective = glm::dot(Row(3), Row(3)) > 1e-12;
		const FVector3 NearNormal = Reversed ? Row(3) - Row(2) : Row(2);
		const double NearNormalLength = glm::length(NearNormal);
		LightDraws.reserve(View.NumStandardDeferredLights());
		for (const auto& SortedLight : View.GetStandardDeferredLights(SortedLightSet))
		{
			const auto* Info = SortedLight.LightSceneInfo;
			const auto Light = GetLocalLightParameters(View, *Info);
			struct alignas(16) FVolumeUniform { std::array<FVector4f, 4> ClipRows; FForwardLocalLightUniform Light; };
			FVolumeUniform Volume{};
			const FVector3 Position(Light.PositionInverseRange);
			const auto Center = M * FVector4(Position, 1.0);
			const double Radius = 1.0 / Light.PositionInverseRange.w;
			const auto& Sphere = Info->GetBoundingSphere();
			// Enclose the curved cap between rings and the circular cone between sides.
			FVector3 X{1, 0, 0}, Y{0, 1, 0}, Z{0, 0, 1};
			if (Light.DirectionType.w > 0.5f)
			{
				Z = glm::normalize(FVector3(Light.DirectionType));
				const FVector3 Up = std::abs(Z.z) < 0.9 ? FVector3{0, 0, 1} : FVector3{0, 1, 0};
				X = glm::normalize(glm::cross(Up, Z));
				Y = glm::cross(Z, X);
				const double CapScale = 1.0 / std::cos(std::acos(std::clamp(double(Light.SpotCone.y), -1.0, 1.0)) / FDeferredLightingResources::Rings);
				const double RingScale = CapScale / std::cos(3.141592653589793 / FDeferredLightingResources::Sides);
				X *= RingScale;
				Y *= RingScale;
				Z *= CapScale;
			}
			for (uint32 I = 0; I < 4; ++I)
			{
				const auto R = Row(I);
				Volume.ClipRows[I] = FVector4f(Radius * FVector3(glm::dot(R, X), glm::dot(R, Y), glm::dot(R, Z)), Center[I]);
				Volume.ClipRows[I].x *= float(Winding);
			}
			const FVector3 BoundsCenter = View.TranslateWorldPosition(FVector3(Sphere));
			const double PaddedRadius = 1.05 * Sphere.w;
			const double Guard = PaddedRadius + 2.0 * View.NearClipDistance;
			const double NearDistance = (Reversed ? Center.w - Center.z : Center.z) + glm::dot(NearNormal, BoundsCenter - Position);
			const bool Entry = Perspective && glm::dot(BoundsCenter, BoundsCenter) > Guard * Guard
				&& NearDistance > PaddedRadius * NearNormalLength;
			// Keep the exit surface for near-plane intersections and orthographic views.
			if (!Entry) Volume.ClipRows[2] = 0.5f * Volume.ClipRows[3];
			Volume.Light = Light;
			LightDraws.push_back({CommandList.CreateUniformBufferRange(&Volume, sizeof(Volume)), Entry});
		}

		Graph.AddRasterPass(RDG_EVENT_NAME("Scene.DeferredLightVolumes"), Parameters,
			[VolumeVS, VolumePS, &Resources, Reversed, LightDraws = std::move(LightDraws),
			 Rect = View.ViewRect, &Timing = View.Observation.SceneColorTiming](FRHICommandListImmediate& Cmd,
				const FDeferredLightVolumePassParameters& Params) {
				RendererPrivate::SetViewportAndScissor(Cmd, Rect);
				FGraphicsPipelineStateInitializer Pipeline;
				Cmd.ApplyCachedRenderTargets(Pipeline);
				require(MakePipeline(Resources, Resources.ExitRasterizer, VolumeVS, VolumePS,
					Resources.VolumeDeclaration, true, Pipeline));
				const auto ExitDepth = Pipeline.DepthStencilState;
				std::optional<bool> BoundEntry;
				Cmd.BindVertexBuffer(0, Resources.VolumeVertices, 0);
				Cmd.BindIndexBuffer(Resources.VolumeIndices, 0);
				for (const auto& Volume : LightDraws)
				{
					if (BoundEntry != Volume.bEntry)
					{
						SetVolumeState(Pipeline, Resources, ExitDepth, Volume.bEntry, Reversed);
						SetGraphicsPipelineState(Cmd, Pipeline, "DeferredLocalLight");
						BoundEntry = Volume.bEntry;
					}
					SetShaderParameters(Cmd, VolumeVS, {.Volume = Volume.Uniform});
					SetShaderParameters(Cmd, VolumePS, Params, {.Volume = Volume.Uniform});
					Cmd.DrawIndexed(FDeferredLightingResources::NumIndices, 0, 0);
				}
				Timing.Finish(Cmd);
			});
	}
} // namespace Durin::DeferredLighting
