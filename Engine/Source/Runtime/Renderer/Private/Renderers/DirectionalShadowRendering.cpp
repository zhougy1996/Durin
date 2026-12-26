#include "Renderers/DirectionalShadowRendering.h"
#include "Renderers/MeshRendererShared.h"
#include "Renderers/MeshPassProcessor.h"
#include "RDG/RDG.h"
#include "RDG/RDGParameterStruct.h"
#include "Renderers/SceneRenderPlan.h"
#include "Renderers/SceneViewPreparation.h"
#include "Renderers/RendererProfilingSamples.h"

#include "DynamicRHI.h"
#include "RHICommandList.h"
#include "Renderers/StaticMeshRenderer.h"
#include "Resources/RenderTargetLayouts.h"

namespace Durin
{
	namespace
	{
		BEGIN_RDG_PARAMETERS(FShadowControlParameters)
		END_RDG_PARAMETERS();
		DEFINE_RDG_PARAMETERS(FShadowControlParameters)
	}

	DEFINE_RDG_PARAMETERS(FDirectionalShadowPassResources)

	auto AddDirectionalShadowPasses(FRDGBuilder& Graph, const FDirectionalShadowFeatureInputs& Inputs) -> FRDGTextureRef
	{
		const auto& Shadow = Inputs.ShadowRecord.View;
		auto& Resolved = Inputs.Shadow;
		if (!Resolved.IsEnabled()) return nullptr;
		const auto Count = Shadow.CascadeCount;
		const auto& Layout = Resolved.Target.Layout;

		auto* Target = Resolved.Target.Depth.GetReference();
		check(Target->GetDimension() == ETextureDimension::Texture2D && Layout.Width == Target->GetSizeX()
			&& Layout.Height == Target->GetSizeY());
		const auto Atlas = Graph.RegisterExternalTexture(Target, DirectionalShadowPassName,
			ERHIAccess::GraphicsShaderRead, ERHIAccess::GraphicsShaderRead, Resolved.Target.Views);
		const char* Setting = std::getenv("DURIN_SHADOW_RECORDING");
		const std::string_view Policy = Setting ? Setting : "auto";
		std::array<TRDGParametersRef<FDirectionalShadowPassResources>, MaxDirectionalShadowCascades> Parameters;
		for (uint32 Cascade = 0; Cascade < Count; ++Cascade)
		{
			auto& P = Parameters[Cascade];
			P = Graph.AllocParameters<FDirectionalShadowPassResources>();
			P->View = CreateViewUniformBuffer(Graph, Shadow.Cascades[Cascade].CasterView, EMaterialViewMode::ShadowDepth, Inputs.View->WaterData);
			if (!P->View.operator->()) return nullptr;
			P->InstanceCulling.Scene = Inputs.SceneUniformBuffer;
			P->RenderTargets.DepthStencil = {Atlas, {ERHITextureAspect::Depth, 0, 1, 0, 1},
				Cascade == 0 ? ERHIRenderTargetLoadAction::Clear : ERHIRenderTargetLoadAction::Load};
		}
		// Prepare every view while the cascades are still sorting and grouping draws.
		// Resolve exact ID streams before the first raster declaration and timing marker.
		for (uint32 Cascade = 0; Cascade < Count; ++Cascade)
		{
			auto& P = Parameters[Cascade];
			if (auto* Depth = Resolved.Cascades[Cascade].Passes.Find(RendererPrivate::EMeshPipelinePass::ShadowDepth);
				Depth && !Depth->BuildRenderingCommands(Graph, P->InstanceCulling)) return nullptr;
		}
		const auto TimingSink = RendererSamples::ShadowDepth.Get();
		const auto Query = TimingSink && ShouldSampleRHIGPUTiming() ? GDynamicRHI->RHICreateGPUTimingQuery() : FGPUTimingQueryRHIRef{};
		FRDGPassHandle BeginTiming;
		if (Query)
			BeginTiming = Graph.AddPass(RDG_EVENT_NAME("Scene.DirectionalShadow.BeginTiming"), ERDGPassType::Graphics,
				Graph.AllocParameters<FShadowControlParameters>(), [Query](FRHICommandListImmediate& Cmd) {
					Cmd.BeginGPUTimingQuery(Query);
				});

		FRDGPassHandle LastCascade;
		for (uint32 Cascade = 0; Cascade < Count; ++Cascade)
		{
			auto& P = Parameters[Cascade];
			const auto Name = std::format("Scene.DirectionalShadow.Cascade{}", Cascade);
			auto Record = [Params = &P.Get(), Rect = Layout.Regions[Cascade],
				&Meshes = Resolved.Cascades[Cascade].Passes](FRHICommandList& Cmd) {
				RendererPrivate::SetViewportAndScissor(Cmd, Rect);
				FStaticMeshRenderer::RecordShadow(Cmd, Meshes, Params->InstanceCulling);
			};
			LastCascade = Policy == "immediate" || Query
				? Graph.AddRasterPass(Name, P, [Record](FRHICommandListImmediate& Cmd) { Record(Cmd); })
				: Graph.AddRasterPass(Name, P, Record, {.bAllowParallelRecording = Policy != "serial", .bAsyncRecording = Policy != "serial"});
			Resolved.Cascades[Cascade].DepthPass = LastCascade;
			if (BeginTiming.IsValid()) Graph.AddPassDependency(BeginTiming, LastCascade);
		}
		if (Query)
		{
			const auto EndTiming = Graph.AddPass(RDG_EVENT_NAME("Scene.DirectionalShadow.EndTiming"), ERDGPassType::Graphics,
				Graph.AllocParameters<FShadowControlParameters>(), [Query, TimingSink](FRHICommandListImmediate& Cmd) {
					Cmd.EndGPUTimingQuery(Query);
					TimingSink(Query);
				});
			Graph.AddPassDependency(LastCascade, EndTiming);
			Graph.MarkPassRoot(EndTiming, "Directional shadow GPU timing");
		}
		return Atlas;
	}
} // namespace Durin

