#include "Panels/MRenderingDiagnostics.h"

#include "Client/SceneViewport.h"
#include "Docking/MTabButton.h"
#include "EditorIcons.h"
#include "EditorToolbar.h"
#include "Misc/StringHelper.h"
#include "PixelFormat.h"
#include "Widgets/MSearchBox.h"
#include "Panels/MPassDiagram.h"
#include "RDG/RDGDiagnostics.h"
#include "Settings/EditorSettings.h"
#include "Styling/MonaBrush.h"
#include "Widgets/MSplitter.h"
#include "Widgets/MWidgetSwitcher.h"

namespace Durin::LevelEditor
{
	using namespace Diagnostics;

	namespace
	{
		class MGraphBody final : public MVerticalBox
		{
		public:
			std::function<bool()> ClearResource;
			auto OnInput(const FMonaInput& Event) -> FMonaReply override
			{
				return {.bHandled = Event.IsCancel() && ClearResource()};
			}
		};

		auto Scroll(const std::shared_ptr<MWidget>& Content) -> std::shared_ptr<MScrollBox>
		{
			auto Box = std::make_shared<MScrollBox>();
			Box->AddChild(Content);
			return Box;
		}

		// Keep the page marker against the content, below the tab label.
		class MPageTab final : public MTabButton
		{
		public:
			using MTabButton::MTabButton;

			static auto Create(const char* Title, std::function<void()> Select) -> std::shared_ptr<MPageTab>
			{
				auto Tab = std::make_shared<MPageTab>(std::move(Select));
				Tab->SetName(FName(Title));
				Tab->SetContent(std::make_shared<MLabel>(Title), {.Padding = {12, 5, 12, 5}, .Horizontal = EMonaAlign::Center});
				return Tab;
			}

		private:
			auto OnPaint(FMonaWindowElementList& Out, FMonaRect Bounds, FMonaRect Clip) const -> void override
			{
				MPressable::OnPaint(Out, Bounds, Clip);
				if (IsForeground()) FMonaStyleSet::Resolve(GetStyleSet()).Dock.Active.PaintBottom(Out, Bounds, Clip);
			}
		};

		auto Item(const std::string& Name, std::string Detail, std::function<void()> Click) -> std::shared_ptr<MButton>
		{
			auto Group = std::make_shared<MVerticalBox>();
			auto Title = std::make_shared<MEllipsisLabel>(Name);
			Title->SetMiddleEllipsis(true, '.');
			Group->AddChild(Title);
			if (!Detail.empty()) Group->AddChild(std::make_shared<MEllipsisLabel>(std::move(Detail), &FMonaStyles::Caption));
			auto Button = MNew<MButton>({.OnClick = std::move(Click), .Content = Group, .Layout = {.Padding = {10, 4, 6, 4}}});
			Button->SetStyleRole(&FMonaStyles::Tool);
			return Button;
		}

		auto ResourceSummary(const FRDGResourceCapture& Resource) -> std::string
		{
			if (Resource.Kind == ERDGResourceKind::Buffer) return std::format("Buffer  ·  {} bytes", Resource.BufferSize);
			return std::format("Texture  ·  {} × {}  ·  {}", Resource.TextureExtent.x, Resource.TextureExtent.y,
				GetPixelFormatInfo(Resource.TextureFormat).Name);
		}

		auto Heading(const std::shared_ptr<MVerticalBox>& Body, const std::string& Title, std::string Detail) -> void
		{
			Body->AddChild(std::make_shared<MWrappedLabel>(Title, &FMonaStyles::Heading), {}, {.Padding = {6, 4, 6, 0}});
			Body->AddChild(std::make_shared<MWrappedLabel>(std::move(Detail), &FMonaStyles::Caption), {}, {.Padding = {6, 0, 6, 4}});
		}
	}

