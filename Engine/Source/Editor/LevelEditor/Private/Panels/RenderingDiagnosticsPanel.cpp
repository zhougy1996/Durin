#include "Panels/RenderingDiagnosticsPanel.h"

#include "Client/SceneViewport.h"
#include "Panels/SceneViewportPanel.h"
#include "RDG/RDGDiagnostics.h"
#include "Viewport/ViewportPresentation.h"
#include "Panels/MRenderingDiagnostics.h"

namespace Durin::LevelEditor
{
	FRenderingDiagnosticsPanel::FRenderingDiagnosticsPanel(
		FSceneViewportPanel& InViewportPanel)
		: ViewportPanel(InViewportPanel)
	{
	}

	auto FRenderingDiagnosticsPanel::Content() -> std::shared_ptr<MWidget>
	{
		if (!View) View = std::make_shared<FMonaRenderingDiagnostics>();
		return View->Build();
	}

	auto FRenderingDiagnosticsPanel::Refresh() -> void
	{
		if (!View || !View->IsVisible()) return;
		const auto Graph = ViewportPanel.GetRenderGraphSnapshot();
		if (State.Update(Graph.Revision, Graph.bAvailable, View->TakeCaptureRequest()))
			ViewportPanel.RequestRenderGraphCapture();
		View->Refresh(ViewportPanel.RequestRenderStatisticsSnapshot(), GetStableEditorFrameTiming(),
			Graph, State.Pending, ViewportPanel.IsRendering());
	}
} // namespace Durin::LevelEditor
