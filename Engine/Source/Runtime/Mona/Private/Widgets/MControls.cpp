#include "Widgets/MControls.h"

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

	auto MButton::OnInput(const FMonaInput& Event) -> FMonaReply
	{
		if (Event.Type == EMonaInput::Down)
		{
			bPressed = true;
			Invalidate(EMonaDirty::Paint);
			return {.bHandled = true, .bFocus = true, .bCapture = true};
		}
		if (bPressed && (Event.Type == EMonaInput::Up || Event.Type == EMonaInput::CaptureLost
			|| Event.Type == EMonaInput::FocusLost || (Event.Type == EMonaInput::KeyDown && Event.Key == EKey::Escape)))
		{
			bPressed = false;
			Invalidate(EMonaDirty::Paint);
			if (Event.Type == EMonaInput::Up && GetArrangedClip().Contains(Event.Position) && Click) Click();
			return {.bHandled = true, .bRelease = true};
		}
		if (Event.Type == EMonaInput::KeyDown && (Event.Key == EKey::Enter || Event.Key == EKey::Space))
		{
			if (!Event.bRepeat && !bPressed && Click) Click();
			return {.bHandled = true};
		}
		return {};
	}

	MNumericDrag::MNumericDrag(int32 Initial, int32 Min, int32 Max, FEdit OnEdit, FMonaStyle InStyle)
		: MLabel({}, std::move(InStyle)), Minimum(std::min(Min, Max)), Maximum(std::max(Min, Max)),
		  Value(std::clamp(Initial, Minimum, Maximum)), Edit(std::move(OnEdit))
	{
		SetText(std::to_string(Value));
	}

	auto MNumericDrag::SetValue(int32 NewValue) -> void
	{
		if (!CanChange() || bEditing) return;
		Value = std::clamp(NewValue, Minimum, Maximum);
		SetText(std::to_string(Value));
	}

	auto MNumericDrag::Preview(int32 Next) -> void
	{
		if (Next == Value) return;
		if (!bChanged)
		{
			bChanged = true;
			if (Edit) Edit(EMonaEdit::Begin, Original);
		}
		Value = Next;
		SetText(std::to_string(Value));
		if (Edit) Edit(EMonaEdit::Preview, Value);
	}

	auto MNumericDrag::Finish(bool bAccept) -> void
	{
		bEditing = false;
		Invalidate(EMonaDirty::Paint);
		if (!std::exchange(bChanged, false)) return;
		const bool bCommit = bAccept && Value != Original;
		if (!bCommit) SetValue(Original);
		if (Edit) Edit(bCommit ? EMonaEdit::Commit : EMonaEdit::Cancel, Value);
	}

	auto MNumericDrag::OnInput(const FMonaInput& Event) -> FMonaReply
	{
		if (!bEditing && Event.Type == EMonaInput::Down)
		{
			Original = Value;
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
				if (std::isfinite(Delta)) Preview(static_cast<int32>(std::clamp<double>(Original + Delta, Minimum, Maximum)));
				if (Event.Type == EMonaInput::Up) Finish(true);
				return {.bHandled = true};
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
			Original = Value;
			bEditing = true;
			if (Event.Key == EKey::Left && Value > Minimum) Preview(Value - 1);
			if (Event.Key == EKey::Right && Value < Maximum) Preview(Value + 1);
			Finish(true);
			return {.bHandled = true};
		}
		return {};
	}

	auto MNumericDrag::OnPaint(FMonaPaintList& Out, FMonaRect Bounds, FMonaRect Clip) const -> void
	{
		PaintControl(Out, Bounds, Clip, GetStyle(), HasFocus(), bEditing);
		const float Ratio = Maximum == Minimum ? 0.f : static_cast<float>((double(Value) - Minimum) / (double(Maximum) - Minimum));
		FMonaRect Bar = Bounds;
		Bar.Min.y = Bar.Max.y - 2;
		Bar.Max.x = Bar.Min.x + (Bar.Max.x - Bar.Min.x) * Ratio;
		if (Ratio > 0) Out.push_back({Bar, Clip, GetStyle().Focus});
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
		Invalidate(EMonaDirty::Layout);
	}

	auto MScrollBox::OnArrangeChildren(FMonaRect Bounds, const FArrangeChild& Arrange) const -> void
	{
		Offset = std::min(Offset, std::max(0.f, GetCachedDesiredSize().y - (Bounds.Max.y - Bounds.Min.y)));
		Bounds.Min.y -= Offset;
		MVerticalBox::OnArrangeChildren(Bounds, Arrange);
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
