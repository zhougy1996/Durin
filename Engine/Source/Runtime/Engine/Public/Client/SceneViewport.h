#pragma once

#include "CoreMinimal.h"

#include "Client/Viewport.h"
#include "Rendering/ViewportDisplaySource.h"
#include "RDG/RDGDiagnostics.h"
#include "ViewRenderStatistics.h"
#include "InstanceCullingCapture.h"
#include "SceneViewState.h"
#include "RenderResourcePreparation.h"

#include "MonaCoreFwd.h"

namespace Durin
{
	class FRHICommandListImmediate;
	struct FSceneView;
	struct FViewPreparationRequest;
	struct FSceneViewRenderOptions;
	class FViewportClient;
	class IRendererModule;
	struct FSceneViewFamily;
	struct FSceneViewFamilyResult;
	class FRHITexture;
	enum class ERenderViewResult : uint8;
	class FSceneInterface;
	class MWindow;

	enum class EScenePresentationState : uint8 { Pending, Presented, Failed };

	// Identifies the latest complete render result published for one scene viewport.
	struct FSceneViewportStatisticsSnapshot
	{
		FSceneViewStatistics Statistics;
		uint64 Revision = 0;
		bool bAvailable = false;

		auto operator==(const FSceneViewportStatisticsSnapshot&) const
			-> bool = default;
	};

	// Identifies the latest explicitly captured graph for one scene viewport.
	struct FSceneViewportRenderGraphSnapshot
	{
		std::shared_ptr<const FRDGCapture> Capture;
		FInstanceCullingCapture InstanceCulling;
		uint64 Revision = 0;
		bool bAvailable = false;
	};

	// Owns Engine window or offscreen output while exposing only its offscreen texture through MonaCore.
	class FSceneViewport final : public FViewport, public IViewportDisplaySource
	{
	public:
		ENGINE_API static auto CreateWindowBacked(
			FViewportClient* InViewportClient,
			const std::shared_ptr<MWindow>& InWindow) -> std::shared_ptr<FSceneViewport>;

		ENGINE_API static auto CreateOffscreen(
			FViewportClient* InViewportClient,
			FSceneInterface* InRenderScene = nullptr) -> std::shared_ptr<FSceneViewport>;

		~FSceneViewport() override = default;

		// Attaches this logical viewport to the active renderer when available.
		ENGINE_API auto InitializeViewState(IRendererModule* RendererModule) -> void;
		ENGINE_API auto ReleaseViewState() -> void;
		auto GetViewStateId() const -> FSceneViewStateId
		{
			return ViewStateOwner.GetId();
		}
		// Camera possession, teleports, cuts, and scene lifecycle owners call this explicitly.
		ENGINE_API auto RequestHistoryReset() const -> void;
		ENGINE_API auto ConsumeHistoryReset() const -> bool;

		// Explicit loading barrier; later streamed combinations use demand preparation.
		auto RequestResourcePreparation() -> void { bResourcePreparationRequested = true; }
		ENGINE_API auto GetViewPreparations_RenderThread(std::span<FViewPreparationRequest> Views) -> void;
		ENGINE_API auto RenderViewFamily_RenderThread(IRendererModule& Renderer, FRHICommandListImmediate& Commands,
			FSceneViewFamily Family, FRHITexture* Output) -> FSceneViewFamilyResult;
		auto GetResourcePreparation_RenderThread() const -> const FRenderResourcePreparation& { return ResourcePreparations.front(); }
		auto GetResourcePreparationProgress_RenderThread() const -> FRenderResourcePreparationProgress
		{ return ResourcePreparations.front().GetProgress(); }
		auto SetSceneGeneration(uint64 Generation) -> void
		{ SceneGeneration = Generation; OutputReceipt = std::make_shared<FViewportOutputReceipt>(); FailedSceneGeneration = 0; }
		auto GetSceneGeneration() const -> uint64 { return SceneGeneration; }
		auto GetOutputReceipt() const -> std::shared_ptr<FViewportOutputReceipt> override { return OutputReceipt; }
		auto OnDisplaySubmitted() -> void override { bDisplayRequested = true; }
		auto ConsumeDisplayRequest() -> bool { return std::exchange(bDisplayRequested, false); }
		// Read-only application-thread query for the current scene generation.
		// Window output uses its own window; offscreen output requires its composition window.
		ENGINE_API auto QueryPresentation(uint64 Generation, const MWindow* CompositionWindow = nullptr) const -> EScenePresentationState;
		ENGINE_API auto PublishRenderOutcome_RenderThread(uint64 Generation, ERenderViewResult Result) -> void;

