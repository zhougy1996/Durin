#include "Panels/MPassDiagram.h"
#include "Styling/MonaBrush.h"
#include "Styling/MonaTableStyle.h"
#include "Styling/MonaTextStyle.h"
#include "Styling/MonaCoreStyle.h"

#include "Fonts/MonaTextMetrics.h"
#include "Math/Vector.h"
#include "RDG/RDGDiagnostics.h"
#include "Rendering/MonaDrawElements.h"
#include "Widgets/MLabel.h"

namespace Durin::LevelEditor
{
	namespace
	{
		constexpr float MapInset = 10;

		// Preserve the identifying suffix at overview scale. Prefer identifier boundaries
		// before falling back to Mona's cluster-aware wrapping.
		auto BreakIdentifier(std::string_view Name) -> std::string
		{
			std::string Result;
			for (size_t I = 0; I < Name.size(); ++I)
			{
				if (I && Name[I] >= 'A' && Name[I] <= 'Z' && Name[I-1] >= 'a' && Name[I-1] <= 'z')
					Result += '\n';
				Result += Name[I];
			}
			return Result;
		}

		auto PassColor(ERDGAccessDomain Type) -> uint32
		{
			switch (Type)
			{
			case ERDGAccessDomain::Graphics: return 0xffed9948u;
			case ERDGAccessDomain::Compute: return 0xffed8cb7u;
			case ERDGAccessDomain::Copy: return 0xff8fc24du;
			}
			return 0xffaaaaaau;
		}

		auto Wire(FVector2f A, FVector2f B, std::optional<float> Bypass, float Gap) -> std::vector<FVector2f>
		{
			std::vector<FVector2f> Points{A};
			auto Curve = [&](FVector2f End, float Lead) {
				const auto Start = Points.back();
				for (int I = 1; I <= 16; ++I)
				{
					const float T = I / 16.f, S = 1 - T;
					Points.push_back(Start + (End - Start) * (T*T*(3 - 2*T))
						+ FVector2f{3*S*T*(S - T)*Lead, 0});
				}
			};
			// Bypass intermediate columns instead of drawing through their nodes.
			if (Bypass)
			{
				Curve({A.x + Gap * .8f, *Bypass}, Gap * .45f);
				Points.push_back({B.x - Gap * .8f, *Bypass});
				Curve(B, Gap * .45f);
			}
			else Curve(B, Gap * .5f);
			return Points;
		}

		// Carry dash phase across curve segments in screen space, independent of zoom.
		auto Stroke(FMonaWindowElementList& Out, int Layer, std::vector<FVector2f> Points,
			Diagnostics::ELinkKind Kind, uint32 Color, float Width) -> void
		{
			if (Kind == Diagnostics::ELinkKind::Data)
			{
				FMonaDrawElement::MakeLines(Out, Layer, {}, std::move(Points), Color, Width);
				return;
			}
			const float Dash = Kind == Diagnostics::ELinkKind::WriteOrder ? 9.f : 2.f;
			const float Period = Dash + 5;
			float Phase = 0;
			for (size_t I = 1; I < Points.size(); ++I)
			{
				const auto Start = Points[I - 1], Delta = Points[I] - Start;
				const float Length = Math::Length(Delta);
				if (Length <= 0) continue;
				for (float D = -Phase; D < Length; D += Period)
				{
					if (D + Dash <= 0) continue;
					const auto A = Start + Delta * (std::max(0.f, D) / Length);
					const auto B = Start + Delta * (std::min(Length, D + Dash) / Length);
					FMonaDrawElement::MakeLines(Out, Layer, {}, {A, B}, Color, Width);
				}
				Phase = std::fmod(Phase + Length, Period);
			}
		}

		auto DistanceSquared(FVector2f P, FVector2f A, FVector2f B) -> float
		{
			auto Dot = [](FVector2f U, FVector2f V) { return U.x * V.x + U.y * V.y; };
			const auto D = B - A;
			const float T = std::clamp(Dot(P - A, D) / std::max(.001f, Dot(D, D)), 0.f, 1.f);
			const auto Delta = P - A - D * T;
			return Dot(Delta, Delta);
		}
	}

