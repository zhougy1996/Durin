#include "Panels/MRenderingDiagnostics.h"

#include "Client/SceneViewport.h"
#include "EditorIcons.h"
#include "Widgets/MSearchBox.h"
#include "Panels/MPassDiagram.h"
#include "RDG/RDGDiagnostics.h"
#include "Settings/EditorSettings.h"
#include "Widgets/MSplitter.h"
#include "Widgets/MWidgetSwitcher.h"

namespace Durin::LevelEditor
{
	using namespace Diagnostics;

	namespace
	{
		auto Scroll(const std::shared_ptr<MWidget>& Content) -> std::shared_ptr<MScrollBox>
		{
			auto Box = std::make_shared<MScrollBox>();
			Box->AddChild(Content);
			return Box;
		}

		auto Text(const std::shared_ptr<MVerticalBox>& Box, std::string Value, bool Heading = false) -> void
		{
			Box->AddChild(std::make_shared<MWrappedLabel>(std::move(Value),
				Heading ? &FMonaStyles::Heading : &FMonaStyles::Label), {}, {.Padding = {4, 2, 4, 2}});
		}
	}

	auto FMonaRenderingDiagnostics::Build(MVerticalBox& Root) -> void
	{
		Root.SetName("RenderingDiagnostics");
		const auto Weak = weak_from_this();
		auto Bar = std::make_shared<MHorizontalBox>();
		Capture = MNew<MButton>({.Caption = "Capture next frame", .OnClick = [Weak] { if (auto Self = Weak.lock()) Self->Requested = true; }});
		Capture->SetName("CaptureNextFrame");
		Capture->SetStyleRole(&FMonaStyles::Primary);
		Bar->AddChild(Capture);
		Settings = MNew<MButton>({.Caption = "Display Settings...", .OnClick = [] { FEditorSettingsRegistry::Get().RequestOpen("editor.display"); }});
		Bar->AddChild(Settings, {}, {.Padding = {4, 0, 0, 0}});
		Status = std::make_shared<MEllipsisLabel>("", &FMonaStyles::Caption);
		Counts = std::make_shared<MEllipsisLabel>("", &FMonaStyles::Caption);
		Bar->AddChild(Counts, FMonaBoxSize::Fill(), {.Padding = {10, 0, 8, 0}, .Vertical = EMonaAlign::Center});
		Root.AddChild(Bar, {}, {.Padding = {6, 5, 6, 0}});
		auto Pages = std::make_shared<MHorizontalBox>();
		for (std::string_view Title : {"Overview", "Scene", "Render Graph"})
		{
			auto Tab = MNew<MButton>({.Caption = std::string(Title), .OnClick = [Weak, Target = static_cast<EPage>(Tabs.size())] {
				if (auto Self = Weak.lock()) Self->SelectPage(Target);
			}});
			Tab->SetName(FName(Title));
			Tabs.push_back(Tab);
			Pages->AddChild(Tab, {}, {.Padding = {0, 0, 6, 0}});
		}
		Pages->AddChild(Status, FMonaBoxSize::Fill(), {.Padding = {4, 0, 4, 0}, .Vertical = EMonaAlign::Center});
		Root.AddChild(Pages, {}, {.Padding = {6, 5, 6, 6}});
		GraphBody = std::make_shared<MVerticalBox>();
		GraphBody->SetCollapsed(true);
		Switcher = MNew<MWidgetSwitcher>({.Slots = {
			{OverviewPage.Body}, {ScenePage.Body}, {GraphBody, {.Padding = {4, 0, 4, 4}}}
		}});
		Root.AddChild(Switcher, FMonaBoxSize::Fill());
		auto Tools = std::make_shared<MHorizontalBox>();
		auto Mode = [&](const char* Name, const char* Id, EGraphView Target) {
			auto Button = MNew<MButton>({.Caption = Name, .OnClick = [Weak, Target] {
				if (auto Self = Weak.lock()) Self->ShowPasses(Target);
			}});
			Button->SetName(Id);
			Tools->AddChild(Button, {}, {.Padding = {0, 0, 4, 0}});
			ViewButtons.push_back(Button);
		};
		Mode("Neighbors", "PassNeighbors", EGraphView::Neighbors);
		Mode("Full graph", "PassGraph", EGraphView::Graph);
		Mode("List", "PassList", EGraphView::List);
		auto Find = MNew<MSearchBox>(MSearchBox::FArguments{}
			.SearchIcon(EditorIcon(EEditorIcon::Search))
			.ClearIcon(EditorIcon(EEditorIcon::Close))
			.HintText("Filter passes")
			.OnTextChanged([Weak](std::string_view) {
				if (auto Self = Weak.lock()) Self->RebuildPasses();
			}));
		Search = Find->GetInput();
		Search->SetName("PassFilter");
		Tools->AddChild(Find, FMonaBoxSize::Fill(), {.Padding = {8, 0, 8, 0}});
		Legend = std::make_shared<MHorizontalBox>();
		auto Key = [&](ELinkKind Kind, const char* Label) {
			Legend->AddChild(std::make_shared<MWireSample>(Kind));
			Legend->AddChild(std::make_shared<MLabel>(Label, &FMonaStyles::Caption),
				{}, {.Padding = {5, 0, 14, 0}, .Vertical = EMonaAlign::Center});
		};
		Key(ELinkKind::Data, "Data");
		Key(ELinkKind::WriteOrder, "Write order");
		Key(ELinkKind::Other, "Other");
		Legend->SetToolTipText("Data includes shader reads. Write order includes attachment loads. Other covers explicit and unclassified dependencies.");
		Tools->AddChild(Legend);
		Fit = MNew<MButton>({.Caption = "Fit", .OnClick = [Weak] {
			if (auto Self = Weak.lock(); Self && Self->Diagram) Self->Diagram->Fit();
		}});
		Fit->SetName("FitGraph");
		Fit->SetToolTipText("Fit all visible passes. Scroll to zoom, drag the background to pan, double-click a pass to frame its neighbors.");
		Tools->AddChild(Fit);
		auto Canvas = std::make_shared<MVerticalBox>();
		Canvas->AddChild(Tools, {}, {.Padding = {0, 0, 6, 6}});
		DiagramSlot = std::make_shared<MSizeBox>();
		Canvas->AddChild(DiagramSlot, FMonaBoxSize::Fill());
		auto Side = std::make_shared<MVerticalBox>();
		auto Options = std::make_shared<MHorizontalBox>();
		Options->AddChild(std::make_shared<MLabel>("Inspector", &FMonaStyles::Heading), FMonaBoxSize::Fill());
		Options->AddChild(MCheckBox::Create("Resources", false, [Weak](bool On) {
			if (auto Self = Weak.lock())
			{
				Self->Resources = On;
				Self->Inspect();
			}
		}));
		Side->AddChild(Options, {}, {.Padding = {6, 0, 6, 6}});
		Inspector = std::make_shared<MSizeBox>();
		Side->AddChild(Inspector, FMonaBoxSize::Fill(), {.Padding = {6, 0, 4, 0}});
		GraphBody->AddChild(MNew<MSplitter>(EMonaOrientation::Horizontal,
			{.Panes = {{Canvas, .72f, 240}, {Side, .28f, 160}}}), FMonaBoxSize::Fill());
		SelectPage(Page);
	}

