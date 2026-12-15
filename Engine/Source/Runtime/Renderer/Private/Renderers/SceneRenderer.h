#pragma once

#include "CoreMinimal.h"
#include "Renderers/ForwardLighting.h"
#include "Renderers/GBufferRendering.h"
#include "Renderers/GPUSceneRendering.h"
#include "Renderers/InstanceCulling.h"
#include "Renderers/SceneTextures.h"
#include "Renderers/SceneRenderGraphTypes.h"

#include "Renderers/ViewInfo.h"
#include "Renderers/SceneVisibility.h"
#include "IRendererModule.h"
#include "RDG/RDGDefinitions.h"
#include "GPUScene.h"

namespace Durin
{
	class FScene;
	struct FRendererResources;

	// One submission owns all prepared views and their shared graph textures.
	class FSceneRenderer final
	{
	public:
		RENDERER_API FSceneRenderer(FRendererResources& SharedResources, const FSceneViewFamily& Family, FRHITexture& Output);
		FSceneRenderer(const FSceneRenderer&) = delete;
		auto operator=(const FSceneRenderer&) -> FSceneRenderer& = delete;
		FSceneRenderer(FSceneRenderer&&) = delete;
		auto operator=(FSceneRenderer&&) -> FSceneRenderer& = delete;
		auto ExecuteFamily(FRHICommandListImmediate& Commands) -> FSceneViewFamilyResult;
		// Authors the staged graph for the prepared views.
		RENDERER_API auto Render(FRDGBuilder& Graph, FRHICommandListImmediate& Commands, FInstanceCullingManager& InstanceCullingManager) -> bool;
		auto GetSceneUniforms() -> FSceneUniformBuffer& { return SceneUniforms; }

		// Same-builder handle for appended consumers; honor the imported final access.
		auto GetOutputTexture() const -> FRDGTextureRef
		{
			check(OutputTexture);
			return OutputTexture;
		}

	private:
		friend struct FSceneRendererTestAccess;
		static auto CreateSceneTextures(FRDGBuilder& Graph, FSceneTextureExtent Extent) -> FSceneTextures;
		auto ConfigureGraph(FRDGBuilder& Graph) const -> void;
		auto AddBasePasses(FRDGBuilder& Graph, FRHICommandListImmediate& Commands, FViewInfo& View,
			const std::optional<FGBufferViewBindings>& Bindings) -> void;
		auto AddLightingPasses(FRDGBuilder& Graph, FRHICommandListImmediate& Commands, FViewInfo& View,
			const FSortedLightSetSceneInfo& SortedLightSet) -> void;
		auto AddOutputPasses(FRDGBuilder& Graph, FRHICommandListImmediate& Commands, FViewInfo& View) -> void;
		auto PrepareGraphResources(FRDGBuilder& Graph, FViewInfo& View) -> void;

		RENDERER_API void PrepareFamilyLights();
		void ComputeLightVisibility();
		void GatherAndSortLights(FSortedLightSetSceneInfo& OutSortedLights) const;
		auto AddLightGridPass(FRDGBuilder& Graph, FViewInfo& View, const FSortedLightSetSceneInfo& SortedLightSet) -> bool;
		auto InitFamilyLayout() -> ERenderViewResult;
		auto BeginInitViews(FRDGBuilder& Graph, FRHICommandListImmediate& Commands, FSceneViewFamilyResult& Result) -> ERenderViewResult;
		auto EndInitViews(FRDGBuilder& Graph, FRHICommandListImmediate& Commands, FSceneViewFamilyResult& Result,
			FInstanceCullingResources& CullingResources, FInstanceCullingManager& InstanceCullingManager) -> ERenderViewResult;
		auto CollectViewForSubmission(FRHICommandListImmediate& Commands, FViewInfo& ViewInfo,
			FSceneViewStatistics* Statistics) -> ERenderViewResult;
		static auto FinishShadowCascade(FViewInfo& View, FPreparedDirectionalShadow& Shadow, uint32 Index, size_t WorkIndex) -> void;
		auto FinishViewCollection(FViewInfo& View) -> ERenderViewResult;
		auto ResolveViewForSubmission(FRHICommandListImmediate& Commands, FViewInfo& View) -> ERenderViewResult;
		auto SetupMeshDrawCommands(FRDGBuilder& Graph, FViewInfo& ViewInfo,
			FInstanceCullingResources& CullingResources, FInstanceCullingManager& Manager) -> ERenderViewResult;
		auto FinishViews(FSceneViewFamilyResult& Result) -> void;
		auto BeginViewSubmission_RenderThread(FViewInfo& ViewInfo) -> void;
		auto BeginTemporalState_RenderThread(FViewInfo& ViewInfo) -> void;
		auto PrepareFeatureResources_RenderThread(FRHICommandListImmediate& CommandList, FViewInfo& ViewInfo) -> ERenderViewResult;
		auto PrepareView_RenderThread(
			FRHICommandListImmediate& CommandList,
			FViewInfo& ViewInfo
		) -> std::expected<FSceneRenderPlan, ERenderViewResult>;
		auto ResolveSceneRenderResources_RenderThread(
			FRHICommandListImmediate& CommandList,
			FViewInfo& ViewInfo
		) -> ERenderViewResult;
		auto BuildPerViewPipelineState(const FViewInfo& View) const -> FPerViewPipelineState;
		auto ExecuteGraph_RenderThread(
			FRDGBuilder& Graph,
			FRHICommandListImmediate& CommandList,
			FRDGCapture* OutRenderGraphCapture
		) -> void;

		FRendererResources& SharedResources;
		FSceneVisibilityResult VisibilityScratch;
		const FSceneViewFamily& Family;
		FRHITexture& Output;
		FScene* const Scene;
		const FFamilyPipelineState FamilyPipelineState;
		FGPUSceneDynamicContext GPUSceneDynamicContext;
		FSceneUniformBuffer SceneUniforms;
		// Sized before preparation. Pass callbacks retain references to these records.
		std::vector<FViewInfo> Views;
		FSortedLightSetSceneInfo SortedLights;
		FSceneTextures SceneTextures;
		FRDGTextureRef OutputTexture = nullptr;
	};
} // namespace Durin
