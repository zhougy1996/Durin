#pragma once

#include "CoreMinimal.h"
#include "Panels/RenderingDiagnostics.h"
#include "Widgets/MControls.h"

namespace Durin
{
	struct FSceneViewportRenderGraphSnapshot;
	class MWidgetSwitcher;
}

namespace Durin::LevelEditor
{
	class MPassDiagram;

	class FMonaRenderingDiagnostics : public std::enable_shared_from_this<FMonaRenderingDiagnostics>
	{
	public:
		auto Build(MVerticalBox& Root) -> void;
		auto TakeCaptureRequest() -> bool { return std::exchange(Requested, false); }
		auto Refresh(const FSceneViewportStatisticsSnapshot& Statistics, const FEngineFrameTiming& Timing,
			const FSceneViewportRenderGraphSnapshot& Graph, bool Pending, bool Rendering) -> void;

	private:
		enum class EPage { Overview, Scene, Graph };
		auto ShowMetrics(const Diagnostics::FMetrics& Rows) -> void;
		auto SelectPage(EPage Target) -> void;
		auto ShowGraph(const FSceneViewportRenderGraphSnapshot& Graph) -> void;
		auto RebuildPasses() -> void;
		auto Inspect() -> void;

		EPage Page = EPage::Overview;
		bool Requested = false, Focus = true, Resources = false;
		std::vector<std::shared_ptr<MButton>> Tabs;
		std::shared_ptr<MButton> Capture, Settings;
		std::shared_ptr<MWrappedLabel> Status, Counts;
		std::shared_ptr<MWidgetSwitcher> Switcher;
		struct FMetricPage
		{
			std::shared_ptr<MSizeBox> Body = std::make_shared<MSizeBox>();
			std::vector<std::shared_ptr<MLabel>> Labels, Values;
		};
		FMetricPage OverviewPage, ScenePage;
		std::shared_ptr<MSizeBox> DiagramSlot, Inspector;
		std::shared_ptr<MVerticalBox> GraphBody;
		std::shared_ptr<MEditableText> Search;
		std::shared_ptr<MPassDiagram> Diagram;
		std::shared_ptr<const FRDGCapture> DisplayedCapture;
	};
}
