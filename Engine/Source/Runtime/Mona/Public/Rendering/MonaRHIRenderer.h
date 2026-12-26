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
	// Tracks one window viewport and the latest resize request awaiting a draw.
	struct FMonaViewportInfo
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

		TRefCountPtr<FRHIViewport> ViewportRHI;
		FIntPoint SubmittedExtent = {};
		std::optional<FIntPoint> PendingExtent;
		bool bFullScreen = false;
		EViewportPresentationPolicy PresentationPolicy = EViewportPresentationPolicy::FramePaced;
	};


	// Owns and lazily resizes the RHI viewports backing Mona windows.
	class FMonaRHIRenderer : public FMonaRenderer
	{
	public:
		MONA_API ~FMonaRHIRenderer() override;

		MONA_API auto CreateViewport(const std::shared_ptr<MWindow>& Window) -> bool override;
		auto HasViewport(const MWindow& Window) const -> bool override { return WindowToViewportInfoMap.contains(&Window); }
		MONA_API auto RequestResize(const std::shared_ptr<MWindow>& Window, uint32 Width, uint32 Height) -> void override;
		MONA_API auto OnWindowDestroyed(const std::shared_ptr<MWindow>& Window) -> void override;

		// External surfaces can submit render commands without installing a renderer.
		// Complete the whole batch before releasing any of its native handles.
		MONA_API static auto FinishWindowDestruction(size_t WindowCount) -> void;

		MONA_API auto IsOutputPresented(const MWindow& Window, const FViewportOutputReceipt& Receipt, uint64 Generation) const -> bool override;
		MONA_API auto IsWindowPresented(const MWindow& Window) const -> bool override;
		MONA_API auto PrepareViewportForDraw(const MWindow& Window) -> TRefCountPtr<FRHIViewport> override;
		MONA_API auto GetViewportPresentMode(const MWindow& Window) const -> EViewportPresentMode override;

		// Window keys are non-owning; this renderer owns every mapped viewport record.
		std::unordered_map<const MWindow*, FMonaViewportInfo*> WindowToViewportInfoMap;
	};
}