	auto GraphTip(std::string Text) -> std::shared_ptr<const FMonaToolTip>
	{
		auto Tip = std::make_shared<FMonaToolTip>();
		Tip->Text = Text;
		Tip->MakeContent = [Text = std::move(Text)] {
			auto Body = MNew<MVerticalBox>({});
			const auto Split = Text.find('\n');
			Body->AddSlot({.Content = MNew<MWrappedLabel>({.Text = Text.substr(0, Split), .Role = "Heading"})});
			if (Split != std::string::npos)
				Body->AddSlot({.Content = MNew<MWrappedLabel>({.Text = Text.substr(Split + 1)}), .Layout = {.Padding = {0, 4, 0, 0}}});
			return Body;
		};
		return Tip;
	}

	auto MWireSample::OnPaint(FMonaWindowElementList& Out, FMonaRect Bounds, FMonaRect Clip) const -> void
	{
		const float Y = (Bounds.Min.y + Bounds.Max.y) * .5f;
		Stroke(Out, 0, {{Bounds.Min.x, Y}, {Bounds.Max.x, Y}}, Kind,
			MonaCoreStyle::Resolve(GetStyleSet()).GetWidgetStyle<FMonaLabelStyle>("Caption").Text.Foreground, 2);
	}

	MPassDiagram::MPassDiagram(std::shared_ptr<const FRDGCapture> Data, std::string_view Filter, bool OnlyData)
		: Projection(*Data, Filter, OnlyData), Capture(std::move(Data))
	{
		SetName("PassCanvas");
		if (Projection.Passes.empty()) return;
		struct FCounts { size_t Inputs = 0, Outputs = 0, Upstream = 0, Downstream = 0; };
		std::vector<FCounts> Counts(Projection.Passes.size());
		Access.resize(Counts.size());
		for (const auto& Users : Projection.ResourceUsers)
			for (const auto& [Index, Role] : Users)
			{
				if (!Projection.Visible[Index]) continue;
				auto& Count = Counts[Projection.Rows[Index]];
				Count.Inputs += Role.Input;
				Count.Outputs += Role.Output;
			}
		for (const auto& Edge : Projection.Links)
		{
			++Counts[Edge.From].Downstream;
			++Counts[Edge.To].Upstream;
		}
		size_t Best = 0;
		for (auto Index : Projection.Passes)
		{
			const auto& Pass = Capture->Passes[Index];
			const auto Row = Projection.Rows[Index];
			const auto& C = Counts[Row];
			Tips.push_back(std::format("{}\n{}  ·  #{}\nInputs {}    Outputs {}\nUpstream {}    Downstream {}",
				Pass.Name, Diagnostics::PassTypeLabel(Pass), Pass.DeclarationIndex, C.Inputs, C.Outputs, C.Upstream, C.Downstream));
			const auto Degree = C.Upstream + C.Downstream;
			if (Projection.Matches[Index] && (!Selected || (Filter.empty() && Degree > Best)))
			{
				Selected = Row;
				Best = Degree;
			}
		}
		LayoutPasses();
		if (!Filter.empty() || Projection.ColumnSizes.size() > 3) Manual = FCamera{Centers[*Selected], Filter.empty() ? .8f : 1.f};
	}

