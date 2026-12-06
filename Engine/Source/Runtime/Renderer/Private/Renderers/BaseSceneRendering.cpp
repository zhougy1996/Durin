#include "Renderers/SceneViewPreparation.h"
#include "Renderers/BaseSceneRendering.h"
#include "Resources/RenderTargetLayouts.h"
#include "Renderers/MeshRendererShared.h"
#include "Renderers/MeshPassProcessor.h"
#include "RDG/RDG.h"
#include "Renderers/SceneTextureGroupParameters.h"
#include "Renderers/SceneRenderTelemetry.h"
#include "Renderers/DirectionalShadowRenderer.h"
#include "Renderers/SkydomeMeshPass.h"
#include "Renderers/StaticMeshRenderer.h"
#include "Resources/DefaultTextureResources.h"

#include "Renderers/SceneRendererProfiling.h"
#include "Profiling/Profiling.h"
#include "RHICommandList.h"
#include "RenderingThread.h"
#include "SceneView.h"

namespace Durin
{
	DEFINE_RDG_PARAMETERS(FBaseScenePassResources)
	DEFINE_RDG_PARAMETERS(FBaseScenePassParameters)
	DEFINE_RDG_PARAMETERS(FProductionDeferredPassParameters)

	namespace
	{
		struct FBaseSceneTiming final
		{
			FGPUTimingQueryRHIRef Query;
			FSceneColorTimingQuerySink Sink = GetSceneColorTimingQuerySink();
			auto Begin(FRHICommandListImmediate& Commands) -> void
			{
				if (!Sink || !ShouldSampleRHIGPUTiming()) return;
				Query = GDynamicRHI->RHICreateGPUTimingQuery();
				if (Query) Commands.BeginGPUTimingQuery(Query);
			}
			auto End(FRHICommandListImmediate& Commands) -> void
			{
				if (!Query) return;
				Commands.EndGPUTimingQuery(Query);
				Sink(Query);
				Query = nullptr;
			}
		};

		struct FBaseSceneRecorder final
		{
			FDeferredDirectionalLightingRenderer& DeferredDirectionalLightingRenderer;
			FStaticMeshRenderer& StaticMeshRenderer;
			FSkydomeMeshPass& SkydomeMeshPass;
			FSceneRenderTelemetry& Telemetry;
			FResolvedSceneResources& ResolvedSceneResources;
			auto RenderBootstrap(FRHICommandListImmediate&, const FSceneGeometryRecordInputs&) -> FSceneColorPassResult;
			auto RenderForwardScene_RenderThread(FRHICommandListImmediate&, const FSceneGeometryRecordInputs&, FRHITexture*) -> bool;
		};
	} // namespace

	auto GetMeshLocalLightsSRV(FRDGBuilder& Graph, const FResolvedSceneResources& Scene,
		std::initializer_list<RendererPrivate::EMeshPipelinePass> Passes) -> FRDGBufferSRVRef
	{
		const auto& Lighting = Scene.Lighting;
		if (!Lighting.LocalRead.Buffer) return nullptr;
		const auto ReadsLights = [&](const FRHIShaderParameterResource& Binding) {
			return Binding.Type == ERHIBindingType::StorageBuffer
				&& Binding.Resource == Lighting.LocalBuffer.GetReference();
		};
		// Preparation gives every permutation the same scene-local light range.
		// A permutation may omit it entirely. Use the accepted descriptor's bytes.
		for (const auto Pass : Passes)
		{
			for (const auto& Draw : Scene.Receiver.StaticMeshes.GetMeshDrawCommandPass({Pass}).GetMeshDrawCommands())
			{
				if (!Draw.Pass) continue;
				for (const auto* Stage : {&Draw.Pass->Vertex, &Draw.Pass->Fragment})
				{
					const auto It = std::ranges::find_if(Stage->Parameters, ReadsLights);
					if (It != Stage->Parameters.end())
						return Graph.CreateSRV(Lighting.LocalRead.Buffer, It->Offset, It->Size);
				}
			}
		}
		return nullptr;
	}

