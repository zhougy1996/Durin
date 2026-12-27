#pragma once

#include "CoreMinimal.h"
#include "Panels/RenderingDiagnostics.h"
#include "Widgets/MControls.h"

namespace Durin::LevelEditor
{
	class MPassDiagram;

	class FMonaRenderingDiagnostics : public std::enable_shared_from_this<FMonaRenderingDiagnostics>
	{
	public:
		auto Build() -> std::shared_ptr<MWidget>;
		auto IsVisible() const -> bool;
		auto TakeCaptureRequest() -> bool { return std::exchange(Requested, false); }
		auto Refresh(const FSceneViewportStatisticsSnapshot& Statistics, const FEngineFrameTiming& Timing,
			const FSceneViewportRenderGraphSnapshot& Graph, bool Pending, bool Rendering) -> void;

	private:
		enum class EPage { Overview, Scene, Graph };
		auto ShowMetrics(const Diagnostics::FMetrics& Rows) -> void;
		auto ShowGraph(const FSceneViewportRenderGraphSnapshot& Graph) -> void;
		auto RebuildPasses(const FRDGCapture& Graph) -> void;
		auto Inspect(const FRDGCapture& Graph) -> void;

		EPage Page = EPage::Overview;
		bool Requested = false, Focus = true, Resources = false;
		std::shared_ptr<MVerticalBox> Root;
		std::vector<std::shared_ptr<MButton>> Tabs;
		std::shared_ptr<MButton> Capture, Settings;
		std::shared_ptr<MWrappedLabel> Status, Counts;
		std::shared_ptr<MSizeBox> Metrics, DiagramSlot, Inspector;
		std::shared_ptr<MVerticalBox> GraphBody;
		std::vector<std::shared_ptr<MLabel>> Labels, Values;
		std::shared_ptr<MEditableText> Search;
		std::string Filter, AppliedFilter;
		std::shared_ptr<MPassDiagram> Diagram;
		std::optional<size_t> Selected, Inspected;
		std::optional<uint64> DisplayedRevision;
		bool ShowingResources = false;
	};
}
