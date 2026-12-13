#include "Renderers/SceneViewPreparation.h"
#include "Renderers/ViewInfo.h"
#include "Renderers/BaseSceneRendering.h"
#include "Resources/RenderTargetLayouts.h"
#include "Resources/RendererResources.h"
#include "Renderers/SceneEnvironment.h"
#include "Renderers/MeshRendererShared.h"
#include "Renderers/MeshPassProcessor.h"
#include "RDG/RDG.h"
#include "Renderers/StaticMeshRenderer.h"

#include "Renderers/SceneRendererProfiling.h"
#include "Profiling/Profiling.h"
#include "RHICommandList.h"
#include "RenderingThread.h"
#include "SceneView.h"

namespace Durin
{
	DEFINE_RDG_PARAMETERS(FBaseScenePassResources)
	DEFINE_RDG_PARAMETERS(FProductionDeferredPassParameters)

	namespace
	{
		struct FBaseSceneRecorder final
		{
			FStaticMeshRenderer& StaticMeshRenderer;
			FResolvedSceneResources& ResolvedSceneResources;
			void RenderBootstrap(FRHICommandListImmediate&, const FSceneGeometryRecordInputs&);
			auto RenderForwardScene_RenderThread(FRHICommandListImmediate&, const FSceneGeometryRecordInputs&) -> void;
		};
	} // namespace

	auto FBasePassUniformParameters::GetRDGParametersMetadata() -> const FRDGParametersMetadata*
	{
		using P = FBasePassUniformParameters;
		constexpr auto Sampler = [](const char* Name, uint32 Offset) {
			return WithRDGShaderBinding(MakeRDGOpaqueMemberMetadata<P, FRHISampler*>(Name, Offset), ERHIBindingType::Sampler);
		};
		constexpr auto Texture = [](const char* Name, uint32 Offset) {
			return MakeRDGTextureSRVMetadata<P, FRDGTextureSRVRef, ERDGPassType::Graphics>(Name, Offset);
		};
		static const std::array Members{
			WithRDGShaderBinding(MakeRDGOpaqueMemberMetadata<P, FViewLightingUniform>("Lighting", offsetof(P, Lighting)),
				ERHIBindingType::UniformBufferDynamic),
			MakeMeshShaderBufferReadMetadata<P, FRDGBufferSRVRef>("LocalLights", offsetof(P, LocalLights)),
			Texture("EnvironmentIrradiance", offsetof(P, EnvironmentIrradiance)),
			Texture("EnvironmentPrefiltered", offsetof(P, EnvironmentPrefiltered)),
			Texture("EnvironmentBrdfLut", offsetof(P, EnvironmentBrdfLut)),
			Sampler("EnvironmentSampler", offsetof(P, EnvironmentSampler)),
			Texture("DirectionalShadowTexture", offsetof(P, DirectionalShadowTexture)),
			Sampler("DirectionalShadowSampler", offsetof(P, DirectionalShadowSampler))};
		static const auto Metadata = MakeInlineRDGParametersMetadata<P>("FBasePassUniformParameters", Members,
			true, ERHIUniformBufferStaticSlot::BasePass);
		return &Metadata;
	}

	static auto CreateBasePassUniformBuffer(FRDGBuilder& Graph, const FViewInfo& View, FRHISampler* FallbackSampler)
		-> TRDGUniformBufferRef<FBasePassUniformParameters>
	{
		const auto& Resources = View.GraphResources;
		const auto& Sky = Resources.Environment;
		const auto& Shadow = Resources.Shadow.Bindings;
		return Graph.CreateUniformBuffer(FBasePassUniformParameters{
			.Lighting = View.Resolved.Scene.Lighting.Constants,
			.LocalLights = Resources.LocalLights,
			.EnvironmentIrradiance = Sky.EnvironmentIrradiance,
			.EnvironmentPrefiltered = Sky.EnvironmentPrefiltered,
			.EnvironmentBrdfLut = Sky.EnvironmentBrdfLut,
			.EnvironmentSampler = Sky.EnvironmentSampler ? Sky.EnvironmentSampler : FallbackSampler,
			.DirectionalShadowTexture = Shadow.DirectionalShadowTexture,
			.DirectionalShadowSampler = Shadow.DirectionalShadowSampler ? Shadow.DirectionalShadowSampler : FallbackSampler});
	}

