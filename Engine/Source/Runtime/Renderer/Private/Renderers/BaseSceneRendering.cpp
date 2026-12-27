#include "Shader/MaterialShader.h"
#include "Renderers/SceneViewPreparation.h"
#include "RHIStaticStates.h"
#include "Renderers/ViewInfo.h"
#include "Renderers/ScreenPass.h"
#include "Renderers/BaseSceneRendering.h"
#include "Renderers/DeferredDirectionalLightingRendering.h"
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
				ERHIBindingType::UniformBuffer),
			MakeMeshShaderBufferReadMetadata<P, FRDGBufferSRVRef>("LocalLights", offsetof(P, LocalLights)),
			MakeMeshShaderBufferReadMetadata<P, FRDGBufferSRVRef>("SkyIrradianceSH", offsetof(P, SkyIrradianceSH)),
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
		const auto& Main = Resources.GetDirectionalVisibility(View.GetMainDirectionalLight());
		const auto& Shadow = Main.HasShadow() ? Main.Shadow : Resources.FallbackShadow;
		return Graph.CreateUniformBuffer(FBasePassUniformParameters{
			.Lighting = View.Resolved.Scene.Lighting,
			.LocalLights = Resources.LocalLights,
			.SkyIrradianceSH = Sky.SkyIrradianceSH,
			.EnvironmentPrefiltered = Sky.EnvironmentPrefiltered,
			.EnvironmentBrdfLut = Sky.EnvironmentBrdfLut,
			.EnvironmentSampler = Sky.EnvironmentSampler,
			.DirectionalShadowTexture = Shadow.DirectionalShadowTexture,
			.DirectionalShadowSampler = Shadow.DirectionalShadowSampler ? Shadow.DirectionalShadowSampler : FallbackSampler});
	}

	bool SetupSharedBasePassParameters(FRDGBuilder& Graph, FRHICommandListImmediate& Commands, FViewInfo& View,
		FRendererResources& Resources, bool bDeferredSceneColor)
	{
		using RendererPrivate::EMeshPipelinePass;
		const auto& Scene = View.Resolved.Scene;
		const auto& Meshes = Scene.Receiver;
		const auto HasDraws = [&](EMeshPipelinePass Pass) {
			return Meshes.Get(Pass).GetMaxNumDraws() != 0;
		};
		const bool bMeshLighting = HasDraws(EMeshPipelinePass::Forward) || HasDraws(EMeshPipelinePass::SortedTranslucency)
			|| HasDraws(EMeshPipelinePass::SingleLayerWater) || HasDraws(EMeshPipelinePass::Sky) || HasDraws(EMeshPipelinePass::HybridSky);
		const bool bFullscreenLighting = bDeferredSceneColor || Scene.WaterReflection;
		if (!bMeshLighting && !bFullscreenLighting) return true;

		auto& Shared = View.GraphResources;
		// Water also uses the integrated BRDF to attenuate scattering without a sky.
		const bool bNeedsBrdf = Meshes.Environment || (bDeferredSceneColor && Scene.Reflections) || HasDraws(EMeshPipelinePass::SingleLayerWater);
		auto* BrdfLut = bNeedsBrdf ? Resources.EnvironmentLighting.GetBrdfLut_RenderThread(Commands, Resources.RDGAllocator) : nullptr;
		if (bNeedsBrdf && !BrdfLut) return false;
		Shared.Environment = CreateDeferredEnvironmentParameters(Graph,
			ImportSceneEnvironment(Graph, Meshes.Environment.get(), Resources, BrdfLut));
		// Mesh and fullscreen shaders use different fallback samplers for the same shadow SRV.
		Shared.FallbackShadow = CreateDeferredShadowParameters(Graph, Shared.DefaultShadowDepth, nullptr);
		if (!Shared.Environment.EnvironmentSampler) return false;
		if (bMeshLighting)
			Shared.BasePassUniformBuffer = CreateBasePassUniformBuffer(Graph, View, Resources.SurfaceMaterials.GetFallbackSampler_RenderThread());
		if (bFullscreenLighting)
			Shared.FullscreenLighting = Commands.CreateUniformBufferRange(&Scene.Lighting, sizeof(Scene.Lighting));
		return true;
	}

	auto AddBaseScenePass(FRDGBuilder& Graph, const FBaseSceneFeatureInputs& Inputs) -> std::expected<FSceneColorGraphOutput, ERenderViewResult>
	{
		FBaseSceneRecorder Recorder{Inputs.StaticMeshes, Inputs.Resolved};
		auto RecordInputs = Inputs.Record;
		using P = RendererPrivate::EMeshPipelinePass;
		const auto SetGeometryParameters = [&](FBaseScenePassResources& Resources, bool bClear) {
			Resources.View = RecordInputs.View.GetShaderParameters();
			Resources.BasePass = RecordInputs.View.GraphResources.BasePassUniformBuffer;
			Resources.InstanceCulling.Scene = Inputs.Resolved.SceneUniformBuffer;
			Resources.RenderTargets[0] = {Inputs.SceneTextures.Color, {ERHITextureAspect::Color, 0, 1, 0, 1}, bClear ? ERHIRenderTargetLoadAction::Clear : ERHIRenderTargetLoadAction::Load};
			Resources.RenderTargets.DepthStencil = {Inputs.SceneTextures.Depth, {ERHITextureAspect::Depth, 0, 1, 0, 1}, bClear ? ERHIRenderTargetLoadAction::Clear : ERHIRenderTargetLoadAction::Load};
		};
		FRDGRasterPassOptions Raster;
		const auto& View = RecordInputs.View;
		Raster.ColorClearValues[0] = FClearValueBinding(View.ClearColor.r, View.ClearColor.g, View.ClearColor.b, View.ClearColor.a);
		Raster.DepthStencilClearValue = FClearValueBinding(SceneDepthFar, 0u);
		if (!Inputs.bDeferredSceneColor)
		{
			if (!Inputs.SceneTextures.Color || !View.ViewRect.Width || !View.ViewRect.Height)
				return std::unexpected(ERenderViewResult::InvalidOutput);
			auto& Receiver = Inputs.Resolved.Receiver;
			auto Parameters = Graph.AllocParameters<FBaseScenePassResources>();
			if (auto* Forward = Receiver.Find(P::Forward); Forward && !Forward->BuildRenderingCommands(Graph, Parameters->InstanceCulling))
				return std::unexpected(ERenderViewResult::RendererResourcesUnavailable);
			auto* SkyPass = Receiver.Find(P::Sky);
			const bool HasSky = SkyPass && SkyPass->GetMaxNumDraws() != 0;
			if (HasSky)
			{
				auto Sky = Graph.AllocParameters<FBaseScenePassResources>();
				SetGeometryParameters(*Sky, !Inputs.bLoadSceneTextures);
				if (!SkyPass->BuildRenderingCommands(Graph, Sky->InstanceCulling))
					return std::unexpected(ERenderViewResult::RendererResourcesUnavailable);
				(void)Graph.AddRasterPass(RDG_EVENT_NAME("Scene.Sky"), Sky, [Recorder, RecordInputs](
					FRHICommandListImmediate& Commands, const FBaseScenePassResources& Pass) mutable {
					const auto& View = RecordInputs.View;
					View.Observation.SceneColorTiming.BeginSceneColor(Commands);
					RendererPrivate::SetViewportAndScissor(Commands, View.ViewRect);
					Recorder.StaticMeshRenderer.ExecutePass_RenderThread(Commands, Recorder.ResolvedSceneResources.Receiver,
						P::Sky, EMeshBasePass::Opaque, View, &Pass.InstanceCulling);
				}, Raster);
			}
			SetGeometryParameters(*Parameters, !HasSky && !Inputs.bLoadSceneTextures);
			(void)Graph.AddRasterPass(RDG_EVENT_NAME(BaseScenePassName), Parameters, [Recorder, RecordInputs, HasSky](FRHICommandListImmediate& Commands,
				const FBaseScenePassResources& Pass) mutable {
				if (!HasSky) RecordInputs.View.Observation.SceneColorTiming.BeginSceneColor(Commands);
				auto Record = RecordInputs;
				Record.MeshPassParameters = &Pass.InstanceCulling;
				Recorder.RenderForwardScene_RenderThread(Commands, Record);
				RecordInputs.View.Observation.SceneColorTiming.Finish(Commands);
			}, Raster);
		}
		else
		{
			auto Bootstrap = Graph.AllocParameters<FBaseScenePassResources>();
			SetGeometryParameters(*Bootstrap, false);
			if (auto* Sky = Inputs.Resolved.Receiver.Find(P::HybridSky); Sky && !Sky->BuildRenderingCommands(Graph, Bootstrap->InstanceCulling))
				return std::unexpected(ERenderViewResult::RendererResourcesUnavailable);
			(void)Graph.AddRasterPass(RDG_EVENT_NAME(HybridBootstrapPassName), Bootstrap, [Recorder, RecordInputs](
				FRHICommandListImmediate& Cmd, const FBaseScenePassResources& P) mutable {
				RecordInputs.View.Observation.SceneColorTiming.BeginSceneColor(Cmd);
				auto Record = RecordInputs;
				Record.MeshPassParameters = &P.InstanceCulling;
				Recorder.RenderBootstrap(Cmd, Record);
			}, Raster);
		}
		const auto& Rect = Inputs.Record.View.ViewRect;
		return FSceneColorGraphOutput{.Color = {Inputs.SceneTextures.Color, {Rect.X, Rect.Y}, {Rect.Width, Rect.Height}}, .Depth = Inputs.SceneTextures.Depth};
	}

	void FBaseSceneRecorder::RenderBootstrap(FRHICommandListImmediate& CommandList, const FSceneGeometryRecordInputs& Inputs)
	{
		const auto& View = Inputs.View;
		check(CommandList.IsInsideRenderPass());
		RendererPrivate::SetViewportAndScissor(CommandList, View.ViewRect);
		StaticMeshRenderer.ExecutePass_RenderThread(CommandList, ResolvedSceneResources.Receiver,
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

		for (const EMeshBasePass Pass : {
				 EMeshBasePass::Opaque, EMeshBasePass::Masked
			 })
		{
			StaticMeshRenderer.ExecutePass_RenderThread(CommandList, ResolvedSceneResources.Receiver,
				RendererPrivate::EMeshPipelinePass::Forward, Pass, View, Inputs.MeshPassParameters);
		}
		StaticMeshRenderer.ExecutePass_RenderThread(CommandList, ResolvedSceneResources.Receiver,
			RendererPrivate::EMeshPipelinePass::Forward, EMeshBasePass::Translucent, View, Inputs.MeshPassParameters);
		StaticMeshRenderer.FinalizeExecution_RenderThread(
			ResolvedSceneResources.Receiver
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
			static constexpr EMeshPipelinePass PassType = Pass;
			auto GetPass() const -> EMeshPipelinePass override { return PassType; }
			static auto ShouldDraw(const FMaterialStaticProperties& Material) -> bool
			{
				constexpr bool Sky = Pass == EMeshPipelinePass::Sky || Pass == EMeshPipelinePass::HybridSky;
				if (Material.bIsSky != Sky) return false;
				const bool bTranslucent = Material.BlendMode == EMaterialBlendMode::Translucent;
				const bool bWater = Material.ShadingModel == EMaterialShadingModel::SingleLayerWater;
				if constexpr (Pass == EMeshPipelinePass::SortedTranslucency) return bTranslucent;
				if constexpr (Pass == EMeshPipelinePass::SingleLayerWater || Pass == EMeshPipelinePass::SingleLayerWaterDepth)
					return bWater && !bTranslucent;
				return true;
			}
			auto IsEnabled(const FSceneRenderPreparationConfig& Config) const -> bool override
			{ return (Pass == EMeshPipelinePass::Forward || Pass == EMeshPipelinePass::Sky) ? Config.Settings.bForward : Config.Settings.bHybrid; }
			static auto FragmentShader() -> const FMeshMaterialShaderType&
			{
				if constexpr (Pass == EMeshPipelinePass::SingleLayerWater) return FSingleLayerWaterFragmentShader::StaticType();
				else if constexpr (Pass == EMeshPipelinePass::SingleLayerWaterDepth) return FSingleLayerWaterDepthFragmentShader::StaticType();
				else return FSurfaceFragmentShader::StaticType();
			}
			auto TryAddMeshBatch(const FMeshBatch& Mesh, uint64 Mask, const FPrimitiveSceneInfo* StaticOwner,
				const FMaterialRenderProxy& Proxy, const FMaterial& Material) const -> bool override
			{
				const auto& Properties = Material.GetEffectiveProperties();
				if (!ShouldDraw(Properties)) return true;
				const auto State = GetRenderState(Properties, ComputeMeshOverrideSettings(Mesh, StaticOwner));
				return Process(Mesh, Mask, Proxy, Material, FragmentShader(), State);
			}
			auto CollectPSOInitializers(const FMaterialPSOPrecacheParams& Input, FPSOPrecacheDataArray& Out) -> void override
			{
				if (!Input.Material || !Input.PrecachePSOParams.Participation.bRenderInMainPass) return;
				const auto& Properties = Input.Material->GetEffectiveProperties();
				if (!ShouldDraw(Properties)) return;
				const auto State = GetRenderState(Properties, ComputeMeshOverrideSettings(Input.PrecachePSOParams));
				FMaterialShaders Shaders;
				if (!TryGetPrecacheShaders(Input, *Input.Material, FragmentShader(), Shaders)) return;
				AddGraphicsPipelineStateInitializer(Input, Shaders, State, GetPSOPrecacheRenderTargets(), Out);
			}
		private:
			static auto GetRenderState(const FMaterialStaticProperties& Material,
				const FMeshDrawingPolicyOverrideSettings& Raster) -> FMeshPassProcessorRenderState
			{
				const auto& Rasterizer = GetMeshRasterizerState(Material, Raster);
				if constexpr (Pass == EMeshPipelinePass::Sky || Pass == EMeshPipelinePass::HybridSky)
					return {Rasterizer, GetStaticDepthStencilState<Pass == EMeshPipelinePass::HybridSky, false, ERHIDepthCompareOp::Equal>()};
				if constexpr (Pass == EMeshPipelinePass::SingleLayerWater)
				{
					constexpr auto RGB = ERHIColorWriteMask::Red | ERHIColorWriteMask::Green | ERHIColorWriteMask::Blue;
					return {Rasterizer, GetStaticDepthStencilState<true, false, ERHIDepthCompareOp::Equal>(), GetStaticBlendState<RGB>()};
				}
				if constexpr (Pass == EMeshPipelinePass::SingleLayerWaterDepth)
					return {Rasterizer, GetStaticDepthStencilState<true, true, ERHIDepthCompareOp::DepthNear>()};

				const bool Translucent = Material.BlendMode == EMaterialBlendMode::Translucent;
				const bool Write = Material.DepthWritePolicy == EMaterialDepthWritePolicy::Enabled
					|| (Material.DepthWritePolicy == EMaterialDepthWritePolicy::Automatic && !Translucent);
				return {Rasterizer, Write ? GetStaticDepthStencilState<true, true, ERHIDepthCompareOp::DepthNearOrEqual>()
					: GetStaticDepthStencilState<true, false, ERHIDepthCompareOp::DepthNearOrEqual>(),
					Translucent ? GetStaticBlendState<ERHIColorWriteMask::All, true>() : GetStaticBlendState<>()};
			}
			static auto GetPSOPrecacheRenderTargets() -> FRHIRenderTargetLayout
			{
				if constexpr (Pass == EMeshPipelinePass::Sky || Pass == EMeshPipelinePass::Forward)
					return RenderTargetLayouts::MakeSceneTargets();
				if constexpr (Pass == EMeshPipelinePass::HybridSky) return RenderTargetLayouts::MakeGraphHybridSceneBootstrap();
				if constexpr (Pass == EMeshPipelinePass::SingleLayerWater) return RenderTargetLayouts::MakeGraphSingleLayerWater();
				if constexpr (Pass == EMeshPipelinePass::SingleLayerWaterDepth) return RenderTargetLayouts::MakeGraphSingleLayerWaterDepth();
				return RenderTargetLayouts::MakeGraphSceneColorDepthLoad();
			}
		};
		template<EMeshPipelinePass Pass>
		using TRegisterBasePass = TRegisterMeshPassProcessor<TBasePassMeshProcessor<Pass>>;

		const TRegisterBasePass<EMeshPipelinePass::Sky> RegisterSky;
		const TRegisterBasePass<EMeshPipelinePass::HybridSky> RegisterHybridSky;
		const TRegisterBasePass<EMeshPipelinePass::Forward> RegisterForward;
		const TRegisterBasePass<EMeshPipelinePass::SortedTranslucency> RegisterSortedTranslucency;
		const TRegisterBasePass<EMeshPipelinePass::SingleLayerWater> RegisterSingleLayerWater;
		const TRegisterBasePass<EMeshPipelinePass::SingleLayerWaterDepth> RegisterSingleLayerWaterDepth;
	}
}
