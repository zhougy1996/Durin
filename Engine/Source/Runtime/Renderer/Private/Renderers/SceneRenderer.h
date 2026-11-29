#pragma once

#include "CoreMinimal.h"

#include "Renderers/ViewInfo.h"
#include "Renderers/SceneRenderResults.h"
#include "RDG/RDGDefinitions.h"
#include "GPUScene.h"

namespace Durin
{
	class FSceneRenderingService;
	class FPipelineState;
	// One submission owns all prepared views and their shared graph textures.
	class FSceneRenderer final
	{
	public:
		RENDERER_API FSceneRenderer(FSceneRenderingService& Service, const FSceneViewFamily& Family, FRHITexture& Output,
			std::vector<std::shared_ptr<FPipelineState>>* PreparationRequests = nullptr);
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

		// Same-builder final CPU result; read only after successful graph execution.
		auto GetCompletion(size_t ViewIndex) const -> TRDGValueHandle<FPostProcessPassResult>
		{
			return Views.at(ViewIndex).Completion.value();
		}

	private:
		friend struct FSceneRendererTestAccess;
		struct FSceneTextures
		{
			FRDGTextureHandle Color, Depth;
			std::optional<FGBufferTextureHandles> GBuffer;
		};

		static auto CreateSceneTextures(FRDGBuilder& Graph, uint32 Width, uint32 Height) -> FSceneTextures;
		static auto ConfigureGraph(FRDGBuilder& Graph, const FSceneViewRenderOptions& Options, size_t ViewCount) -> void;
		auto AddBasePasses(FRDGBuilder& Graph, FViewInfo& View, const std::optional<FGBufferViewBindings>& Bindings) -> void;
		auto AddLightingPasses(FRDGBuilder& Graph, FViewInfo& View) -> void;
		auto AddOutputPasses(FRDGBuilder& Graph, FViewInfo& View, std::optional<TRDGValueHandle<FSceneColorPassResult>> FamilyReady) -> void;
		auto PrepareGraphResources(FRDGBuilder& Graph, FViewInfo& View) -> void;

		struct FHistoryCandidates;
		auto InitViews(FRHICommandListImmediate& Commands, FSceneViewFamilyResult& Result,
			FRDGCapture* Capture, FHistoryCandidates& Histories) -> ERenderViewResult;
		auto PrepareSubmission(FRHICommandListImmediate& Commands, FViewInfo& ViewInfo,
			FSceneViewStatistics* Statistics) -> ERenderViewResult;
		auto FinishViews(FRDGBuilder& Graph, FSceneViewFamilyResult& Result, uint64 RecordedDraws) -> void;
		auto FinishSubmission(FViewInfo&, FRDGBuilder&, FSceneViewStatistics*, std::string_view Scope = {}) -> ERenderViewResult;
		using FResourcePreparationStage = auto (FSceneRenderer::*)(
			FRHICommandListImmediate&, FViewInfo&, bool) -> ERenderViewResult;
		auto ResolvePipelineStage_RenderThread(FRHICommandListImmediate& CommandList,
			FViewInfo& ViewInfo, FResourcePreparationStage Stage, bool bPrepareOnly) -> ERenderViewResult;
		auto PrepareViewResources_RenderThread(FRHICommandListImmediate& CommandList, FViewInfo& ViewInfo, bool bPrepareOnly) -> ERenderViewResult;
		auto SelectViewState_RenderThread(FViewInfo& ViewInfo) -> void;
		auto BeginTemporalState_RenderThread(FViewInfo& ViewInfo) -> void;
		auto PrepareFeatureResources_RenderThread(FRHICommandListImmediate& CommandList, FViewInfo& ViewInfo, bool bPrepareOnly) -> ERenderViewResult;
		auto PrepareView_RenderThread(
			FRHICommandListImmediate& CommandList,
			FViewInfo& ViewInfo, bool bPrepareOnly
		) -> std::expected<FSceneRenderPlan, ERenderViewResult>;
		auto ResolveSceneRenderResources_RenderThread(
			FRHICommandListImmediate& CommandList,
			FViewInfo& ViewInfo, bool bPrepareOnly
		) -> ERenderViewResult;
		auto BuildSceneFrameFeaturePlan(const FViewInfo& View) const -> FSceneFrameFeaturePlan;
		auto ExecuteGraph_RenderThread(
			FRDGBuilder& Graph,
			FRHICommandListImmediate& CommandList,
			FRDGCapture* OutRenderGraphCapture
		) -> bool;

		std::vector<std::shared_ptr<FPipelineState>>* PreparationRequests = nullptr;
		FSceneRenderingService& Service;
		const FSceneViewFamily& Family;
		FRHITexture& Output;
		// Sized before preparation. Pass callbacks retain references to these records.
		std::vector<FViewInfo> Views;
		FSceneTextures SceneTextures;
		std::optional<FRDGTextureHandle> OutputTexture;
	};
} // namespace Durin