	void SetupSharedBasePassParameters(FRDGBuilder& Graph, FRHICommandListImmediate& Commands, FViewInfo& View,
		FRendererResources& Resources, FRDGTextureRef DirectionalShadow, bool bDeferredSceneColor)
	{
		using RendererPrivate::EMeshPipelinePass;
		const auto& Scene = View.Resolved.Scene;
		const auto& Meshes = Scene.Receiver.StaticMeshes;
		const auto HasDraws = [&](EMeshPipelinePass Pass) {
			return !Meshes.GetMeshDrawCommandPass(Pass).GetMeshDrawCommands().empty();
		};
		const bool bMeshLighting = HasDraws(EMeshPipelinePass::Forward) || HasDraws(EMeshPipelinePass::SortedTranslucency)
			|| HasDraws(EMeshPipelinePass::SingleLayerWater) || HasDraws(EMeshPipelinePass::Sky) || HasDraws(EMeshPipelinePass::HybridSky);
		const bool bFullscreenLighting = bDeferredSceneColor || View.Logical.Requirements.bIsolatedDeferred || Scene.WaterReflection;
		if (!bMeshLighting && !bFullscreenLighting) return;

		auto& Shared = View.GraphResources;
		Shared.Environment = CreateDeferredEnvironmentParameters(Graph,
			ImportSceneEnvironment(Graph, Meshes.Environment.get(), Resources.DefaultTextures));
		// Mesh and fullscreen shaders use different fallback samplers for the same shadow SRV.
		Shared.Shadow = CreateDeferredShadowParameters(Graph, DirectionalShadow, Shared.DefaultShadowArray,
			Resources.DirectionalShadowRenderer.GetSampler_RenderThread(), nullptr);
		if (bMeshLighting)
			Shared.BasePassUniformBuffer = CreateBasePassUniformBuffer(Graph, View, Resources.SurfaceMaterials.GetFallbackSampler_RenderThread());
		if (bFullscreenLighting)
			Shared.FullscreenLighting = Commands.CreateUniformBufferRange(&Scene.Lighting.Constants, sizeof(Scene.Lighting.Constants));
	}

