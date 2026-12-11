#pragma once

#include "CoreMinimal.h"
#include "Renderers/GBufferRendering.h"
#include "Renderers/GPUSceneRendering.h"
#include "Renderers/InstanceCulling.h"
#include "Renderers/SceneTextures.h"
#include "Renderers/SceneRenderGraphTypes.h"

#include "Renderers/ViewInfo.h"
#include "IRendererModule.h"
#include "RDG/RDGDefinitions.h"
#include "GPUScene.h"

namespace Durin
{
	class FScene;
	class FSceneRenderingService;
	class FSceneViewState;
	struct FViewResourcePreparation;

	// One submission owns all prepared views and their shared graph textures.
	class FSceneRenderer final
	{
	public:
		RENDERER_API FSceneRenderer(FSceneRenderingService& Service, const FSceneViewFamily& Family, FRHITexture& Output);
		FSceneRenderer(const FSceneRenderer&) = delete;
		auto operator=(const FSceneRenderer&) -> FSceneRenderer& = delete;
		FSceneRenderer(FSceneRenderer&&) = delete;
		auto operator=(FSceneRenderer&&) -> FSceneRenderer& = delete;
		auto PrepareFamilyResources(FRHICommandListImmediate& Commands, FViewResourcePreparation& Demand) -> ERenderViewResult;
		auto ExecuteFamily(FRHICommandListImmediate& Commands) -> FSceneViewFamilyResult;
		// Authors the staged graph for the prepared views.
		RENDERER_API auto Render(FRDGBuilder& Graph, FRHICommandListImmediate& Commands, FInstanceCullingManager& InstanceCullingManager) -> bool;
		RENDERER_API static auto GetSceneRenderer(const FRDGBuilder& GraphBuilder) -> FSceneRenderer*;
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
		auto AddLightingPasses(FRDGBuilder& Graph, FRHICommandListImmediate& Commands, FViewInfo& View) -> void;
		auto AddOutputPasses(FRDGBuilder& Graph, FRHICommandListImmediate& Commands, FViewInfo& View) -> void;
		auto PrepareGraphResources(FRDGBuilder& Graph, FViewInfo& View) -> void;

		struct FHistoryCandidates;
		RENDERER_API void PrepareFamilyLights();
		void GatherAndSortLights(FSortedLightSetSceneInfo& OutSortedLights) const;
		auto InitFamilyLayout() -> ERenderViewResult;
		auto InitViews(FRDGBuilder& Graph, FRHICommandListImmediate& Commands, FSceneViewFamilyResult& Result,
			FHistoryCandidates& Histories, FInstanceCullingResources& CullingResources, FInstanceCullingManager& InstanceCullingManager) -> ERenderViewResult;
		auto CollectViewForSubmission(FRHICommandListImmediate& Commands, FViewInfo& ViewInfo,
			FSceneViewStatistics* Statistics, FViewResourcePreparation& Preparation, bool bPrepareOnly) -> ERenderViewResult;
		static auto FinishShadowCascade(FViewInfo& View, uint32 Index) -> void;
		auto CollectViewGPUScene(FViewInfo& View) -> ERenderViewResult;
		auto ResolveViewForSubmission(FRHICommandListImmediate& Commands, FViewInfo& View,
			FViewResourcePreparation& Preparation, FInstanceCullingResources& CullingResources, bool bPrepareOnly) -> ERenderViewResult;
		auto SetupMeshDrawCommands(FRDGBuilder& Graph, FRHICommandListImmediate& Commands, FViewInfo& ViewInfo) -> ERenderViewResult;
		auto FinishViews(FRDGBuilder& Graph, FSceneViewFamilyResult& Result, uint64 RecordedDraws) -> void;
		auto FinishSubmission(FViewInfo&, FRDGBuilder&, FSceneViewStatistics*, std::string_view Scope = {}) -> void;
		auto SelectViewState_RenderThread(FViewInfo& ViewInfo) -> void;
		auto BeginTemporalState_RenderThread(FViewInfo& ViewInfo) -> void;
		auto PrepareFeatureResources_RenderThread(FRHICommandListImmediate& CommandList, FViewInfo& ViewInfo,
			FViewResourcePreparation& Preparation, FInstanceCullingResources& CullingResources, bool bPrepareOnly) -> ERenderViewResult;
		auto PrepareView_RenderThread(
			FRHICommandListImmediate& CommandList,
			FViewInfo& ViewInfo, FSceneViewState* DrawViewState
		) -> std::expected<FSceneRenderPlan, ERenderViewResult>;
		auto ResolveSceneRenderResources_RenderThread(
			FRHICommandListImmediate& CommandList,
			FViewInfo& ViewInfo, FViewResourcePreparation& Preparation, bool bPrepareOnly
		) -> ERenderViewResult;
		auto BuildPerViewPipelineState(const FViewInfo& View) const -> FPerViewPipelineState;
		auto ExecuteGraph_RenderThread(
			FRDGBuilder& Graph,
			FRHICommandListImmediate& CommandList,
			FRDGCapture* OutRenderGraphCapture
		) -> void;

		FSceneRenderingService& Service;
		const FSceneViewFamily& Family;
		FRHITexture& Output;
		FScene* const Scene;
		const FFamilyPipelineState FamilyPipelineState;
		FSceneUniformBuffer SceneUniforms;
		// Sized before preparation. Pass callbacks retain references to these records.
		std::vector<FViewInfo> Views;
		FSortedLightSetSceneInfo SortedLights;
		FSceneTextures SceneTextures;
		FRDGTextureRef OutputTexture = nullptr;
	};
} // namespace Durin
