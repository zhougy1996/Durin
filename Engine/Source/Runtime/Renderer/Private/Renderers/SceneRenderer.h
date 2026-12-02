#pragma once

#include "CoreMinimal.h"
#include "Renderers/SceneTextures.h"

#include "Renderers/ViewInfo.h"
#include "Renderers/SceneRenderResults.h"
#include "RDG/RDGDefinitions.h"
#include "GPUScene.h"

namespace Durin
{
	class FSceneRenderingService;
	struct FViewResourcePreparation;

	// One submission owns all prepared views and their shared graph textures.
	class FSceneRenderer final
	{
	public:
		RENDERER_API FSceneRenderer(FSceneRenderingService& Service, const FSceneViewFamily& Family, FRHITexture& Output,
			FViewResourcePreparation* FamilyPreparation = nullptr);
		FSceneRenderer(const FSceneRenderer&) = delete;
		auto operator=(const FSceneRenderer&) -> FSceneRenderer& = delete;
		FSceneRenderer(FSceneRenderer&&) = delete;
		auto operator=(FSceneRenderer&&) -> FSceneRenderer& = delete;
		auto ExecuteFamily(FRHICommandListImmediate& Commands) -> FSceneViewFamilyResult;
		// Authors the staged graph for the prepared views.
		RENDERER_API auto Render(FRDGBuilder& Graph, FRHICommandListImmediate& Commands) -> bool;

		// Same-builder handle for appended consumers; honor the imported final access.
		auto GetOutputTexture() const -> FRDGTextureHandle
		{
			check(OutputTexture.has_value());
			return *OutputTexture;
		}

		// Family scene-color gate, readable after successful graph execution.
		auto GetOutputReady() const -> TRDGValueHandle<FSceneColorPassResult>
		{
			return OutputReady;
		}

	private:
		friend struct FSceneRendererTestAccess;
		static auto CreateSceneTextures(FRDGBuilder& Graph, FSceneTextureExtent Extent) -> FSceneTextures;
		auto ConfigureGraph(FRDGBuilder& Graph, const FSceneViewRenderOptions& Options) const -> void;
		auto AddBasePasses(FRDGBuilder& Graph, FViewInfo& View, const std::optional<FGBufferViewBindings>& Bindings) -> void;
		auto AddLightingPasses(FRDGBuilder& Graph, FViewInfo& View) -> void;
		auto AddOutputPasses(FRDGBuilder& Graph, FViewInfo& View) -> void;
		auto PrepareGraphResources(FRDGBuilder& Graph, FViewInfo& View) -> void;

		struct FHistoryCandidates;
		auto InitViews(FRDGBuilder& Graph, FRHICommandListImmediate& Commands, FSceneViewFamilyResult& Result,
			FHistoryCandidates& Histories) -> ERenderViewResult;
		auto CollectViewForSubmission(FRHICommandListImmediate& Commands, FViewInfo& ViewInfo,
			FSceneViewStatistics* Statistics, FViewResourcePreparation& Preparation) -> ERenderViewResult;
		auto CollectViewGPUScene(FViewInfo& View) -> ERenderViewResult;
		auto ResolveViewForSubmission(FRDGBuilder& Graph, FRHICommandListImmediate& Commands, FViewInfo& View,
			FViewResourcePreparation& Preparation) -> ERenderViewResult;
		auto SetupMeshDrawCommands(FRDGBuilder& Graph, FRHICommandListImmediate& Commands, FViewInfo& ViewInfo) -> ERenderViewResult;
		auto FinishViews(FRDGBuilder& Graph, FSceneViewFamilyResult& Result, uint64 RecordedDraws) -> void;
		auto FinishSubmission(FViewInfo&, FRDGBuilder&, FSceneViewStatistics*, std::string_view Scope = {}) -> void;
		auto PrepareViewResources_RenderThread(FRHICommandListImmediate& CommandList, FViewInfo& ViewInfo, FViewResourcePreparation& Preparation) -> ERenderViewResult;
		auto SelectViewState_RenderThread(FViewInfo& ViewInfo) -> void;
		auto BeginTemporalState_RenderThread(FViewInfo& ViewInfo) -> void;
		auto PrepareFeatureResources_RenderThread(FRHICommandListImmediate& CommandList, FViewInfo& ViewInfo, FViewResourcePreparation& Preparation) -> ERenderViewResult;
		auto PrepareView_RenderThread(
			FRHICommandListImmediate& CommandList,
			FViewInfo& ViewInfo, bool bPrepareOnly
		) -> std::expected<FSceneRenderPlan, ERenderViewResult>;
		auto ResolveSceneRenderResources_RenderThread(
			FRHICommandListImmediate& CommandList,
			FViewInfo& ViewInfo, FViewResourcePreparation& Preparation
		) -> ERenderViewResult;
		auto BuildSceneFrameFeaturePlan(const FViewInfo& View) const -> FSceneFrameFeaturePlan;
		auto ExecuteGraph_RenderThread(
			FRDGBuilder& Graph,
			FRHICommandListImmediate& CommandList,
			FRDGCapture* OutRenderGraphCapture
		) -> bool;

		FViewResourcePreparation* FamilyPreparation = nullptr;
		FSceneRenderingService& Service;
		const FSceneViewFamily& Family;
		FRHITexture& Output;
		// Sized before preparation. Pass callbacks retain references to these records.
		std::vector<FViewInfo> Views;
		FSceneTextures SceneTextures;
		TRDGValueHandle<FSceneColorPassResult> OutputReady;
		std::optional<FRDGTextureHandle> OutputTexture;
	};
} // namespace Durin