	auto AddBaseScenePasses(FRDGBuilder& Graph, FRHICommandListImmediate& Commands, const FBaseSceneFeatureInputs& Inputs) -> std::expected<FSceneColorGraphOutput, ERenderViewResult>
	{
		FBaseSceneRecorder Recorder{Inputs.StaticMeshes, Inputs.Resolved};
		auto RecordInputs = Inputs.Record;
		const bool bHybrid = Inputs.bDeferredSceneColor;
		const auto SetGeometryParameters = [&](FBaseScenePassResources& Resources, bool bClear) {
			Resources.View = RecordInputs.View.GetShaderParameters();
			Resources.BasePass = RecordInputs.View.GraphResources.BasePassUniformBuffer;
			Resources.InstanceCulling = Inputs.Resolved.Receiver.StaticMeshes.GetInstanceCullingDrawParams(
				Graph, Inputs.Resolved.SceneUniformBuffer);
			Resources.RenderTargets[0] = {Inputs.SceneTextures.Color, {ERHITextureAspect::Color, 0, 1, 0, 1}, bClear ? ERHIRenderTargetLoadAction::Clear : ERHIRenderTargetLoadAction::Load};
			Resources.RenderTargets.DepthStencil = {Inputs.SceneTextures.Depth, {ERHITextureAspect::Depth, 0, 1, 0, 1}, bClear ? ERHIRenderTargetLoadAction::Clear : ERHIRenderTargetLoadAction::Load};
		};
		FRDGRasterPassOptions Raster;
		const auto& View = RecordInputs.View;
		Raster.ColorClearValues[0] = FClearValueBinding(View.ClearColor.r, View.ClearColor.g, View.ClearColor.b, View.ClearColor.a);
		Raster.DepthStencilClearValue = FClearValueBinding(View.DepthConvention == ESceneDepthConvention::ReversedZ ? 0.0f : 1.0f, 0u);
		if (!bHybrid)
		{
			if (!Inputs.SceneTextures.Color || !View.ViewRect.Width || !View.ViewRect.Height)
				return std::unexpected(ERenderViewResult::InvalidOutput);
			auto Parameters = Graph.AllocParameters<FBaseScenePassResources>();
			SetGeometryParameters(Parameters.Get(), !Inputs.bLoadSceneTextures);
			(void)Graph.AddRasterPass(RDG_EVENT_NAME(BaseScenePassName), Parameters, [Recorder, RecordInputs](FRHICommandListImmediate& Commands,
				const FBaseScenePassResources& Pass) mutable {
				TScopedRendererGPUTimingQuery Timing(Commands, RendererSamples::SceneColor.Get());
				auto Record = RecordInputs;
				Record.MeshPassParameters = &Pass.InstanceCulling;
				Recorder.RenderForwardScene_RenderThread(Commands, Record);
				Timing.Commit();
			}, Raster);
		}
		else
		{
			const auto& Resources = Inputs.Deferred.Inputs;
			auto Selected = SelectDeferredLightingResources(Resources, View, View.GraphResources.FullscreenLighting);
			auto Draw = Resources.LocalLighting.LocalLights && Inputs.SceneTextures.Color && Selected
				? DeferredLighting::PrepareProduction(Commands, Inputs.FullscreenGeometry, Inputs.LightingResources, *Selected,
					Inputs.Resolved.Lighting.bDrawLocalLightVolumes ? &Inputs.Resolved.Lighting.PackedLocalLights : nullptr) : nullptr;
			if (!Draw)
			{
				return std::unexpected(ERenderViewResult::RendererResourcesUnavailable);
			}
			const auto TimingSink = RendererSamples::SceneColor.Get();
			const auto Query = TimingSink && ShouldSampleRHIGPUTiming() ? GDynamicRHI->RHICreateGPUTimingQuery() : FGPUTimingQueryRHIRef{};
			auto Bootstrap = Graph.AllocParameters<FBaseScenePassResources>();
			SetGeometryParameters(Bootstrap.Get(), false);
			(void)Graph.AddRasterPass(RDG_EVENT_NAME(HybridBootstrapPassName), Bootstrap, [Recorder, RecordInputs, Query](
				FRHICommandListImmediate& Cmd, const FBaseScenePassResources& P) mutable {
				if (Query) Cmd.BeginGPUTimingQuery(Query);
				auto Record = RecordInputs;
				Record.MeshPassParameters = &P.InstanceCulling;
				Recorder.RenderBootstrap(Cmd, Record);
			}, Raster);

			auto Lighting = Graph.AllocParameters<FProductionDeferredPassParameters>();
			Lighting->Inputs = Resources;
			if (Inputs.Resolved.Lighting.bDrawLocalLightVolumes)
				Lighting->RenderTargets.DepthStencil = {.Texture = Inputs.SceneTextures.Depth,
					.Range = {ERHITextureAspect::Depth, 0, 1, 0, 1}, .LoadAction = ERHIRenderTargetLoadAction::Load,
					.Access = SampledDepthRead};
			Lighting->RenderTargets[0] = {Inputs.SceneTextures.Color, {ERHITextureAspect::Color, 0, 1, 0, 1},
				ERHIRenderTargetLoadAction::Load, ERHIRenderTargetStoreAction::Store};
			const auto* Params = &Lighting.Get();
			Graph.AddRasterPass(RDG_EVENT_NAME(ProductionDeferredPassName), Lighting,
				[Draw = std::move(Draw), Query, TimingSink, Params](FRHICommandListImmediate& Cmd) {
					TScopedRendererGPUTimingQuery LightingTiming(Cmd, RendererSamples::DeferredDirectional.Get());
					DeferredLighting::DrawProduction(Cmd, *Params, *Draw);
					LightingTiming.Commit();
					if (Query)
					{
						Cmd.EndGPUTimingQuery(Query);
						TimingSink(Query);
					}
				});
		}
		const auto& Rect = Inputs.Record.View.ViewRect;
		return FSceneColorGraphOutput{.Color = {Inputs.SceneTextures.Color, {Rect.X, Rect.Y}, {Rect.Width, Rect.Height}}, .Depth = Inputs.SceneTextures.Depth};
	}

