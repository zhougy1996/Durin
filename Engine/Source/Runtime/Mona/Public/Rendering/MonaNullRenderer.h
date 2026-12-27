#pragma once

#include "Rendering/MonaRenderer.h"
#include "Rendering/MonaSurfaceSubmission.h"

namespace Durin::Mona
{
	// Runs layout and paint with inline popups, without allocating presentation targets.
	class FMonaNullRenderer : public FMonaRenderer
	{
	public:
		auto CreateSurfaceViewport(const std::shared_ptr<MWindow>& Window, FPrepareSurfaceShaders) -> bool override { return Window != nullptr; }
		auto SupportsNativePopups() const -> bool override { return false; }
		auto DrawWindows(std::span<FMonaWindowDraw>) -> void override {}

		auto CreateViewport(const std::shared_ptr<MWindow>&) -> bool override { return false; }
		auto HasViewport(const MWindow&) const -> bool override { return false; }
		auto RequestResize(const std::shared_ptr<MWindow>&, uint32, uint32) -> void override {}
		auto OnWindowDestroyed(const std::shared_ptr<MWindow>&) -> void override {}
		auto FinishWindowDestruction(size_t) -> void override {}
		auto IsOutputPresented(const MWindow&, const FViewportOutputReceipt&, uint64) const -> bool override { return false; }
		auto PrepareViewportForDraw(const MWindow&) -> TRefCountPtr<FRHIViewport> override { return {}; }
	};
}
