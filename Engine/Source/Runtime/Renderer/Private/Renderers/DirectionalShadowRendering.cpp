#include "Renderers/DirectionalShadowRendering.h"
#include "Renderers/MeshRendererShared.h"
#include "Renderers/MeshPassProcessor.h"
#include "RDG/RDG.h"
#include "RDG/RDGParameterStruct.h"
#include "Renderers/SceneRenderTelemetry.h"
#include "Renderers/DirectionalShadowRenderer.h"

#include "DynamicRHI.h"
#include "RHICommandList.h"
#include "Renderers/StaticMeshRenderer.h"
#include "Resources/RenderTargetLayouts.h"
#include "SceneView.h"

namespace Durin
{
	namespace
	{
		BEGIN_RDG_PARAMETERS(FShadowTimestampParameters)
		END_RDG_PARAMETERS();
		DEFINE_RDG_PARAMETERS(FShadowTimestampParameters)

		BEGIN_RDG_PARAMETERS(FShadowObservationParameters)
			RDG_PARAMETER_FIELD(Shadow, (FRDGTextureParameter), MakeRDGTextureReadMetadata)
		END_RDG_PARAMETERS();
		DEFINE_RDG_PARAMETERS(FShadowObservationParameters)
	}

	DEFINE_RDG_PARAMETERS(FDirectionalShadowPassResources)

