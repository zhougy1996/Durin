#pragma once

#include "CoreMinimal.h"

#include "Panels/LevelEditorPanel.h"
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
	class FRenderingDiagnosticsPanel final : public ILevelEditorPanel
	{
	public:
		explicit FRenderingDiagnosticsPanel(FSceneViewportPanel& InViewportPanel);

		auto GetWindowName() const -> const char* override
		{
			return "Rendering Diagnostics";
		}
		auto Draw(FLevelEditorContext& Context) -> void override;

		auto Content() -> std::shared_ptr<MWidget>;
		auto UpdateRetained() -> void;

	private:
		auto DrawRenderGraph(const FRDGCapture* Capture) -> void;

		FSceneViewportPanel& ViewportPanel;
		Diagnostics::FCaptureState State;
		std::shared_ptr<FMonaRenderingDiagnostics> Retained;
		int32 SelectedPass = -1;
		bool bFocusDependencies = true;
		float RenderGraphSidebarRatio = 0.27f;
		std::array<char, 128> PassFilter{};
	};
} // namespace Durin::LevelEditor
