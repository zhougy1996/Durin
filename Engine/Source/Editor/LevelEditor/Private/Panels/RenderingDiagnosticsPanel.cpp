#include "Panels/RenderingDiagnosticsPanel.h"

#include "Client/SceneViewport.h"
#include "Panels/SceneViewportPanel.h"
#include "RDG/RDGDiagnostics.h"
#include "Viewport/ViewportPresentation.h"
#include "Panels/MRenderingDiagnostics.h"
#include "Rendering/MonaReview.h"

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

	auto MRenderingDiagnosticsPanel::Tick(const FMonaGeometry& Geometry, double, float) -> void
	{
		auto Viewport = ViewportPanel.lock();
		if (!Viewport || !Geometry.IsArranged()) return;
		const Mona::Review::FPanelScope Timing;
		const auto Graph = Viewport->GetRenderGraphSnapshot();
		if (State.Update(Graph.Revision, Graph.bAvailable, View->TakeCaptureRequest()))
			Viewport->RequestRenderGraphCapture();
		View->Refresh(Viewport->RequestRenderStatisticsSnapshot(), GetStableEditorFrameTiming(),
			Graph, State.Pending, Viewport->IsRendering());
	}
}