	auto FMonaRenderingDiagnostics::SelectPage(EPage Target) -> void
	{
		if (!Switcher->SetActiveWidgetIndex(size_t(Target))) return;
		Page = Target;
		NextUpdate = 0;
		Settings->SetCollapsed(Page != EPage::Overview);
		Counts->SetCollapsed(Page != EPage::Graph);
		for (size_t I = 0; I < Tabs.size(); ++I)
			Tabs[I]->SetStyleRole(I == size_t(Page) ? &FMonaStyles::CheckedTool : &FMonaStyles::Tool);
	}

	auto FMonaRenderingDiagnostics::RefreshCapture(const FSceneViewportRenderGraphSnapshot& Graph, bool Pending, bool Rendering) -> void
	{
		const auto* Data = Graph.bAvailable ? Graph.Capture.get() : nullptr;
		Capture->SetEnabled(!Pending);
		Status->SetText(Pending ? (Rendering ? "Waiting for the next rendered frame..." : "Show the viewport to capture a frame.")
			: Data ? std::format("Captured frame graph #{}", Graph.Revision) : "Frame graph unavailable");
		if (DisplayedCapture && DisplayedCapture.get() != Data)
		{
			DisplayedCapture.reset();
			Counts->SetText("");
			Diagram.reset();
			PassList.reset();
			PassButtons.clear();
			DiagramSlot->SetContent({});
			Inspector->SetContent({});
			GraphBody->SetCollapsed(true);
		}
		if (Page == EPage::Graph && Data) ShowGraph(Graph);
	}

