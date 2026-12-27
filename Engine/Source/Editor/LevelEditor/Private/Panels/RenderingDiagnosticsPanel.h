#pragma once

#include "CoreMinimal.h"

#include "Panels/RenderingDiagnostics.h"

namespace Durin
{
	class MWidget;
}

namespace Durin::LevelEditor
{
	class FSceneViewportPanel;
	class FMonaRenderingDiagnostics;

	// Presents bounded viewport telemetry and explicit frame-graph captures.
	class FRenderingDiagnosticsPanel final
	{
	public:
		explicit FRenderingDiagnosticsPanel(FSceneViewportPanel& InViewportPanel);

		auto Content() -> std::shared_ptr<MWidget>;
		auto Refresh() -> void;

	private:
		FSceneViewportPanel& ViewportPanel;
		Diagnostics::FCaptureState State;
		std::shared_ptr<FMonaRenderingDiagnostics> View;
	};
} // namespace Durin::LevelEditor
