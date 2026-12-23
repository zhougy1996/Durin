#include "Widgets/MControls.h"

namespace Durin
{
	namespace
	{
		auto PaintControl(FMonaPaintList& Out, FMonaRect Bounds, FMonaRect Clip,
			const FMonaFrameStyle& Style, const MWidget& Widget, bool PressedInside) -> void
		{
			Out.push_back({Bounds, Clip, Style.Resolve(Widget, PressedInside)});
			if (Widget.HasFocusWithin())
			{
				Bounds.Max.x = Bounds.Min.x + 3;
				Out.push_back({Bounds, Clip, Style.Focus});
			}
		}
	}

	auto MBorder::SetFrameStyle(FMonaFrameStyle Style) -> void
	{
		if (!CanChange() || Frame == Style) return;
		Frame = Style;
		Invalidate(EMonaDirty::Paint);
	}

	auto MBorder::OnPaint(FMonaPaintList& Out, FMonaRect Bounds, FMonaRect Clip) const -> void
	{
		PaintControl(Out, Bounds, Clip, Frame, *this, IsPressed() && IsHovered());
	}

	auto MButton::Create(std::string Caption, std::function<void()> OnClick, FMonaStyle Style)
		-> std::shared_ptr<MButton>
	{
		auto Button = std::make_shared<MButton>(std::move(OnClick), Style.Frame);
		const float Pad = std::isfinite(Style.Padding) && Style.Padding >= 0 ? Style.Padding : 0;
		Style.Padding = 0;
		auto Label = std::make_shared<MLabel>(std::move(Caption), std::move(Style));
		Button->SetContent(Label, {.Padding = {Pad, Pad, Pad, Pad}});
		return Button;
	}

