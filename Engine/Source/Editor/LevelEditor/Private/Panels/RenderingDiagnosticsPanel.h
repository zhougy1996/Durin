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
		struct FArguments { std::weak_ptr<FSceneViewportPanel> Viewport; };
		auto Construct(FArguments Args) -> void;

	private:
		auto CanTick() const -> bool override { return true; }
		auto Tick(const FMonaGeometry& Geometry, double, float) -> void override;

		std::weak_ptr<FSceneViewportPanel> ViewportPanel;
		Diagnostics::FCaptureState State;
		std::shared_ptr<FMonaRenderingDiagnostics> View;
	};
}
