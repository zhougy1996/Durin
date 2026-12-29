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
	class MTimingBar;

	class FMonaRenderingDiagnostics : public std::enable_shared_from_this<FMonaRenderingDiagnostics>
	{
	public:
		auto Build(MVerticalBox& Root) -> void;
		auto TakeCaptureRequest() -> bool { return std::exchange(Requested, false); }
		auto RefreshCapture(const FSceneViewportRenderGraphSnapshot& Graph, bool Pending, bool Rendering) -> void;
		auto NeedsMetrics(double Now, bool CaptureChanged = false) const -> bool
		{
			return Page != EPage::Graph && (Now >= NextUpdate || (Page == EPage::Overview && CaptureChanged));
		}
		auto RefreshMetrics(double Now, const FSceneViewportStatisticsSnapshot& Statistics, const FEngineFrameTiming& Timing,
			float FPS, const FRDGCapture* CaptureData) -> void;

	private:
		enum class EPage { Overview, Scene, Graph };
		enum class EGraphView { Neighbors, Graph, List };
		auto ShowMetrics(const Diagnostics::FMetrics& Rows) -> void;
		auto SelectPage(EPage Target) -> void;
		auto ShowGraph(const FSceneViewportRenderGraphSnapshot& Graph) -> void;
		auto RebuildPasses() -> void;
		auto ShowPasses(EGraphView Target) -> void;
		auto Navigate(size_t Row) -> std::function<void()>;
		auto Inspect() -> void;

		double NextUpdate = 0;
		EPage Page = EPage::Overview;
		EGraphView GraphView = EGraphView::Neighbors;
		bool Requested = false, Resources = false;
		std::vector<std::shared_ptr<MButton>> Tabs;
		std::shared_ptr<MButton> Capture, Settings, Fit;
		std::vector<std::shared_ptr<MButton>> ViewButtons;
		std::shared_ptr<MEllipsisLabel> Status, Counts;
		std::shared_ptr<MWidgetSwitcher> Switcher;
		struct FMetricPage
		{
			std::shared_ptr<MSizeBox> Body = std::make_shared<MSizeBox>();
			struct FRow
			{
				std::string Label;
				Diagnostics::EMetricKind Kind;
				std::shared_ptr<MLabel> Value;
				std::shared_ptr<MTimingBar> Bar;
			};
			std::vector<FRow> Rows;
			std::unordered_set<std::string> Collapsed;
		};
		FMetricPage OverviewPage, ScenePage;
		std::shared_ptr<MHorizontalBox> Legend;
		std::shared_ptr<MSizeBox> DiagramSlot, Inspector;
		std::shared_ptr<MVerticalBox> GraphBody;
		std::shared_ptr<MEditableText> Search;
		std::shared_ptr<MPassDiagram> Diagram;
		std::shared_ptr<MScrollBox> PassList;
		std::vector<std::shared_ptr<MButton>> PassButtons;
		std::shared_ptr<const FRDGCapture> DisplayedCapture;
	};
}