	auto MButton::SetText(std::string Caption) -> void
	{
		if (GetChildren().empty()) return;
		if (auto Label = std::dynamic_pointer_cast<MLabel>(GetChildren().front()))
			Label->SetText(std::move(Caption));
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

	auto MPressable::OnInput(const FMonaInput& Event) -> FMonaReply
	{
		auto Reply = HandlePress(Event, bPressed, GetArrangedClip().Contains(Event.Position), [&] {
			Activate(Event.Type == EMonaInput::KeyDown);
		});
		if (Reply.bHandled) Invalidate(EMonaDirty::Paint);
		return Reply;
	}

	class MCheckIndicator final : public MBox
	{
	public:
		MCheckIndicator(const std::shared_ptr<MCheckBox>& Owner, const FMonaStyle& InStyle)
			: MBox(FVector2f(InStyle.Text.FontSize), 0), Check(Owner), Style(InStyle) {}

	private:
		auto OnPaint(FMonaPaintList& Out, FMonaRect Bounds, FMonaRect Clip) const -> void override
		{
			auto Owner = Check.lock();
			if (!Owner) return;
			const uint32 Ink = IsEffectivelyEnabled() ? Style.Text.Foreground : Style.Disabled;
			const FVector2f Inset((Bounds.Max.x - Bounds.Min.x) * 0.1f);
			Out.push_back({Bounds, Clip, Ink});
			Out.push_back({{Bounds.Min + Inset, Bounds.Max - Inset}, Clip, Style.Frame.Background});
			if (Owner->IsChecked())
				Out.push_back({{Bounds.Min + 2.f * Inset, Bounds.Max - 2.f * Inset}, Clip, Ink});
		}
		std::weak_ptr<MCheckBox> Check;
		FMonaStyle Style;
	};

	auto MCheckBox::Create(std::string Caption, bool Initial, FChange Change, FMonaStyle Style)
		-> std::shared_ptr<MCheckBox>
	{
		auto LabelStyle = Style;
		LabelStyle.Padding = 0;
		return Create(std::make_shared<MLabel>(std::move(Caption), std::move(LabelStyle)), Initial,
			std::move(Change), std::move(Style));
	}

	auto MCheckBox::Create(std::shared_ptr<MWidget> Content, bool Initial, FChange Change, FMonaStyle Style)
		-> std::shared_ptr<MCheckBox>
	{
		if (!Content || !Style.IsValid()) return {};
		auto Check = std::shared_ptr<MCheckBox>(new MCheckBox(Initial, std::move(Change), Style.Frame));
		const float Pad = Style.Padding;
		auto Row = std::make_shared<MHorizontalBox>();
		Row->AddChild(std::make_shared<MCheckIndicator>(Check, Style),
			{.Padding = {.Right = Pad}, .Vertical = EMonaAlign::Center});
		if (!Row->AddChild(Content, {.Vertical = EMonaAlign::Center, .FillWeight = 1.f})) return {};
		Check->SetContent(Row, {.Padding = {Pad, Pad, Pad, Pad}});
		return Check;
	}

	auto MCheckBox::SetChecked(bool Value) -> void
	{
		if (!CanChange() || bChecked == Value) return;
		bChecked = Value;
		Invalidate(EMonaDirty::Paint);
	}

	class MComboBox::MArrow final : public MBox
	{
	public:
		explicit MArrow(const std::shared_ptr<MComboBox>& Combo) : MBox({}, 0), Owner(Combo) {}

	private:
		auto OnPaint(FMonaPaintList& Out, FMonaRect Bounds, FMonaRect Clip) const -> void override
		{
			auto Combo = Owner.lock();
			if (!Combo) return;
			const auto& Style = Combo->Style;
			const uint32 Color = IsEffectivelyEnabled() ? Style.Text.Foreground : Style.Disabled;
			const FVector2f Center = (Bounds.Min + Bounds.Max) * 0.5f;
			const float Unit = Style.Text.FontSize / 16;
			for (int I = 0; I < 3; ++I)
			{
				const float Y = Center.y + ((Combo->IsOpen() ? 1 - I : I - 1) * 2 - 1) * Unit;
				const float Half = (5.f - 2.f * I) * Unit;
				Out.push_back({{{Center.x - Half, Y}, {Center.x + Half, Y + 2 * Unit}}, Clip, Color});
			}
		}

		std::weak_ptr<MComboBox> Owner;
	};

	auto MComboBox::Create(std::string Caption, std::vector<std::string> Options, FSelect Select, FMonaStyle Style)
		-> std::shared_ptr<MComboBox>
	{
		auto Combo = std::shared_ptr<MComboBox>(new MComboBox);
		Combo->Options = std::move(Options);
		Combo->Select = std::move(Select);
		Combo->Row = std::make_shared<MHorizontalBox>();
		Combo->Caption = std::make_shared<MLabel>(std::move(Caption));
		Combo->ValueLabel = std::make_shared<MLabel>("");
		Combo->Arrow = std::make_shared<MArrow>(Combo);
		Combo->Caption->SetCollapsed(Combo->Caption->GetText().empty());
		Combo->Row->AddChild(Combo->Caption);
		Combo->Row->AddChild(Combo->ValueLabel, {.FillWeight = 1.f});
		Combo->Row->AddChild(Combo->Arrow);
		Combo->SetStyle(Style.IsValid() ? std::move(Style) : FMonaStyle{});
		return Combo;
	}

	auto MComboBox::SetSelection(std::optional<size_t> Index, std::string_view InUnknown) -> void
	{
		if (!CanChange() || (Index && *Index >= Options.size())) return;
		if (Index == Selected && InUnknown == Unknown) return;
		Selected = Index;
		Unknown = InUnknown;
		DismissPopup();
		ValueLabel->SetText(Selected ? Options[*Selected] : Unknown);
	}

	class MComboBox::MOption final : public MLabel
	{
	public:
		MOption(const std::shared_ptr<MComboBox>& Combo, size_t InIndex, const FMonaStyle& Style)
			: MLabel(Combo->Options[InIndex], Style), Owner(Combo), Index(InIndex) {}

	private:
		auto ComputeDesiredSize() const -> FVector2f override
		{
			auto Size = MLabel::ComputeDesiredSize();
			Size.y = std::max(Size.y, GetStyle().Text.FontSize + 2 * GetStyle().Padding);
			return Size;
		}

		auto OnPaint(FMonaPaintList& Out, FMonaRect Bounds, FMonaRect Clip) const -> void override
		{
			if (auto Combo = Owner.lock())
			{
				const auto& Frame = GetStyle().Frame;
				const bool Active = Pressed && IsHovered();
				const auto Color = !Active && Combo->Highlight == Index ? Frame.Highlight : Frame.Resolve(*this, Active);
				Out.push_back({Bounds, Clip, Color});
				if (Combo->Selected == Index)
				{
					auto Mark = Bounds;
					Mark.Max.x = Mark.Min.x + 3;
					Out.push_back({Mark, Clip, Frame.Selected});
				}
				MLabel::OnPaint(Out, Bounds, Clip);
			}
		}

		auto OnInput(const FMonaInput& Event) -> FMonaReply override
		{
			auto Combo = Owner.lock();
			if (!Combo || !Combo->IsOpen()) return {};
			const bool Inside = GetArrangedClip().Contains(Event.Position);
			if (Inside && Event.Type == EMonaInput::Move && Combo->Highlight != Index)
			{
				Combo->Highlight = Index;
				Invalidate(EMonaDirty::Paint);
			}
			if (Event.Type == EMonaInput::CaptureLost) Combo->DismissPopup();
			auto Reply = HandlePress(Event, Pressed, Inside, [&] { Combo->Choose(Index); });
			Reply.bFocus = false;
			return Reply;
		}

		std::weak_ptr<MComboBox> Owner;
		size_t Index;
		bool Pressed = false;
	};

	class MComboBox::MMenu final : public MScrollBox
	{
	public:
		auto ApplyStyle(const FMonaStyle& Style) -> void
		{
			for (const auto& Item : GetChildren())
				std::static_pointer_cast<MOption>(Item)->SetStyle(Style);
		}
	};

	auto MComboBox::SetStyle(FMonaStyle Value) -> void
	{
		if (!CanChange() || !Value.IsValid() || (Style == Value && Row->GetParent())) return;
		Style = std::move(Value);
		SetFrameStyle(Style.Frame);
		auto Text = Style;
		const float Pad = std::exchange(Text.Padding, 0.f);
		Caption->SetStyle(Text);
		ValueLabel->SetStyle(Text);
		Arrow->SetSize(FVector2f(Style.Text.FontSize));
		Row->SetSlot(Caption, {.Padding = {.Right = Pad}, .Vertical = EMonaAlign::Center});
		Row->SetSlot(Arrow, {.Padding = {.Left = Pad}, .Vertical = EMonaAlign::Center});
		SetContent(Row, {.Padding = {Pad, Pad, Pad, Pad}});
		if (auto List = Menu.lock()) List->ApplyStyle(Style);
	}

	auto MComboBox::OpenMenu() -> void
	{
		auto Self = std::static_pointer_cast<MComboBox>(shared_from_this());
		auto List = std::make_shared<MMenu>();
		for (size_t I = 0; I < Options.size(); ++I) List->AddChild(std::make_shared<MOption>(Self, I, Style));
		auto Place = [](FMonaRect Anchor, FVector2f Desired, FVector2f Extent) {
			const float Below = Extent.y - Anchor.Max.y;
			const bool Above = Desired.y > Below && Anchor.Min.y > Below;
			const float Height = std::min(Desired.y, Above ? Anchor.Min.y : Below);
			const float Width = std::min(Extent.x, std::max(Desired.x, Anchor.Max.x - Anchor.Min.x));
			const float X = std::min(Anchor.Min.x, Extent.x - Width);
			const float Y = Above ? Anchor.Min.y - Height : Anchor.Max.y;
			return FMonaRect{{X, Y}, {X + Width, Y + Height}};
		};
		if (!ShowPopup(List, Place)) return;
		Menu = List;
		Highlight = Selected.value_or(0);
		List->RevealRow(Highlight);
		Invalidate(EMonaDirty::Paint);
	}

	auto MComboBox::OnPopupDismissed() -> void
	{
		Menu.reset();
		Invalidate(EMonaDirty::Paint);
	}

	auto MComboBox::Choose(size_t Index) -> void
	{
		DismissPopup();
		if (Index != Selected && Select) Select(Index);
	}

	auto MComboBox::Activate(bool Keyboard) -> void
	{
		if (!IsOpen()) OpenMenu();
		else if (Keyboard) Choose(Highlight);
		else DismissPopup();
	}

	auto MComboBox::OnInput(const FMonaInput& Event) -> FMonaReply
	{
		if (Options.empty()) return {};
		const bool Key = Event.Type == EMonaInput::KeyDown;
		if (IsOpen() && (Event.Type == EMonaInput::CaptureLost || (Key && Event.Key == EKey::Escape)))
		{
			MPressable::OnInput(Event);
			DismissPopup();
			return {.bHandled = true, .bRelease = true};
		}
		if (Key && !IsPressed() && (Event.Key == EKey::Down || Event.Key == EKey::Up))
		{
			if (auto List = Menu.lock())
			{
				Highlight = (Highlight + (Event.Key == EKey::Down ? 1 : Options.size() - 1)) % Options.size();
				List->RevealRow(Highlight);
			}
			else OpenMenu();
			return {.bHandled = true};
		}
		return MPressable::OnInput(Event);
	}

	class MNumericDrag::MNumberEditor final : public MTextEntry
	{
	public:
		MNumberEditor(const std::shared_ptr<MNumericDrag>& Field, FMonaStyle Style)
			: MTextEntry({}, std::move(Style)), Owner(Field) {}

		auto Start(double Value) -> void
		{
			BeginText(std::format("{}", Value), true);
			SetCollapsed(false);
			RequestFocus();
		}

		auto Stop() -> void
		{
			if (IsEditingText()) CancelText();
			SetCollapsed(true);
		}

	private:
		auto AcceptText(const std::string& Text, EMonaTextCommit) -> bool override
		{
			auto Field = Owner.lock();
			return Field && Field->AcceptText(Text);
		}

		auto OnInput(const FMonaInput& Event) -> FMonaReply override
		{
			const bool Editing = IsEditingText();
			auto Reply = MTextEntry::OnInput(Event);
			if (Editing && !IsEditingText())
				if (auto Field = Owner.lock()) Field->ShowDisplay(HasFocus());
			return Reply;
		}

		std::weak_ptr<MNumericDrag> Owner;
	};

	auto MNumericDrag::Create(int32 Initial, int32 Min, int32 Max, FEdit OnEdit, FMonaStyle Style)
		-> std::shared_ptr<MNumericDrag>
	{
		return Create(Initial, FMonaNumber{.Minimum = Min, .Maximum = Max, .bInteger = true},
			[Handler = std::move(OnEdit)](EMonaEdit Phase, double Next) {
				if (Handler) Handler(Phase, static_cast<int32>(Next));
				return Next;
			}, std::move(Style));
	}

	auto MNumericDrag::Create(double Initial, FMonaNumber Format, FNumericEdit OnEdit, FMonaStyle Style)
		-> std::shared_ptr<MNumericDrag>
	{
		auto Field = std::shared_ptr<MNumericDrag>(new MNumericDrag);
		const float Pad = std::isfinite(Style.Padding) && Style.Padding >= 0 ? Style.Padding : 0;
		Style.Padding = 0;
		Field->Frame = Style.Frame;
		Field->Caption = std::make_shared<MLabel>("", Style);
		Field->DisplayValue = std::make_shared<MLabel>("", Style);
		Field->Units = std::make_shared<MLabel>("", Style);
		Field->Editor = std::make_shared<MNumberEditor>(Field, Style);
		Field->Editor->SetCollapsed(true);
		auto Row = std::make_shared<MHorizontalBox>();
		Row->AddChild(Field->Caption, {.Padding = {.Right = Pad}});
		Row->AddChild(Field->DisplayValue, {.FillWeight = 1.f});
		Row->AddChild(Field->Editor, {.FillWeight = 1.f});
		Row->AddChild(Field->Units, {.Padding = {.Left = Pad}});
		Field->ReplaceContent(Row, {.Padding = {Pad, Pad, Pad, Pad}});
		Field->RebindNumber(Initial, std::move(Format), std::move(OnEdit));
		return Field;
	}

	auto MNumericDrag::IsEditingText() const -> bool { return Editor->IsEditingText(); }
	auto MNumericDrag::HasValidationError() const -> bool { return Editor->HasValidationError(); }

	auto MNumericDrag::ShowEditor() -> void
	{
		DisplayValue->SetCollapsed(true);
		Editor->Start(Value);
	}

	auto MNumericDrag::ShowDisplay(bool RestoreFocus) -> void
	{
		Editor->Stop();
		DisplayValue->SetCollapsed(false);
		if (RestoreFocus) RequestFocus();
	}

	auto MNumericDrag::RebindNumber(double Initial, FMonaNumber InFormat, FNumericEdit OnEdit) -> bool
	{
		if (IsMounted() || bEditing || IsEditingText()) return false;
		Format = std::move(InFormat);
		Caption->SetText(Format.Caption);
		Caption->SetCollapsed(Format.Caption.empty());
		Units->SetText(Format.Units);
		Units->SetCollapsed(Format.Units.empty());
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
		if (!CanChange() || bEditing || !std::isfinite(NewValue) || Value == NewValue) return;
		if (IsEditingText()) ShowDisplay(true);
		Display(NewValue);
	}

	auto MNumericDrag::Display(double Next) -> void
	{
		if (Format.Minimum) Next = std::max(*Format.Minimum, Next);
		if (Format.Maximum) Next = std::min(*Format.Maximum, Next);
		Value = Next;
		const auto Number = std::format("{:.{}f}", Value, Format.Precision);
		DisplayValue->SetText(Number);
	}

	auto MNumericDrag::Preview(double Next, EMonaEdit Phase) -> bool
	{
		if (!std::isfinite(Next)) return false;
		if (Format.Minimum) Next = std::max(*Format.Minimum, Next);
		if (Format.Maximum) Next = std::min(*Format.Maximum, Next);
		if (Next == Proposed) return true;
		if (!bChanged)
		{
			if (Edit && !Edit(EMonaEdit::Begin, Original))
			{
				Finish(false);
				return false;
			}
			bChanged = true;
		}
		Proposed = Next;
		const auto Accepted = Edit ? Edit(Phase, Next) : std::optional(Next);
		if (!Accepted || !std::isfinite(*Accepted))
		{
			Finish(false);
			return false;
		}
		Display(*Accepted);
		return true;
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

	auto MNumericDrag::AcceptText(const std::string& Text) -> bool
	{
		double Next = 0;
		const auto End = Text.data() + Text.size();
		auto Parse = [&](auto& ValueToParse) {
			const auto Result = std::from_chars(Text.data(), End, ValueToParse);
			return Result.ec == std::errc{} && Result.ptr == End;
		};
		if (Format.bInteger)
		{
			int32 Integer;
			if (!Parse(Integer)) return false;
			Next = Integer;
		}
		else if (!Parse(Next) || !std::isfinite(Next)) return false;
		Original = Proposed = Value;
		if (!Preview(Next, EMonaEdit::PreviewText)) return false;
		Finish(true);
		return true;
	}

	auto MNumericDrag::OnInput(const FMonaInput& Event) -> FMonaReply
	{
		if (IsEditingText()) return {};
		if (!bEditing && Event.Type == EMonaInput::KeyDown && Event.Key == EKey::Enter && !Event.bRepeat)
		{
			ShowEditor();
			return {.bHandled = true};
		}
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
				if (bEditing && Event.Type == EMonaInput::Up)
				{
					const bool Click = !bChanged && Delta == 0 && GetArrangedClip().Contains(Event.Position);
					Finish(true);
					if (Click) ShowEditor();
				}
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
		PaintControl(Out, Bounds, Clip, Frame, *this, bEditing);
		if (Format.Minimum && Format.Maximum && *Format.Maximum > *Format.Minimum)
		{
			const float Ratio = static_cast<float>((Value - *Format.Minimum) / (*Format.Maximum - *Format.Minimum));
			FMonaRect Bar = Bounds;
			Bar.Min.y = Bar.Max.y - 2;
			Bar.Max.x = Bar.Min.x + (Bar.Max.x - Bar.Min.x) * Ratio;
			if (Ratio > 0) Out.push_back({Bar, Clip, Frame.Focus});
		}
	}

	auto MScrollBox::RevealRow(size_t Index) -> void
	{
		if (!CanChange()) return;
		RequestedRow = Index;
		Invalidate(EMonaDirty::Arrange);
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
		const float Height = Bounds.Max.y - Bounds.Min.y;
		if (auto Index = std::exchange(RequestedRow, {}); Index && *Index < RowEnds.size())
		{
			const float Top = *Index ? RowEnds[*Index - 1] : 0;
			Offset = std::min(Top, std::max(Offset, RowEnds[*Index] - Height));
		}
		Offset = std::min(Offset, std::max(0.f, GetCachedDesiredSize().y - Height));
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