	auto FMonaRenderingDiagnostics::RefreshMetrics(double Now, const FSceneViewportStatisticsSnapshot& Statistics,
		const FEngineFrameTiming& Timing, float FPS, const FRDGCapture* CaptureData) -> void
	{
		NextUpdate = Now + .25;
		ShowMetrics(Page == EPage::Scene ? Scene(Statistics) : Overview(Statistics, Timing, FPS, CaptureData));
	}

	class MTimingBar final : public MLeafWidget
	{
	public:
		auto SetFraction(float Next) -> void
		{
			if (std::exchange(Fraction, Next) != Next) Invalidate(EMonaInvalidateWidgetReason::Paint);
		}

	private:
		float Fraction = 0;
		auto ComputeDesiredSize() const -> FVector2f override { return {64, 5}; }
		auto OnPaint(FMonaWindowElementList& Out, FMonaRect Bounds, FMonaRect Clip) const -> void override
		{
			const auto& Style = FMonaStyleSet::Resolve(GetStyleSet());
			Style.TableScrollBar.Track.Paint(Out, Bounds, Clip);
			Bounds.Max.x = std::lerp(Bounds.Min.x, Bounds.Max.x, Fraction);
			if (Fraction > 0) Style.InfoMark.Paint(Out, Bounds, Clip);
		}
	};

	auto FMonaRenderingDiagnostics::ShowMetrics(const FMetrics& Rows) -> void
	{
		auto& Metrics = Page == EPage::Scene ? ScenePage : OverviewPage;
		auto& Widgets = Metrics.Rows;
		if (!std::ranges::equal(Widgets, Rows, [](const auto& Widget, const FMetric& Row) {
			return Widget.Kind == Row.Kind && Widget.Label == Row.Label;
		}))
		{
			auto Body = std::make_shared<MVerticalBox>();
			auto Group = Body;
			std::shared_ptr<MHorizontalBox> Summary;
			Widgets.clear();
			for (const auto& Row : Rows)
			{
				auto& Widget = Widgets.emplace_back(Row.Label, Row.Kind);
				if (Row.Kind == EMetricKind::Section)
				{
					Group = std::make_shared<MVerticalBox>();
					Group->SetCollapsed(Metrics.Collapsed.contains(Row.Label));
					auto Title = std::make_shared<MLabel>((Group->IsCollapsed() ? "+  " : "-  ") + Row.Label, &FMonaStyles::Heading);
					auto Toggle = MNew<MButton>({
						.OnClick = [Weak = weak_from_this(), Target = Page, Group, Title, Name = Row.Label] {
							if (auto Self = Weak.lock())
							{
								auto& Closed = (Target == EPage::Scene ? Self->ScenePage : Self->OverviewPage).Collapsed;
								if (!Closed.erase(Name)) Closed.insert(Name);
								Group->SetCollapsed(Closed.contains(Name));
								Title->SetText((Group->IsCollapsed() ? "+  " : "-  ") + Name);
							}
						},
						.Content = Title, .Layout = {.Horizontal = EMonaAlign::Start}});
					Toggle->SetName(FName(Row.Label));
					Toggle->SetStyleRole(&FMonaStyles::Tool);
					Body->AddChild(Toggle, {}, {.Padding = {4, 6, 4, 0}});
					Body->AddChild(Group);
					continue;
				}
				auto Label = std::make_shared<MWrappedLabel>(Row.Label, &FMonaStyles::Caption);
				if (Row.Hint) Label->SetToolTipText(Row.Hint);
				if (Row.Kind == EMetricKind::Summary)
				{
					if (!Summary)
					{
						Summary = std::make_shared<MHorizontalBox>();
						Body->AddChild(Summary, {}, {.Padding = {6, 6, 6, 2}});
					}
					auto Cell = std::make_shared<MVerticalBox>();
					Widget.Value = std::make_shared<MWrappedLabel>("", &FMonaStyles::Heading);
					Cell->AddChild(Widget.Value);
					Cell->AddChild(Label);
					Summary->AddChild(Cell, FMonaBoxSize::Fill());
					continue;
				}
				auto Line = std::make_shared<MHorizontalBox>();
				Line->AddChild(Label, FMonaBoxSize::Fill());
				if (Row.Kind == EMetricKind::Timing)
				{
					Widget.Bar = std::make_shared<MTimingBar>();
					Widget.Bar->SetToolTipText("Fraction of the frame interval, capped at 100%. These ranges cover only part of the frame.");
					Line->AddChild(Widget.Bar, FMonaBoxSize::Fill(.8f), {.Vertical = EMonaAlign::Center});
				}
				if (Widget.Bar) Widget.Value = std::make_shared<MLabel>("");
				else Widget.Value = std::make_shared<MWrappedLabel>("");
				Line->AddChild(Widget.Value, FMonaBoxSize::Fill(Widget.Bar ? .5f : 1.f),
					{.Padding = {6, 0, 0, 0}, .Horizontal = EMonaAlign::End});
				Group->AddChild(Line, {}, {.Padding = {8, 2, 8, 2}});
			}
			Metrics.Body->SetContent(Scroll(Body));
		}
		for (size_t I = 0; I < Rows.size(); ++I)
		{
			auto& Widget = Widgets[I];
			if (Widget.Value) Widget.Value->SetText(Rows[I].Value);
			if (Widget.Bar) Widget.Bar->SetFraction(Rows[I].Fraction);
		}
	}