	auto MPassDiagram::LayoutPasses() -> void
	{
		VisibleRows.clear();
		Centers.resize(Projection.Passes.size());
		Paths.clear();
		TopEdge = 0;
		if (!Selected) return;
		// Wide graphs need room for multi-line labels even when many columns fit on screen.
		const bool Wide = !Focus && Projection.ColumnSizes.size() > 3;
		Half = Wide ? FVector2f{96, 58} : FVector2f{116, 32};
		const auto Step = Wide ? FVector2f{244, 196} : FVector2f{310, 84};
		if (Focus)
		{
			std::vector<size_t> Inputs, Outputs;
			for (const auto& Edge : Projection.Links)
			{
				if (Edge.To == Selected) Inputs.push_back(Edge.From);
				if (Edge.From == Selected) Outputs.push_back(Edge.To);
			}
			const auto Rows = std::max({size_t(1), Inputs.size(), Outputs.size()});
			Extent = {2 * (Half.x + Step.x), 2 * Half.y + Step.y * (Rows - 1)};
			Centers[*Selected] = Extent * .5f;
			VisibleRows.push_back(*Selected);
			auto Place = [&](const std::vector<size_t>& Side, float X) {
				float Y = (Extent.y + Step.y * (1.f - Side.size())) * .5f;
				for (auto Row : Side)
				{
					VisibleRows.push_back(Row);
					Centers[Row] = {X, Y};
					Y += Step.y;
				}
			};
			Place(Inputs, Half.x);
			Place(Outputs, Extent.x - Half.x);
		}
		else
		{
			Extent = {Step.x * (Projection.ColumnSizes.size() - 1) + Half.x * 2,
				Step.y * (*std::ranges::max_element(Projection.ColumnSizes) - 1) + Half.y * 2};
			for (size_t Row = 0; Row < Centers.size(); ++Row)
			{
				const auto Column = Projection.Columns[Row];
				const float Top = (Extent.y - Step.y * (Projection.ColumnSizes[Column] - 1)) * .5f;
				Centers[Row] = {Half.x + Step.x * Column, Top + Step.y * Projection.Lanes[Row]};
				VisibleRows.push_back(Row);
			}
		}
		BottomEdge = Extent.y;
		const FVector2f Port{Half.x, 0};
		Paths.resize(Projection.Links.size());
		for (size_t I = 0; I < Paths.size(); ++I)
		{
			const auto& Edge = Projection.Links[I];
			if (Focus && Edge.From != Selected && Edge.To != Selected) continue;
			const auto Left = Projection.Columns[Edge.From], Right = Projection.Columns[Edge.To];
			std::optional<float> Bypass;
			if (!Focus && Right > Left + 1)
			{
				// Route around only the intervening stacks, on the nearer side.
				const auto& Counts = Projection.ColumnSizes;
				const size_t Tallest = *std::max_element(Counts.begin() + Left + 1, Counts.begin() + Right);
				const float Offset = (Tallest - 1) * Step.y * .5f + Half.y + 24 + 18 * (I % 6);
				const bool Above = Centers[Edge.From].y + Centers[Edge.To].y < Extent.y;
				Bypass = Extent.y * .5f + (Above ? -Offset : Offset);
				TopEdge = std::min(TopEdge, *Bypass);
				BottomEdge = std::max(BottomEdge, *Bypass);
			}
			Paths[I] = Wire(Centers[Edge.From] + Port, Centers[Edge.To] - Port, Bypass, Step.x - 2 * Half.x);
		}
	}

	auto MPassDiagram::MapHeight(FVector2f Size) const -> float
	{
		return !Focus && Size.y >= 260 && Size.x >= 360 && Extent.x > Size.x ? 84.f : 0.f;
	}

	auto MPassDiagram::AccessColor(Diagnostics::FResourcePorts Use) -> uint32
	{
		return !Use.Input ? 0xff429bffu : !Use.Output ? 0xffed9948u : 0xffee87bdu;
	}

	auto MPassDiagram::SetResource(std::optional<uint32> Id, bool Frame) -> void
	{
		Resource = Id;
		std::ranges::fill(Access, std::nullopt);
		if (Id)
			for (const auto& [Index, Role] : Projection.ResourceUsers[*Id])
				if (Projection.Visible[Index]) Access[Projection.Rows[Index]] = Role;
		Hover({}, {});
		if (Frame)
		{
			Fit();
			for (auto Row : VisibleRows)
			{
				if (!Access[Row]) continue;
				const auto P = Centers[Row];
				if (!Framed) Framed = FMonaRect{P - Half, P + Half};
				Framed->Min = glm::min(Framed->Min, P - Half);
				Framed->Max = glm::max(Framed->Max, P + Half);
			}
		}
		Repaint();
	}

