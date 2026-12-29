#include "Panels/RenderingDiagnosticsPanel.h"

#include "Client/SceneViewport.h"
#include "Panels/SceneViewportPanel.h"
#include "RDG/RDGDiagnostics.h"
#include "Viewport/ViewportPresentation.h"
#include "Panels/MRenderingDiagnostics.h"

namespace Durin::LevelEditor
{
	auto MRenderingDiagnosticsPanel::Create(const std::shared_ptr<FSceneViewportPanel>& Viewport)
		-> std::shared_ptr<MRenderingDiagnosticsPanel>
	{
		auto Panel = std::make_shared<MRenderingDiagnosticsPanel>();
		Panel->ViewportPanel = Viewport;
		Panel->View = std::make_shared<FMonaRenderingDiagnostics>();
		Panel->View->Build(*Panel);
		return Panel;
	}

	auto MRenderingDiagnosticsPanel::Tick(const FMonaGeometry& Geometry, double Now, float) -> void
	{
		auto Viewport = ViewportPanel.lock();
		if (!Viewport || !Geometry.IsArranged()) return;
		const auto Graph = Viewport->GetRenderGraphSnapshot();
		const bool CaptureChanged = Graph.Revision != State.Revision;
		if (State.Update(Graph.Revision, Graph.bAvailable, View->TakeCaptureRequest()))
			Viewport->RequestRenderGraphCapture();
		View->RefreshCapture(Graph, State.Pending, Viewport->IsRendering());
		if (View->NeedsMetrics(Now, CaptureChanged))
			View->RefreshMetrics(Now, Viewport->RequestRenderStatisticsSnapshot(), GetStableEditorFrameTiming(),
				GetStableEditorFramesPerSecond(), Graph.bAvailable ? Graph.Capture.get() : nullptr);
	}
}