		ENGINE_API auto PrepareDisplay(const FVector2f& DesiredSize) -> void override;
		ENGINE_API auto GetDisplayTexture() const -> const FTextureRHIRef& override;

		ENGINE_API auto UpdateRHIViewport() -> void override;
		ENGINE_API auto IsWindowBacked() const -> bool;
		ENGINE_API auto GetDesiredSize() const -> FVector2f;
		ENGINE_API auto GetRenderTargetRHI() const -> const FTextureRHIRef&;
		// Visible consumers share a request for the next viewport submission.
		auto RequestRenderStatisticsSnapshot() -> FSceneViewportStatisticsSnapshot
		{
			bPrimaryViewStatisticsRequested.store(true);
			return GetRenderStatisticsSnapshot();
		}
		auto ConsumePrimaryViewStatisticsRequest() -> bool { return bPrimaryViewStatisticsRequested.exchange(false); }
		// Publishes one render-thread result without retaining partial failure data.
		ENGINE_API auto PublishRenderStatistics_RenderThread(
			const FSceneViewStatistics& Statistics,
			bool bAvailable) -> void;
		ENGINE_API auto GetRenderStatisticsSnapshot() const
			-> FSceneViewportStatisticsSnapshot;
		// Requests one full owning graph capture from the next submitted frame.
		ENGINE_API auto RequestRenderGraphCapture() -> void;
		ENGINE_API auto ConsumeRenderGraphCaptureRequest() -> bool;
		ENGINE_API auto PublishRenderGraphCapture_RenderThread(
			std::shared_ptr<const FRDGCapture> Capture,
			bool bAvailable, FInstanceCullingCapture InstanceCulling = {}) -> void;
		ENGINE_API auto GetRenderGraphSnapshot() const
			-> FSceneViewportRenderGraphSnapshot;

		// Auxiliary editor viewports may render an isolated scene instead of leaking preview primitives into the level.
		ENGINE_API auto GetRenderScene() const -> FSceneInterface* { return RenderScene; }

	private:
		enum class EOutputPolicy
		{
			Window,
			Offscreen
		};

		FSceneViewport(FViewportClient* InViewportClient, const std::shared_ptr<MWindow>& InWindow);
		FSceneViewport(FViewportClient* InViewportClient, FSceneInterface* InRenderScene);

		static auto SanitizeDisplayExtent(const FVector2f& DesiredSize) -> FVector2f;

		std::atomic_bool bResourcePreparationRequested = false;
		uint64 SceneGeneration = 0;
		std::shared_ptr<FViewportOutputReceipt> OutputReceipt = std::make_shared<FViewportOutputReceipt>();
		std::atomic<uint64> FailedSceneGeneration = 0;
		bool bDisplayRequested = false;
		std::vector<FRenderResourcePreparation> ResourcePreparations{1};
		EOutputPolicy OutputPolicy = EOutputPolicy::Window;
		std::weak_ptr<MWindow> Window;
		FVector2f OffscreenExtent = {640.0f, 360.0f};
		FTextureRHIRef RenderTargetRHI;
		FSceneInterface* RenderScene = nullptr;
		FSceneViewStateOwner ViewStateOwner;
		mutable bool bHistoryResetRequested = true;
		std::atomic_bool bPrimaryViewStatisticsRequested = false;
		mutable std::mutex StatisticsMutex;
		FSceneViewportStatisticsSnapshot StatisticsSnapshot;
		std::atomic_bool bRenderGraphCaptureRequested = false;
		mutable std::mutex RenderGraphMutex;
		FSceneViewportRenderGraphSnapshot RenderGraphSnapshot;
	};
}
