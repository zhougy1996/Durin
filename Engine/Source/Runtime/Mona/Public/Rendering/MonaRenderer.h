#pragma once

#include "CoreMinimal.h"
#include "Containers/ArrayView.h"

#include "MonaAPI.h"
#include "MonaFwd.h"
#include "Rendering/ViewportDisplaySource.h"

namespace Durin::Mona
{
	// Defines the renderer services required by Mona application windows.
	class FMonaRenderer
	{
	public:
		virtual ~FMonaRenderer() = default;

		// Retained windows consume batches. Direct scene targets only need a viewport.
		virtual auto CreateSurfaceViewport(const std::shared_ptr<MWindow>& Window) -> bool = 0;
		virtual auto SupportsNativePopups() const -> bool = 0;
		virtual auto DrawWindows(TArrayView<FMonaWindowDraw> Draws) -> void = 0;

		virtual auto CreateViewport(const std::shared_ptr<MWindow>& Window) -> bool = 0;
		virtual auto HasViewport(const MWindow& Window) const -> bool = 0;

		virtual auto RequestResize(const std::shared_ptr<MWindow>& Window, uint32 Width, uint32 Height) -> void = 0;

		// Revoke access immediately. Queued draws can still reference the retired viewport.
		virtual auto OnWindowDestroyed(const std::shared_ptr<MWindow>& Window) -> void = 0;

		// Complete previously submitted work before the application releases native handles.
		virtual auto FinishWindowDestruction(size_t WindowCount) -> void = 0;

		// Read-only application-thread receipt check against the window's current viewport.
		// Never creates, resizes or changes presentation policy.
		virtual auto IsOutputPresented(const MWindow& Window, const FViewportOutputReceipt& Receipt, uint64 Generation) const -> bool = 0;
		// Read-only first-presentation check for automation without a scene (e.g. project browser).
		virtual auto IsWindowPresented(const MWindow& Window) const -> bool { return false; }

		// Consumes the latest resize request before returning the viewport used by
		// this draw. Callers must invoke this immediately before enqueueing work.
		virtual auto GetViewportResource(const MWindow& Window) -> FMonaResourceHandle { return {}; }
		virtual auto FlushCommands() -> void {}

		// Application-thread override for all existing and future window viewports.
		auto SetPresentationPolicyOverride(EViewportPresentationPolicy Policy) -> void { PresentationPolicyOverride = Policy; }
		auto GetPresentationPolicyOverride() const -> std::optional<EViewportPresentationPolicy> { return PresentationPolicyOverride; }
		virtual auto GetViewportPresentMode(const MWindow& Window) const -> EViewportPresentMode { return EViewportPresentMode::Unavailable; }

	private:
		std::optional<EViewportPresentationPolicy> PresentationPolicyOverride;
	};
}