	auto MPassDiagram::Camera(FVector2f Size) const -> FCamera
	{
		if (Manual) return *Manual;
		if (Centers.empty()) return {{}, 1};
		const auto Min = Framed ? Framed->Min : FVector2f{0, TopEdge};
		const auto Span = Framed ? Framed->Max - Min : FVector2f{Extent.x, BottomEdge - TopEdge};
		const float Scale = std::min((Size.x - 32) / Span.x, (Size.y - 32) / Span.y);
		return {Min + Span * .5f, std::clamp(Scale, Framed ? .30f : .001f, 1.2f)};
	}

	auto MPassDiagram::Fit() -> void
	{
		Manual.reset();
		Framed.reset();
		Hover({}, {});
		Repaint();
	}

	auto MPassDiagram::SetFocusDependencies(bool On) -> void
	{
		if (Focus == On) return;
		Focus = On;
		LayoutPasses();
		Fit();
		if (!Focus && Selected && Projection.ColumnSizes.size() > 3)
			Manual = FCamera{Centers[*Selected], .8f};
	}

	auto MPassDiagram::Select(size_t Row, bool Center) -> void
	{
		const bool Changed = std::exchange(Selected, Row) != Row;
		if (Focus && Changed)
		{
			LayoutPasses();
			Fit();
		}
		else if (Center)
		{
			Manual = FCamera{Centers[Row], 1};
			Hover({}, {});
		}
		Repaint();
		if (OnPassSelected) OnPassSelected();
	}

	auto MPassDiagram::Hover(std::optional<size_t> Row, std::optional<size_t> Link) -> void
	{
		if (Hovered == Row && HoveredLink == Link) return;
		Hovered = Row;
		HoveredLink = Link;
		if (Link)
		{
			const auto& Edge = Projection.Links[*Link];
			SetToolTip(GraphTip(std::format("{} → {}\n{}", Capture->Passes[PassIndex(Edge.From)].Name,
				Capture->Passes[PassIndex(Edge.To)].Name, Edge.Reasons)));
		}
		else if (Row && Access[*Row])
		{
			const auto Use = *Access[*Row];
			const auto Role = !Use.Input ? "Writes" : !Use.Output ? "Reads" : "Reads and writes";
			SetToolTip(GraphTip(std::format("{}\n{}  {}", Tips[*Row], Role, Capture->Resources[*Resource].Name)));
		}
		else SetToolTip(Row ? GraphTip(Tips[*Row]) : nullptr);
		Repaint();
	}

	auto MPassDiagram::OnHoverChanged(bool Inside) -> void
	{
		if (!Inside) Hover({}, {});
	}

	auto MPassDiagram::OnMouseCaptureLost(const FMonaCaptureLostEvent& Event) -> void
	{
		if (Panning || MapDrag) CancelPan();
	}

	auto MPassDiagram::OnFocusLost(const FMonaFocusEvent& Event) -> void
	{
		CancelPan();
	}

	auto MPassDiagram::OnKeyDown(const FMonaGeometry& Geometry, const FMonaKeyEvent& Event) -> FMonaReply
	{
		if (!Event.IsCancel() || (!Panning && !MapDrag)) return FMonaReply::Unhandled();
		CancelPan();
		return FMonaReply::Handled().ReleaseMouseCapture();
	}

	auto MPassDiagram::CancelPan() -> void
	{
		Panning = MapDrag = false;
		BackgroundClick.reset();
		Hover({}, {});
	}

	auto MPassDiagram::OnMouseButtonDoubleClick(const FMonaGeometry& Geometry, const FMonaPointerEvent& Event) -> FMonaReply
	{
		auto Reply = OnMouseButtonDown(Geometry, Event);
		if (Reply.IsEventHandled() && Hovered)
		{
			if (!Focus && OnFocusRequested) OnFocusRequested();
			Fit();
		}
		return Reply;
	}

