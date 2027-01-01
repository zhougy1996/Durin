#pragma once

#include "CoreMinimal.h"
#include "Panels/RenderingDiagnostics.h"
#include "Widgets/MButton.h"
#include "Widgets/MCheckBox.h"
#include "Widgets/MLabel.h"
#include "Widgets/MScrollBox.h"

namespace Durin
{
	struct FSceneViewportRenderGraphSnapshot;
	class MWidgetSwitcher;
	class MTabButton;
	class MSearchBox;
}

namespace Durin::LevelEditor
{
	class MPassDiagram;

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
		enum class EGraphView { Neighbors, Graph, Passes, Resources };
		auto ShowMetrics(const Diagnostics::FMetrics& Rows) -> void;
		auto SelectPage(EPage Target) -> void;
		auto ShowGraph(const FSceneViewportRenderGraphSnapshot& Graph) -> void;
		auto RebuildPasses(bool OnlyData, std::optional<size_t> Selection) -> void;
		auto ShowView(EGraphView Target, bool Reset = false) -> void;
		auto Navigate(size_t PassIndex) -> std::function<void()>;
		auto SelectRow(size_t Row) -> void;
		auto BrowseResources() -> void;
		auto InspectPass() -> void;
		auto InspectResource(uint32 Id) -> void;
		auto ResourceTip(uint32 Id) const -> std::string;
		auto OpenResource(uint32 Id) -> std::function<void()>;
		auto Section(const std::shared_ptr<MVerticalBox>& Parent, std::string Name, std::optional<size_t> Count = {},
			std::optional<Diagnostics::FResourcePorts> Role = {}) -> std::shared_ptr<MVerticalBox>;

		double NextUpdate = 0;
		std::array<std::unordered_set<std::string>, 3> Collapsed;
		EPage Page = EPage::Overview;
		std::optional<uint32> SelectedResource;
		EGraphView GraphView = EGraphView::Neighbors;
		bool Requested = false;
		std::vector<std::shared_ptr<MTabButton>> Tabs;
		std::shared_ptr<MButton> Capture, Settings, Fit;
		std::vector<std::shared_ptr<MButton>> ViewButtons;
		std::shared_ptr<MEllipsisLabel> Status, Counts;
		std::shared_ptr<MWidgetSwitcher> Switcher;
		struct FMetricPage
		{
			std::shared_ptr<MSizeBox> Body = MNew<MSizeBox>({});
			struct FRow
			{
				std::string Label;
				Diagnostics::EMetricKind Kind;
				std::shared_ptr<MLabel> Value;
			};
			std::vector<FRow> Rows;
			bool Wide = false;
		};
		FMetricPage OverviewPage, ScenePage;
		std::shared_ptr<MCheckBox> DataOnly;
		std::shared_ptr<MHorizontalBox> Legend;
		std::shared_ptr<MSizeBox> DiagramSlot, Inspector;
		std::shared_ptr<MVerticalBox> GraphBody;
		std::shared_ptr<MSearchBox> Search, ResourceSearch;
		std::shared_ptr<MPassDiagram> Diagram;
		std::shared_ptr<MScrollBox> BrowserList;
		std::optional<size_t> ActiveRow;
		std::vector<std::shared_ptr<MButton>> ListButtons;
		std::shared_ptr<const FRDGCapture> DisplayedCapture;
	};
}