	auto FMonaRenderingDiagnostics::ShowGraph(const FSceneViewportRenderGraphSnapshot& Graph) -> void
	{
		const auto& Data = *Graph.Capture;
		if (DisplayedCapture == Graph.Capture) return;
		DisplayedCapture = Graph.Capture;
		Counts->SetText(std::format("{} passes  |  {} resources  |  {} dependencies",
			Data.Passes.size(), Data.Resources.size(), Data.Dependencies.size()));
		RebuildPasses();
		GraphBody->SetCollapsed(false);
	}

	auto FMonaRenderingDiagnostics::RebuildPasses() -> void
	{
		if (!DisplayedCapture) return;
		Diagram = std::make_shared<MPassDiagram>(DisplayedCapture, Search->GetCurrentText());
		Diagram->OnFocusRequested = [Weak = weak_from_this(), Source = std::weak_ptr(Diagram)] {
			if (auto Self = Weak.lock(); Self && Self->Diagram == Source.lock()) Self->ShowPasses(EGraphView::Neighbors);
		};
		Diagram->OnSelectionChanged = [Weak = weak_from_this(), Source = std::weak_ptr(Diagram)] {
			if (auto Self = Weak.lock(); Self && Self->Diagram == Source.lock() && !Self->Resources) Self->Inspect();
		};
		ShowPasses(GraphView);
		Inspect();
	}

	auto FMonaRenderingDiagnostics::ShowPasses(EGraphView Target) -> void
	{
		GraphView = Target;
		PassList.reset();
		PassButtons.clear();
		for (size_t I = 0; I < ViewButtons.size(); ++I)
			ViewButtons[I]->SetStyleRole(I == size_t(Target) ? &FMonaStyles::CheckedTool : &FMonaStyles::Tool);
		Legend->SetCollapsed(Target == EGraphView::List);
		Fit->SetEnabled(Target != EGraphView::List && Diagram && Diagram->Selection().has_value());
		if (!Diagram || !Diagram->Selection())
		{
			DiagramSlot->SetContent(std::make_shared<MLabel>("No passes match the filter."));
			return;
		}
		if (Target != EGraphView::List)
		{
			Diagram->SetFocusDependencies(Target == EGraphView::Neighbors);
			DiagramSlot->SetContent(Diagram);
			return;
		}
		PassList = std::make_shared<MScrollBox>();
		const auto& Projection = Diagram->Projection;
		for (auto Index : Projection.Passes)
		{
			const auto Row = Projection.Rows[Index];
			const auto& Pass = DisplayedCapture->Passes[Index];
			auto Line = std::make_shared<MHorizontalBox>();
			Line->AddChild(std::make_shared<MEllipsisLabel>(Pass.Name,
				Projection.Matches[Index] ? &FMonaStyles::Label : &FMonaStyles::Caption), FMonaBoxSize::Fill());
			Line->AddChild(std::make_shared<MLabel>(PassTypeLabel(Pass.Type), &FMonaStyles::Caption));
			auto Button = MNew<MButton>({.OnClick = Navigate(Row), .Content = Line, .Layout = {.Padding = {6, 2, 6, 2}}});
			Button->SetStyleRole(Diagram->Selection() == Row ? &FMonaStyles::CheckedTool : &FMonaStyles::Tool);
			Button->SetToolTipText(Diagram->Tips[Row]);
			PassButtons.push_back(Button);
			PassList->AddChild(Button);
		}
		PassList->RevealRow(*Diagram->Selection());
		DiagramSlot->SetContent(PassList);
	}