	auto MPassDiagram::OnMouseButtonDown(const FMonaGeometry& Geometry, const FMonaPointerEvent& Event) -> FMonaReply
	{
		if (Event.Button == EMouseButton::Right) return FMonaReply::Unhandled();
		const auto Local = Geometry.SurfaceToLocal(Event.Position);
		const auto Bounds = GetArrangedBounds();
		auto Size = Bounds.Max - Bounds.Min;
		const float Strip = MapHeight(Size);
		Size.y -= Strip;
		const auto View = Camera(Size);
		Pointer = Local;
		if (Event.Button == EMouseButton::Left && Strip && Local.y >= Size.y)
		{
			Hover({}, {});
			MapDrag = true;
			MoveMap(Local, Size, Strip);
			return FMonaReply::Handled().CaptureMouse(shared_from_this());
		}
		const auto Delta = Local - Size * .5f;
		const auto World = View.Center + Delta / View.Zoom;
		if (Event.Button == EMouseButton::Left)
		{
			for (auto I : VisibleRows)
			{
				const auto P = Centers[I];
				if (!FMonaRect{P - Half, P + Half}.Contains(World)) continue;
				Hover(I, {});
				Select(I);
				return FMonaReply::Handled().SetUserFocus(shared_from_this());
			}
		}
		Panning = true;
		BackgroundClick = Event.Button == EMouseButton::Left && !NearestPath(World, View.Zoom) ? std::optional(Local) : std::nullopt;
		Hover({}, {});
		return FMonaReply::Handled().SetUserFocus(shared_from_this()).CaptureMouse(shared_from_this());
	}

	auto MPassDiagram::OnMouseMove(const FMonaGeometry& Geometry, const FMonaPointerEvent& Event) -> FMonaReply
	{
		const auto Local = Geometry.SurfaceToLocal(Event.Position);
		const auto Bounds = GetArrangedBounds();
		auto Size = Bounds.Max - Bounds.Min;
		const float Strip = MapHeight(Size);
		Size.y -= Strip;
		const auto View = Camera(Size);
		const auto Previous = std::exchange(Pointer, Local);
		if (MapDrag)
		{
			if (Strip) MoveMap(Local, Size, Strip);
			return FMonaReply::Handled();
		}
		if (Panning)
		{
			Manual = FCamera{View.Center - (Local - Previous) / View.Zoom, View.Zoom};
			if (BackgroundClick && glm::distance(Local, *BackgroundClick) > 3) BackgroundClick.reset();
			Repaint();
			return FMonaReply::Handled();
		}
		if (Strip && Local.y >= Size.y)
		{
			Hover({}, {});
			return FMonaReply::Handled();
		}
		const auto Delta = Local - Size * .5f;
		const auto World = View.Center + Delta / View.Zoom;
		for (auto I : VisibleRows)
		{
			const auto P = Centers[I];
			if (!FMonaRect{P - Half, P + Half}.Contains(World)) continue;
			Hover(I, {});
			return FMonaReply::Handled();
		}
		Hover({}, NearestPath(World, View.Zoom));
		return FMonaReply::Handled();
	}

	auto MPassDiagram::OnMouseButtonUp(const FMonaGeometry& Geometry, const FMonaPointerEvent& Event) -> FMonaReply
	{
		if (!HasCapture() || Event.Button == EMouseButton::Right) return FMonaReply::Unhandled();
		if (!MapDrag && !Panning) return FMonaReply::Handled().ReleaseMouseCapture();
		OnMouseMove(Geometry, Event);
		Panning = MapDrag = false;
		if (std::exchange(BackgroundClick, {}) && Resource && OnPassSelected) OnPassSelected();
		return FMonaReply::Handled().ReleaseMouseCapture();
	}