	void FBaseSceneRecorder::RenderBootstrap(FRHICommandListImmediate& CommandList, const FSceneGeometryRecordInputs& Inputs)
	{
		const auto& View = Inputs.View;
		check(CommandList.IsInsideRenderPass());
		RendererPrivate::SetViewportAndScissor(CommandList, View.ViewRect);
		StaticMeshRenderer.ExecutePass_RenderThread(CommandList, ResolvedSceneResources.Receiver.StaticMeshes,
			RendererPrivate::EMeshPipelinePass::HybridSky, EMeshBasePass::Opaque, View, Inputs.MeshPassParameters);
	}

	auto FBaseSceneRecorder::RenderForwardScene_RenderThread(
		FRHICommandListImmediate& CommandList,
		const FSceneGeometryRecordInputs& Inputs
	) -> void
	{
		check(IsInRenderingThread());
		check(CommandList.IsInsideRenderPass());
		DURIN_PROFILE_CPU_ZONE_NAMED("Renderer.RenderScene");
		const FSceneView& View = Inputs.View;
		RendererPrivate::SetViewportAndScissor(CommandList, View.ViewRect);

		StaticMeshRenderer.ExecutePass_RenderThread(CommandList, ResolvedSceneResources.Receiver.StaticMeshes,
			RendererPrivate::EMeshPipelinePass::Sky, EMeshBasePass::Opaque, View, Inputs.MeshPassParameters);
		for (const EMeshBasePass Pass : {
				 EMeshBasePass::Opaque, EMeshBasePass::Masked
			 })
		{
			StaticMeshRenderer.ExecutePass_RenderThread(CommandList, ResolvedSceneResources.Receiver.StaticMeshes,
				RendererPrivate::EMeshPipelinePass::Forward, Pass, View, Inputs.MeshPassParameters);
		}
		FMeshDrawCommandStateCache TranslucentBindings;
		for (const FPreparedStaticMeshDraw& Draw :
			 Inputs.Receiver.StaticMeshes.Translucent)
		{
			StaticMeshRenderer.ExecutePreparedDraw_RenderThread(CommandList, Draw,
				ResolvedSceneResources.Receiver.StaticMeshes, RendererPrivate::EMeshPipelinePass::Forward, &TranslucentBindings, Inputs.MeshPassParameters);
		}
		StaticMeshRenderer.FinalizeExecution_RenderThread(
			ResolvedSceneResources.Receiver.StaticMeshes
		);
	}
} // namespace Durin

