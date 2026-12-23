#include "Widgets/MControls.h"
#include "Fonts/MonaFontServices.h"

namespace Durin
{
	namespace
	{
		auto PaintControl(FMonaPaintList& Out, FMonaRect Bounds, FMonaRect Clip,
			const FMonaStyle& Style, bool bFocused, bool bPressed) -> void
		{
			Out.push_back({Bounds, Clip, bPressed ? Style.Pressed : Style.Background});
			if (bFocused)
			{
				Bounds.Max.x = Bounds.Min.x + 3;
				Out.push_back({Bounds, Clip, Style.Focus});
			}
		}
	}

	auto MButton::OnPaint(FMonaPaintList& Out, FMonaRect Bounds, FMonaRect Clip) const -> void
	{
		PaintControl(Out, Bounds, Clip, GetStyle(), HasFocus(), bPressed);
		MLabel::OnPaint(Out, Bounds, Clip);
	}

	static auto HandlePress(const FMonaInput& Event, bool& bPressed, bool Inside, auto Activate) -> FMonaReply
	{
		if (Event.Type == EMonaInput::Down)
		{
			bPressed = true;
			return {.bHandled = true, .bFocus = true, .bCapture = true};
		}
		if (bPressed && (Event.Type == EMonaInput::Up || Event.Type == EMonaInput::CaptureLost
			|| Event.Type == EMonaInput::FocusLost || (Event.Type == EMonaInput::KeyDown && Event.Key == EKey::Escape)))
		{
			bPressed = false;
			if (Event.Type == EMonaInput::Up && Inside) Activate();
			return {.bHandled = true, .bRelease = true};
		}
		if (Event.Type == EMonaInput::KeyDown && (Event.Key == EKey::Enter || Event.Key == EKey::Space))
		{
			if (!Event.bRepeat && !bPressed) Activate();
			return {.bHandled = true};
		}
		return {};
	}

	auto MButton::OnInput(const FMonaInput& Event) -> FMonaReply
	{
		auto Reply = HandlePress(Event, bPressed, GetArrangedClip().Contains(Event.Position), [&] { if (Click) Click(); });
		if (Reply.bHandled) Invalidate(EMonaDirty::Paint);
		return Reply;
	}

	auto MCheckBox::SetChecked(bool Value) -> void
	{
		if (!CanChange() || bChecked == Value) return;
		bChecked = Value;
		Invalidate(EMonaDirty::Paint);
	}

	auto MCheckBox::ComputeDesiredSize() const -> FVector2f
	{
		auto Size = MLabel::ComputeDesiredSize();
		Size.y = std::max(Size.y, GetStyle().FontSize + 2 * GetStyle().Padding);
		Size.x += GetStyle().FontSize + GetStyle().Padding;
		return Size;
	}

	auto MCheckBox::OnPaint(FMonaPaintList& Out, FMonaRect Bounds, FMonaRect Clip) const -> void
	{
		const auto& Style = GetStyle();
		PaintControl(Out, Bounds, Clip, Style, HasFocus(), bPressed);
		const float Side = Style.FontSize;
		const FVector2f Start{Bounds.Min.x + Style.Padding, (Bounds.Min.y + Bounds.Max.y - Side) * 0.5f};
		const FVector2f End = Start + FVector2f(Side);
		Out.push_back({{Start, End}, Clip, bChecked ? Style.Focus : Style.Foreground});
		const FVector2f Inset(Side * 0.1f);
		Out.push_back({{Start + Inset, End - Inset}, Clip, Style.Background});
		if (bChecked) Out.push_back({{Start + 2.f * Inset, End - 2.f * Inset}, Clip, Style.Focus});
		Bounds.Min.x += Side + Style.Padding;
		MLabel::OnPaint(Out, Bounds, Clip);
	}

	auto MCheckBox::OnInput(const FMonaInput& Event) -> FMonaReply
	{
		auto Reply = HandlePress(Event, bPressed, GetArrangedClip().Contains(Event.Position), [&] {
			if (Change) Change(!bChecked);
		});
		if (Reply.bHandled) Invalidate(EMonaDirty::Paint);
		return Reply;
	}

	MComboBox::MComboBox(std::string InCaption, std::vector<std::string> InOptions,
		std::function<void(size_t)> OnSelect, FMonaStyle Style)
		: MLabel({}, std::move(Style)), Caption(std::move(InCaption)), Options(std::move(InOptions)), Select(std::move(OnSelect))
	{
		UpdateCaption();
	}

	auto MComboBox::UpdateCaption() -> void
	{
		const auto& Text = bOpen ? Options[Highlight] : Selected ? Options[*Selected] : Unknown;
		SetText(Caption + "     " + Text);
	}