	auto MPassDiagram::OnMouseWheel(const FMonaGeometry& Geometry, const FMonaPointerEvent& Event) -> FMonaReply
	{
		if (Centers.empty()) return FMonaReply::Unhandled();
		const auto Local = Geometry.SurfaceToLocal(Event.Position);
		const auto Bounds = GetArrangedBounds();
		auto Size = Bounds.Max - Bounds.Min;
		const float Strip = MapHeight(Size);
		Size.y -= Strip;
		const auto View = Camera(Size);
		if (Local.y >= Size.y) return FMonaReply::Handled();
		const auto Delta = Local - Size * .5f;
		const auto World = View.Center + Delta / View.Zoom;
		const float Minimum = std::min({.25f, Size.x / Extent.x, Size.y / (BottomEdge - TopEdge)});
		const float Zoom = std::clamp(View.Zoom * std::pow(1.2f, Event.WheelDelta), Minimum * .5f, 2.f);
		Manual = FCamera{World - Delta / Zoom, Zoom};
		Hover({}, {});
		Repaint();
		return FMonaReply::Handled();
	}

	auto MPassDiagram::MoveMap(FVector2f Local, FVector2f Size, float Strip) -> void
	{
		const auto View = Camera(Size);
		const auto X = std::clamp((Local.x - MapInset) / (Size.x - 2 * MapInset), 0.f, 1.f);
		const auto Y = std::clamp((Local.y - Size.y - MapInset) / (Strip - 2 * MapInset), 0.f, 1.f);
		const float Zoom = std::max(1.f, View.Zoom);
		auto Center = [Zoom](float Position, float Span, float Screen) {
			const float Margin = std::min(Span, (Screen - 36) / Zoom) * .5f;
			return std::clamp(Position * Span, Margin, Span - Margin);
		};
		Manual = FCamera{{Center(X, Extent.x, Size.x), Center(Y, Extent.y, Size.y)}, Zoom};
		Repaint();
	}

	auto MPassDiagram::NearestPath(FVector2f World, float Zoom) const -> std::optional<size_t>
	{
		std::optional<size_t> Nearest;
		float Best = 25.f / (Zoom * Zoom);
		for (size_t I = 0; I < Paths.size(); ++I)
			for (size_t J = 1; J < Paths[I].size(); ++J)
			{
				const float D = DistanceSquared(World, Paths[I][J-1], Paths[I][J]);
				if (D < Best)
				{
					Best = D;
					Nearest = I;
				}
			}
		return Nearest;
	}

	auto MPassDiagram::PaintMap(FMonaWindowElementList& Out, FMonaRect Bounds, FMonaRect Clip, FCamera View) const -> void
	{
		const auto& Style = MonaCoreStyle::Resolve(GetStyleSet());
		const auto& ToolBarStyle = Style.GetWidgetStyle<FMonaBrush>("ToolBar");
		const auto& LabelStyle = Style.GetWidgetStyle<FMonaLabelStyle>("Label");
		const auto& InfoMarkStyle = Style.GetWidgetStyle<FMonaBrush>("InfoMark");
		const float Strip = MapHeight(Bounds.Max - Bounds.Min);
		const FVector2f End{Bounds.Max.x, Bounds.Max.y - Strip};
		const auto HalfView = (End - Bounds.Min) / (2 * View.Zoom);
		Bounds.Min.y = End.y;
		FMonaDrawElement::MakeBox(Out, 0, {Bounds}, ToolBarStyle.Tint);
		const FVector2f Padding{MapInset, MapInset};
		const auto Size = Bounds.Max - Bounds.Min - Padding * 2.f;
		const FVector2f Scale{Size.x / Extent.x, Size.y / Extent.y};
		auto Map = [&](FVector2f P) {
			return Bounds.Min + Padding + FVector2f{P.x * Scale.x, P.y * Scale.y};
		};
		Out.PushClip(Bounds);
		for (auto Row : VisibleRows)
		{
			const auto P = Centers[Row];
			FMonaDrawElement::MakeBox(Out, 1, {{Map(P - Half), Map(P + Half)}},
				Access[Row] ? AccessColor(*Access[Row]) : Resource ? 0xff514842u :
				Selected == Row ? LabelStyle.Text.Foreground : PassColor(Capture->Passes[PassIndex(Row)].Type), {1});
		}
		FMonaDrawElement::MakeBox(Out, 2, {{Map(View.Center - HalfView), Map(View.Center + HalfView)}},
			(InfoMarkStyle.Tint & 0xffffff) | 0x33000000, {3, 1.5f, InfoMarkStyle.Tint});
		Out.PopClip();
	}

