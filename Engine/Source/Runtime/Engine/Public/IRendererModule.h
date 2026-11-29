#pragma once

#include "CoreMinimal.h"

#include "EngineAPI.h"
#include "SceneOwnership.h"
#include "HitProxy.h"
#include "SceneView.h"
#include "ViewRenderStatistics.h"
#include "RHIResources.h"
#include "RHIFeatureLevel.h"
#include "Shader/ShaderMapPreparation.h"
#include "RenderResourcePreparation.h"
#include "PSOPrecacheMaterial.h"

namespace Durin
{
	class FRHICommandListImmediate;
	class FRHITexture;
	class FSceneInterface;
	struct FRDGCapture;

	// Reports whether the admitted scene and selected feature routes produced an output.
	enum class ERenderViewResult : uint8
	{
		Success,
		InvalidOutput,
		RendererResourcesUnavailable,
		RequiredEnvironmentUnavailable,
		RendererResourcesPending
	};

	using FViewPreparationProvider = std::function<FRenderResourcePreparation(size_t, const FSceneView&)>;

	struct FSceneViewRenderRequest
	{
		FSceneInterface* Scene = nullptr;
		FSceneViewInitOptions ViewInitOptions;
		FRHITexture* OutputTarget = nullptr;
		bool bPresentOutput = false;
		FSceneViewRenderOptions Options;
		FSceneViewStatistics* Statistics = nullptr;
		FRDGCapture* Capture = nullptr;
		FViewPreparationProvider GetViewPreparation;
	};

	struct FSceneViewFamilyResult
	{
		ERenderViewResult Result = ERenderViewResult::InvalidOutput;
		std::vector<FSceneViewStatistics> Statistics;
		std::vector<std::shared_ptr<FRDGCapture>> Captures;
	};

	ENGINE_API auto AddSceneView(FSceneViewInitOptions InitOptions) -> void;

	// Moved into the render queue. Scene destruction is ordered behind submitted families.
	struct FSceneViewFamily
	{
		FSceneViewFamily() = default;
		ENGINE_API explicit FSceneViewFamily(const FSceneViewRenderRequest& Request);
		FSceneInterface* Scene = nullptr;
		// Each view submits its UnconstrainedViewRect in output pixels. A zero rectangle
		// on a singleton selects the entire acquired output. InitViews computes ViewRect.
		auto GetViews() -> std::span<FSceneView> { return Views; }
		auto GetViews() const -> std::span<const FSceneView> { return Views; }
		FSceneViewRenderOptions Options;
		bool bPresentOutput = false;
		bool bCollectStatistics = false;
		bool bCaptureGraph = false;
		// Output owner acquires and releases the target exactly once on the render thread.
		std::function<FTextureRHIRef(FRHICommandListImmediate&)> AcquireOutput;
		std::function<void(FRHICommandListImmediate&, FRHITexture*, FSceneViewFamilyResult)> FinishOutput;
		FViewPreparationProvider GetViewPreparation;

	private:
		friend ENGINE_API auto AddSceneView(FSceneViewInitOptions) -> void;
		std::vector<FSceneView> Views;
	};

	// Defines scene ownership and frame rendering services exposed by the renderer module.
	class IRendererModule : public IModuleInterface
	{
	public:
		// Game thread submission. Completion is delivered on the render thread.
		ENGINE_API auto BeginRenderingViewFamily(FSceneViewFamily Family) -> void;
		// GameThread. Renderer owns policy, capability capture and version publication.
		virtual auto GetSceneRenderPreparationConfig(ERHIFeatureLevel) const -> FSceneRenderPreparationConfig { return {}; }
		virtual auto SetPreparationSettings(const FRendererPreparationSettings&) -> bool { return false; }
		virtual auto PrecacheMaterialPSOs(FMaterialPSOPrecacheParams) -> FMaterialPSOPrecacheRequestID
		{ return FMaterialPSOPrecacheRequestID::Rejected("Renderer does not support material PSO precaching."); }
		virtual auto RenderHitProxies(FRHICommandListImmediate&, FSceneInterface*, const FHitProxyRenderRequest&) -> std::shared_ptr<const FHitProxyMap> { return {}; }
		virtual auto CreateScene() -> FScenePtr = 0;
		virtual auto CreateScene(ERHIFeatureLevel FeatureLevel) -> FScenePtr { return {}; }
		// Starts CPU-only built-in shader work for the lit scene-thumbnail profile.
		virtual auto PrepareSceneThumbnailShaders() -> FShaderMapPreparation { return {}; }
		// Called inside an active RHI frame, independently of viewport submission.
		virtual auto BeginFrame_RenderThread(FRHICommandListImmediate&) -> void {}
		// Opt-in GPU graph timing. Set/clear on the render thread; the sink owns
		// each query until its nonblocking completion. Empty disables all overhead.
		virtual auto SetViewGPUTimingSink_RenderThread(std::function<void(FGPUTimingQueryRHIRef)> Sink) -> void {}
		// Creates an opt-in persistent stream; registry mutation is render-thread ordered.
		virtual auto CreateViewState() -> FSceneViewStateOwner = 0;
		virtual auto InvalidateViewState(FSceneViewStateId Id) -> void = 0;
		virtual auto InvalidateAllViewStates() -> void = 0;
		// Pump on the render thread with the actual upcoming scene/view/output.
		// Pending never joins PSOs or draws; callers retain the handle through activation.
		ENGINE_API auto PrepareViewResources(FRHICommandListImmediate& CommandList,
			const FSceneViewRenderRequest& Request, const FRenderResourcePreparation& Preparation) -> FRenderResourcePreparationProgress;
		virtual auto PrepareViewFamilyResources(FRHICommandListImmediate& CommandList,
			const FSceneViewFamily& Family, FRHITexture* Output, const FRenderResourcePreparation& Preparation) -> FRenderResourcePreparationProgress
		{ Preparation.Retire_RenderThread(ERenderResourcePreparationState::Failed); return Preparation.GetProgress(); }
		// Draw ready components and selected feature fallbacks. Capture owners first
		// wait through PrepareViewResources; Capture requests a graph snapshot only.
		ENGINE_API auto RenderView(FRHICommandListImmediate& CommandList,
			const FSceneViewRenderRequest& Request) -> ERenderViewResult;
	protected:
		virtual auto RenderViewFamily_RenderThread(FRHICommandListImmediate& Commands,
			const FSceneViewFamily& Family, FRHITexture& Output) -> FSceneViewFamilyResult = 0;
	private:
		auto SubmitFamily_RenderThread(FRHICommandListImmediate& Commands, FSceneViewFamily& Family) -> void;
	};
}
