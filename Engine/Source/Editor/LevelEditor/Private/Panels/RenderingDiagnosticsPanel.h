#pragma once

#include "CoreMinimal.h"

#include "Panels/RenderingDiagnostics.h"
#include "Widgets/MWidget.h"

namespace Durin::LevelEditor
{
	class FSceneViewportPanel;
	class FMonaRenderingDiagnostics;

	// Presents bounded viewport telemetry and explicit frame-graph captures.
	class MRenderingDiagnosticsPanel final : public MVerticalBox
	{
	public:
		static auto Create(const std::shared_ptr<FSceneViewportPanel>& Viewport) -> std::shared_ptr<MRenderingDiagnosticsPanel>;

	private:
		auto CanTick() const -> bool override { return true; }
		auto Tick(const FMonaGeometry& Geometry, double, float) -> void override;

		std::weak_ptr<FSceneViewportPanel> ViewportPanel;
		Diagnostics::FCaptureState State;
		std::shared_ptr<FMonaRenderingDiagnostics> View;
	};
}
