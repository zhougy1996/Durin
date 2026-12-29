#include "Panels/MRenderingDiagnostics.h"

#include "Client/SceneViewport.h"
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

	// Each pass owns one row. Keep dependency lines in a separate gutter so the
	// diagram remains readable in a narrow dock as well as a floating window.
	struct FPassPlacement
	{
		size_t Index;
		ERDGPassType Type;
	};

	class MPassDiagram final : public TMonaSlotPanel<FPassPlacement>
	{
	public:
		static constexpr float Step = 50, Gutter = 48;
		struct FEdge { size_t From, To; bool Explicit; };
		std::vector<FEdge> Edges;
		auto PassIndex(size_t Row) const -> size_t { return SlotAt(Row).Value.Index; }
		auto ButtonAt(size_t Row) const -> MButton& { return static_cast<MButton&>(*SlotAt(Row).Content); }

		std::optional<size_t> Selected;
		std::function<void()> OnSelectionChanged;

		auto Add(size_t Index, ERDGPassType Type) -> std::shared_ptr<MButton>
		{
			const auto Row = SlotCount();
			std::weak_ptr<MPassDiagram> Weak = std::static_pointer_cast<MPassDiagram>(shared_from_this());
			auto Button = MNew<MButton>({
				.OnClick = [Weak, Row] { if (auto Self = Weak.lock()) Self->Select(Row); },
				.OnHoverChanged = [Weak, Row](bool Inside) {
					if (auto Self = Weak.lock())
					{
						if (Inside) Self->Hovered = Row;
						else if (Self->Hovered == Row) Self->Hovered.reset();
						Self->UpdateHighlight();
					}
				}});
			AddSlot({Button, {Index, Type}});
			return Button;
		}

		auto Select(size_t Row) -> void
		{
			if (Selected == Row) return;
			if (Selected) ButtonAt(*Selected).SetStyleRole(&FMonaStyles::Tool);
			Selected = Row;
			ButtonAt(Row).SetStyleRole(&FMonaStyles::CheckedTool);
			UpdateHighlight();
			if (OnSelectionChanged) OnSelectionChanged();
		}

		auto SetFocusDependencies(bool On) -> void
		{
			Focus = On;
			UpdateHighlight();
		}

	private:
		bool Focus = true;
		std::optional<size_t> Hovered, Active;

		auto UpdateHighlight() -> void
		{
			const auto Next = Focus ? (Hovered ? Hovered : Selected) : std::nullopt;
			if (std::exchange(Active, Next) != Next) Invalidate(EMonaInvalidateWidgetReason::Paint);
		}

		auto ComputeDesiredSize() const -> FVector2f override
		{
			return {Gutter + 180, Step * SlotCount()};
		}

		auto NodeBounds(FMonaRect Bounds, size_t Row) const -> FMonaRect
		{
			const float Width = std::max(0.f, Bounds.Max.x - Bounds.Min.x - Gutter - 6);
			const bool Wide = Width >= 660;
			const float Span = Wide ? Width / 3 : Width;
			const auto Type = SlotAt(Row).Value.Type;
			const int Lane = !Wide || Type == ERDGPassType::Graphics ? 0 : (Type == ERDGPassType::Compute ? 1 : 2);
			const float Left = Bounds.Min.x + Gutter + Lane * Span;
			const float Top = Bounds.Min.y + Step * Row;
			return {{Left, Top + 2}, {Left + Span, Top + Step - 2}};
		}

		auto OnArrangeChildren(FMonaRect Bounds, const FArrangeChild& Arrange) const -> void override
		{
			for (size_t I = 0; I < SlotCount(); ++I) Arrange(ButtonAt(I), NodeBounds(Bounds, I));
		}

		auto OnPaint(FMonaWindowElementList& Out, FMonaRect Bounds, FMonaRect Clip) const -> void override
		{
			const auto& Style = FMonaStyleSet::Resolve(GetStyleSet());
			for (const auto& [From, To, Explicit] : Edges)
			{
				if (Active && *Active != From && *Active != To) continue;
				const float A = Bounds.Min.y + Step * (From + .64f);
				const float B = Bounds.Min.y + Step * (To + .36f);
				if (std::max(A, B) < Clip.Min.y || std::min(A, B) > Clip.Max.y) continue;
				const float Start = NodeBounds(Bounds, From).Min.x;
				const float End = NodeBounds(Bounds, To).Min.x;
				const float X = Bounds.Min.x + Gutter - 10 - 4 * ((From + 3 * To) % 9);
				const uint32 Color = Explicit ? Style.Alert.Text.Foreground : Style.Caption.Text.Foreground;
				Out.push_back({{{X, A}, {Start, A + 1}}, Clip, Color});
				Out.push_back({{{X, std::min(A, B)}, {X + 1, std::max(A, B)}}, Clip, Color});
				Out.push_back({{{X, B}, {End, B + 1}}, Clip, Color});
				Out.push_back({{{End - 5, B - 2}, {End, B + 3}}, Clip, Color});
			}
		}
	};

	auto FMonaRenderingDiagnostics::Build(MVerticalBox& Root) -> void
	{
		Root.SetName("RenderingDiagnostics");
		const auto Weak = weak_from_this();
		auto Bar = std::make_shared<MHorizontalBox>();
		Capture = MNew<MButton>({.Caption = "Capture next frame", .OnClick = [Weak] { if (auto Self = Weak.lock()) Self->Requested = true; }});
		Capture->SetName("CaptureNextFrame");
		Bar->AddChild(Capture);
		Settings = MNew<MButton>({.Caption = "Display Settings...", .OnClick = [] { FEditorSettingsRegistry::Get().RequestOpen("editor.display"); }});
		Bar->AddChild(Settings, {}, {.Padding = {4, 0, 0, 0}});
		Root.AddChild(Bar, {}, {.Padding = {4, 4, 4, 0}});
		Status = std::make_shared<MWrappedLabel>("", &FMonaStyles::Caption);
		Root.AddChild(Status, {}, {.Padding = {4, 2, 4, 2}});
		auto Pages = std::make_shared<MHorizontalBox>();
		for (std::string_view Title : {"Overview", "Scene", "Render Graph"})
		{
			auto Tab = MNew<MButton>({.Caption = std::string(Title), .OnClick = [Weak, Target = static_cast<EPage>(Tabs.size())] {
				if (auto Self = Weak.lock()) Self->SelectPage(Target);
			}});
			Tab->SetName(FName(Title));
			Tabs.push_back(Tab);
			Pages->AddChild(Tab, FMonaBoxSize::Fill(Title == "Render Graph" ? 1.4f : 1.f));
		}
		Root.AddChild(Pages, {}, {.Padding = {4, 0, 4, 4}});
		GraphBody = std::make_shared<MVerticalBox>();
		GraphBody->SetCollapsed(true);
		Switcher = MNew<MWidgetSwitcher>({.Slots = {
			{OverviewPage.Body}, {ScenePage.Body}, {GraphBody, {.Padding = {4, 0, 4, 4}}}
		}});
		Root.AddChild(Switcher, FMonaBoxSize::Fill());
		Counts = std::make_shared<MWrappedLabel>("", &FMonaStyles::Caption);
		GraphBody->AddChild(Counts);
		auto Find = std::make_shared<MHorizontalBox>();
		Find->AddChild(std::make_shared<MLabel>("Filter passes"));
		Search = std::make_shared<MEditableText>("", MEditableText::FCommit{});
		Search->SetOnTextChanged([Weak](std::string_view) {
			if (auto Self = Weak.lock()) Self->RebuildPasses();
		});
		Search->SetName("PassFilter");
		Find->AddChild(Search, FMonaBoxSize::Fill());
		GraphBody->AddChild(Find);
		auto Options = std::make_shared<MHorizontalBox>();
		Options->AddChild(MCheckBox::Create("Focus dependencies", true, [Weak](bool On) {
			if (auto Self = Weak.lock())
			{
				Self->Focus = On;
				if (Self->Diagram) Self->Diagram->SetFocusDependencies(On);
			}
		}));
		Options->AddChild(MCheckBox::Create("Resources", false, [Weak](bool On) {
			if (auto Self = Weak.lock())
			{
				Self->Resources = On;
				Self->Inspect();
			}
		}));
		GraphBody->AddChild(Options);
		DiagramSlot = std::make_shared<MSizeBox>();
		Inspector = std::make_shared<MSizeBox>();
		GraphBody->AddChild(MNew<MSplitter>(EMonaOrientation::Vertical, {.Panes = {{DiagramSlot, .6f, 54}, {Inspector, .4f, 36}}}), FMonaBoxSize::Fill());
		SelectPage(Page);
	}

	auto FMonaRenderingDiagnostics::SelectPage(EPage Target) -> void
	{
		if (!Switcher->SetActiveWidgetIndex(size_t(Target))) return;
		Page = Target;
		NextUpdate = 0;
		Settings->SetCollapsed(Page != EPage::Overview);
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
			Diagram.reset();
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
				Widget.Value = std::make_shared<MWrappedLabel>("");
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
		const auto& Graph = *DisplayedCapture;
		const FPassFilter Projection(Graph, Search->GetCurrentText());
		Diagram = std::make_shared<MPassDiagram>();
		std::vector<std::string> Tips(Projection.Passes.size());
		for (const auto& Edge : Graph.Dependencies)
		{
			const auto A = Projection.Find(Edge.BeforePass), B = Projection.Find(Edge.AfterPass);
			if (A >= Graph.Passes.size() || B >= Graph.Passes.size() || !Projection.Visible[A] || !Projection.Visible[B]) continue;
			const auto From = Projection.Rows[A], To = Projection.Rows[B];
			Diagram->Edges.push_back({From, To, !Edge.ResourceName});
			const auto Name = Edge.ResourceName.value_or("Explicit dependency");
			Tips[From] += std::format("\nTo {} | {}", Graph.Passes[B].Name, Name);
			Tips[To] += std::format("\nFrom {} | {}", Graph.Passes[A].Name, Name);
		}
		Diagram->SetFocusDependencies(Focus);
		if (Projection.Passes.empty())
		{
			DiagramSlot->SetContent(std::make_shared<MLabel>("No passes match the filter."));
			Inspect();
			return;
		}
		for (size_t Index : Projection.Passes)
		{
			const auto Row = Projection.Rows[Index];
			const auto& Pass = Graph.Passes[Index];
			auto Node = Diagram->Add(Index, Pass.Type);
			auto Body = MNew<MVerticalBox>({.Slots = {
				{std::make_shared<MEllipsisLabel>(Pass.Name, Projection.Matches[Index] ? &FMonaStyles::Label : &FMonaStyles::Caption)},
				{std::make_shared<MEllipsisLabel>(PassTypeLabel(Pass.Type), &FMonaStyles::Caption)}
			}});
			Node->SetContent(Body, {.Padding = {6, 0, 2, 0}, .Vertical = EMonaAlign::Center});
			Node->SetStyleRole(&FMonaStyles::Tool);
			Node->SetToolTipText(Pass.Name + Tips[Row]);
			if (!Diagram->Selected && Projection.Matches[Index]) Diagram->Select(Row);
		}
		Diagram->OnSelectionChanged = [Weak = weak_from_this(), Source = std::weak_ptr(Diagram)] {
			if (auto Self = Weak.lock(); Self && Self->Diagram == Source.lock() && !Self->Resources) Self->Inspect();
		};
		DiagramSlot->SetContent(Scroll(Diagram));
		Inspect();
	}

	auto FMonaRenderingDiagnostics::Inspect() -> void
	{
		if (!DisplayedCapture) return;
		const auto& Graph = *DisplayedCapture;
		const auto Selected = Diagram->Selected;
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
			for (const auto& Field : Graph.Parameters)
			{
				if (Field.PassDeclarationIndex != Pass.DeclarationIndex || !Field.bPresent || Field.ResourceId >= Graph.Resources.size()) continue;
				const auto& Resource = Graph.Resources[Field.ResourceId];
				Text(Body, std::format("{} | {}", UseLabel(Field.Use), Resource.Name), true);
				Text(Body, DescribeUse(Field, Resource));
				if (!Field.FieldPath.empty()) Text(Body, Field.FieldPath);
			}
		}
		Inspector->SetContent(Scroll(Body));
	}
}
