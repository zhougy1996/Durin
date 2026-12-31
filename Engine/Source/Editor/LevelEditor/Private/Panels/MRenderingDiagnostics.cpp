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
	static constexpr Diagnostics::FResourcePorts InputOnly{.Input = true};
	static constexpr Diagnostics::FResourcePorts OutputOnly{.Output = true};
	static constexpr Diagnostics::FResourcePorts InputOutput{.Input = true, .Output = true};

	using namespace Diagnostics;

	namespace
	{
		class MGraphBody final : public MVerticalBox
		{
		public:
			std::function<bool()> ClearResource;
			auto OnKeyDown(const FMonaGeometry& Geometry, const FMonaKeyEvent& Event) -> FMonaReply override
			{
				return Event.IsCancel() && ClearResource() ? FMonaReply::Handled() : FMonaReply::Unhandled();
			}
		};

		auto Scroll(const std::shared_ptr<MWidget>& Content) -> std::shared_ptr<MScrollBox>
		{
			auto Box = MNew<MScrollBox>({});
			Box->AddSlot({.Content = Content});
			return Box;
		}

		// Keep the page marker against the content, below the tab label.
		class MPageTab final : public MTabButton
		{
		private:
			auto OnPaint(FMonaWindowElementList& Out, FMonaRect Bounds, FMonaRect Clip) const -> void override
			{
				MPressable::OnPaint(Out, Bounds, Clip);
				if (IsForeground()) FMonaStyleSet::Resolve(GetStyleSet()).Dock.Active.PaintBottom(Out, Bounds, Clip);
			}
		};

		auto Item(const std::string& Name, std::string Detail, std::function<void()> Click) -> std::shared_ptr<MButton>
		{
			auto Group = MNew<MVerticalBox>({});
			auto Title = MNew<MEllipsisLabel>({.Text = Name});
			Title->SetMiddleEllipsis(true, '.');
			Group->AddSlot({.Content = Title});
			if (!Detail.empty()) Group->AddSlot({.Content = MNew<MEllipsisLabel>({.Text = std::move(Detail), .Role = &FMonaStyles::Caption})});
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
			Body->AddSlot({.Content = MNew<MWrappedLabel>({.Text = Title, .Role = &FMonaStyles::Heading}), .Layout = {.Padding = {6, 4, 6, 0}}});
			Body->AddSlot({.Content = MNew<MWrappedLabel>({.Text = std::move(Detail), .Role = &FMonaStyles::Caption}), .Layout = {.Padding = {6, 0, 6, 4}}});
		}
	}

	auto FMonaRenderingDiagnostics::Build(MVerticalBox& Root) -> void
	{
		Root.SetName("RenderingDiagnostics");
		Collapsed[size_t(EPage::Graph)].insert("Binding details");
		const auto Weak = weak_from_this();
		auto Bar = MNew<MHorizontalBox>({});
		Capture = MNew<MButton>({.Caption = "Capture next frame", .OnClick = [Weak] { if (auto Self = Weak.lock()) Self->Requested = true; }});
		Capture->SetName("CaptureNextFrame");
		Capture->SetStyleRole(&FMonaStyles::Primary);
		Bar->AddSlot({.Content = Capture});
		Settings = MNew<MButton>({.Caption = "Display Settings...", .OnClick = [] { FEditorSettingsRegistry::Get().RequestOpen("editor.display"); }});
		Bar->AddSlot({.Content = Settings, .Layout = {.Padding = {4, 0, 0, 0}}});
		Status = MNew<MEllipsisLabel>({.Text = "", .Role = &FMonaStyles::Caption});
		Counts = MNew<MEllipsisLabel>({.Text = "", .Role = &FMonaStyles::Caption});
		Bar->AddSlot({.Content = Counts, .Placement = FMonaBoxSize::Fill(), .Layout = {.Padding = {10, 0, 8, 0}, .Vertical = EMonaAlign::Center}});
		Root.AddSlot({.Content = Bar, .Layout = {.Padding = {6, 5, 6, 0}}});
		auto Pages = MNew<MEditorStrip>({.Role = &FMonaStyles::MenuBar});
		for (const char* Title : {"Overview", "Scene", "Render Graph"})
		{
			auto Tab = MNew<MPageTab>({.OnSelect = [Weak, Target = static_cast<EPage>(Tabs.size())] {
				if (auto Self = Weak.lock()) Self->SelectPage(Target);
			}});
			Tab->SetName(FName(Title));
			Tab->SetContent(MNew<MLabel>({.Text = Title}), {.Padding = {12, 5, 12, 5}, .Horizontal = EMonaAlign::Center});
			Tabs.push_back(Tab);
			Pages->AddSlot({.Content = Tab});
		}
		Pages->AddSlot({.Content = Status, .Placement = FMonaBoxSize::Fill(), .Layout = {.Padding = {4, 0, 4, 0}, .Vertical = EMonaAlign::Center}});
		Root.AddSlot({.Content = Pages, .Layout = {.Padding = {6, 5, 6, 6}}});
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
		Root.AddSlot({.Content = Switcher, .Placement = FMonaBoxSize::Fill()});
		auto Tools = MNew<MHorizontalBox>({});
		auto Modes = MNew<MEditorStrip>({.Role = &FMonaStyles::MenuBar});
		Tools->AddSlot({.Content = Modes});
		auto Mode = [&](const char* Name, const char* Id, EGraphView Target) {
			auto Button = MNew<MButton>({.Caption = Name, .OnClick = [Weak, Target] {
				if (auto Self = Weak.lock()) Self->ShowView(Target);
			}});
			Button->SetName(Id);
			if (!ViewButtons.empty()) Modes->AddSlot({.Content = MNew<MEditorDivider>({}), .Layout = {.Vertical = EMonaAlign::Center}});
			Modes->AddSlot({.Content = Button, .Layout = {.Padding = {2, 2, 2, 2}}});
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
			Tools->AddSlot({.Content = Box, .Placement = FMonaBoxSize::Fill(), .Layout = {.Padding = {8, 0, 8, 0}}});
			return Box;
		};
		Search = Filter("Filter passes", "PassFilter");
		ResourceSearch = Filter("Filter resources", "ResourceFilter");
		Legend = MNew<MHorizontalBox>({});
		auto Key = [&](ELinkKind Kind, const char* Label) {
			Legend->AddSlot({.Content = std::make_shared<MWireSample>(Kind)});
			Legend->AddSlot({.Content = MNew<MLabel>({.Text = Label, .Role = &FMonaStyles::Caption}), .Layout = {.Padding = {5, 0, 14, 0}, .Vertical = EMonaAlign::Center}});
		};
		Key(ELinkKind::Data, "Data");
		Key(ELinkKind::WriteOrder, "Write order");
		Key(ELinkKind::Other, "Other");
		Legend->SetToolTipText("Data includes shader reads. Write order includes attachment loads. Other covers explicit and unclassified dependencies.");
		Tools->AddSlot({.Content = Legend});
		DataOnly = MNew<MCheckBox>({.Caption = "Data only", .IsChecked = false, .OnChanged = [Weak](bool On) {
			if (auto Self = Weak.lock())
			{
				Self->DataOnly->SetChecked(On);
				Self->ShowView(EGraphView::Graph);
			}
		}});
		DataOnly->SetName("PassDataOnly");
		DataOnly->SetToolTipText("Keep all passes and show only data dependencies. Hide write order and other links.");
		Tools->AddSlot({.Content = DataOnly, .Layout = {.Padding = {0, 0, 10, 0}}});
		Fit = MNew<MButton>({.Caption = "Fit", .OnClick = [Weak] {
			if (auto Self = Weak.lock(); Self && Self->Diagram) Self->Diagram->Fit();
		}});
		Fit->SetName("FitGraph");
		Fit->SetToolTipText("Fit all visible passes. Scroll to zoom, drag the background to pan, double-click a pass to frame its neighbors.");
		Tools->AddSlot({.Content = Fit});
		auto Canvas = MNew<MVerticalBox>({});
		Canvas->AddSlot({.Content = Tools, .Layout = {.Padding = {0, 0, 6, 6}}});
		DiagramSlot = MNew<MSizeBox>({});
		Canvas->AddSlot({.Content = DiagramSlot, .Placement = FMonaBoxSize::Fill()});
		auto Side = MNew<MVerticalBox>({});
		Side->AddSlot({.Content = MNew<MLabel>({.Text = "Inspector", .Role = &FMonaStyles::Heading}), .Layout = {.Padding = {10, 3, 6, 6}}});
		Inspector = MNew<MSizeBox>({});
		Side->AddSlot({.Content = Inspector, .Placement = FMonaBoxSize::Fill(), .Layout = {.Padding = {6, 0, 4, 0}}});
		GraphBody->AddSlot({.Content = MNew<MSplitter>({.Orientation = EMonaOrientation::Horizontal, .Panes = {{Canvas, .72f, 240}, {Side, .28f, 160}}}), .Placement = FMonaBoxSize::Fill()});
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
		std::optional<Diagnostics::FResourcePorts> Role) -> std::shared_ptr<MVerticalBox>
	{
		auto Group = MNew<MVerticalBox>({});
		auto Header = MNew<MEditorStrip>({.Role = &FMonaStyles::MenuBar});
		auto Arrow = MNew<MSizeBox>({});
		Header->AddSlot({.Content = Arrow, .Layout = {.Padding = {4, 0, 4, 0}, .Vertical = EMonaAlign::Center}});
		if (Role)
			Header->AddSlot({.Content = MNew<MImage>({.Brush = FMonaBrush::Solid(MPassDiagram::AccessColor(*Role), {9, 9})}), .Layout = {.Padding = {0, 0, 6, 0}, .Vertical = EMonaAlign::Center}});
		Header->AddSlot({.Content = MNew<MLabel>({.Text = Name, .Role = &FMonaStyles::Heading}), .Placement = FMonaBoxSize::Fill(),
			.Layout = {.Padding = {0, 4, 0, 4}}});
		if (Count) Header->AddSlot({.Content = MNew<MLabel>({.Text = std::to_string(*Count), .Role = &FMonaStyles::Caption}), .Layout = {.Padding = {4, 0, 10, 0}, .Vertical = EMonaAlign::Center}});
		auto Apply = [Group, Arrow](bool Closed) {
			Group->SetCollapsed(Closed);
			Arrow->SetContent(MNew<MEditorIcon>({.Icon = Closed ? EEditorIcon::Expand : EEditorIcon::Collapse}));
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
		Parent->AddSlot({.Content = Toggle, .Layout = {.Padding = {0, 6, 0, 2}}});
		Parent->AddSlot({.Content = Group});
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
			auto Body = MNew<MVerticalBox>({});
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
						Columns = MNew<MHorizontalBox>({});
						Body->AddSlot({.Content = Columns});
					}
					if (Wide && (SectionIndex == 0 || SectionIndex == LeftCount))
					{
						Column = MNew<MVerticalBox>({});
						Columns->AddSlot({.Content = Column, .Placement = FMonaBoxSize::Fill(), .Layout = {.Padding = {6, 0, 6, 0}}});
					}
					++SectionIndex;
					Group = Section(Column, Row.Label);
					continue;
				}
				auto Label = MNew<MWrappedLabel>({.Text = Row.Label, .Role = &FMonaStyles::Caption});
				if (Row.Hint) Label->SetToolTipText(Row.Hint);
				if (Row.Kind == EMetricKind::Summary)
				{
					if (!Summary)
					{
						Summary = MNew<MHorizontalBox>({});
						Body->AddSlot({.Content = Summary, .Layout = {.Padding = {6, 6, 6, 2}}});
					}
					auto Cell = MNew<MVerticalBox>({});
					Widget.Value = MNew<MLabel>({.Text = "", .Role = &FMonaStyles::Heading});
					Cell->AddSlot({.Content = Widget.Value});
					Cell->AddSlot({.Content = Label});
					Summary->AddSlot({.Content = Cell, .Placement = FMonaBoxSize::Fill()});
					continue;
				}
				auto Line = MNew<MHorizontalBox>({});
				Line->AddSlot({.Content = Label, .Placement = FMonaBoxSize::Fill()});
				Widget.Value = MNew<MEllipsisLabel>({.Text = "", .Role = &FMonaStyles::Label, .Align = EMonaAlign::End, .Padding = 0});
				Line->AddSlot({.Content = Widget.Value, .Placement = FMonaBoxSize::Fill(), .Layout = {.Padding = {6, 0, 0, 0}, .Vertical = EMonaAlign::Center}});
				Group->AddSlot({.Content = Line, .Layout = {.Padding = {8, 2, 8, 2}}});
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
			DiagramSlot->SetContent(MNew<MLabel>({.Text = "No passes match the filter."}));
			return;
		}
		if (Canvas)
		{
			DiagramSlot->SetContent(Diagram);
			return;
		}
		BrowserList = MNew<MScrollBox>({});
		const auto& Projection = Diagram->Projection;
		for (auto Index : Projection.Passes)
		{
			const auto Row = Projection.Rows[Index];
			const auto& Pass = DisplayedCapture->Passes[Index];
			auto Line = MNew<MHorizontalBox>({});
			Line->AddSlot({.Content = MNew<MLabel>({.Text = std::format("#{}", Pass.DeclarationIndex), .Role = &FMonaStyles::Caption}), .Layout = {.Padding = {4, 0, 12, 0}, .Vertical = EMonaAlign::Center}});
			Line->AddSlot({.Content = MNew<MEllipsisLabel>({.Text = Pass.Name,
				.Role = Projection.Matches[Index] ? &FMonaStyles::Label : &FMonaStyles::Caption}), .Placement = FMonaBoxSize::Fill()});
			Line->AddSlot({.Content = MNew<MLabel>({.Text = PassTypeLabel(Pass), .Role = &FMonaStyles::Caption})});
			auto Button = MNew<MButton>({.OnClick = Navigate(Index), .Content = Line, .Layout = {.Padding = {6, 2, 6, 2}}});
			Button->SetStyleRole(&FMonaStyles::Tool);
			Button->SetToolTip(GraphTip(Diagram->Tips[Row]));
			ListButtons.push_back(Button);
			BrowserList->AddSlot({.Content = Button});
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
			Writers += Role.Output;
			Readers += Role.Input;
		}
		return std::format("{}\n{}\nWriters {}    Readers {}", Resource.Name, ResourceSummary(Resource), Writers, Readers);
	}

	auto FMonaRenderingDiagnostics::BrowseResources() -> void
	{
		BrowserList = MNew<MScrollBox>({});
		const auto Filter = ResourceSearch->GetInput()->GetCurrentText();
		const auto& Resources = DisplayedCapture->Resources;
		std::optional<size_t> Selected;
		for (uint32 Id = 0; Id < Resources.size(); ++Id)
		{
			const auto& Resource = Resources[Id];
			if (!Filter.empty() && !StringUtils::ContainsInsensitive(Resource.Name, Filter)) continue;
			auto Line = MNew<MHorizontalBox>({});
			auto Name = MNew<MEllipsisLabel>({.Text = Resource.Name});
			Name->SetMiddleEllipsis(true, '.');
			Line->AddSlot({.Content = Name, .Placement = FMonaBoxSize::Fill()});
			Line->AddSlot({.Content = MNew<MEllipsisLabel>({.Text = ResourceSummary(Resource), .Role = &FMonaStyles::Caption}),
				.Placement = FMonaBoxSize::Fill(.7f), .Layout = {.Vertical = EMonaAlign::Center}});
			Line->AddSlot({.Content = MNew<MEllipsisLabel>({.Text = Resource.AllocationDisposition, .Role = &FMonaStyles::Caption}),
				.Placement = FMonaBoxSize::Fill(.35f), .Layout = {.Horizontal = EMonaAlign::End, .Vertical = EMonaAlign::Center}});
			const auto Row = ListButtons.size();
			auto Button = MNew<MButton>({.OnClick = [Weak = weak_from_this(), Source = std::weak_ptr(BrowserList), Row, Id] {
				auto Self = Weak.lock();
				if (!Self || !Self->BrowserList || Self->BrowserList != Source.lock()) return;
				Self->SelectRow(Row);
				Self->InspectResource(Id);
			}, .Content = Line, .Layout = {.Padding = {10, 4, 10, 4}}});
			Button->SetToolTip(GraphTip(ResourceTip(Id)));
			Button->SetStyleRole(&FMonaStyles::Tool);
			BrowserList->AddSlot({.Content = Button});
			ListButtons.push_back(Button);
			if (SelectedResource == Id) Selected = Row;
		}
		if (ListButtons.empty())
		{
			DiagramSlot->SetContent(MNew<MLabel>({.Text = "No resources match the filter."}));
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
		auto Body = MNew<MVerticalBox>({});
		if (GraphView != EGraphView::Resources && Diagram->Selection())
		{
			const auto Index = Diagram->PassIndex(*Diagram->Selection());
			auto Back = MNew<MButton>({.OnClick = Navigate(Index),
				.Content = MNew<MEllipsisLabel>({.Text = "‹  " + Graph.Passes[Index].Name}), .Layout = {.Padding = {6, 3, 6, 3}}});
			Back->SetName("BackToPass");
			Back->SetStyleRole(&FMonaStyles::Tool);
			Body->AddSlot({.Content = Back});
		}
		Heading(Body, Resource.Name, ResourceSummary(Resource));
		Body->AddSlot({.Content = MNew<MLabel>({.Text = Resource.AllocationDisposition, .Role = &FMonaStyles::Caption}), .Layout = {.Padding = {6, 0, 6, 4}}});
		const auto& Projection = Diagram->Projection;
		const auto& Access = Projection.ResourceUsers[Id];
		for (auto Use : {OutputOnly, InputOutput, InputOnly})
		{
			const auto Count = std::ranges::count_if(Access, [Use](const auto& Pair) { return Pair.second == Use; });
			if (!Count) continue;
			auto Group = Section(Body, Use == OutputOnly ? "Written by" : Use == InputOnly ? "Read by" : "Read and written by", Count, Use);
			for (const auto& [Index, Role] : Access)
			{
				if (Role != Use) continue;
				const auto& Pass = Graph.Passes[Index];
				auto Link = Item(Pass.Name, std::format("{}  ·  #{}", PassTypeLabel(Pass), Pass.DeclarationIndex), Navigate(Index));
				Link->SetToolTip(GraphTip("Go to " + Pass.Name + std::format("\n{}  ·  #{}", PassTypeLabel(Pass), Pass.DeclarationIndex)));
				Group->AddSlot({.Content = Link});
			}
		}
		if (Access.empty()) Body->AddSlot({.Content = MNew<MLabel>({.Text = "No retained passes", .Role = &FMonaStyles::Caption})});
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
		auto Body = MNew<MVerticalBox>({});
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
				Group->AddSlot({.Content = Link});
			}
		}
		std::vector<const FRDGParameterCapture*> Bindings;
		for (const auto& Field : Graph.Parameters)
			if (Field.PassDeclarationIndex == Pass.DeclarationIndex && Field.bPresent && Field.ResourceId < Graph.Resources.size())
				Bindings.push_back(&Field);
		for (auto Use : {InputOnly, InputOutput, OutputOnly})
		{
			std::vector<uint32> Ids;
			const auto& Users = Diagram->Projection.ResourceUsers;
			for (uint32 Id = 0; Id < Users.size(); ++Id)
				if (auto It = Users[Id].find(PassIndex); It != Users[Id].end() && It->second == Use) Ids.push_back(Id);
			if (Ids.empty()) continue;
			auto Group = Section(Body, Use == InputOnly ? "Inputs" : Use == OutputOnly ? "Outputs" : "Read / write", Ids.size());
			for (auto Id : Ids)
			{
				const auto& Resource = Graph.Resources[Id];
				auto Link = Item(Resource.Name, {}, OpenResource(Id));
				Link->SetToolTip(GraphTip("Show passes using " + ResourceTip(Id)));
				Group->AddSlot({.Content = Link});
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
				Details->AddSlot({.Content = Link});
				Details->AddSlot({.Content = MNew<MWrappedLabel>({.Text = Detail, .Role = &FMonaStyles::Caption}), .Layout = {.Padding = {10, 0, 6, 0}}});
				if (!Field->FieldPath.empty())
					Details->AddSlot({.Content = MNew<MWrappedLabel>({.Text = Field->FieldPath, .Role = &FMonaStyles::Caption}), .Layout = {.Padding = {10, 0, 6, 6}}});
			}
		}
		Inspector->SetContent(Scroll(Body));
	}
}