	auto FMonaRenderingDiagnostics::Navigate(size_t Row) -> std::function<void()>
	{
		return [Weak = weak_from_this(), Source = std::weak_ptr(Diagram), Row] {
			auto Canvas = Source.lock();
			auto Self = Weak.lock();
			if (!Canvas || !Self || Self->Diagram != Canvas) return;
			if (Self->PassList)
			{
				Self->PassButtons[*Canvas->Selection()]->SetStyleRole(&FMonaStyles::Tool);
				Self->PassButtons[Row]->SetStyleRole(&FMonaStyles::CheckedTool);
				Self->PassList->RevealRow(Row);
			}
			Canvas->Select(Row, true);
		};
	}

	auto FMonaRenderingDiagnostics::Inspect() -> void
	{
		if (!DisplayedCapture) return;
		const auto& Graph = *DisplayedCapture;
		const auto Selected = Diagram->Selection();
		auto Body = std::make_shared<MVerticalBox>();
		if (Resources)
		{
			Text(Body, "Resources", true);
			for (const auto& Resource : Graph.Resources)
			{
				Text(Body, Resource.Name, true);
				auto Shape = Resource.Kind == ERDGResourceKind::Texture
					? std::format("Texture {} x {}", Resource.TextureExtent.x, Resource.TextureExtent.y)
					: std::format("Buffer {} bytes", Resource.BufferSize);
				Text(Body, std::format("{}  |  {}", Shape, Resource.AllocationDisposition));
			}
		}
		else if (Selected)
		{
			const auto& Pass = Graph.Passes[Diagram->PassIndex(*Selected)];
			Text(Body, Pass.Name, true);
			Text(Body, std::format("Declaration {} | {}", Pass.DeclarationIndex, PassTypeLabel(Pass.Type)));
			for (const auto& Edge : Diagram->Projection.Links)
			{
				const bool Incoming = Edge.To == Selected;
				if (!Incoming && Edge.From != Selected) continue;
				const auto Row = Incoming ? Edge.From : Edge.To;
				const auto& Neighbor = Graph.Passes[Diagram->PassIndex(Row)];
				auto Name = std::format("{}  {}", Incoming ? "From" : "To", Neighbor.Name);
				auto Label = std::make_shared<MVerticalBox>();
				Label->AddChild(std::make_shared<MEllipsisLabel>(Name));
				const auto First = Edge.Reasons.find('\n');
				auto Reason = Edge.Reasons.substr(0, First);
				if (First != std::string::npos) Reason += " …";
				Label->AddChild(std::make_shared<MEllipsisLabel>(Reason, &FMonaStyles::Caption),
					{}, {.Padding = {16, 0, 0, 0}});
				auto Link = MNew<MButton>({.OnClick = Navigate(Row), .Content = Label,
					.Layout = {.Padding = {4, 2, 4, 2}}});
				Link->SetStyleRole(&FMonaStyles::Tool);
				Link->SetToolTipText(Name + "\n" + Edge.Reasons);
				Body->AddChild(Link);
			}
			for (const auto Use : {ERDGUse::Read, ERDGUse::ReadWrite, ERDGUse::Write})
			{
				bool Heading = true;
				for (const auto& Field : Graph.Parameters)
				{
					if (Field.PassDeclarationIndex != Pass.DeclarationIndex || Field.Use != Use ||
						!Field.bPresent || Field.ResourceId >= Graph.Resources.size()) continue;
					if (Heading) Text(Body, Use == ERDGUse::Read ? "Inputs" : Use == ERDGUse::Write ? "Outputs" : "Inputs / Outputs", true);
					Heading = false;
					const auto& Resource = Graph.Resources[Field.ResourceId];
					Text(Body, Resource.Name, true);
					Text(Body, DescribeUse(Field, Resource));
					if (!Field.FieldPath.empty()) Text(Body, Field.FieldPath);
				}
			}
		}
		Inspector->SetContent(Scroll(Body));
	}
}
