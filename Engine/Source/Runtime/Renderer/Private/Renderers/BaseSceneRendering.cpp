#include "Shader/MaterialShader.h"
#include "Renderers/SceneViewPreparation.h"
#include "RHIStaticStates.h"
#include "Renderers/SceneRenderer.h"
#include "Renderers/ScreenPass.h"
#include "Renderers/BaseSceneRendering.h"
#include "Renderers/DeferredDirectionalLightingRendering.h"
#include "Resources/RenderTargetLayouts.h"
#include "Resources/RendererResources.h"
#include "Renderers/SceneEnvironment.h"
#include "Renderers/MeshRendererShared.h"
#include "Renderers/MeshPassProcessor.h"
#include "Renderers/MeshDrawCommandPassSet.h"
#include "Renderers/InstanceCullingContext.h"
#include "InstanceCullingCapture.h"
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
			FMeshDrawCommandPassSet& MeshPasses;
			const FSceneView& View;
			const FSceneColorTiming& Timing;
			void RenderBootstrap(FRHICommandListImmediate&, const FInstanceCullingDrawParams&);
			auto RenderForwardScene_RenderThread(FRHICommandListImmediate&, const FInstanceCullingDrawParams&) -> bool;
		};
	} // namespace

	auto FBasePassUniformParameters::GetRDGParametersMetadata() -> const FRDGParametersMetadata*
	{
		using P = FBasePassUniformParameters;
		constexpr auto Texture = [](const char* Name, uint32 Offset) {
			return MakeRDGTextureSRVMetadata<P, FRDGTextureSRVRef>(Name, Offset);
		};
		static const std::array Members{
			MakeRDGUniformConstantsMetadata<FViewLightingUniform>("Lighting", offsetof(P, Lighting)),
			MakeRDGBufferSRVMetadata<P, FRDGBufferSRVRef>("LocalLights", offsetof(P, LocalLights)),
			MakeRDGBufferSRVMetadata<P, FRDGBufferSRVRef>("SkyIrradianceSH", offsetof(P, SkyIrradianceSH)),
			Texture("EnvironmentPrefiltered", offsetof(P, EnvironmentPrefiltered)),
			Texture("EnvironmentBrdfLut", offsetof(P, EnvironmentBrdfLut)),
			MakeRDGSamplerMetadata("EnvironmentSampler", offsetof(P, EnvironmentSampler)),
			Texture("DirectionalShadowTexture", offsetof(P, DirectionalShadowTexture)),
			MakeRDGSamplerMetadata("DirectionalShadowSampler", offsetof(P, DirectionalShadowSampler))};
		static const FRDGUniformBufferLayout Layout(Members, ERHIUniformBufferStaticSlot::BasePass);
		static const auto Metadata = MakeInlineRDGParametersMetadata<P>("FBasePassUniformParameters", Members, &Layout);
		return &Metadata;
	}

	bool FSceneRenderer::SetupSharedBasePassParameters(FRDGBuilder& Graph, FRHICommandListImmediate& Commands,
		const FViewInfo& View, FDeferredDirectionalLightingPassResources& Lighting,
		TRDGUniformBufferRef<FBasePassUniformParameters>& BasePass)
	{
		using RendererPrivate::EMeshPipelinePass;
		const bool bDeferredSceneColor = FamilyPipelineState.UsesDeferredSceneColor();
		const auto& Meshes = View.MeshPasses;
		const auto HasDraws = [&](EMeshPipelinePass Pass) { return Meshes.Get(Pass).GetMaxNumDraws() != 0; };
		const bool bMeshLighting = HasDraws(EMeshPipelinePass::Forward) || HasDraws(EMeshPipelinePass::SortedTranslucency)
			|| HasDraws(EMeshPipelinePass::SingleLayerWater) || HasDraws(EMeshPipelinePass::Sky) || HasDraws(EMeshPipelinePass::HybridSky);
		if (!bMeshLighting && !bDeferredSceneColor) return true;

		const bool bNeedsBrdf = SkyLighting || Lighting.Reflections || HasDraws(EMeshPipelinePass::SingleLayerWater);
		auto* BrdfLut = bNeedsBrdf ? SharedResources.EnvironmentLighting.GetBrdfLut_RenderThread(Commands, SharedResources.RDGAllocator) : nullptr;
		if (bNeedsBrdf && !BrdfLut) return false;
		auto& Sky = Lighting.Composition.Environment;
		Sky = CreateDeferredEnvironmentParameters(Graph, ImportSceneEnvironment(Graph, SkyLighting.get(), SharedResources, BrdfLut));
		if (!Sky.EnvironmentSampler) return false;
		if (auto* Depth = SharedResources.DefaultTextures.GetShadowDepth_RenderThread())
		{
			const auto Texture = Graph.RegisterExternalTexture(FTextureRHIRef(Depth), "Scene.Default.ShadowDepth",
				ERHIAccess::GraphicsShaderRead, ERHIAccess::GraphicsShaderRead);
			Lighting.FallbackShadow = CreateDeferredShadowParameters(Graph, Texture, nullptr);
		}
		if (bDeferredSceneColor)
		{
			Lighting.Composition.LocalLighting.LocalLights = View.LocalLights;
			Lighting.Composition.Lighting = Commands.CreateUniformBufferRange(&View.Lighting, sizeof(View.Lighting));
		}
		if (!bMeshLighting) return true;
		const auto& Main = Lighting.GetDirectionalVisibility(View.GetMainDirectionalLight());
		const auto& Shadow = Main.HasShadow() ? Main.Shadow : Lighting.FallbackShadow;
		auto* FallbackSampler = SharedResources.SurfaceMaterials.GetFallbackSampler_RenderThread();
		BasePass = Graph.CreateUniformBuffer(FBasePassUniformParameters{
			.Lighting = View.Lighting,
			.LocalLights = View.LocalLights,
			.SkyIrradianceSH = Sky.SkyIrradianceSH,
			.EnvironmentPrefiltered = Sky.EnvironmentPrefiltered,
			.EnvironmentBrdfLut = Sky.EnvironmentBrdfLut,
			.EnvironmentSampler = Sky.EnvironmentSampler,
			.DirectionalShadowTexture = Shadow.DirectionalShadowTexture,
			.DirectionalShadowSampler = Shadow.DirectionalShadowSampler ? Shadow.DirectionalShadowSampler : FallbackSampler});
		return true;
	}

	auto AddBaseScenePass(FRDGBuilder& Graph, const FBaseSceneFeatureInputs& Inputs) -> std::expected<FSceneColorGraphOutput, ERenderViewResult>
	{
		FBaseSceneRecorder Recorder{Inputs.StaticMeshes, Inputs.MeshPasses, Inputs.View, Inputs.Timing};
		using P = RendererPrivate::EMeshPipelinePass;
		const auto SetGeometryParameters = [&](FBaseScenePassResources& Resources, bool bClear) {
			Resources.View = Inputs.ViewUniform;
			Resources.BasePass = Inputs.BasePass;
			Resources.InstanceCulling.Scene = Inputs.SceneUniform;
			Resources.RenderTargets[0] = {Inputs.SceneTextures.Color, {ERHITextureAspect::Color, 0, 1, 0, 1}, bClear ? ERHIRenderTargetLoadAction::Clear : ERHIRenderTargetLoadAction::Load};
			Resources.RenderTargets.DepthStencil = {Inputs.SceneTextures.Depth, {ERHITextureAspect::Depth, 0, 1, 0, 1}, bClear ? ERHIRenderTargetLoadAction::Clear : ERHIRenderTargetLoadAction::Load};
		};
		FRDGRasterPassOptions Raster;
		const auto& View = Inputs.View;
		Raster.ColorClearValues[0] = FClearValueBinding(View.ClearColor.r, View.ClearColor.g, View.ClearColor.b, View.ClearColor.a);
		Raster.DepthStencilClearValue = FClearValueBinding(SceneDepthFar, 0u);
		if (!Inputs.bDeferredSceneColor)
		{
			if (!Inputs.SceneTextures.Color || !View.ViewRect.Width || !View.ViewRect.Height)
				return std::unexpected(ERenderViewResult::InvalidOutput);
			auto& Receiver = Inputs.MeshPasses;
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
				(void)Graph.AddRasterPass(RDG_EVENT_NAME("Scene.Sky"), Sky, [Recorder](
					FRHICommandListImmediate& Commands, const FBaseScenePassResources& Pass) mutable {
					const auto& View = Recorder.View;
					Recorder.Timing.BeginSceneColor(Commands);
					RendererPrivate::SetViewportAndScissor(Commands, View.ViewRect);
					Recorder.StaticMeshRenderer.ExecutePass_RenderThread(Commands, Recorder.MeshPasses,
						P::Sky, EMeshBasePass::Opaque, View, &Pass.InstanceCulling);
				}, Raster);
			}
			SetGeometryParameters(*Parameters, !HasSky && !Inputs.bLoadSceneTextures);
			(void)Graph.AddRasterPass(RDG_EVENT_NAME(BaseScenePassName), Parameters,
				[Recorder, HasSky, Capture = Inputs.Capture](FRHICommandListImmediate& Commands,
					const FBaseScenePassResources& Pass) mutable {
					if (!HasSky) Recorder.Timing.BeginSceneColor(Commands);
					const bool bComplete = Recorder.RenderForwardScene_RenderThread(Commands, Pass.InstanceCulling);
					Recorder.Timing.Finish(Commands);
					if (Capture && bComplete)
					{
						const auto& Forward = std::as_const(Recorder.MeshPasses).Get(P::Forward);
						Capture->IndirectDraws = Forward.GetInstanceCullingContext().GetIndirectArgs().size();
					}
				}, Raster);
		}
		else
		{
			auto Bootstrap = Graph.AllocParameters<FBaseScenePassResources>();
			SetGeometryParameters(*Bootstrap, false);
			if (auto* Sky = Inputs.MeshPasses.Find(P::HybridSky); Sky && !Sky->BuildRenderingCommands(Graph, Bootstrap->InstanceCulling))
				return std::unexpected(ERenderViewResult::RendererResourcesUnavailable);
			(void)Graph.AddRasterPass(RDG_EVENT_NAME(HybridBootstrapPassName), Bootstrap, [Recorder](
				FRHICommandListImmediate& Cmd, const FBaseScenePassResources& P) mutable {
				Recorder.Timing.BeginSceneColor(Cmd);
				Recorder.RenderBootstrap(Cmd, P.InstanceCulling);
			}, Raster);
		}
		const auto& Rect = Inputs.View.ViewRect;
		return FSceneColorGraphOutput{.Color = {Inputs.SceneTextures.Color, {Rect.X, Rect.Y}, {Rect.Width, Rect.Height}}, .Depth = Inputs.SceneTextures.Depth};
	}

	void FBaseSceneRecorder::RenderBootstrap(FRHICommandListImmediate& CommandList, const FInstanceCullingDrawParams& DrawParams)
	{
		check(CommandList.IsInsideRenderPass());
		RendererPrivate::SetViewportAndScissor(CommandList, View.ViewRect);
		StaticMeshRenderer.ExecutePass_RenderThread(CommandList, MeshPasses,
			RendererPrivate::EMeshPipelinePass::HybridSky, EMeshBasePass::Opaque, View, &DrawParams);
	}

	auto FBaseSceneRecorder::RenderForwardScene_RenderThread(
		FRHICommandListImmediate& CommandList,
		const FInstanceCullingDrawParams& DrawParams
	) -> bool
	{
		check(IsInRenderingThread());
		check(CommandList.IsInsideRenderPass());
		DURIN_PROFILE_CPU_ZONE_NAMED("Renderer.RenderScene");
		RendererPrivate::SetViewportAndScissor(CommandList, View.ViewRect);

		bool bComplete = true;
		for (const auto Bucket : {EMeshBasePass::Opaque, EMeshBasePass::Masked, EMeshBasePass::Translucent})
		{
			bComplete &= StaticMeshRenderer.ExecutePass_RenderThread(CommandList, MeshPasses,
				RendererPrivate::EMeshPipelinePass::Forward, Bucket, View, &DrawParams);
		}
		return bComplete;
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