	auto FMonaRenderingDiagnostics::Build(MVerticalBox& Root) -> void
	{
		Root.SetName("RenderingDiagnostics");
		Collapsed[size_t(EPage::Graph)].insert("Binding details");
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
		auto Pages = std::make_shared<MEditorStrip>(&FMonaStyles::MenuBar);
		for (const char* Title : {"Overview", "Scene", "Render Graph"})
		{
			auto Tab = MPageTab::Create(Title, [Weak, Target = static_cast<EPage>(Tabs.size())] {
				if (auto Self = Weak.lock()) Self->SelectPage(Target);
			});
			Tabs.push_back(Tab);
			Pages->AddChild(Tab);
		}
		Pages->AddChild(Status, FMonaBoxSize::Fill(), {.Padding = {4, 0, 4, 0}, .Vertical = EMonaAlign::Center});
		Root.AddChild(Pages, {}, {.Padding = {6, 5, 6, 6}});
		auto Graph = std::make_shared<MGraphBody>();
		Graph->ClearResource = [Weak] {
			auto Self = Weak.lock();
			if (!Self || !Self->SelectedResource) return false;
			Self->SelectedResource.reset();
			Self->ShowView(Self->GraphView);
			return true;
		};
		GraphBody = Graph;
		GraphBody->SetCollapsed(true);
		Switcher = MNew<MWidgetSwitcher>({.Slots = {
			{OverviewPage.Body}, {ScenePage.Body}, {GraphBody, {.Padding = {4, 0, 4, 4}}}
		}});
		Root.AddChild(Switcher, FMonaBoxSize::Fill());
		auto Tools = std::make_shared<MHorizontalBox>();
		auto Modes = std::make_shared<MEditorStrip>(&FMonaStyles::MenuBar);
		Tools->AddChild(Modes);
		auto Mode = [&](const char* Name, const char* Id, EGraphView Target) {
			auto Button = MNew<MButton>({.Caption = Name, .OnClick = [Weak, Target] {
				if (auto Self = Weak.lock()) Self->ShowView(Target);
			}});
			Button->SetName(Id);
			if (!ViewButtons.empty()) Modes->AddChild(std::make_shared<MEditorDivider>(), {}, {.Vertical = EMonaAlign::Center});
			Modes->AddChild(Button, {}, {.Padding = {2, 2, 2, 2}});
			ViewButtons.push_back(Button);
		};
		Mode("Neighbors", "PassNeighbors", EGraphView::Neighbors);
		Mode("Full graph", "PassGraph", EGraphView::Graph);
		Mode("Passes", "PassList", EGraphView::Passes);
		Mode("Resources", "Resources", EGraphView::Resources);
		auto Filter = [&](const char* Hint, const char* Name) {
			auto Box = MNew<MSearchBox>(MSearchBox::FArguments{}
				.SearchIcon(EditorIcon(EEditorIcon::Search))
				.ClearIcon(EditorIcon(EEditorIcon::Close))
				.HintText(Hint)
				.OnTextChanged([Weak](std::string_view) {
					if (auto Self = Weak.lock(); Self && Self->DisplayedCapture)
						Self->ShowView(Self->GraphView, Self->GraphView != EGraphView::Resources);
				}));
			Box->GetInput()->SetName(Name);
			Tools->AddChild(Box, FMonaBoxSize::Fill(), {.Padding = {8, 0, 8, 0}});
			return Box;
		};
		Search = Filter("Filter passes", "PassFilter");
		ResourceSearch = Filter("Filter resources", "ResourceFilter");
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
		DataOnly = MCheckBox::Create("Data only", false, [Weak](bool On) {
			if (auto Self = Weak.lock())
			{
				Self->DataOnly->SetChecked(On);
				Self->ShowView(EGraphView::Graph);
			}
		});
		DataOnly->SetName("PassDataOnly");
		DataOnly->SetToolTipText("Keep all passes and show only data dependencies. Hide write order and other links.");
		Tools->AddChild(DataOnly, {}, {.Padding = {0, 0, 10, 0}});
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
		Side->AddChild(std::make_shared<MLabel>("Inspector", &FMonaStyles::Heading), {}, {.Padding = {10, 3, 6, 6}});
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
			Tabs[I]->SetForeground(I == size_t(Page));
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
			SelectedResource.reset();
			Counts->SetText("");
			Diagram.reset();
			BrowserList.reset();
			ListButtons.clear();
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

	auto FMonaRenderingDiagnostics::Section(const std::shared_ptr<MVerticalBox>& Parent, std::string Name, std::optional<size_t> Count,
		std::optional<ERDGUse> Role) -> std::shared_ptr<MVerticalBox>
	{
		auto Group = std::make_shared<MVerticalBox>();
		auto Header = std::make_shared<MEditorStrip>(&FMonaStyles::MenuBar);
		auto Arrow = std::make_shared<MSizeBox>();
		Header->AddChild(Arrow, {}, {.Padding = {4, 0, 4, 0}, .Vertical = EMonaAlign::Center});
		if (Role)
			Header->AddChild(std::make_shared<MImage>(FMonaBrush::Solid(MPassDiagram::AccessColor(*Role), {9, 9})),
				{}, {.Padding = {0, 0, 6, 0}, .Vertical = EMonaAlign::Center});
		Header->AddChild(std::make_shared<MLabel>(Name, &FMonaStyles::Heading), FMonaBoxSize::Fill(),
			{.Padding = {0, 4, 0, 4}});
		if (Count) Header->AddChild(std::make_shared<MLabel>(std::to_string(*Count), &FMonaStyles::Caption),
			{}, {.Padding = {4, 0, 10, 0}, .Vertical = EMonaAlign::Center});
		auto Apply = [Group, Arrow](bool Closed) {
			Group->SetCollapsed(Closed);
			Arrow->SetContent(std::make_shared<MEditorIcon>(Closed ? EEditorIcon::Expand : EEditorIcon::Collapse));
		};
		Apply(Collapsed[size_t(Page)].contains(Name));
		auto Toggle = MNew<MButton>({.OnClick = [Weak = weak_from_this(), Target = Page, Apply, Name] {
			if (auto Self = Weak.lock())
			{
				auto& Closed = Self->Collapsed[size_t(Target)];
				if (!Closed.erase(Name)) Closed.insert(Name);
				Apply(Closed.contains(Name));
			}
		}, .Content = Header});
		Toggle->SetName(FName(Name));
		Toggle->SetStyleRole(&FMonaStyles::Tool);
		Parent->AddChild(Toggle, {}, {.Padding = {0, 6, 0, 2}});
		Parent->AddChild(Group);
		return Group;
	}

	auto FMonaRenderingDiagnostics::ShowMetrics(const FMetrics& Rows) -> void
	{
		auto& Metrics = Page == EPage::Scene ? ScenePage : OverviewPage;
		auto& Widgets = Metrics.Rows;
		const bool Wide = Metrics.Body->GetArrangedGeometry().GetLocalSize().x >= 860;
		if (Wide != Metrics.Wide || !std::ranges::equal(Widgets, Rows, [](const auto& Widget, const FMetric& Row) {
			return Widget.Kind == Row.Kind && Widget.Label == Row.Label;
		}))
		{
			auto Body = std::make_shared<MVerticalBox>();
			Metrics.Wide = Wide;
			auto Group = Body;
			auto Column = Body;
			size_t SectionIndex = 0;
			const size_t LeftCount = (std::ranges::count(Rows, EMetricKind::Section, &FMetric::Kind) + 1) / 2;
			std::shared_ptr<MHorizontalBox> Columns;
			std::shared_ptr<MHorizontalBox> Summary;
			Widgets.clear();
			for (const auto& Row : Rows)
			{
				auto& Widget = Widgets.emplace_back(Row.Label, Row.Kind);
				if (Row.Kind == EMetricKind::Section)
				{
					if (Wide && !Columns)
					{
						Columns = std::make_shared<MHorizontalBox>();
						Body->AddChild(Columns);
					}
					if (Wide && (SectionIndex == 0 || SectionIndex == LeftCount))
					{
						Column = std::make_shared<MVerticalBox>();
						Columns->AddChild(Column, FMonaBoxSize::Fill(), {.Padding = {6, 0, 6, 0}});
					}
					++SectionIndex;
					Group = Section(Column, Row.Label);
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
					Widget.Value = std::make_shared<MLabel>("", &FMonaStyles::Heading);
					Cell->AddChild(Widget.Value);
					Cell->AddChild(Label);
					Summary->AddChild(Cell, FMonaBoxSize::Fill());
					continue;
				}
				auto Line = std::make_shared<MHorizontalBox>();
				Line->AddChild(Label, FMonaBoxSize::Fill());
				Widget.Value = std::make_shared<MEllipsisLabel>("", &FMonaStyles::Label, EMonaAlign::End, 0.f);
				Line->AddChild(Widget.Value, FMonaBoxSize::Fill(), {.Padding = {6, 0, 0, 0}, .Vertical = EMonaAlign::Center});
				Group->AddChild(Line, {}, {.Padding = {8, 2, 8, 2}});
			}
			Metrics.Body->SetContent(Scroll(Body));
		}
		for (size_t I = 0; I < Rows.size(); ++I)
		{
			auto& Widget = Widgets[I];
			if (Widget.Value) Widget.Value->SetText(Rows[I].Value);
		}
	}

	auto FMonaRenderingDiagnostics::ShowGraph(const FSceneViewportRenderGraphSnapshot& Graph) -> void
	{
		const auto& Data = *Graph.Capture;
		if (DisplayedCapture == Graph.Capture) return;
		DisplayedCapture = Graph.Capture;
		Counts->SetText(std::format("{} passes  |  {} resources  |  {} dependencies",
			Data.Passes.size(), Data.Resources.size(), Data.Dependencies.size()));
		ShowView(GraphView, true);
		GraphBody->SetCollapsed(false);
	}

	auto FMonaRenderingDiagnostics::RebuildPasses(bool OnlyData, std::optional<size_t> Selection) -> void
	{
		if (!DisplayedCapture) return;
		Diagram = std::make_shared<MPassDiagram>(DisplayedCapture, Search->GetInput()->GetCurrentText(), OnlyData);
		if (Selection) Diagram->Select(*Selection, true);
		Diagram->OnFocusRequested = [Weak = weak_from_this(), Source = std::weak_ptr(Diagram)] {
			if (auto Self = Weak.lock(); Self && Self->Diagram == Source.lock()) Self->ShowView(EGraphView::Neighbors);
		};
		Diagram->OnPassSelected = [Weak = weak_from_this(), Source = std::weak_ptr(Diagram)] {
			if (auto Self = Weak.lock(); Self && Self->Diagram == Source.lock()) Self->InspectPass();
		};
	}

	auto FMonaRenderingDiagnostics::ShowView(EGraphView Target, bool Reset) -> void
	{
		const bool Catalog = Target == EGraphView::Resources;
		const bool Canvas = Target == EGraphView::Neighbors || Target == EGraphView::Graph;
		const bool EnterGraph = Target == EGraphView::Graph && GraphView != Target;
		GraphView = Target;
		if (EnterGraph && SelectedResource && !Search->GetInput()->GetCurrentText().empty())
		{
			// A previous pass search must not hide resource users on entry.
			Search->GetInput()->ResetText("");
			return;
		}
		BrowserList.reset();
		ActiveRow.reset();
		ListButtons.clear();
		for (size_t I = 0; I < ViewButtons.size(); ++I)
			ViewButtons[I]->SetStyleRole(I == size_t(Target) ? &FMonaStyles::CheckedTool : &FMonaStyles::Tool);
		Search->SetCollapsed(Catalog);
		ResourceSearch->SetCollapsed(!Catalog);
		Fit->SetCollapsed(!Canvas);
		DataOnly->SetCollapsed(Target != EGraphView::Graph);
		const bool OnlyData = Target == EGraphView::Graph && DataOnly->IsChecked();
		Legend->SetCollapsed(!Canvas || OnlyData);
		if (Reset || !Diagram || Diagram->Projection.DataOnly != OnlyData)
			RebuildPasses(OnlyData, Reset || !Diagram ? std::nullopt : Diagram->Selection());
		if (!Diagram) return;
		if (Canvas) Diagram->SetFocusDependencies(Target == EGraphView::Neighbors);
		if (SelectedResource) InspectResource(*SelectedResource);
		else InspectPass();
		if (Catalog) return BrowseResources();
		Fit->SetEnabled(Diagram->Selection().has_value());
		if (!Diagram->Selection())
		{
			DiagramSlot->SetContent(std::make_shared<MLabel>("No passes match the filter."));
			return;
		}
		if (Canvas)
		{
			DiagramSlot->SetContent(Diagram);
			return;
		}
		BrowserList = std::make_shared<MScrollBox>();
		const auto& Projection = Diagram->Projection;
		for (auto Index : Projection.Passes)
		{
			const auto Row = Projection.Rows[Index];
			const auto& Pass = DisplayedCapture->Passes[Index];
			auto Line = std::make_shared<MHorizontalBox>();
			Line->AddChild(std::make_shared<MLabel>(std::format("#{}", Pass.DeclarationIndex), &FMonaStyles::Caption),
				{}, {.Padding = {4, 0, 12, 0}, .Vertical = EMonaAlign::Center});
			Line->AddChild(std::make_shared<MEllipsisLabel>(Pass.Name,
				Projection.Matches[Index] ? &FMonaStyles::Label : &FMonaStyles::Caption), FMonaBoxSize::Fill());
			Line->AddChild(std::make_shared<MLabel>(PassTypeLabel(Pass), &FMonaStyles::Caption));
			auto Button = MNew<MButton>({.OnClick = Navigate(Index), .Content = Line, .Layout = {.Padding = {6, 2, 6, 2}}});
			Button->SetStyleRole(&FMonaStyles::Tool);
			Button->SetToolTip(GraphTip(Diagram->Tips[Row]));
			ListButtons.push_back(Button);
			BrowserList->AddChild(Button);
		}
		if (!SelectedResource) SelectRow(*Diagram->Selection());
		DiagramSlot->SetContent(BrowserList);
	}

	auto FMonaRenderingDiagnostics::Navigate(size_t PassIndex) -> std::function<void()>
	{
		return [Weak = weak_from_this(), Source = std::weak_ptr(Diagram), PassIndex] {
			auto Canvas = Source.lock();
			auto Self = Weak.lock();
			if (!Canvas || !Self || Self->Diagram != Canvas) return;
			if (Self->GraphView == EGraphView::Resources) Self->ShowView(EGraphView::Passes);
			// Global resources can reference passes outside the current name filter.
			if (!Self->Diagram->Projection.Visible[PassIndex]) Self->Search->GetInput()->ResetText("");
			Canvas = Self->Diagram;
			const auto Row = Canvas->Projection.Rows[PassIndex];
			if (Self->BrowserList) Self->SelectRow(Row);
			Canvas->Select(Row, true);
		};
	}

	auto FMonaRenderingDiagnostics::OpenResource(uint32 Id) -> std::function<void()>
	{
		return [Weak = weak_from_this(), Source = std::weak_ptr(Diagram), Id] {
			if (auto Self = Weak.lock(); Self && Self->Diagram && Self->Diagram == Source.lock())
			{
				Self->InspectResource(Id);
				if (Self->GraphView == EGraphView::Resources) Self->BrowseResources();
			}
		};
	}

	auto FMonaRenderingDiagnostics::SelectRow(size_t Row) -> void
	{
		if (ActiveRow) ListButtons[*ActiveRow]->SetStyleRole(&FMonaStyles::Tool);
		ActiveRow = Row;
		ListButtons[Row]->SetStyleRole(&FMonaStyles::CheckedTool);
		BrowserList->RevealRow(Row);
	}

	auto FMonaRenderingDiagnostics::ResourceTip(uint32 Id) const -> std::string
	{
		const auto& Resource = DisplayedCapture->Resources[Id];
		const auto& Users = Diagram->Projection.ResourceUsers[Id];
		size_t Writers = 0, Readers = 0;
		for (const auto& [Index, Role] : Users)
		{
			Writers += Role != ERDGUse::Read;
			Readers += Role != ERDGUse::Write;
		}
		return std::format("{}\n{}\nWriters {}    Readers {}", Resource.Name, ResourceSummary(Resource), Writers, Readers);
	}

	auto FMonaRenderingDiagnostics::BrowseResources() -> void
	{
		BrowserList = std::make_shared<MScrollBox>();
		const auto Filter = ResourceSearch->GetInput()->GetCurrentText();
		const auto& Resources = DisplayedCapture->Resources;
		std::optional<size_t> Selected;
		for (uint32 Id = 0; Id < Resources.size(); ++Id)
		{
			const auto& Resource = Resources[Id];
			if (!Filter.empty() && !StringUtils::ContainsInsensitive(Resource.Name, Filter)) continue;
			auto Line = std::make_shared<MHorizontalBox>();
			auto Name = std::make_shared<MEllipsisLabel>(Resource.Name);
			Name->SetMiddleEllipsis(true, '.');
			Line->AddChild(Name, FMonaBoxSize::Fill());
			Line->AddChild(std::make_shared<MEllipsisLabel>(ResourceSummary(Resource), &FMonaStyles::Caption),
				FMonaBoxSize::Fill(.7f), {.Vertical = EMonaAlign::Center});
			Line->AddChild(std::make_shared<MEllipsisLabel>(Resource.AllocationDisposition, &FMonaStyles::Caption),
				FMonaBoxSize::Fill(.35f), {.Horizontal = EMonaAlign::End, .Vertical = EMonaAlign::Center});
			const auto Row = ListButtons.size();
			auto Button = MNew<MButton>({.OnClick = [Weak = weak_from_this(), Source = std::weak_ptr(BrowserList), Row, Id] {
				auto Self = Weak.lock();
				if (!Self || !Self->BrowserList || Self->BrowserList != Source.lock()) return;
				Self->SelectRow(Row);
				Self->InspectResource(Id);
			}, .Content = Line, .Layout = {.Padding = {10, 4, 10, 4}}});
			Button->SetToolTip(GraphTip(ResourceTip(Id)));
			Button->SetStyleRole(&FMonaStyles::Tool);
			BrowserList->AddChild(Button);
			ListButtons.push_back(Button);
			if (SelectedResource == Id) Selected = Row;
		}
		if (ListButtons.empty())
		{
			DiagramSlot->SetContent(std::make_shared<MLabel>("No resources match the filter."));
			return;
		}
		if (Selected) SelectRow(*Selected);
		DiagramSlot->SetContent(BrowserList);
	}

	auto FMonaRenderingDiagnostics::InspectResource(uint32 Id) -> void
	{
		const auto& Graph = *DisplayedCapture;
		SelectedResource = Id;
		if (GraphView == EGraphView::Passes && ActiveRow)
		{
			ListButtons[*ActiveRow]->SetStyleRole(&FMonaStyles::Tool);
			ActiveRow.reset();
		}
		const auto& Resource = Graph.Resources[Id];
		auto Body = std::make_shared<MVerticalBox>();
		if (GraphView != EGraphView::Resources && Diagram->Selection())
		{
			const auto Index = Diagram->PassIndex(*Diagram->Selection());
			auto Back = MNew<MButton>({.OnClick = Navigate(Index),
				.Content = std::make_shared<MEllipsisLabel>("‹  " + Graph.Passes[Index].Name), .Layout = {.Padding = {6, 3, 6, 3}}});
			Back->SetName("BackToPass");
			Back->SetStyleRole(&FMonaStyles::Tool);
			Body->AddChild(Back);
		}
		Heading(Body, Resource.Name, ResourceSummary(Resource));
		Body->AddChild(std::make_shared<MLabel>(Resource.AllocationDisposition, &FMonaStyles::Caption), {}, {.Padding = {6, 0, 6, 4}});
		const auto& Projection = Diagram->Projection;
		const auto& Access = Projection.ResourceUsers[Id];
		for (auto Use : {ERDGUse::Write, ERDGUse::ReadWrite, ERDGUse::Read})
		{
			const auto Count = std::ranges::count_if(Access, [Use](const auto& Pair) { return Pair.second == Use; });
			if (!Count) continue;
			auto Group = Section(Body, Use == ERDGUse::Write ? "Written by" : Use == ERDGUse::Read ? "Read by" : "Read and written by", Count, Use);
			for (const auto& [Index, Role] : Access)
			{
				if (Role != Use) continue;
				const auto& Pass = Graph.Passes[Index];
				auto Link = Item(Pass.Name, std::format("{}  ·  #{}", PassTypeLabel(Pass), Pass.DeclarationIndex), Navigate(Index));
				Link->SetToolTip(GraphTip("Go to " + Pass.Name + std::format("\n{}  ·  #{}", PassTypeLabel(Pass), Pass.DeclarationIndex)));
				Group->AddChild(Link);
			}
		}
		if (Access.empty()) Body->AddChild(std::make_shared<MLabel>("No retained passes", &FMonaStyles::Caption));
		Diagram->SetResource(Id, GraphView == EGraphView::Graph);
		Inspector->SetContent(Scroll(Body));
	}

	auto FMonaRenderingDiagnostics::InspectPass() -> void
	{
		SelectedResource.reset();
		Diagram->SetResource({}, false);
		const auto Selected = Diagram->Selection();
		if (!Selected)
		{
			Inspector->SetContent({});
			return;
		}
		const auto& Graph = *DisplayedCapture;
		const auto PassIndex = Diagram->PassIndex(*Selected);
		const auto& Pass = Graph.Passes[PassIndex];
		auto Body = std::make_shared<MVerticalBox>();
		Heading(Body, Pass.Name, std::format("{}  ·  #{}\nRequested {} | Resolved {}", PassTypeLabel(Pass), Pass.DeclarationIndex,
			Pass.RequestedQueue == ERDGQueueAssignment::AsyncCompute ? "Async Compute" : "Graphics",
			Pass.ResolvedQueue == ERDGQueueAssignment::AsyncCompute ? "Async Compute" : "Graphics"));
		for (bool Incoming : {true, false})
		{
			const auto& Links = Diagram->Projection.Links;
			auto Matches = [&](const auto& Edge) { return (Incoming ? Edge.To : Edge.From) == Selected; };
			const auto Count = std::ranges::count_if(Links, Matches);
			if (!Count) continue;
			auto Group = Section(Body, Incoming ? "Upstream" : "Downstream", Count);
			for (const auto& Edge : Links)
			{
				if (!Matches(Edge)) continue;
				const auto Index = Diagram->PassIndex(Incoming ? Edge.From : Edge.To);
				const auto& Neighbor = Graph.Passes[Index];
				auto Link = Item(Neighbor.Name, {}, Navigate(Index));
				Link->SetToolTip(GraphTip(std::format("{}  {}\n{}", Incoming ? "From" : "To", Neighbor.Name, Edge.Reasons)));
				Group->AddChild(Link);
			}
		}
		std::vector<const FRDGParameterCapture*> Bindings;
		for (const auto& Field : Graph.Parameters)
			if (Field.PassDeclarationIndex == Pass.DeclarationIndex && Field.bPresent && Field.ResourceId < Graph.Resources.size())
				Bindings.push_back(&Field);
		for (auto Use : {ERDGUse::Read, ERDGUse::ReadWrite, ERDGUse::Write})
		{
			std::vector<uint32> Ids;
			const auto& Users = Diagram->Projection.ResourceUsers;
			for (uint32 Id = 0; Id < Users.size(); ++Id)
				if (auto It = Users[Id].find(PassIndex); It != Users[Id].end() && It->second == Use) Ids.push_back(Id);
			if (Ids.empty()) continue;
			auto Group = Section(Body, Use == ERDGUse::Read ? "Inputs" : Use == ERDGUse::Write ? "Outputs" : "Read / write", Ids.size());
			for (auto Id : Ids)
			{
				const auto& Resource = Graph.Resources[Id];
				auto Link = Item(Resource.Name, {}, OpenResource(Id));
				Link->SetToolTip(GraphTip("Show passes using " + ResourceTip(Id)));
				Group->AddChild(Link);
			}
		}
		if (!Bindings.empty())
		{
			auto Details = Section(Body, "Binding details", Bindings.size());
			for (const auto* Field : Bindings)
			{
				const auto& Resource = Graph.Resources[Field->ResourceId];
				const auto Detail = DescribeUse(*Field, Resource);
				auto Link = Item(Resource.Name, {}, OpenResource(Field->ResourceId));
				Link->SetToolTip(GraphTip("Show passes using " + ResourceTip(Field->ResourceId)));
				Details->AddChild(Link);
				Details->AddChild(std::make_shared<MWrappedLabel>(Detail, &FMonaStyles::Caption), {}, {.Padding = {10, 0, 6, 0}});
				if (!Field->FieldPath.empty())
					Details->AddChild(std::make_shared<MWrappedLabel>(Field->FieldPath, &FMonaStyles::Caption), {}, {.Padding = {10, 0, 6, 6}});
			}
		}
		Inspector->SetContent(Scroll(Body));
	}
}