namespace Durin::RendererPrivate
{
	namespace
	{
		class FShadowDepthPassMeshProcessor final : public FMeshPassProcessor
		{
		public:
			using FMeshPassProcessor::FMeshPassProcessor;
			auto GetPass() const -> EMeshPipelinePass override { return EMeshPipelinePass::ShadowDepth; }
			auto AddMeshBatch(FStaticMeshCommandBuildContext& Context, const FMeshBatch& MeshBatch,
				uint64 BatchElementMask, int32 StaticMeshId) -> void override
			{
				if (MeshBatch.CastShadow)
					ProcessStaticMeshBatch(Context, MeshBatch, BatchElementMask, StaticMeshId, EMeshCollectionPurpose::Shadow);
			}
			auto IsMaterialRelevant(const FMaterialStaticProperties& Material, bool bSupportsGBuffer) const -> bool override
			{
				return Material.BlendMode != EMaterialBlendMode::Translucent;
			}
			auto IsEnabled(const FSceneRenderPreparationConfig&) const -> bool override { return true; }
			auto GetVertexFactoryPass() const -> uint32 override { return MaterialMeshPassShadow; }
			auto GetFragmentShader(EMaterialBlendMode Blend) const -> FMeshPassFragmentShader override
			{
				if (Blend == EMaterialBlendMode::Masked) return {&FSurfaceMaskedShadowFragmentShader::StaticType()};
				return {&FSurfaceOpaqueShadowFragmentShader::StaticType()};
			}
			auto GetPSOPrecacheVariants(const FSceneRenderPreparationConfig& Config, const FPSOPrecacheParams& Params) const -> std::vector<FMeshPSOPrecacheVariant> override
			{ return RasterVariants(Config, Params, 2, true); }
			auto DescribeMeshDraw(const FMeshPipelineState& State, FGraphicsPipelineStateInitializer::EPrimitiveTopology Topology,
				EMaterialBlendMode) const -> FMeshPipelineDescription override
			{
				const auto Shadow = MakeShadowMeshPipelineState(State);
				return {.RenderTargets = RenderTargetLayouts::MakeDirectionalShadowDepth(), .Topology = Topology,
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
