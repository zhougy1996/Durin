#pragma once

#include "CoreMinimal.h"

#include "MonaAPI.h"
#include "RHIResources.h"
#include "Rendering/MonaRenderer.h"

namespace Durin
{
	class MWindow;
}

namespace Durin::Mona
{
	struct FMonaViewportInfo;

	// Application-thread state. No RHI ownership or render-thread registration.
	struct FMonaViewportResizeState
	{
		// Keeps only the newest extent and ignores the size already submitted.
		auto QueueResize(const FIntPoint& RequestedExtent) -> void
		{
			if (RequestedExtent == SubmittedExtent) PendingExtent.reset();
			else PendingExtent = RequestedExtent;
		}

		// Transfers the pending request to the draw preparation boundary.
		auto TakePendingResize() -> std::optional<FIntPoint>
		{
			return std::exchange(PendingExtent, std::nullopt);
		}

		FIntPoint SubmittedExtent = {};
		std::optional<FIntPoint> PendingExtent;
	};

	// Owns and lazily resizes the RHI viewports backing Mona windows.
	class FMonaRHIRenderer : public FMonaRenderer
	{
	public:
		FMonaRHIRenderer() = default;
		FMonaRHIRenderer(const FMonaRHIRenderer&) = delete;
		auto operator=(const FMonaRHIRenderer&) -> FMonaRHIRenderer& = delete;
		MONA_API ~FMonaRHIRenderer() override;

		MONA_API auto CreateSurfaceViewport(const std::shared_ptr<MWindow>& Window, FPrepareSurfaceShaders Prepare) -> bool override;
		auto SupportsNativePopups() const -> bool override { return true; }
		MONA_API auto DrawWindows(std::span<FMonaWindowDraw> Draws) -> void override;
		MONA_API auto CreateViewport(const std::shared_ptr<MWindow>& Window) -> bool override;
		auto HasViewport(const MWindow& Window) const -> bool override { return WindowToViewportInfoMap.contains(&Window); }
		MONA_API auto RequestResize(const std::shared_ptr<MWindow>& Window, uint32 Width, uint32 Height) -> void override;
		MONA_API auto OnWindowDestroyed(const std::shared_ptr<MWindow>& Window) -> void override;

		MONA_API auto FinishWindowDestruction(size_t WindowCount) -> void override;

		MONA_API auto IsOutputPresented(const MWindow& Window, const FViewportOutputReceipt& Receipt, uint64 Generation) const -> bool override;
		MONA_API auto IsWindowPresented(const MWindow& Window) const -> bool override;
		MONA_API auto PrepareViewportForDraw(const MWindow& Window) -> TRefCountPtr<FRHIViewport> override;
		MONA_API auto GetViewportPresentMode(const MWindow& Window) const -> EViewportPresentMode override;

	private:
		friend struct FMonaViewportTestAccess;
		MONA_API auto RegisterViewport(const MWindow& Window, FViewportRHIRef Target, FIntPoint Extent,
			bool bFullscreen, EViewportPresentationPolicy Policy) -> FMonaViewportResizeState&;

		// Erasure revokes lookup immediately. RenderCore owns the ordered release and cleanup.
		std::unordered_map<const MWindow*, std::shared_ptr<FMonaViewportInfo>> WindowToViewportInfoMap;
		auto PrepareViewportForDraw(const MWindow& Window, FMonaViewportInfo& Info) -> TRefCountPtr<FRHIViewport>;
		std::shared_ptr<FSurfaceResources> SurfaceResources;
	};
}
