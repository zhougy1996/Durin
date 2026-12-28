#include "Shader/MaterialShader.h"
#include "Renderers/DirectionalShadowRendering.h"
#include "RHIStaticStates.h"
#include "Materials/MaterialInterface.h"
#include "Materials/Material.h"
#include "Materials/MaterialShaderMap.h"
#include "Renderers/MeshRendererShared.h"
#include "Renderers/MeshPassProcessor.h"
#include "RDG/RDG.h"
#include "RDG/RDGParameterStruct.h"
#include "Renderers/SceneRenderPlan.h"
#include "Renderers/DirectionalShadowResources.h"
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
		std::array<FDirectionalShadowPassResources*, MaxDirectionalShadowCascades> Parameters{};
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
			auto Record = [Rect = Layout.Regions[Cascade],
				&Meshes = Resolved.Cascades[Cascade].Passes](FRHICommandList& Cmd, const FDirectionalShadowPassResources& Params) {
				RendererPrivate::SetViewportAndScissor(Cmd, Rect);
				FStaticMeshRenderer::RecordShadow(Cmd, Meshes, Params.InstanceCulling);
			};
			LastCascade = Policy == "immediate" || Query
				? Graph.AddRasterPass(Name, P, [Record](FRHICommandListImmediate& Cmd, const auto& Params) { Record(Cmd, Params); })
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
			static constexpr EMeshPipelinePass PassType = EMeshPipelinePass::ShadowDepth;
			auto GetPass() const -> EMeshPipelinePass override { return PassType; }
			auto IsEnabled(const FSceneRenderPreparationConfig&) const -> bool override { return true; }
			static auto ShouldDraw(const FMaterialStaticProperties& Properties) -> bool
			{
				return !Properties.bIsSky && Properties.BlendMode != EMaterialBlendMode::Translucent;
			}
			static auto UseDefaultMaterial(const FMaterial& Material) -> bool
			{
				const auto& Properties = Material.GetEffectiveProperties();
				const auto* Map = Material.GetShaderMapToUse();
				return Properties.BlendMode == EMaterialBlendMode::Opaque
					&& Properties.ShadingModel != EMaterialShadingModel::SingleLayerWater
					&& Map && !Map->MaterialModifiesMeshPosition();
			}
			static auto FragmentShader(EMaterialBlendMode Blend) -> const FMeshMaterialShaderType&
			{
				if (Blend == EMaterialBlendMode::Masked) return FSurfaceMaskedShadowFragmentShader::StaticType();
				return FSurfaceOpaqueShadowFragmentShader::StaticType();
			}
			auto TryAddMeshBatch(const FMeshBatch& Mesh, uint64 Mask, const FPrimitiveSceneInfo* StaticOwner,
				const FMaterialRenderProxy& Proxy, const FMaterial& Material) const -> bool override
			{
				const auto& Properties = Material.GetEffectiveProperties();
				if (!ShouldDraw(Properties)) return true;
				const auto& Fragment = FragmentShader(Properties.BlendMode);
				const auto State = GetRenderState(Properties, ComputeMeshOverrideSettings(Mesh, StaticOwner));
				if (UseDefaultMaterial(Material))
				{
					const auto Level = GetFeatureLevel();
					const auto* Default = FMaterialRenderProxy::GetDefaultMaterial_RenderThread(Level);
					if (Default && Default != &Proxy)
					{
						const auto* Replacement = Default->GetMaterialNoFallback(Level);
						if (Replacement && Replacement != &Material && Replacement->IsRenderingThreadShaderMapComplete()
							&& Process(Mesh, Mask, *Default, *Replacement, Fragment, State)) return true;
					}
				}
				// Never retry a masked or displaced caster as a solid silhouette.
				Process(Mesh, Mask, Proxy, Material, Fragment, State);
				return true;
			}
			auto CollectPSOInitializers(const FMaterialPSOPrecacheParams& Input, FPSOPrecacheDataArray& Out) -> void override
			{
				const auto* Material = Input.Material.get();
				if (!Material || !Input.PrecachePSOParams.Participation.bCastShadow) return;
				const auto& Properties = Material->GetEffectiveProperties();
				if (!ShouldDraw(Properties)) return;
				const auto State = GetRenderState(Properties, ComputeMeshOverrideSettings(Input.PrecachePSOParams));
				if (UseDefaultMaterial(*Material))
				{
					const auto* Asset = DMaterial::GetDefaultMaterial();
					const auto* Default = Asset ? Asset->GetMaterialResource(Input.FeatureLevel, Material->Configuration.Quality) : nullptr;
					if (Default && Default->Configuration == Material->Configuration) Material = Default;
				}
				FMaterialShaders Shaders;
				if (!TryGetPrecacheShaders(Input, *Material, FragmentShader(Properties.BlendMode), Shaders)) return;
				AddGraphicsPipelineStateInitializer(Input, Shaders, State, RenderTargetLayouts::MakeDirectionalShadowDepth(), Out);
			}
		private:
			static auto GetRenderState(const FMaterialStaticProperties& Material,
				const FMeshDrawingPolicyOverrideSettings& Raster) -> FMeshPassProcessorRenderState
			{
				return {GetMeshRasterizerState(Material, Raster, true),
					GetStaticDepthStencilState<true, true, ERHIDepthCompareOp::Less>()};
			}
		};
		const TRegisterMeshPassProcessor<FShadowDepthPassMeshProcessor> RegisterShadowDepth;

	}
}
