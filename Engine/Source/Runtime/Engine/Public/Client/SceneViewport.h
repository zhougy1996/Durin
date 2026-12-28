#pragma once

#include "CoreMinimal.h"

#include "Client/Viewport.h"
#include "Rendering/ViewportDisplaySource.h"
#include "ViewRenderStatistics.h"
#include "InstanceCullingCapture.h"
#include "SceneViewStateReference.h"

#include "MonaCoreFwd.h"

namespace Durin
{
	class FRHICommandListImmediate;
	struct FRDGCapture;
	struct FSceneView;
	struct FSceneViewRenderOptions;
	class FViewportClient;
	class IRendererModule;
	struct FSceneViewFamily;
	struct FSceneViewFamilyResult;
	class FRHITexture;
	enum class ERenderViewResult : uint8;
	class FSceneInterface;
	class MWindow;
	class MViewport;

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

		// A widget presents the offscreen output without retaining the producer.
		ENGINE_API static auto CreateOffscreen(FViewportClient* Client,
			const std::shared_ptr<MViewport>& Widget = {}, FSceneInterface* Scene = nullptr) -> std::shared_ptr<FSceneViewport>;
		ENGINE_API auto FindPresentationWindow() const -> std::shared_ptr<MWindow>;

		~FSceneViewport() override = default;

		// Attaches this logical viewport to the active renderer when available.
		ENGINE_API auto InitializeViewState(IRendererModule* RendererModule) -> void;
		ENGINE_API auto ReleaseViewState() -> void;
		auto GetViewState() const -> FSceneViewStateInterface* { return ViewState.GetReference(); }
		// Camera possession, teleports, cuts, and scene lifecycle owners call this explicitly.
		ENGINE_API auto RequestHistoryReset() const -> void;
		ENGINE_API auto ConsumeHistoryReset() const -> bool;

		auto SetSceneGeneration(uint64 Generation) -> void
		{ SceneGeneration = Generation; InvalidatePresentation(); }
		auto InvalidatePresentation() -> void { OutputReceipt = std::make_shared<FViewportOutputReceipt>(); }
		auto GetSceneGeneration() const -> uint64 { return SceneGeneration; }
		auto GetOutputReceipt() const -> std::shared_ptr<FViewportOutputReceipt> override { return OutputReceipt; }
		auto OnDisplaySubmitted() -> void override { bDisplayRequested = true; }
		auto ConsumeDisplayRequest() -> bool
		{
			bWasDisplayed = std::exchange(bDisplayRequested, false);
			return bWasDisplayed;
		}
		auto WasDisplayed() const -> bool { return bWasDisplayed; }
		// Read-only application-thread query for the current scene generation.
		ENGINE_API auto QueryPresentation(uint64 Generation) const -> EScenePresentationState;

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

		uint64 SceneGeneration = 0;
		std::shared_ptr<FViewportOutputReceipt> OutputReceipt = std::make_shared<FViewportOutputReceipt>();
		bool bDisplayRequested = false;
		bool bWasDisplayed = false;
		EOutputPolicy OutputPolicy = EOutputPolicy::Window;
		std::weak_ptr<MWindow> Window;
		std::weak_ptr<MViewport> ViewportWidget;
		FVector2f OffscreenExtent = {640.0f, 360.0f};
		FTextureRHIRef RenderTargetRHI;
		FSceneInterface* RenderScene = nullptr;
		FSceneViewStateReference ViewState;
		mutable bool bHistoryResetRequested = true;
		std::atomic_bool bPrimaryViewStatisticsRequested = false;
		mutable std::mutex StatisticsMutex;
		FSceneViewportStatisticsSnapshot StatisticsSnapshot;
		std::atomic_bool bRenderGraphCaptureRequested = false;
		mutable std::mutex RenderGraphMutex;
		FSceneViewportRenderGraphSnapshot RenderGraphSnapshot;
	};
}