	auto AddDirectionalShadowPasses(FRDGBuilder& Graph, const FDirectionalShadowFeatureInputs& Inputs) -> FRDGTextureRef
	{
		const auto* Shadow = Inputs.ShadowRecord;
		auto* Resolved = Inputs.Resolved.DirectionalShadow ? &*Inputs.Resolved.DirectionalShadow : nullptr;
		if (!Shadow || !Shadow->View.bEnabled || !Resolved || !Resolved->bEnabled) return nullptr;
		const auto Count = Shadow->View.CascadeCount;
		if (!Count || Count > DirectionalShadowCascadeCount) return nullptr;

		auto* Target = Inputs.Renderer.GetTexture_RenderThread();
		if (!Target || Count > Target->GetArraySize() || Inputs.bFailLastCascade) return nullptr;
		const auto Array = Graph.RegisterExternalTexture(Target, DirectionalShadowPassName,
			ERHIAccess::GraphicsShaderRead, ERHIAccess::GraphicsShaderRead, Inputs.Renderer.GetViewCache_RenderThread());
		const FRHITextureSubresourceRange Layers{ERHITextureAspect::Depth, 0, 1, 0, Count};
		const char* Setting = std::getenv("DURIN_SHADOW_RECORDING");
		const std::string_view Policy = Setting ? Setting : "auto";
		const auto TimingSink = GetShadowDepthTimingQuerySink();
		const auto Query = TimingSink && ShouldSampleRHIGPUTiming() ? GDynamicRHI->RHICreateGPUTimingQuery() : FGPUTimingQueryRHIRef{};
		FRDGPassHandle BeginTiming;
		if (Query)
			BeginTiming = Graph.AddPass(RDG_EVENT_NAME("Scene.DirectionalShadow.BeginTiming"), ERDGPassType::Graphics,
				Graph.AllocParameters<FShadowTimestampParameters>(), [Query](FRHICommandListImmediate& Cmd) {
					Cmd.BeginGPUTimingQuery(Query);
				});

		auto Counts = std::make_shared<std::array<FStaticMeshRenderObservations, DirectionalShadowCascadeCount>>();
		FRDGPassHandle PreviousCascade;
		for (uint32 Cascade = 0; Cascade < Count; ++Cascade)
		{
			auto P = Graph.AllocParameters<FDirectionalShadowPassResources>();
			P->InstanceCulling = Resolved->StaticMeshes[Cascade].GetInstanceCullingDrawParams(
				Graph, Inputs.Resolved.SceneUniformBuffer);
			P->RenderTargets.DepthStencil = {Array, {ERHITextureAspect::Depth, 0, 1, Cascade, 1}, ERHIRenderTargetLoadAction::Clear};
			const auto Name = std::format("Scene.DirectionalShadow.Cascade{}", Cascade);
			auto Record = [Params = &P.Get(), Resolution = static_cast<float>(Target->GetSizeX()), Counts, Cascade,
				&Prepared = Shadow->StaticMeshes[Cascade], &Meshes = Resolved->StaticMeshes[Cascade]](FRHICommandList& Cmd) {
				Cmd.SetViewport(0.0f, 0.0f, 0.0f, Resolution, Resolution, 1.0f);
				Cmd.SetScissor(0.0f, 0.0f, Resolution, Resolution);
				(*Counts)[Cascade] = FStaticMeshRenderer::RecordShadow(Cmd, Prepared, Meshes, &Params->InstanceCulling);
			};
			const auto Pass = Policy == "immediate" || TimingSink
				? Graph.AddRasterPass(Name, P, [Record](FRHICommandListImmediate& Cmd) { Record(Cmd); })
				: Graph.AddRasterPass(Name, P, Record);
			if (BeginTiming.IsValid()) Graph.AddPassDependency(BeginTiming, Pass);
			if (Policy == "serial" && PreviousCascade.IsValid()) Graph.AddPassDependency(PreviousCascade, Pass);
			PreviousCascade = Pass;
		}
		auto Observation = Graph.AllocParameters<FShadowObservationParameters>();
		Observation->Shadow = {Array, Layers};
		const auto Pass = Graph.AddPass(RDG_EVENT_NAME("Scene.DirectionalShadow.Observations"), ERDGPassType::Graphics, Observation,
			[Counts, Count, Resolved, Query, TimingSink, &Telemetry = Inputs.Telemetry.View](FRHICommandListImmediate& Commands,
				const FShadowObservationParameters& P) {
				if (Query)
				{
					Commands.EndGPUTimingQuery(Query);
					TimingSink(Query);
				}
				FDirectionalShadowRenderer::Complete_RenderThread(Commands, P.Shadow.Texture->GetRHI(),
					std::span(*Counts).first(Count), *Resolved, Telemetry);
			});
		Graph.MarkPassRoot(Pass, "Directional shadow telemetry and capture");
		return Array;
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
		class FShadowDepthPassMeshProcessor final : public FMeshPassProcessor
		{
		public:
			using FMeshPassProcessor::FMeshPassProcessor;
			auto GetPass() const -> EMeshPipelinePass override { return EMeshPipelinePass::ShadowDepth; }
			auto AddMeshBatch(const FMeshBatch& MeshBatch, uint64 BatchElementMask,
				const FPrimitiveSceneProxy* PrimitiveSceneProxy, int32 StaticMeshId) -> void override
			{
				if (MeshBatch.CastShadow)
					ProcessStaticMeshBatch(MeshBatch, BatchElementMask, PrimitiveSceneProxy, StaticMeshId, EMeshCollectionPurpose::Shadow);
			}
			auto IsMaterialRelevant(const FMaterialPlanningPassIdentity& Material, bool bSupportsGBuffer) const -> bool override
			{
				return Material.ShaderMap.BlendMode != EMaterialBlendMode::Translucent;
			}
			auto IsEnabled(const FSceneRenderPreparationConfig&) const -> bool override { return true; }
			auto GetVertexFactoryPass() const -> uint32 override { return MaterialMeshPassShadow; }
			auto GetFragmentShader(FMaterialShaderBlendModeKey Blend) const -> FMeshPassFragmentShader override
			{
				if (Blend == EMaterialBlendMode::Masked) return FragmentShader<FSurfaceMaskedShadowFragmentShader>();
				auto Shader = FragmentShader<FSurfaceOpaqueShadowFragmentShader>();
				Shader.FixedModule = "SurfaceMaterial"; Shader.FixedRequest = "Surface.OpaqueShadow";
				return Shader;
			}
			auto GetPSOPrecacheVariants(const FSceneRenderPreparationConfig& Config, const FPSOPrecacheParams& Params) const -> std::vector<FMeshPSOPrecacheVariant> override
			{ return RasterVariants(Config, Params, 2, true); }
			auto DescribeMeshDraw(const FMeshPipelineState& State, FGraphicsPipelineStateInitializer::EPrimitiveTopology Topology,
				FMaterialShaderBlendModeKey, bool) const -> FMeshPipelineDescription override
			{
				const auto Shadow = MakeShadowMeshPipelineState(State);
				return {.RenderTargets = RenderTargetLayouts::MakeGraphDirectionalShadowDepth(), .Topology = Topology,
					.Rasterizer = Shadow.Rasterizer, .Depth = Shadow.Depth};
			}
		};
		auto CreateShadowMeshPassProcessor(int32 PSOCollectorIndex) -> std::unique_ptr<FMeshPassProcessor>
		{ return std::make_unique<FShadowDepthPassMeshProcessor>(PSOCollectorIndex); }
		auto CreateShadowDepthPSOCollector(ERHIFeatureLevel) -> std::unique_ptr<IPSOCollector>
		{ return CreateShadowMeshPassProcessor(FPSOCollectorCreateManager::GetIndex(EShadingPath::Deferred, "ShadowDepth")); }
		const FRegisterPSOCollectorCreateFunction RegisterShadowDepthPSO(&CreateShadowDepthPSOCollector, EShadingPath::Deferred, "ShadowDepth");
		const FRegisterPassProcessorCreateFunction RegisterShadowMeshPass(&CreateShadowMeshPassProcessor, EShadingPath::Deferred, EMeshPipelinePass::ShadowDepth, EMeshPassFlags::CachedMeshCommands, RegisterShadowDepthPSO.GetIndex());

	}
}