	auto MPassDiagram::OnPaint(FMonaWindowElementList& Out, FMonaRect Bounds, FMonaRect Clip) const -> void
	{
		const auto& Style = MonaCoreStyle::Resolve(GetStyleSet());
		const auto& MenuBarStyle = Style.GetWidgetStyle<FMonaBrush>("MenuBar");
		const auto& InfoMarkStyle = Style.GetWidgetStyle<FMonaBrush>("InfoMark");
		const auto& SuccessMarkStyle = Style.GetWidgetStyle<FMonaBrush>("SuccessMark");
		const auto& CaptionStyle = Style.GetWidgetStyle<FMonaLabelStyle>("Caption");
		const auto& SeparatorStyle = Style.GetWidgetStyle<FMonaBrush>("Separator");
		const auto& TableRowStyle = Style.GetWidgetStyle<FMonaTableRowStyle>("TableRow");
		const auto& ToolBarStyle = Style.GetWidgetStyle<FMonaBrush>("ToolBar");
		const auto& LabelStyle = Style.GetWidgetStyle<FMonaLabelStyle>("Label");
		const float Strip = MapHeight(Bounds.Max - Bounds.Min);
		const auto View = Camera(Bounds.Max - Bounds.Min - FVector2f{0, Strip});
		if (Strip)
		{
			PaintMap(Out, Bounds, Clip, View);
			Bounds.Max.y -= Strip;
			Clip.Max.y = std::min(Clip.Max.y, Bounds.Max.y);
			Out.PushClip(Clip);
		}
		const auto Geometry = GetArrangedGeometry();
		FMonaDrawElement::MakeBox(Out, -3, {Bounds}, MenuBarStyle.Tint);
		const auto Origin = (Bounds.Min + Bounds.Max) * .5f - View.Center * View.Zoom;
		auto Project = [&](FVector2f Point) { return Origin + Point * View.Zoom; };
		const auto Active = Resource ? std::nullopt : (Hovered ? Hovered : Selected);

		for (size_t I = 0; I < Paths.size(); ++I)
		{
			const auto& Edge = Projection.Links[I];
			const bool Related = Resource && std::ranges::find(Edge.Resources, *Resource) != Edge.Resources.end();
			const bool Bright = Related || (HoveredLink ? HoveredLink == I : Active == Edge.From || Active == Edge.To);
			const auto& Path = Paths[I];
			if (Path.empty()) continue;
			const auto A = Project(Path.front()), B = Project(Path.back());
			if (A.x > Clip.Max.x || B.x < Clip.Min.x) continue;
			std::vector<FVector2f> Points;
			Points.reserve(Path.size());
			for (auto P : Path) Points.push_back(Project(P));
			const uint32 Color = Related ? AccessColor(*Access[Edge.To]) : Bright ? (Edge.To == Active ? InfoMarkStyle.Tint : SuccessMarkStyle.Tint)
				: (CaptionStyle.Text.Foreground & 0xffffff) | (Resource ? 0x18000000 : 0x38000000);
			const int Layer = Bright ? -1 : -2;
			Stroke(Out, Layer, std::move(Points), Edge.Kind, Color, Bright ? 2.f : 1.f);
			const float Arrow = std::min(7.f, 12.f * View.Zoom);
			FMonaDrawElement::MakeLines(Out, Layer, {}, {B - FVector2f{Arrow, Arrow*.65f}, B, B - FVector2f{Arrow, -Arrow*.65f}}, Color, 2);
		}
		for (auto I : VisibleRows)
		{
			const auto P = Project(Centers[I]), Radius = Half * View.Zoom;
			const FMonaRect Box{P - Radius, P + Radius};
			if (Box.Min.x > Clip.Max.x || Box.Max.x < Clip.Min.x || Box.Min.y > Clip.Max.y || Box.Max.y < Clip.Min.y) continue;
			const auto& Pass = Capture->Passes[PassIndex(I)];
			const bool Chosen = !Resource && Selected == I;
			const bool Dim = Resource && !Access[I] && Hovered != I;
			const uint32 Accent = Access[I] ? AccessColor(*Access[I]) : Dim ? SeparatorStyle.Tint : PassColor(Pass.Type);
			const uint32 Outline = Chosen ? TableRowStyle.Selector.Tint : Access[I] || Hovered == I ? Accent : SeparatorStyle.Tint;
			const float Z = View.Zoom;
			const auto Fill = Chosen || Hovered == I ? TableRowStyle.Inactive.Tint : ToolBarStyle.Tint;
			FMonaDrawElement::MakeBox(Out, 0, {Box}, Dim ? MenuBarStyle.Tint : Fill,
				{6 * Z, std::min(Radius.y, Chosen || Access[I] ? 2.f : 1.f), Outline});
			FMonaDrawElement::MakeBox(Out, 1, {{Box.Min + FVector2f{5, 7} * Z,
				{Box.Min.x + 9 * Z, Box.Max.y - 7 * Z}}}, Accent, {2 * Z});
			if (Z < .15f) continue;
			const float Width = (2 * Half.x - 24) * Z;
			const float Height = (2 * Half.y - 10) * Z;
			auto Face = LabelStyle.Text;
			Face.FontSize = std::max(Z < .35f ? 9.f : 11.f, 14 * Z);
			Face.LineHeight = Face.Baseline = 0;
			Face.Weight = 600;
			std::string_view Name = Pass.Name;
			if (Name.starts_with("Scene.")) Name.remove_prefix(6);
			const auto Split = Name.rfind('.');
			const std::string Leaf(Name.substr(Split + 1));
			const auto Number = std::format("#{}", Pass.DeclarationIndex);
			Mona::FTextLayout Title;
			Title.Reflow(Leaf, Face);
			if (Title.Size.x > Width)
			{
				Title.Reflow(BreakIdentifier(Leaf), Face, Width);
				if (Title.Size.y > Height) Title.Reflow(Leaf, Face, Width);
			}
			else if (Split != Name.npos && Z >= .7f)
			{
				Title.Reflow(std::string(Name), Face);
				if (Title.Size.x > Width)
					Title.Reflow(std::string(Name.substr(0, Split)) + "\n" + Leaf, Face);
				if (Title.Size.x > Width || Title.Size.y > Height) Title.Reflow(Leaf, Face);
			}
			const bool NumberOnly = Title.Size.y > Height || Title.Size.x > Width;
			if (NumberOnly)
			{
				Face.FontSize = std::max(8.f, std::min(10.f, Height * .75f));
				Title.Reflow(Number, Face);
			}

			Face.Weight = 400;
			Face.FontSize = std::max(9.f, 12 * Z);
			const auto Detail = std::format("{}  {}", Diagnostics::PassTypeLabel(Pass), Number);
			const auto Meta = Mona::ShapeText(Detail, Face);
			const float Gap = 5 * Z;
			const bool ShowMeta = !NumberOnly && Meta && Meta->Size.x <= Width && Title.Size.y + Gap + Meta->Size.y <= Height;
			const float Top = P.y - (Title.Size.y + (ShowMeta ? Gap + Meta->Size.y : 0.f)) * .5f;
			Out.PushClip(Box);
			auto DrawLine = [&](const Mona::FShapedGlyphSequencePtr& Run, float Y, uint32 Color) {
				if (!Run) return;
				const float X = P.x + 4 * Z - Run->Size.x * .5f;
				FMonaDrawElement::MakeShapedText(Out, 2, Geometry.ToPaintGeometry({X, Y}, Run->Size), Run,
					EMonaDrawEffect::None, Dim ? (Color & 0xffffff) | 0x65000000 : Color);
			};
			for (const auto& Line : Title.Lines) DrawLine(Line.Run, Top + Line.Top, LabelStyle.Text.Foreground);
			if (ShowMeta) DrawLine(Meta, Top + Title.Size.y + Gap, CaptionStyle.Text.Foreground);
			Out.PopClip();
		}
		if (Strip) Out.PopClip();
	}
}