	auto AddBaseScenePasses(FRDGBuilder& Graph, const FBaseSceneFeatureInputs& Inputs) -> FSceneColorGraphOutput
	{
		FBaseSceneRecorder Recorder{Inputs.DeferredRenderer, Inputs.StaticMeshes, Inputs.SkyBox, Inputs.Telemetry, Inputs.Resolved};
		auto RecordInputs = Inputs.Record;
		RecordInputs.bRequireEnvironmentTexture = RecordInputs.Environment && RecordInputs.Environment->Texture;
		const bool bHybrid = Inputs.bDeferredSceneColor;
		const auto Failure = Inputs.Failure;
		const auto Completion = Graph.CreateValue<FSceneColorPassResult>("Scene.BaseValue", "scene-color-result");
		FRDGTextureRef Sky = nullptr;
		FRHITexture* SkyTexture = RecordInputs.Environment ? RecordInputs.Environment->Texture.GetReference() : nullptr;
		if (SkyTexture)
			Sky = Graph.RegisterExternalTexture(RecordInputs.Environment->Texture, "Scene.Environment.Sky", ERHIAccess::GraphicsShaderRead, ERHIAccess::GraphicsShaderRead);
		const auto MakeGeometryParameters = [&](TRDGValueHandle<FSceneColorPassResult> Result, bool bClear) {
			auto Parameters = Graph.AllocParameters<FBaseScenePassParameters>();
			Parameters->Completion = {.Value = Result};
			Parameters->Resources.InstanceCulling = Inputs.Resolved.Receiver.StaticMeshes.GetInstanceCullingDrawParams(Graph);
			Parameters->Resources.SceneColorOutput = {Inputs.SceneTextures.Color, {ERHITextureAspect::Color, 0, 1, 0, 1}, bClear ? ERHIRenderTargetLoadAction::Clear : ERHIRenderTargetLoadAction::Load};
			Parameters->Resources.SceneDepthOutput = {Inputs.SceneTextures.Depth, {ERHITextureAspect::Depth, 0, 1, 0, 1}, bClear ? ERHIRenderTargetLoadAction::Clear : ERHIRenderTargetLoadAction::Load};
			using RendererPrivate::EMeshPipelinePass;
			if (!bHybrid && RecordInputs.bRequireEnvironmentTexture)
				Parameters->Resources.LocalLights = GetMeshLocalLightsSRV(Graph, Inputs.Resolved, {EMeshPipelinePass::Forward});
			else if (!bHybrid)
				Parameters->Resources.LocalLights = GetMeshLocalLightsSRV(Graph, Inputs.Resolved,
					{EMeshPipelinePass::Forward, EMeshPipelinePass::Sky});
			else if (!RecordInputs.bRequireEnvironmentTexture)
				Parameters->Resources.LocalLights = GetMeshLocalLightsSRV(Graph, Inputs.Resolved, {EMeshPipelinePass::HybridSky});
			SceneTextureGroups::FPersistentTextureReads{Parameters->Resources}.AssignLighting(
				{Inputs.DirectionalShadow, Inputs.DirectionalShadowRenderer.GetTexture_RenderThread()},
				{Inputs.DefaultWhite, Inputs.DefaultTextures.Get_RenderThread(EDefaultTexture::White)},
				{Inputs.DefaultShadowArray, Inputs.DefaultTextures.GetArray_RenderThread()}, Inputs.Environment);
			return Parameters;
		};
		FRDGRasterPassOptions Raster;
		const auto& View = RecordInputs.View;
		Raster.ColorClearValues[0] = FClearValueBinding(View.ClearColor.r, View.ClearColor.g, View.ClearColor.b, View.ClearColor.a);
		Raster.DepthStencilClearValue = FClearValueBinding(View.DepthConvention == ESceneDepthConvention::ReversedZ ? 0.0f : 1.0f, 0u);
		if (!bHybrid)
		{
			auto Parameters = MakeGeometryParameters(Completion, !Inputs.bLoadSceneTextures);
			// Sky can alias a declared environment fallback; retain one range declaration.
			SceneTextureGroups::AssignSkyRead(Parameters->Resources, Sky, SkyTexture);
			(void)Graph.AddRasterPass(BaseScenePassName, Parameters, [Recorder, RecordInputs, Sky, Failure](FRHICommandListImmediate& Commands, const FBaseScenePassParameters& Pass, const FRDGParameterResolver& Resolver) mutable {
				TScopedRendererGPUTimingQuery Timing(Commands, GetSceneColorTimingQuerySink());
				auto Environment = SceneTextureGroups::ResolveSky(Resolver, Pass.Resources, Sky, RecordInputs.Environment);
				auto Record = RecordInputs;
				Record.MeshPassParameters = &Pass.Resources.InstanceCulling;
				Record.Environment = Environment ? &*Environment : nullptr;
				const bool bRendered = Failure != ESceneRasterFailure::Forward && Recorder.RenderForwardScene_RenderThread(Commands, Record, Resolver.GetColorAttachment(Pass.Resources.SceneColorOutput).Texture);
				Resolver.WriteValue(Pass.Completion) = {.Result = bRendered ? ERenderViewResult::Success : ERenderViewResult::RequiredEnvironmentUnavailable};
				Timing.Commit();
			}, Raster);
		}
		else
		{
			const auto Bootstrap = Graph.CreateValue<FSceneColorPassResult>("Scene.Base.BootstrapValue", "scene-color-result");
			auto Timing = std::make_shared<FBaseSceneTiming>();
			auto Parameters = MakeGeometryParameters(Bootstrap, false);
			SceneTextureGroups::AssignSkyRead(Parameters->Resources, Sky, SkyTexture);
			(void)Graph.AddRasterPass(HybridBootstrapPassName, Parameters, [Recorder, RecordInputs, Sky, Timing, Failure](FRHICommandListImmediate& Commands, const FBaseScenePassParameters& Pass, const FRDGParameterResolver& Resolver) mutable {
				Timing->Begin(Commands);
				auto Environment = SceneTextureGroups::ResolveSky(Resolver, Pass.Resources, Sky, RecordInputs.Environment);
				auto Record = RecordInputs;
				Record.MeshPassParameters = &Pass.Resources.InstanceCulling;
				Record.Environment = Environment ? &*Environment : nullptr;
				Resolver.WriteValue(Pass.Completion) = Failure == ESceneRasterFailure::HybridBootstrap
						? FSceneColorPassResult{.Result = ERenderViewResult::RequiredEnvironmentUnavailable}
						: Recorder.RenderBootstrap(Commands, Record);
			}, Raster);
			auto Lighting = Graph.AllocParameters<FProductionDeferredPassParameters>();
			Lighting->Inputs = Inputs.Deferred.Inputs;
			Lighting->Predecessor = {.Value = Bootstrap};
			Lighting->Completion = {.Value = Completion};
			Lighting->SceneColorOutput = {Inputs.SceneTextures.Color, {ERHITextureAspect::Color, 0, 1, 0, 1}};
			(void)Graph.AddPass(ProductionDeferredPassName, ERDGPassType::Graphics, Lighting, [Recorder, RecordInputs, Failure, Timing, Policy = Inputs.Deferred.Policy](FRHICommandListImmediate& Commands, const FProductionDeferredPassParameters& Pass, const FRDGParameterResolver& Resolver) mutable {
				auto& Result = Resolver.WriteValue(Pass.Completion);
				Result = Resolver.ReadValue(Pass.Predecessor);
				if (Result.IsSuccess())
				{
					const auto LightingParameters = SelectDeferredLightingResources(Pass.Inputs, Policy, RecordInputs.View, FSceneViewRenderOptions{}, Recorder.ResolvedSceneResources.Lighting.UniformBuffer);
					FRHIRenderPassInfo Native;
					const auto ColorBinding = MakeRDGNativeAttachmentBinding(Resolver.GetColorAttachment(Pass.SceneColorOutput));
					Native.RenderTargetLayout.NumColorRenderTargets = 1;
					Native.RenderTargetLayout.ColorAttachments[0].RenderTarget = ColorBinding.Layout;
					ColorBinding.BindColor(Native, 0);
					TScopedRendererGPUTimingQuery LightingTiming(Commands, GetDeferredDirectionalTimingQuerySink());
					const bool bRendered = Failure != ESceneRasterFailure::ProductionDeferred && LightingParameters && Recorder.DeferredDirectionalLightingRenderer.RenderProduction_RenderThread(Commands, Native, *LightingParameters);
					LightingTiming.Commit();
					if (!bRendered)
					{
						++Recorder.Telemetry.View.Deferred.HybridDeferredUnavailableViews;
						Result = {};
					}
				}
				Timing->End(Commands);
			});
		}
		const auto& Rect = Inputs.Record.View.ViewRect;
		return {.Completion = Completion, .Color = {Inputs.SceneTextures.Color, {Rect.X, Rect.Y}, {Rect.Width, Rect.Height}}, .Depth = Inputs.SceneTextures.Depth};
	}