	auto MComboBox::SetSelection(std::optional<size_t> Index, std::string_view InUnknown) -> void
	{
		if (!CanChange() || (Index && *Index >= Options.size())) return;
		if (Index == Selected && InUnknown == Unknown) return;
		Selected = Index;
		Unknown = InUnknown;
		SetOpen(false);
		UpdateCaption();
	}

	auto MComboBox::SetOpen(bool Open) -> void
	{
		if (bOpen == Open) return;
		bOpen = Open;
		Highlight = Selected.value_or(0);
		UpdateCaption();
		Invalidate(EMonaDirty::MeasureLeaf);
	}

	auto MComboBox::ComputeDesiredSize() const -> FVector2f
	{
		auto Size = MLabel::ComputeDesiredSize();
		const auto& Style = GetStyle();
		RowHeight = std::max(Size.y, Style.FontSize + 2 * Style.Padding);
		Size.x += Style.FontSize + Style.Padding;
		Size.y = RowHeight;
		Lines.clear();
		if (bOpen)
		{
			for (const auto& Option : Options)
			{
				auto& Line = Lines.emplace_back(Mona::FMonaFontServices::Shape(Option, Style, GetSurfaceScale()));
				if (Line) Size.x = std::max(Size.x, Line->Size.x + Style.Padding * 3);
				Size.y += RowHeight;
			}
		}
		return Size;
	}

	auto MComboBox::OnPaint(FMonaPaintList& Out, FMonaRect Bounds, FMonaRect Clip) const -> void
	{
		const auto& Style = GetStyle();
		Bounds.Max.y = Bounds.Min.y + RowHeight;
		PaintControl(Out, Bounds, Clip, Style, HasFocus(), bPressed);
		MLabel::OnPaint(Out, Bounds, Clip);
		const float X = Bounds.Max.x - Style.Padding - 6;
		for (int I = 0; I < 3; ++I)
		{
			const float Y = Bounds.Min.y + RowHeight * 0.5f + (bOpen ? 1 - I : I - 1) * 2;
			const float Half = 5.f - 2.f * I;
			Out.push_back({{{X - Half, Y}, {X + Half, Y + 2}}, Clip, Style.Foreground});
		}
		if (!bOpen) return;
		for (size_t I = 0; I < Lines.size(); ++I)
		{
			Bounds.Min.y = Bounds.Max.y;
			Bounds.Max.y += RowHeight;
			if (Bounds.Min.y >= Clip.Max.y) break;
			if (Bounds.Max.y <= Clip.Min.y) continue;
			PaintControl(Out, Bounds, Clip, Style, Selected == I, Highlight == I);
			const auto& Line = Lines[I];
			if (!Line || !Line->Mask) continue;
			const auto Start = Bounds.Min + FVector2f{2 * Style.Padding, Style.Padding};
			Out.push_back({.Bounds = {Start, Start + Line->Size}, .Clip = Clip, .Color = Style.Foreground, .Text = Line});
		}
	}

	auto MComboBox::OnInput(const FMonaInput& Event) -> FMonaReply
	{
		if (Options.empty()) return {};
		const bool Key = Event.Type == EMonaInput::KeyDown;
		if (bOpen && (Event.Type == EMonaInput::FocusLost || Event.Type == EMonaInput::CaptureLost
			|| (Key && Event.Key == EKey::Escape)))
		{
			bPressed = false;
			SetOpen(false);
			return {.bHandled = true, .bRelease = true};
		}
		if (Key && !bPressed && (Event.Key == EKey::Down || Event.Key == EKey::Up))
		{
			if (!bOpen) SetOpen(true);
			else
			{
				Highlight = (Highlight + (Event.Key == EKey::Down ? 1 : Options.size() - 1)) % Options.size();
				UpdateCaption();
				Invalidate(EMonaDirty::Paint);
			}
			return {.bHandled = true};
		}
		const bool Inside = GetArrangedClip().Contains(Event.Position);
		const size_t Row = Inside && RowHeight > 0 ? static_cast<size_t>((Event.Position.y - GetArrangedBounds().Min.y) / RowHeight) : 0;
		if (Event.Type == EMonaInput::Down) PressedRow = Row;
		if (bOpen && Event.Type == EMonaInput::Move && Row && Row <= Options.size() && Highlight != Row - 1)
		{
			Highlight = Row - 1;
			Invalidate(EMonaDirty::Paint);
		}
		auto Reply = HandlePress(Event, bPressed, Inside && Row == PressedRow, [&] {
			if (!bOpen || (!Key && !Row)) return SetOpen(!bOpen);
			const size_t Choice = Key ? Highlight : Row - 1;
			SetOpen(false);
			if (Choice < Options.size() && Choice != Selected && Select) Select(Choice);
		});
		if (Reply.bHandled) Invalidate(EMonaDirty::Paint);
		return Reply;
	}

