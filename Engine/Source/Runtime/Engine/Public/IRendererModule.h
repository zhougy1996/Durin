#pragma once

#include "CoreMinimal.h"

#include "EngineAPI.h"
#include "SceneOwnership.h"
#include "HitProxy.h"
#include "SceneView.h"
#include "SceneViewExtension.h"
#include "ViewRenderStatistics.h"
#include "InstanceCullingCapture.h"
#include "RHIResources.h"
#include "RHIFeatureLevel.h"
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
		RendererResourcesPending
	};

	// One render-thread call after layout validation. Entries are in family order.
	struct FViewPreparationRequest
	{
		const FSceneView& View;
		FRenderResourcePreparation Handle;
	};
	using FViewPreparationProvider = std::function<void(std::span<FViewPreparationRequest>)>;

	enum class EViewStatisticsScope : uint8 { None, PrimaryView, AllViews };

	struct FSceneViewFamilyResult
	{
		ERenderViewResult Result = ERenderViewResult::InvalidOutput;
		// The primary view resolved a published environment instead of the default black textures.
		bool bPrimaryViewHasEnvironment = false;
		// Requested prefix of the views in family order: empty, primary only, or all views.
		std::vector<FSceneViewStatistics> PerViewStatistics;
		std::shared_ptr<const FRDGCapture> GraphCapture;
		FInstanceCullingCapture InstanceCulling;
	};

	ENGINE_API auto AddSceneView(FSceneViewInitOptions InitOptions) -> void;

	struct FViewFamilyOutput
	{
		// Optional render-thread acquisition when Family.RenderTarget is unset.
		std::function<FTextureRHIRef(FRHICommandListImmediate&)> AcquireOutput;
		// Called once on the render thread with the selected target, including null on acquisition failure.
		std::function<void(FRHICommandListImmediate&, FRHITexture*, FSceneViewFamilyResult)> FinishOutput;
	};

	// Moved into the render queue. Scene destruction is ordered behind submitted families.
	struct FSceneViewFamily
	{
		FSceneViewFamily() = default;
		ENGINE_API FSceneViewFamily(FSceneInterface* InScene, FSceneViewInitOptions View, FSceneViewRenderOptions InOptions = {}, bool bPresent = false);
		FSceneInterface* Scene = nullptr;
		// Direct submissions retain the exact output allocation selected on the game thread.
		FTextureRHIRef RenderTarget;
		// Each view submits its UnconstrainedViewRect in output pixels. A zero rectangle
		// on a singleton selects the entire acquired output. InitViews computes ViewRect.
		auto GetViews() -> std::span<FSceneView> { return Views; }
		auto GetViews() const -> std::span<const FSceneView> { return Views; }
		FSceneViewRenderOptions Options;
		bool bPresentOutput = false;
		EViewStatisticsScope StatisticsScope = EViewStatisticsScope::None;
		bool bCaptureGraph = false;
		FViewPreparationProvider GetViewPreparations;

		// Explicit extensions also work for synchronous render-thread submissions.
		ENGINE_API void AddViewExtension(FSceneViewExtensionRef Extension);
		auto GetViewExtensions() const -> std::span<const FSceneViewExtensionRef> { return ViewExtensions; }

	private:
		friend ENGINE_API auto AddSceneView(FSceneViewInitOptions) -> void;
		friend class FSceneViewExtensions;
		std::vector<FSceneView> Views;
		std::vector<FSceneViewExtensionRef> ViewExtensions;
	};

	// Defines scene ownership and frame rendering services exposed by the renderer module.
	class IRendererModule : public IModuleInterface
	{
	public:
		// Draw to Family.RenderTarget. The optional render-thread observer sees the draw result before UI composition.
		ENGINE_API auto BeginRenderingViewFamily(FSceneViewFamily Family,
			std::function<void(FSceneViewFamilyResult)> OnRendered = {}, const FSceneViewport* Viewport = nullptr) -> void;
		// Complete a draw to Family.RenderTarget or acquire an output on the render thread.
		ENGINE_API auto BeginRenderingViewFamily(FSceneViewFamily Family, FViewFamilyOutput Output,
			const FSceneViewport* Viewport = nullptr) -> void;
		// GameThread. Renderer owns policy, capability capture and version publication.
		virtual auto GetSceneRenderPreparationConfig(ERHIFeatureLevel) const -> FSceneRenderPreparationConfig { return {}; }
		virtual auto SetPreparationSettings(const FRendererPreparationSettings&) -> bool { return false; }
		virtual auto PrecacheMaterialPSOs(FMaterialPSOPrecacheParams) -> FMaterialPSOPrecacheRequestID
		{ return FMaterialPSOPrecacheRequestID::Rejected("Renderer does not support material PSO precaching."); }
		virtual auto RenderHitProxies(FRHICommandListImmediate&, FSceneInterface*, const FHitProxyRenderRequest&) -> std::shared_ptr<const FHitProxyMap> { return {}; }
		virtual auto CreateScene() -> FScenePtr = 0;
		virtual auto CreateScene(ERHIFeatureLevel FeatureLevel) -> FScenePtr { return {}; }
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
		virtual auto PrepareViewFamilyResources(FRHICommandListImmediate& CommandList,
			const FSceneViewFamily& Family, FRHITexture* Output, const FRenderResourcePreparation& Preparation) -> FRenderResourcePreparationProgress
		{ Preparation.Retire_RenderThread(ERenderResourcePreparationState::Failed); return Preparation.GetProgress(); }
		// Synchronous draw into the supplied target inside the current render-thread frame.
		virtual auto RenderViewFamily_RenderThread(FRHICommandListImmediate& Commands,
			const FSceneViewFamily& Family, FRHITexture* Output) -> FSceneViewFamilyResult = 0;
	private:
		auto SubmitFamily_RenderThread(FRHICommandListImmediate& Commands, const FSceneViewFamily& Family, const FViewFamilyOutput& Output) -> void;
	};
}
