#include "Panels/MPassDiagram.h"

#include "RDG/RDGDiagnostics.h"
#include "Rendering/MonaDrawContext.h"
#include "Widgets/MControls.h"

namespace Durin::LevelEditor
{
	namespace
	{
		const FVector2f Half{116, 32}, Step{310, 84};
		constexpr float MapInset = 10;

		auto PassColor(ERDGPassType Type) -> uint32
		{
			switch (Type)
			{
			case ERDGPassType::Graphics: return 0xffed9948u;
			case ERDGPassType::Compute: return 0xffed8cb7u;
			case ERDGPassType::Copy: return 0xff8fc24du;
			}
			return 0xffaaaaaau;
		}

		auto Wire(FVector2f A, FVector2f B, std::optional<float> Bypass) -> std::vector<FVector2f>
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
				Curve({A.x + 62, *Bypass}, 36);
				Points.push_back({B.x - 62, *Bypass});
				Curve(B, 36);
			}
			else Curve(B, 38);
			return Points;
		}

		// Carry dash phase across curve segments in screen space, independent of zoom.
		auto Stroke(FMonaDrawContext& Draw, int Layer, std::vector<FVector2f> Points,
			Diagnostics::ELinkKind Kind, uint32 Color, float Width) -> void
		{
			if (Kind == Diagnostics::ELinkKind::Data)
			{
				Draw.MakeLines(Layer, std::move(Points), Color, Width);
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
					Draw.MakeLines(Layer, {A, B}, Color, Width);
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

	auto MWireSample::OnPaint(FMonaWindowElementList& Out, FMonaRect Bounds, FMonaRect Clip) const -> void
	{
		const float Y = (Bounds.Min.y + Bounds.Max.y) * .5f;
		FMonaDrawContext Draw(Out, Clip);
		Stroke(Draw, 0, {{Bounds.Min.x, Y}, {Bounds.Max.x, Y}}, Kind,
			FMonaStyleSet::Resolve(GetStyleSet()).Caption.Text.Foreground, 2);
	}

	MPassDiagram::MPassDiagram(std::shared_ptr<const FRDGCapture> Data, std::string_view Filter)
		: Projection(*Data, Filter), Capture(std::move(Data))
	{
		SetName("PassCanvas");
		if (Projection.Passes.empty()) return;
		std::vector<size_t> Degree(Projection.Passes.size());
		for (auto Index : Projection.Passes)
		{
			Tips.push_back(Capture->Passes[Index].Name);
			if (!Selected && Projection.Matches[Index]) Selected = Projection.Rows[Index];
		}
		for (const auto& [From, To, Reasons, Kind] : Projection.Links)
		{
			++Degree[From];
			++Degree[To];
			Tips[From] += std::format("\nTo {} | {}", Capture->Passes[PassIndex(To)].Name, Reasons);
			Tips[To] += std::format("\nFrom {} | {}", Capture->Passes[PassIndex(From)].Name, Reasons);
		}
		if (Filter.empty()) Selected = std::ranges::max_element(Degree) - Degree.begin();
		LayoutPasses();
		if (!Filter.empty() || Projection.ColumnSizes.size() > 3) Manual = FCamera{Centers[*Selected], 1};
	}

	auto MPassDiagram::LayoutPasses() -> void
	{
		VisibleRows.clear();
		Centers.resize(Projection.Passes.size());
		Paths.clear();
		TopEdge = 0;
		if (!Selected) return;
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
				const float Offset = (Tallest - 1) * Step.y * .5f + Half.y + 18 + 14 * (I % 6);
				const bool Above = Centers[Edge.From].y + Centers[Edge.To].y < Extent.y;
				Bypass = Extent.y * .5f + (Above ? -Offset : Offset);
				TopEdge = std::min(TopEdge, *Bypass);
				BottomEdge = std::max(BottomEdge, *Bypass);
			}
			Paths[I] = Wire(Centers[Edge.From] + Port, Centers[Edge.To] - Port, Bypass);
		}
	}

	auto MPassDiagram::MapHeight(FVector2f Size) const -> float
	{
		return !Focus && Size.y >= 260 && Size.x >= 360 && Extent.x > Size.x ? 84.f : 0.f;
	}

	auto MPassDiagram::Camera(FVector2f Size) const -> FCamera
	{
		if (Manual) return *Manual;
		if (Centers.empty()) return {{}, 1};
		const FVector2f Min{0, TopEdge};
		const FVector2f Span{Extent.x, BottomEdge - TopEdge};
		const float Scale = std::min((Size.x - 32) / Span.x, (Size.y - 32) / Span.y);
		return {Min + Span * .5f, std::clamp(Scale, .001f, 1.2f)};
	}

	auto MPassDiagram::Fit() -> void
	{
		Manual.reset();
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
			Manual = FCamera{Centers[*Selected], 1};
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
		if (Changed && OnSelectionChanged) OnSelectionChanged();
	}

	auto MPassDiagram::Hover(std::optional<size_t> Row, std::optional<size_t> Link) -> void
	{
		if (Hovered == Row && HoveredLink == Link) return;
		Hovered = Row;
		HoveredLink = Link;
		if (Link)
		{
			const auto& Edge = Projection.Links[*Link];
			SetToolTipText(std::format("{} -> {}\n{}", Capture->Passes[PassIndex(Edge.From)].Name,
				Capture->Passes[PassIndex(Edge.To)].Name, Edge.Reasons));
		}
		else SetToolTipText(Row ? std::string_view(Tips[*Row]) : std::string_view{});
		Repaint();
	}

	auto MPassDiagram::OnHoverChanged(bool Inside) -> void
	{
		if (!Inside) Hover({}, {});
	}

	auto MPassDiagram::OnInput(const FMonaInput& Event) -> FMonaReply
	{
		const auto Type = Event.Type;
		if (Type == EMonaInput::CaptureLost || Type == EMonaInput::FocusLost || Event.IsCancel())
		{
			Panning = MapDrag = false;
			Hover({}, {});
			return {.bRelease = true};
		}
		const auto Local = Event.GetLocalPosition();
		if (!Local) return {};
		const auto Bounds = GetArrangedBounds();
		auto Size = Bounds.Max - Bounds.Min;
		const float Strip = MapHeight(Size);
		Size.y -= Strip;
		const auto View = Camera(Size);
		if (!Panning && Strip && (MapDrag || Local->y >= Size.y))
		{
			Hover({}, {});
			if (Type == EMonaInput::Down || MapDrag)
			{
				const auto X = std::clamp((Local->x - MapInset) / (Size.x - 2 * MapInset), 0.f, 1.f);
				const auto Y = std::clamp((Local->y - Size.y - MapInset) / (Strip - 2 * MapInset), 0.f, 1.f);
				const float Zoom = std::max(1.f, View.Zoom);
				auto Center = [Zoom](float Position, float Span, float Screen) {
					const float Margin = std::min(Span, (Screen - 36) / Zoom) * .5f;
					return std::clamp(Position * Span, Margin, Span - Margin);
				};
				Manual = FCamera{{Center(X, Extent.x, Size.x), Center(Y, Extent.y, Size.y)}, Zoom};
				MapDrag = Type != EMonaInput::Up;
				Repaint();
				return {.bHandled = true, .bCapture = Type == EMonaInput::Down, .bRelease = !MapDrag};
			}
			return {.bHandled = true};
		}
		const auto Delta = *Local - Size * .5f;
		const auto World = View.Center + Delta / View.Zoom;
		const auto Previous = std::exchange(Pointer, *Local);
		if (Type == EMonaInput::Wheel && !Centers.empty())
		{
			const float Minimum = std::min({.25f, Size.x / Extent.x, Size.y / (BottomEdge - TopEdge)});
			const float Zoom = std::clamp(View.Zoom * std::pow(1.2f, Event.WheelDelta), Minimum * .5f, 2.f);
			Manual = FCamera{World - Delta / Zoom, Zoom};
			Hover({}, {});
			Repaint();
			return {.bHandled = true};
		}
		if (Panning && (Type == EMonaInput::Move || Type == EMonaInput::MiddleUp || Type == EMonaInput::Up))
		{
			Manual = FCamera{View.Center - (*Local - Previous) / View.Zoom, View.Zoom};
			Panning = Type == EMonaInput::Move;
			Repaint();
			return {.bHandled = true, .bRelease = !Panning};
		}
		if (Type != EMonaInput::Down && Type != EMonaInput::MiddleDown && Type != EMonaInput::Move) return {};
		if (Type != EMonaInput::MiddleDown)
		{
			for (auto I : VisibleRows)
			{
				const auto P = Centers[I];
				if (!FMonaRect{P - Half, P + Half}.Contains(World)) continue;
				Hover(I, {});
				if (Type == EMonaInput::Down)
				{
					Select(I);
					if (Event.bDoubleClick)
					{
						if (!Focus && OnFocusRequested) OnFocusRequested();
						Fit();
					}
				}
				return {.bHandled = true, .bFocus = Type == EMonaInput::Down};
			}
		}
		if (Type != EMonaInput::Move)
		{
			Panning = true;
			Hover({}, {});
			return {.bHandled = true, .bFocus = true, .bCapture = true};
		}
		std::optional<size_t> Nearest;
		float Best = 25.f / (View.Zoom * View.Zoom);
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
		Hover({}, Nearest);
		return {.bHandled = true};
	}

	auto MPassDiagram::PaintMap(FMonaWindowElementList& Out, FMonaRect Bounds, FMonaRect Clip, FCamera View) const -> void
	{
		const auto& Style = FMonaStyleSet::Resolve(GetStyleSet());
		const float Strip = MapHeight(Bounds.Max - Bounds.Min);
		const FVector2f End{Bounds.Max.x, Bounds.Max.y - Strip};
		const auto HalfView = (End - Bounds.Min) / (2 * View.Zoom);
		Bounds.Min.y = End.y;
		FMonaDrawContext Draw(Out, Clip);
		Draw.MakeBox(0, Bounds, Style.ToolBar.Tint);
		const FVector2f Padding{MapInset, MapInset};
		const auto Size = Bounds.Max - Bounds.Min - Padding * 2.f;
		const FVector2f Scale{Size.x / Extent.x, Size.y / Extent.y};
		auto Map = [&](FVector2f P) {
			return Bounds.Min + Padding + FVector2f{P.x * Scale.x, P.y * Scale.y};
		};
		Draw.PushClip(Bounds);
		for (auto Row : VisibleRows)
		{
			const auto P = Centers[Row];
			Draw.MakeBox(1, {Map(P - Half), Map(P + Half)},
				Selected == Row ? Style.Label.Text.Foreground : PassColor(Capture->Passes[PassIndex(Row)].Type), {1});
		}
		Draw.MakeBox(2, {Map(View.Center - HalfView), Map(View.Center + HalfView)},
			(Style.InfoMark.Tint & 0xffffff) | 0x33000000, {3, 1.5f, Style.InfoMark.Tint});
		Draw.PopClip();
	}

	auto MPassDiagram::OnPaint(FMonaWindowElementList& Out, FMonaRect Bounds, FMonaRect Clip) const -> void
	{
		const auto& Style = FMonaStyleSet::Resolve(GetStyleSet());
		const float Strip = MapHeight(Bounds.Max - Bounds.Min);
		const auto View = Camera(Bounds.Max - Bounds.Min - FVector2f{0, Strip});
		if (Strip)
		{
			PaintMap(Out, Bounds, Clip, View);
			Bounds.Max.y -= Strip;
			Clip.Max.y = std::min(Clip.Max.y, Bounds.Max.y);
		}
		FMonaDrawContext Draw(Out, Clip);
		Draw.MakeBox(-3, Bounds, Style.MenuBar.Tint);
		const auto Origin = (Bounds.Min + Bounds.Max) * .5f - View.Center * View.Zoom;
		auto Project = [&](FVector2f Point) { return Origin + Point * View.Zoom; };
		const auto Active = Hovered ? Hovered : Selected;

		for (size_t I = 0; I < Paths.size(); ++I)
		{
			const auto& Edge = Projection.Links[I];
			const bool Bright = HoveredLink ? HoveredLink == I : Active == Edge.From || Active == Edge.To;
			const auto& Path = Paths[I];
			if (Path.empty()) continue;
			const auto A = Project(Path.front()), B = Project(Path.back());
			if (A.x > Clip.Max.x || B.x < Clip.Min.x) continue;
			std::vector<FVector2f> Points;
			Points.reserve(Path.size());
			for (auto P : Path) Points.push_back(Project(P));
			const uint32 Color = Bright ? (Edge.To == Active ? Style.InfoMark.Tint : Style.SuccessMark.Tint)
				: (Style.Caption.Text.Foreground & 0xffffff) | 0x38000000;
			const int Layer = Bright ? -1 : -2;
			Stroke(Draw, Layer, std::move(Points), Edge.Kind, Color, Bright ? 2.f : 1.f);
			const float Arrow = std::min(7.f, 12.f * View.Zoom);
			Draw.MakeLines(Layer, {B - FVector2f{Arrow, Arrow*.65f}, B, B - FVector2f{Arrow, -Arrow*.65f}}, Color, 2);
		}
		for (auto I : VisibleRows)
		{
			const auto P = Project(Centers[I]), Radius = Half * View.Zoom;
			const FMonaRect Box{P - Radius, P + Radius};
			if (Box.Min.x > Clip.Max.x || Box.Max.x < Clip.Min.x || Box.Min.y > Clip.Max.y || Box.Max.y < Clip.Min.y) continue;
			const auto& Pass = Capture->Passes[PassIndex(I)];
			const uint32 Accent = PassColor(Pass.Type);
			const bool Chosen = Selected == I;
			const uint32 Outline = Chosen ? Style.TableRow.Selector.Tint : Hovered == I ? Accent : Style.Separator.Tint;
			const float Z = View.Zoom;
			Draw.MakeBox(0, Box, Chosen ? Style.TableRow.Inactive.Tint : Style.ToolBar.Tint,
				{6 * Z, std::min(Radius.y, Chosen ? 2.f : 1.f), Outline});
			Draw.MakeBox(1, {Box.Min + FVector2f{5, 7} * Z,
				{Box.Min.x + 9 * Z, Box.Max.y - 7 * Z}}, Accent, {2 * Z});
			Draw.PushClip({Box.Min, {Box.Max.x - 5 * Z, Box.Max.y}});
			auto Text = [&](const std::string& Label, float Y, float Font, uint32 Color, bool Bold = false) {
				auto Face = Style.Label.Text;
				Face.FontSize = Font;
				Face.LineHeight = Face.Baseline = 0;
				if (Bold) Face.Weight = 600;
				const float Width = (Half.x * 2 - 21) * Z;
				auto Run = MTextBlock::ShapeText(Label, Face, GetSurfaceScale());
				if (Run && Run->Size.x > Width)
				{
					Face.FontSize = std::max(9.f, Font * Width / Run->Size.x);
					Run = MTextBlock::ShapeText(Label, Face, GetSurfaceScale());
				}
				if (Run) Draw.MakeText(2, {Box.Min.x + 15 * Z, P.y + Y - Run->Size.y * .5f}, Run, Color);
			};
			std::string_view Name = Pass.Name;
			if (Name.starts_with("Scene.")) Name.remove_prefix(6);
			if (Z >= .55f)
			{
				const auto Split = Name.rfind('.');
				const bool Wrap = Name.size() > 25 && Split != Name.npos;
				if (Wrap)
				{
					Text(std::string(Name.substr(0, Split)), -18 * Z, 12 * Z, Style.Label.Text.Foreground, true);
					Text(std::string(Name.substr(Split + 1)), -2 * Z, 13 * Z, Style.Label.Text.Foreground, true);
				}
				else Text(std::string(Name), -10 * Z, std::max(11.f, 14 * Z), Style.Label.Text.Foreground, true);
				Text(std::format("{}    #{}", Diagnostics::PassTypeLabel(Pass.Type), Pass.DeclarationIndex),
					(Wrap ? 16 : 11) * Z, std::max(9.f, 12 * Z), Style.Caption.Text.Foreground);
			}
			else if (Z >= .15f)
			{
				auto Short = Name.substr(Name.rfind('.') + 1);
				Text(Short.size() <= 36 * Z ? std::string(Short) : std::format("#{}", Pass.DeclarationIndex),
					0, std::min(10.f, 44 * Z), Style.Label.Text.Foreground);
			}
			Draw.PopClip();
		}
	}
}