	MNumericDrag::MNumericDrag(int32 Initial, int32 Min, int32 Max, FEdit OnEdit, FMonaStyle InStyle)
		: MNumericDrag(Initial, FMonaNumber{.Minimum = Min, .Maximum = Max},
			[Handler = std::move(OnEdit)](EMonaEdit Phase, double Next) {
				if (Handler) Handler(Phase, static_cast<int32>(Next));
				return Next;
			}, std::move(InStyle)) {}

	MNumericDrag::MNumericDrag(double Initial, FMonaNumber InFormat, FNumericEdit OnEdit, FMonaStyle InStyle)
		: MLabel({}, std::move(InStyle))
	{
		RebindNumber(Initial, std::move(InFormat), std::move(OnEdit));
	}

	auto MNumericDrag::RebindNumber(double Initial, FMonaNumber InFormat, FNumericEdit OnEdit) -> bool
	{
		if (IsMounted() || bEditing) return false;
		Format = std::move(InFormat);
		Edit = std::move(OnEdit);
		if (Format.Minimum && !std::isfinite(*Format.Minimum)) Format.Minimum.reset();
		if (Format.Maximum && !std::isfinite(*Format.Maximum)) Format.Maximum.reset();
		if (Format.Minimum && Format.Maximum && *Format.Minimum > *Format.Maximum)
			std::swap(Format.Minimum, Format.Maximum);
		if (!std::isfinite(Format.Step) || Format.Step <= 0) Format.Step = 1;
		Format.Precision = std::clamp(Format.Precision, 0, 15);
		Display(std::isfinite(Initial) ? Initial : 0);
		return true;
	}

	auto MNumericDrag::GetValue() const -> int32
	{
		return static_cast<int32>(std::clamp<double>(Value, std::numeric_limits<int32>::min(), std::numeric_limits<int32>::max()));
	}

	auto MNumericDrag::SetValue(int32 NewValue) -> void { SetNumber(NewValue); }

	auto MNumericDrag::SetNumber(double NewValue) -> void
	{
		if (CanChange() && !bEditing && std::isfinite(NewValue) && Value != NewValue) Display(NewValue);
	}

	auto MNumericDrag::Display(double Next) -> void
	{
		if (Format.Minimum) Next = std::max(*Format.Minimum, Next);
		if (Format.Maximum) Next = std::min(*Format.Maximum, Next);
		Value = Next;
		const auto Number = std::format("{:.{}f}", Value, Format.Precision);
		SetText(Format.Caption + Number + Format.Units);
	}

	auto MNumericDrag::Preview(double Next) -> void
	{
		if (!std::isfinite(Next)) return;
		if (Format.Minimum) Next = std::max(*Format.Minimum, Next);
		if (Format.Maximum) Next = std::min(*Format.Maximum, Next);
		if (Next == Proposed) return;
		if (!bChanged)
		{
			if (Edit && !Edit(EMonaEdit::Begin, Original)) return Finish(false);
			bChanged = true;
		}
		Proposed = Next;
		const auto Accepted = Edit ? Edit(EMonaEdit::Preview, Next) : std::optional(Next);
		if (!Accepted || !std::isfinite(*Accepted)) return Finish(false);
		Display(*Accepted);
	}

	auto MNumericDrag::Finish(bool bAccept) -> void
	{
		bEditing = false;
		Invalidate(EMonaDirty::Paint);
		if (!std::exchange(bChanged, false)) return;
		const bool bCommit = bAccept && Value != Original;
		const auto Phase = bCommit ? EMonaEdit::Commit : EMonaEdit::Cancel;
		const double Next = bCommit ? Value : Original;
		const auto Accepted = Edit ? Edit(Phase, Next) : std::optional(Next);
		Display(Accepted && std::isfinite(*Accepted) ? *Accepted : Original);
	}