namespace Durin::RendererPrivate
{
	namespace
	{
		template<EMeshPipelinePass Pass> class TBasePassMeshProcessor final : public FMeshPassProcessor
		{
		public:
			using FMeshPassProcessor::FMeshPassProcessor;
			auto GetPass() const -> EMeshPipelinePass override { return Pass; }
			auto IsMaterialRelevant(const FMaterialPlanningPassIdentity& Material, bool bSupportsGBuffer) const -> bool override
			{
				const bool bTranslucent = Material.ShaderMap.BlendMode == EMaterialBlendMode::Translucent;
				const bool bWater = Material.ShaderMap.ShadingModel == EMaterialShadingModel::SingleLayerWater;
				if constexpr (Pass == EMeshPipelinePass::SortedTranslucency) return bTranslucent;
				if constexpr (Pass == EMeshPipelinePass::SingleLayerWater || Pass == EMeshPipelinePass::SingleLayerWaterDepth)
					return bWater && !bTranslucent;
				return true;
			}
			auto IsEnabled(const FSceneRenderPreparationConfig& Config) const -> bool override
			{ return (Pass == EMeshPipelinePass::Forward || Pass == EMeshPipelinePass::Sky) ? Config.Settings.bForward : Config.Settings.bHybrid; }
			auto GetVertexFactoryPass() const -> uint32 override { return MaterialMeshPassForward; }
			auto GetFragmentShader(FMaterialShaderBlendModeKey) const -> FMeshPassFragmentShader override
			{
				if constexpr (Pass == EMeshPipelinePass::SingleLayerWater) return {&FSingleLayerWaterFragmentShader::StaticType()};
				else if constexpr (Pass == EMeshPipelinePass::SingleLayerWaterDepth) return {&FSingleLayerWaterDepthFragmentShader::StaticType()};
				else return {&FSurfaceFragmentShader::StaticType()};
			}
			auto GetPSOPrecacheVariants(const FSceneRenderPreparationConfig& Config, const FPSOPrecacheParams& Params) const -> std::vector<FMeshPSOPrecacheVariant> override
			{ return RasterVariants(Config, Params, 8); }
			auto DescribeMeshDraw(const FMeshPipelineState& State, FGraphicsPipelineStateInitializer::EPrimitiveTopology Topology,
				FMaterialShaderBlendModeKey Blend, bool bReversedZ) const -> FMeshPipelineDescription override
			{
				FMeshPipelineDescription Result{.Topology = Topology, .Rasterizer = State.Rasterizer, .Depth = State.Depth};
				if constexpr (Pass == EMeshPipelinePass::Sky || Pass == EMeshPipelinePass::HybridSky)
				{
					Result.RenderTargets = Pass == EMeshPipelinePass::Sky ? RenderTargetLayouts::MakeGraphSceneTargets() : RenderTargetLayouts::MakeGraphHybridSceneBootstrap();
					Result.Depth.bEnableWrite = false;
					Result.Depth.bEnableTest = Pass == EMeshPipelinePass::HybridSky;
					Result.Depth.CompareOp = ERHIDepthCompareOp::Equal;
					return Result;
				}
				if constexpr (Pass == EMeshPipelinePass::Forward) Result.RenderTargets = RenderTargetLayouts::MakeGraphSceneTargets();
				else if constexpr (Pass == EMeshPipelinePass::SingleLayerWater)
				{
					Result.RenderTargets = RenderTargetLayouts::MakeGraphSingleLayerWater();
					Result.Depth.bEnableWrite = false;
					Result.Depth.CompareOp = ERHIDepthCompareOp::Equal;
					Result.ColorBlends[0].ColorWriteMask =
						ERHIColorWriteMask::Red | ERHIColorWriteMask::Green | ERHIColorWriteMask::Blue;
					return Result;
				}
				else if constexpr (Pass == EMeshPipelinePass::SingleLayerWaterDepth)
				{
					Result.RenderTargets = RenderTargetLayouts::MakeGraphSingleLayerWaterDepth();
					Result.Depth.bEnableWrite = true;
					Result.Depth.CompareOp = bReversedZ ? ERHIDepthCompareOp::Greater : ERHIDepthCompareOp::Less;
					return Result;
				}
				else Result.RenderTargets = RenderTargetLayouts::MakeGraphSceneColorDepthLoad();
				Result.ColorBlends[0] = State.ColorBlend;
				if (Blend == EMaterialBlendMode::Translucent) Result.ColorBlends[1].ColorWriteMask = ERHIColorWriteMask::None;
				return Result;
			}
		};
		template<EMeshPipelinePass Pass> auto CreateBasePassMeshProcessor(int32 PSOCollectorIndex) -> std::unique_ptr<FMeshPassProcessor>
		{ return std::make_unique<TBasePassMeshProcessor<Pass>>(PSOCollectorIndex); }
		template<EMeshPipelinePass Pass> auto CreateBasePSOCollector(ERHIFeatureLevel) -> std::unique_ptr<IPSOCollector>
		{
			constexpr auto Name = Pass == EMeshPipelinePass::Sky ? "Sky"
				: Pass == EMeshPipelinePass::HybridSky ? "HybridSky"
				: Pass == EMeshPipelinePass::Forward ? "Forward"
				: Pass == EMeshPipelinePass::SingleLayerWater ? "SingleLayerWater"
				: Pass == EMeshPipelinePass::SingleLayerWaterDepth ? "SingleLayerWaterDepth" : "SortedTranslucency";
			return CreateBasePassMeshProcessor<Pass>(FPSOCollectorCreateManager::GetIndex(EShadingPath::Deferred, Name));
		}
		const FRegisterPSOCollectorCreateFunction RegisterSkyPSO(&CreateBasePSOCollector<EMeshPipelinePass::Sky>, EShadingPath::Deferred, "Sky");
		const FRegisterPSOCollectorCreateFunction RegisterHybridSkyPSO(&CreateBasePSOCollector<EMeshPipelinePass::HybridSky>, EShadingPath::Deferred, "HybridSky");
		const FRegisterPSOCollectorCreateFunction RegisterForwardPSO(&CreateBasePSOCollector<EMeshPipelinePass::Forward>, EShadingPath::Deferred, "Forward");
		const FRegisterPSOCollectorCreateFunction RegisterSortedPSO(&CreateBasePSOCollector<EMeshPipelinePass::SortedTranslucency>, EShadingPath::Deferred, "SortedTranslucency");
		const FRegisterPSOCollectorCreateFunction RegisterWaterPSO(&CreateBasePSOCollector<EMeshPipelinePass::SingleLayerWater>, EShadingPath::Deferred, "SingleLayerWater");
		const FRegisterPSOCollectorCreateFunction RegisterWaterDepthPSO(&CreateBasePSOCollector<EMeshPipelinePass::SingleLayerWaterDepth>, EShadingPath::Deferred, "SingleLayerWaterDepth");
		const FRegisterPassProcessorCreateFunction RegisterSky(&CreateBasePassMeshProcessor<EMeshPipelinePass::Sky>, EShadingPath::Deferred, EMeshPipelinePass::Sky, EMeshPassFlags::CachedMeshCommands, RegisterSkyPSO.GetIndex());
		const FRegisterPassProcessorCreateFunction RegisterHybridSky(&CreateBasePassMeshProcessor<EMeshPipelinePass::HybridSky>, EShadingPath::Deferred, EMeshPipelinePass::HybridSky, EMeshPassFlags::CachedMeshCommands, RegisterHybridSkyPSO.GetIndex());
		const FRegisterPassProcessorCreateFunction RegisterForwardBasePass(&CreateBasePassMeshProcessor<EMeshPipelinePass::Forward>, EShadingPath::Deferred, EMeshPipelinePass::Forward, EMeshPassFlags::CachedMeshCommands, RegisterForwardPSO.GetIndex());
		const FRegisterPassProcessorCreateFunction RegisterSortedTranslucency(&CreateBasePassMeshProcessor<EMeshPipelinePass::SortedTranslucency>, EShadingPath::Deferred, EMeshPipelinePass::SortedTranslucency, EMeshPassFlags::CachedMeshCommands, RegisterSortedPSO.GetIndex());
		const FRegisterPassProcessorCreateFunction RegisterWater(&CreateBasePassMeshProcessor<EMeshPipelinePass::SingleLayerWater>, EShadingPath::Deferred, EMeshPipelinePass::SingleLayerWater, EMeshPassFlags::CachedMeshCommands, RegisterWaterPSO.GetIndex());
		const FRegisterPassProcessorCreateFunction RegisterWaterDepth(&CreateBasePassMeshProcessor<EMeshPipelinePass::SingleLayerWaterDepth>, EShadingPath::Deferred, EMeshPipelinePass::SingleLayerWaterDepth, EMeshPassFlags::CachedMeshCommands, RegisterWaterDepthPSO.GetIndex());
	}
}