	auto FBaseSceneRecorder::RenderBootstrap(FRHICommandListImmediate& CommandList, const FSceneGeometryRecordInputs& Inputs) -> FSceneColorPassResult
	{
		const auto& View = Inputs.View;
		check(CommandList.IsInsideRenderPass());
		RendererPrivate::SetViewportAndScissor(CommandList, View.ViewRect);
		bool bBootstrapRendered = true;
		if (Inputs.Environment)
		{
			const bool bSkyRendered = SkydomeMeshPass.Draw_RenderThread(CommandList, *Inputs.Environment);
			bBootstrapRendered = bSkyRendered || !Inputs.bRequireEnvironmentTexture;
		}
		if (!Inputs.bRequireEnvironmentTexture)
			StaticMeshRenderer.ExecutePass_RenderThread(CommandList, ResolvedSceneResources.Receiver.StaticMeshes,
				{RendererPrivate::EMeshPipelinePass::HybridSky}, EMeshBasePass::Opaque, View, Inputs.MeshPassParameters);
		if (!bBootstrapRendered)
		{
			return {
				.Result = ERenderViewResult::RequiredEnvironmentUnavailable
			};
		}

		return {.Result = ERenderViewResult::Success};
	}

	auto FBaseSceneRecorder::RenderForwardScene_RenderThread(
		FRHICommandListImmediate& CommandList,
		const FSceneGeometryRecordInputs& Inputs,
		FRHITexture* RenderTarget
	) -> bool
	{
		check(IsInRenderingThread());
		check(CommandList.IsInsideRenderPass());
		DURIN_PROFILE_CPU_ZONE_NAMED("Renderer.RenderScene");
		const FSceneView& View = Inputs.View;
		const uint32 Width = View.ViewRect.Width;
		const uint32 Height = View.ViewRect.Height;
		if (RenderTarget == nullptr || Width == 0 || Height == 0)
		{
			return false;
		}

		RendererPrivate::SetViewportAndScissor(CommandList, View.ViewRect);

		if (Inputs.Environment)
		{
			const bool bSkyRendered = SkydomeMeshPass.Draw_RenderThread(CommandList, *Inputs.Environment);
			if (!bSkyRendered && Inputs.bRequireEnvironmentTexture) return false;
		}

		if (!Inputs.bRequireEnvironmentTexture)
			StaticMeshRenderer.ExecutePass_RenderThread(CommandList, ResolvedSceneResources.Receiver.StaticMeshes,
				{RendererPrivate::EMeshPipelinePass::Sky}, EMeshBasePass::Opaque, View, Inputs.MeshPassParameters);
		for (const EMeshBasePass Pass : {
				 EMeshBasePass::Opaque, EMeshBasePass::Masked
			 })
		{
			StaticMeshRenderer.ExecutePass_RenderThread(CommandList, ResolvedSceneResources.Receiver.StaticMeshes,
				{RendererPrivate::EMeshPipelinePass::Forward}, Pass, View, Inputs.MeshPassParameters);
		}
		FMeshDrawCommandStateCache TranslucentBindings;
		for (const FPreparedStaticMeshDraw& Draw :
			 Inputs.Receiver.StaticMeshes.Translucent)
		{
			StaticMeshRenderer.ExecutePreparedDraw_RenderThread(CommandList, Draw,
				ResolvedSceneResources.Receiver.StaticMeshes, {RendererPrivate::EMeshPipelinePass::Forward}, &TranslucentBindings, Inputs.MeshPassParameters);
		}
		StaticMeshRenderer.FinalizeExecution_RenderThread(
			ResolvedSceneResources.Receiver.StaticMeshes
		);
		return true;
	}
} // namespace Durin

namespace Durin::RendererPrivate
{
	namespace
	{
		template<typename T> auto FragmentShader() -> FMeshPassFragmentShader
		{
			FMeshPassFragmentShader Result{&T::StaticType(), +[](const FMeshMaterialShaderMap& Map) { return TMaterialShaderRef<T>(Map).GetRHIShader(false); }};
			if constexpr (std::is_base_of_v<FCompiledSurfaceMaterialShader, T>)
				Result.ResolveLayout = +[](const FMeshMaterialShaderMap& Map) -> const FCompiledSurfaceBindingLayout* { return &TMaterialShaderRef<T>(Map).GetShader()->GetSurfaceLayout(); };
			return Result;
		}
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
				if constexpr (Pass == EMeshPipelinePass::SingleLayerWater) return FragmentShader<FSingleLayerWaterFragmentShader>();
				else if constexpr (Pass == EMeshPipelinePass::SingleLayerWaterDepth) return FragmentShader<FSingleLayerWaterDepthFragmentShader>();
				else return FragmentShader<FSurfaceFragmentShader>();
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