	auto MNumericDrag::OnInput(const FMonaInput& Event) -> FMonaReply
	{
		if (!bEditing && Event.Type == EMonaInput::Down)
		{
			Proposed = Original = Value;
			Origin = Event.Position.x;
			bEditing = true;
			Invalidate(EMonaDirty::Paint);
			return {.bHandled = true, .bFocus = true, .bCapture = true};
		}
		if (bEditing)
		{
			if (Event.Type == EMonaInput::Move || Event.Type == EMonaInput::Up)
			{
				const double Delta = std::round((double(Event.Position.x) - Origin) / 4.0);
				Preview(Original + Delta * Format.Step);
				if (bEditing && Event.Type == EMonaInput::Up) Finish(true);
				return {.bHandled = true, .bRelease = !bEditing};
			}
			if (Event.Type == EMonaInput::CaptureLost || Event.Type == EMonaInput::FocusLost
				|| (Event.Type == EMonaInput::KeyDown && Event.Key == EKey::Escape))
			{
				Finish(false);
				return {.bHandled = true, .bRelease = true};
			}
			return {};
		}
		if (Event.Type == EMonaInput::KeyDown && (Event.Key == EKey::Left || Event.Key == EKey::Right))
		{
			Proposed = Original = Value;
			bEditing = true;
			Preview(Value + (Event.Key == EKey::Left ? -Format.Step : Format.Step));
			if (bEditing) Finish(true);
			return {.bHandled = true};
		}
		return {};
	}

	auto MNumericDrag::OnPaint(FMonaPaintList& Out, FMonaRect Bounds, FMonaRect Clip) const -> void
	{
		PaintControl(Out, Bounds, Clip, GetStyle(), HasFocus(), bEditing);
		if (Format.Minimum && Format.Maximum && *Format.Maximum > *Format.Minimum)
		{
			const float Ratio = static_cast<float>((Value - *Format.Minimum) / (*Format.Maximum - *Format.Minimum));
			FMonaRect Bar = Bounds;
			Bar.Min.y = Bar.Max.y - 2;
			Bar.Max.x = Bar.Min.x + (Bar.Max.x - Bar.Min.x) * Ratio;
			if (Ratio > 0) Out.push_back({Bar, Clip, GetStyle().Focus});
		}
		MLabel::OnPaint(Out, Bounds, Clip);
	}

	auto MScrollBox::ScrollBy(float Delta) -> void
	{
		if (!CanChange() || !std::isfinite(Delta)) return;
		const auto Bounds = GetArrangedBounds();
		const float Limit = std::max(0.f, GetCachedDesiredSize().y - (Bounds.Max.y - Bounds.Min.y));
		const float Next = std::clamp(Offset + Delta, 0.f, Limit);
		if (Next == Offset) return;
		Offset = Next;
		Invalidate(EMonaDirty::Arrange);
	}

	auto MScrollBox::ComputeDesiredSize() const -> FVector2f
	{
		FVector2f Size{};
		RowEnds.clear();
		RowEnds.reserve(GetChildren().size());
		for (const auto& Child : GetChildren())
		{
			const auto Desired = Child->GetCachedDesiredSize();
			Size.x = std::max(Size.x, Desired.x);
			Size.y += std::max(0.f, Desired.y);
			RowEnds.push_back(Size.y);
		}
		return Size;
	}

	auto MScrollBox::OnArrangeChildren(FMonaRect Bounds, const FArrangeChild& Arrange) const -> void
	{
		Offset = std::min(Offset, std::max(0.f, GetCachedDesiredSize().y - (Bounds.Max.y - Bounds.Min.y)));
		const float Origin = Bounds.Min.y - Offset;
		const auto Clip = GetArrangedClip();
		const auto First = std::ranges::upper_bound(RowEnds, Clip.Min.y - Origin);
		const auto& Children = GetChildren();
		for (size_t I = First - RowEnds.begin(); I < RowEnds.size(); ++I)
		{
			Bounds.Min.y = Origin + (I ? RowEnds[I - 1] : 0.f);
			if (Bounds.Min.y >= Clip.Max.y) break;
			Bounds.Max.y = Origin + RowEnds[I];
			if (Bounds.Max.y > Bounds.Min.y) Arrange(*Children[I], Bounds);
		}
	}

	auto MScrollBox::RevealChild(const MWidget& Child) -> void
	{
		const auto Bounds = GetArrangedBounds();
		const float Height = Bounds.Max.y - Bounds.Min.y;
		float Y = -Offset;
		for (const auto& Item : GetChildren())
		{
			const float Size = Item->GetCachedDesiredSize().y;
			if (Item.get() == &Child)
			{
				if (Y < 0 || Size > Height) ScrollBy(Y);
				else if (Y + Size > Height) ScrollBy(Y + Size - Height);
				return;
			}
			Y += Size;
		}
	}

	auto MScrollBox::OnInput(const FMonaInput& Event) -> FMonaReply
	{
		if (Event.Type != EMonaInput::Wheel) return {};
		const float Before = Offset;
		ScrollBy(-Event.WheelDelta * 36);
		return {.bHandled = Offset != Before};
	}
}
