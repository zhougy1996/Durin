#include "Widgets/MControls.h"

namespace Durin
{
	namespace
	{
		auto PaintControl(FMonaWindowElementList& Out, FMonaRect Bounds, FMonaRect Clip,
			const FMonaFrameStyle& Style, const MWidget& Widget, bool PressedInside) -> void
		{
			Style.Resolve(Widget, PressedInside).Paint(Out, Bounds, Clip);
			if (Widget.HasFocusWithin()) Style.PaintFocus(Out, Bounds, Clip);
		}
	}

	auto MModalLayer::Open(const std::shared_ptr<MWidget>& Content, const std::shared_ptr<MWidget>& InitialFocus,
		const std::shared_ptr<MWidget>& Background, const std::shared_ptr<MWidget>& ReturnFocus,
		std::optional<FVector2f> Anchor) -> void
	{
		if (!Content || !Background || !InitialFocus || !ReturnFocus) return;
		auto Card = std::make_shared<MBorder>();
		if (!Card->SetContent(Content, {.Padding = {8, 8, 8, 8}}) || !ReplaceContent(Card)) return;
		Position = Anchor;
		PendingFocus = InitialFocus;
		Restore = ReturnFocus;
		if (Background->IsEnabled())
		{
			Panel = Background;
			Background->SetEnabled(false);
		}
		SetCollapsed(false);
	}

	auto MModalLayer::Close() -> void
	{
		PendingFocus.reset();
		SetCollapsed(true);
		ReplaceContent(nullptr);
		if (auto Background = Panel.lock()) Background->SetEnabled(true);
		Panel.reset();
		if (auto Target = Restore.lock()) Target->RequestFocus();
		Restore.reset();
	}

	auto MModalLayer::OnArrangeChildren(FMonaRect Bounds, const FArrangeChild& Arrange) const -> void
	{
		if (GetChildren().empty()) return;
		auto& Card = *GetChildren().front();
		auto Size = Card.GetCachedDesiredSize();
		Size.x = std::min(Size.x, Bounds.Max.x - Bounds.Min.x);
		Size.y = std::min(Size.y, Bounds.Max.y - Bounds.Min.y);
		auto Min = Position.value_or((Bounds.Min + Bounds.Max - Size) * 0.5f);
		Min.x = std::clamp(Min.x, Bounds.Min.x, Bounds.Max.x - Size.x);
		Min.y = std::clamp(Min.y, Bounds.Min.y, Bounds.Max.y - Size.y);
		Arrange(Card, {Min, Min + Size});
	}

	auto MModalLayer::UpdateChildrenAfterLayout() -> void
	{
		// Input handlers can queue a replacement. Wait for the new subtree to mount.
		if (auto Target = PendingFocus.lock(); Target && Target->GetArrangedGeometry().IsArranged())
		{
			PendingFocus.reset();
			Target->RequestFocus();
		}
	}

	auto MModalLayer::OnInput(const FMonaInput& Event) -> FMonaReply
	{
		const bool Press = Event.Type == EMonaInput::Down || Event.Type == EMonaInput::ContextMenu;
		if (Event.IsCancel() || (Press && !GetChildren().front()->GetArrangedGeometry().Clip.Contains(Event.Position)))
		{
			Close();
			return {true};
		}
		return {Press};
	}

	auto MTableRow::ApplyStyle(const FMonaTableRowStyle& Value) -> void
	{
		if (Style == Value) return;
		Style = Value;
		Invalidate(EMonaDirty::Paint);
	}

	auto MTableRow::OnPaint(FMonaWindowElementList& Out, FMonaRect Bounds, FMonaRect Clip) const -> void
	{
		auto List = GetOwnerList();
		if (!List) return;
		const auto* Background = *GetIndexInList() % 2 ? &Style.Odd : &Style.Even;
		if (IsItemSelected()) Background = List->HasFocusWithin() ? &Style.Active : &Style.Inactive;
		else if (IsHovered() && IsEffectivelyEnabled() && IsItemSelectable()) Background = &Style.Hovered;
		Background->Paint(Out, Bounds, Clip);
		if (HasSelectorFocus()) Style.Selector.PaintLeft(Out, Bounds, Clip);
	}

	auto MTableRow::OnPaintDragOver(FMonaWindowElementList& Out, FMonaRect Bounds, FMonaRect Clip) const -> void
	{
		const auto Zone = GetItemDropZone();
		if (!Zone) return;
		switch (*Zone)
		{
		case EMonaItemDropZone::AboveItem:
			Bounds.Max.y = std::min(Bounds.Max.y, Bounds.Min.y + Style.DropAbove.Size.y);
			Style.DropAbove.Paint(Out, Bounds, Clip);
			break;
		case EMonaItemDropZone::OntoItem:
			Style.DropOnto.Paint(Out, Bounds, Clip);
			break;
		case EMonaItemDropZone::BelowItem:
			Style.DropBelow.PaintBottom(Out, Bounds, Clip);
			break;
		}
	}

	auto MBorder::SetFrameStyle(FMonaFrameStyle Style) -> void
	{
		if (!CanChange() || !Style.IsValid()) return;
		LocalFrame = std::make_unique<FMonaFrameStyle>(std::move(Style));
		ApplyFrame(*LocalFrame);
	}

	auto MBorder::ApplyFrame(const FMonaFrameStyle& Style) -> void
	{
		const auto& Next = LocalFrame ? *LocalFrame : Style;
		if (Frame == Next) return;
		Frame = Next;
		Invalidate(EMonaDirty::Paint);
	}

	auto MBorder::OnPaint(FMonaWindowElementList& Out, FMonaRect Bounds, FMonaRect Clip) const -> void
	{
		PaintControl(Out, Bounds, Clip, Frame, *this, IsPressed() && IsHovered());
	}

	auto MButton::Create(std::string Caption, std::function<void()> OnClick, std::optional<FMonaButtonStyle> Style)
		-> std::shared_ptr<MButton>
	{
		auto Button = std::make_shared<MButton>(std::move(OnClick));
		auto Label = std::make_shared<MLabel>(std::move(Caption));
		Button->CaptionLabel = Label;
		Button->SetContent(Label);
		Button->InitializeStyle(std::move(Style));
		return Button;
	}

	auto MButton::ApplyStyle(const FMonaButtonStyle& Style) -> void
	{
		ApplyFrame(Style.Frame);
		auto Label = CaptionLabel.lock();
		if (!Label || Label->GetParent().get() != this) return;
		auto Text = Style.Label;
		const auto Pad = Text.TakePadding();
		Label->SetStyle(std::move(Text));
		SetContent(Label, {.Padding = Pad, .Horizontal = Style.CaptionAlignment, .Vertical = Style.CaptionAlignment});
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
			|| Event.Type == EMonaInput::FocusLost || Event.IsCancel()))
		{
			bPressed = false;
			if (Event.Type == EMonaInput::Up && Inside) Activate();
			return {.bHandled = true, .bRelease = true};
		}
		if (Event.GetAction() == EMonaAction::Accept)
		{
			if (!Event.bRepeat && !bPressed) Activate();
			return {.bHandled = true};
		}
		return {};
	}

	auto MPressable::OnInput(const FMonaInput& Event) -> FMonaReply
	{
		auto Reply = HandlePress(Event, bPressed, Event.Geometry.Clip.Contains(Event.Position), [&] {
			Activate(Event.Source);
		});
		if (Reply.bHandled) Invalidate(EMonaDirty::Paint);
		return Reply;
	}

	// Reserve the largest state so even an undetermined mark only repaints.
	class MStateImage final : public MLeafWidget
	{
		auto GetClipping() const -> EMonaClipping override { return EMonaClipping::OnDemand; }

	public:
		auto SetStyle(const FMonaIconStyle& Value, const FMonaBrush& Mixed = {}) -> void
		{
			if (Style == Value && Undetermined == Mixed) return;
			const auto Previous = ComputeDesiredSize();
			Style = Value;
			Undetermined = Mixed;
			Invalidate(Previous != ComputeDesiredSize() ? EMonaDirty::MeasureLeaf : EMonaDirty::Paint);
		}

		auto SetAlternate(std::optional<bool> Value) -> void
		{
			if (Alternate == Value) return;
			Alternate = Value;
			Invalidate(EMonaDirty::Paint);
		}

	private:
		auto ComputeDesiredSize() const -> FVector2f override
		{
			const auto Size = Style.Extent();
			return {std::max(Size.x, Undetermined.Size.x), std::max(Size.y, Undetermined.Size.y)};
		}
		auto OnPaint(FMonaWindowElementList& Out, FMonaRect Bounds, FMonaRect Clip) const -> void override
		{
			auto Brush = !Alternate ? Undetermined : (*Alternate ? Style.Alternate : Style.Normal);
			if (!IsEffectivelyEnabled()) Brush.Tint = Style.DisabledTint;
			const auto Min = (Bounds.Min + Bounds.Max - Brush.Size) * 0.5f;
			Brush.Paint(Out, {Min, Min + Brush.Size}, Clip, GetSurfaceScale());
		}

		FMonaIconStyle Style;
		FMonaBrush Undetermined;
		std::optional<bool> Alternate = false;
	};

	auto MCheckBox::Create(std::string Caption, std::optional<bool> Initial, FChange Change, std::optional<FMonaCheckBoxStyle> Style)
		-> std::shared_ptr<MCheckBox>
	{
		auto Label = std::make_shared<MLabel>(std::move(Caption));
		auto Check = Create(Label, Initial, std::move(Change), std::move(Style));
		if (Check)
		{
			Check->CaptionLabel = Label;
			Check->OnStyleChanged();
		}
		return Check;
	}

	auto MCheckBox::Create(std::shared_ptr<MWidget> Content, std::optional<bool> Initial, FChange Change, std::optional<FMonaCheckBoxStyle> Style)
		-> std::shared_ptr<MCheckBox>
	{
		if (!Content) return {};
		auto Check = std::shared_ptr<MCheckBox>(new MCheckBox(Initial, std::move(Change)));
		Check->Row = std::make_shared<MHorizontalBox>();
		Check->Indicator = std::make_shared<MStateImage>();
		Check->Indicator->SetAlternate(Initial);
		Check->Row->AddChild(Check->Indicator);
		if (!Check->Row->AddChild(Content, FMonaBoxSize::Fill(), {.Vertical = EMonaAlign::Center})) return {};
		Check->InitializeStyle(std::move(Style));
		return Check;
	}

	auto MCheckBox::ApplyStyle(const FMonaCheckBoxStyle& Style) -> void
	{
		ApplyFrame(Style.Button.Frame);
		Indicator->SetStyle(Style.Indicator, Style.Undetermined);
		auto Text = Style.Button.Label;
		const auto Pad = Text.TakePadding();
		if (CaptionLabel) CaptionLabel->SetStyle(std::move(Text));
		Row->SetSlot(Indicator, {}, {.Padding = {.Right = Pad.Right}, .Vertical = EMonaAlign::Center});
		SetContent(Row, {.Padding = Pad});
	}

	auto MCheckBox::SetChecked(std::optional<bool> Value) -> void
	{
		if (!CanChange() || Checked == Value) return;
		Checked = Value;
		Indicator->SetAlternate(Value);
	}

	auto MComboBox::Create(std::string Caption, std::vector<std::string> Options, FSelect Select, std::optional<FMonaComboStyle> Style)
		-> std::shared_ptr<MComboBox>
	{
		auto Combo = std::shared_ptr<MComboBox>(new MComboBox);
		for (auto& Text : Options) Combo->Options.push_back({std::move(Text)});
		Combo->Select = std::move(Select);
		Combo->Row = std::make_shared<MHorizontalBox>();
		Combo->Caption = std::make_shared<MLabel>(std::move(Caption));
		Combo->ValueLabel = std::make_shared<MEllipsisLabel>("");
		Combo->Arrow = std::make_shared<MStateImage>();
		Combo->Caption->SetCollapsed(Combo->Caption->GetText().empty());
		Combo->Row->AddChild(Combo->Caption);
		Combo->Row->AddChild(Combo->ValueLabel, FMonaBoxSize::Fill());
		Combo->Row->AddChild(Combo->Arrow);
		Combo->InitializeStyle(std::move(Style));
		return Combo;
	}

	auto MComboBox::SetSelection(std::optional<size_t> Index, std::string_view InUnknown) -> void
	{
		if (!CanChange() || (Index && *Index >= Options.size())) return;
		if (Index == Selected && InUnknown == Unknown) return;
		Selected = Index;
		Unknown = InUnknown;
		DismissPopup();
		ValueLabel->SetText(Selected ? Options[*Selected].Label : Unknown);
	}

	auto MMenuAnchor::CreateMenu(std::string Text, size_t Count, FQuery Get, FSelect Invoke, FCapture Capture)
		-> std::shared_ptr<MMenuAnchor>
	{
		auto Anchor = std::shared_ptr<MMenuAnchor>(new MMenuAnchor);
		Anchor->Options.resize(Count);
		Anchor->Caption = std::make_shared<MLabel>(std::move(Text));
		Anchor->Query = std::move(Get);
		Anchor->Capture = std::move(Capture);
		Anchor->Select = std::move(Invoke);
		Anchor->SetStyleRole(&FMonaStyles::Menu);
		return Anchor;
	}

	class MMenuAnchor::MOption final : public MHorizontalBox
	{
	public:
		auto Initialize(const std::shared_ptr<MMenuAnchor>& Anchor, size_t InIndex) -> void
		{
			Owner = Anchor;
			Index = InIndex;
			Label = std::make_shared<MLabel>("", Anchor->Style.Option.Label);
			AddChild(Label, {.Rule = EMonaSizeRule::StretchContent});
			if (Anchor->Query)
			{
				Hint = std::make_shared<MLabel>("", &FMonaStyles::Shortcut);
				AddChild(Hint, {}, {.Padding = {.Left = 20, .Right = 6}, .Vertical = EMonaAlign::Center});
			}
			Refresh(Anchor->Options[Index]);
			OnStyleChanged();
		}
		auto Refresh(const FMonaMenuEntry& Entry) -> void
		{
			Label->SetText(Entry.Label);
			if (Hint)
			{
				Hint->SetText(Entry.Shortcut);
				Hint->SetCollapsed(Entry.Shortcut.empty());
			}
			SetEnabled(Entry.bEnabled);
			Invalidate(EMonaDirty::Paint);
		}
		std::shared_ptr<MLabel> Label;

	private:
		std::shared_ptr<MLabel> Hint;
		FMonaBrush Mark;
		auto OnStyleChanged() -> void override
		{
			if (!Hint) return;
			const auto& Next = FMonaStyleSet::Resolve(GetStyleSet()).CheckBox.Indicator.Alternate;
			if (Mark == Next) return;
			Mark = Next;
			SetSlot(Label, {.Rule = EMonaSizeRule::StretchContent}, {.Padding = {.Left = Mark.Size.x + 4}});
			Invalidate(EMonaDirty::Paint);
		}
		auto ComputeDesiredSize() const -> FVector2f override
		{
			auto Size = MHorizontalBox::ComputeDesiredSize();
			if (auto Anchor = Owner.lock())
			{
				const auto& Text = Anchor->Style.Option.Label;
				Size.y = std::max(Size.y, std::max(Text.Text.LineHeight, Text.Text.FontSize) + 2 * Text.Padding);
			}
			return Size;
		}
		auto OnPaint(FMonaWindowElementList& Out, FMonaRect Bounds, FMonaRect Clip) const -> void override
		{
			if (auto Combo = Owner.lock())
			{
				const auto& Option = Combo->Style.Option;
				const bool Active = Pressed && IsHovered();
				const auto& Brush = IsEffectivelyEnabled() && !Active && Combo->Highlight == Index
					? Option.Highlight : Option.Frame.Resolve(*this, Active);
				Brush.Paint(Out, Bounds, Clip);
				if (Combo->Selected == Index) Option.Selected.PaintLeft(Out, Bounds, Clip);
				if (Combo->Options[Index].bChecked)
				{
					const FVector2f Min{Bounds.Min.x + 4, (Bounds.Min.y + Bounds.Max.y - Mark.Size.y) * .5f};
					Mark.Paint(Out, {Min, Min + Mark.Size}, Clip, GetSurfaceScale());
				}
			}
		}

		auto OnInput(const FMonaInput& Event) -> FMonaReply override
		{
			auto Combo = Owner.lock();
			if (!Combo || !Combo->IsOpen()) return {};
			const bool Inside = Event.Geometry.Clip.Contains(Event.Position);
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

		std::weak_ptr<MMenuAnchor> Owner;
		size_t Index;
		bool Pressed = false;
	};

	class MMenuAnchor::MMenu final : public MScrollBox
	{
	public:
		auto Refresh(size_t Index, const FMonaMenuEntry& Entry) -> void
		{
			std::static_pointer_cast<MOption>(GetChildren().at(Index))->Refresh(Entry);
		}
		auto ApplyStyle(const FMonaComboStyle& Style) -> void
		{
			Shadow = Style.PopupShadow;
			for (const auto& Item : GetChildren())
				std::static_pointer_cast<MOption>(Item)->Label->SetStyle(Style.Option.Label);
		}

	private:
		// The popup is a separate surface-level tree. Only its artwork extends
		// outside the hit rectangle. Packet preparation clips to the surface.
		auto OnPaint(FMonaWindowElementList& Out, FMonaRect Bounds, FMonaRect) const -> void override
		{
			if (Shadow.Draw == EMonaBrushDraw::None) return;
			const auto& M = Shadow.Margin;
			Bounds.Min -= Shadow.Size * FVector2f{M.Left, M.Top};
			Bounds.Max += Shadow.Size * FVector2f{M.Right, M.Bottom};
			Shadow.Paint(Out, Bounds, Bounds);
		}
		FMonaBrush Shadow;
	};

	auto MMenuAnchor::ApplyStyle(const FMonaComboStyle& Value) -> void
	{
		ApplyFrame(Value.Button.Frame);
		if (Style == Value && !GetChildren().empty()) return;
		Style = Value;
		Invalidate(EMonaDirty::Paint);
		auto Text = Style.Button.Label;
		const auto Pad = Text.TakePadding();
		Caption->SetStyle(Text);
		if (auto List = Menu.lock()) List->ApplyStyle(Style);
		if (!Row)
		{
			SetContent(Caption, {.Padding = Pad, .Vertical = EMonaAlign::Center});
			return;
		}
		ValueLabel->SetStyle(Text);
		Arrow->SetStyle(Style.Arrow);
		Row->SetSlot(Caption, {}, {.Padding = {.Right = Pad.Right}, .Vertical = EMonaAlign::Center});
		Row->SetSlot(Arrow, {}, {.Padding = {.Left = Pad.Left}, .Vertical = EMonaAlign::Center});
		SetContent(Row, {.Padding = Pad});
	}

	auto MMenuAnchor::RefreshMenu() -> void
	{
		auto List = Menu.lock();
		if (!List || !Query) return;
		if (Current && !Current()) return DismissPopup();
		bool Changed = false;
		for (size_t I = 0; I < Options.size(); ++I)
		{
			auto Entry = Query(I);
			if (Options[I] == Entry) continue;
			Options[I] = std::move(Entry);
			Changed = true;
			List->Refresh(I, Options[I]);
		}
		if (Changed && !Options[Highlight].bEnabled) Advance(1);
	}

	auto MMenuAnchor::Advance(int Direction) -> void
	{
		for (size_t I = 0; I < Options.size(); ++I)
		{
			Highlight = (Highlight + (Direction > 0 ? 1 : Options.size() - 1)) % Options.size();
			if (Options[Highlight].bEnabled) break;
		}
		if (auto List = Menu.lock()) List->RevealRow(Highlight);
	}

	auto MMenuAnchor::OpenMenu() -> void
	{
		if (Capture) Current = Capture();
		if (Current && !Current()) return;
		auto Self = std::static_pointer_cast<MMenuAnchor>(shared_from_this());
		auto List = std::make_shared<MMenu>();
		List->ApplyStyle(Style);
		for (size_t I = 0; I < Options.size(); ++I)
		{
			if (Query) Options[I] = Query(I);
			auto Option = std::make_shared<MOption>();
			Option->Initialize(Self, I);
			List->AddChild(Option);
		}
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
		if (!Options[Highlight].bEnabled) Advance(1);
		else List->RevealRow(Highlight);
		if (Arrow) Arrow->SetAlternate(true);
	}

	auto MMenuAnchor::OnPopupDismissed() -> void
	{
		Menu.reset();
		Current = {};
		if (Arrow) Arrow->SetAlternate(false);
	}

	auto MMenuAnchor::Choose(size_t Index) -> void
	{
		if (Current && !Current()) return DismissPopup();
		if (!Options[Index].bEnabled || (Query && !Query(Index).bEnabled)) return;
		DismissPopup();
		if (Index != Selected && Select) Select(Index);
	}

	auto MMenuAnchor::Activate(EMonaInputSource Source) -> void
	{
		if (!IsOpen()) OpenMenu();
		else if (Source != EMonaInputSource::Pointer) Choose(Highlight);
		else DismissPopup();
	}

	auto MMenuAnchor::OnInput(const FMonaInput& Event) -> FMonaReply
	{
		if (Options.empty()) return {};
		const bool Key = Event.Type == EMonaInput::KeyDown;
		if (IsOpen() && (Event.Type == EMonaInput::CaptureLost || Event.GetAction() == EMonaAction::Back))
		{
			MPressable::OnInput(Event);
			DismissPopup();
			return {.bHandled = true, .bRelease = true};
		}
		if (Key && !IsPressed() && (Event.Key == EKey::Down || Event.Key == EKey::Up))
		{
			if (IsOpen()) Advance(Event.Key == EKey::Down ? 1 : -1);
			else OpenMenu();
			return {.bHandled = true};
		}
		return MPressable::OnInput(Event);
	}

	class MNumericDrag::MNumberEditor final : public MTextEntry
	{
	public:
		MNumberEditor(const std::shared_ptr<MNumericDrag>& Field)
			: MTextEntry({}, {}), Owner(Field) {}

		auto Start(std::string Text) -> void
		{
			BeginText(std::move(Text), true);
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

	auto MNumericDrag::Create(int32 Initial, int32 Min, int32 Max, FEdit OnEdit, std::optional<FMonaNumericStyle> Style)
		-> std::shared_ptr<MNumericDrag>
	{
		return Create(Initial, FMonaNumber{.Minimum = Min, .Maximum = Max, .bInteger = true},
			[Handler = std::move(OnEdit)](EMonaEdit Phase, FNumericValue Next) {
				if (Handler) Handler(Phase, Next.AsInteger<int32>().value());
				return Next;
			}, std::move(Style));
	}

	auto MNumericDrag::Create(FNumericValue Initial, FMonaNumber Format, FNumericEdit OnEdit, std::optional<FMonaNumericStyle> Style)
		-> std::shared_ptr<MNumericDrag>
	{
		auto Field = std::shared_ptr<MNumericDrag>(new MNumericDrag);
		Field->Caption = std::make_shared<MLabel>("");
		Field->DisplayValue = std::make_shared<MEllipsisLabel>("");
		Field->Units = std::make_shared<MLabel>("");
		Field->Editor = std::make_shared<MNumberEditor>(Field);
		Field->Editor->SetCollapsed(true);
		Field->Row = std::make_shared<MHorizontalBox>();
		Field->Row->AddChild(Field->Caption);
		Field->Row->AddChild(Field->DisplayValue, FMonaBoxSize::Fill());
		Field->Row->AddChild(Field->Editor, FMonaBoxSize::Fill());
		Field->Row->AddChild(Field->Units);
		Field->InitializeStyle(std::move(Style));
		Field->RebindNumber(Initial, std::move(Format), std::move(OnEdit));
		return Field;
	}

	auto MNumericDrag::ApplyStyle(const FMonaNumericStyle& Value) -> void
	{
		if (Frame != Value.Field.Frame || Range != Value.Range) Invalidate(EMonaDirty::Paint);
		Frame = Value.Field.Frame;
		Range = Value.Range;
		auto Text = Value.Field;
		const auto Pad = Text.Label.TakePadding();
		for (auto& Label : {Caption, DisplayValue, Units}) Label->SetStyle(Text.Label);
		Editor->SetStyle(std::move(Text));
		Row->SetSlot(Caption, {}, {.Padding = {.Right = Pad.Right}});
		Row->SetSlot(Units, {}, {.Padding = {.Left = Pad.Left}});
		ReplaceContent(Row, {.Padding = Pad});
	}

	auto MNumericDrag::IsEditingText() const -> bool { return Editor->IsEditingText(); }
	auto MNumericDrag::HasValidationError() const -> bool { return Editor->HasValidationError(); }

	auto MNumericDrag::ShowEditor() -> void
	{
		DisplayValue->SetCollapsed(true);
		Editor->Start(Undetermined.empty() ? Value.ToString() : std::string{});
	}

	auto MNumericDrag::ShowDisplay(bool RestoreFocus) -> void
	{
		Editor->Stop();
		DisplayValue->SetCollapsed(false);
		if (RestoreFocus) RequestFocus();
	}

	auto MNumericDrag::RebindNumber(FNumericValue Initial, FMonaNumber InFormat, FNumericEdit OnEdit) -> bool
	{
		if (IsMounted() || bEditing || IsEditingText()) return false;
		Undetermined.clear();
		Format = std::move(InFormat);
		Caption->SetText(Format.Caption);
		Caption->SetCollapsed(Format.Caption.empty());
		Units->SetText(Format.Units);
		Units->SetCollapsed(Format.Units.empty());
		Edit = std::move(OnEdit);
		if (Format.Minimum && !Format.Minimum->IsFinite()) Format.Minimum.reset();
		if (Format.Maximum && !Format.Maximum->IsFinite()) Format.Maximum.reset();
		if (Format.Minimum && Format.Maximum && *Format.Minimum > *Format.Maximum)
			std::swap(Format.Minimum, Format.Maximum);
		if (!Format.Step.IsFinite() || Format.Step <= 0 || (Format.bInteger && !Format.Step.AsInteger<uint64>())) Format.Step = 1;
		Format.Precision = std::clamp(Format.Precision, 0, 17);
		Display(Initial.IsFinite() ? Initial : FNumericValue{});
		return true;
	}

	auto MNumericDrag::GetValue() const -> int32
	{
		return static_cast<int32>(std::clamp<double>(Value.AsDouble(), std::numeric_limits<int32>::min(), std::numeric_limits<int32>::max()));
	}

	auto MNumericDrag::SetValue(int32 NewValue) -> void { SetNumber(NewValue); }

	auto MNumericDrag::SetNumber(FNumericValue NewValue) -> void
	{
		if (!CanChange() || bEditing || !NewValue.IsFinite() || (Undetermined.empty() && Value == NewValue)) return;
		Undetermined.clear();
		if (IsEditingText()) ShowDisplay(true);
		Display(NewValue);
	}

	auto MNumericDrag::SetUndetermined(std::string Label) -> void
	{
		if (!CanChange() || bEditing) return;
		Undetermined = std::move(Label);
		DisplayValue->SetText(Undetermined);
	}

	auto MNumericDrag::Display(FNumericValue Next) -> void
	{
		Value = Format.bInteger ? Next : FNumericValue(Next.AsDouble());
		DisplayValue->SetText(Value.ToString(Format.Precision));
	}

	auto MNumericDrag::Preview(FNumericValue Next, EMonaEdit Phase) -> bool
	{
		if (!Next.IsFinite()) return false;
		if (Format.Minimum) Next = std::max(*Format.Minimum, Next);
		if (Format.Maximum) Next = std::min(*Format.Maximum, Next);
		if (Undetermined.empty() && Next == Proposed) return true;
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
		if (!Accepted || !Accepted->IsFinite())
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
		const bool bCommit = bAccept && (!Undetermined.empty() || Value != Original);
		const auto Phase = bCommit ? EMonaEdit::Commit : EMonaEdit::Cancel;
		const FNumericValue Next = bCommit ? Value : Original;
		const auto Accepted = Edit ? Edit(Phase, Next) : std::optional(Next);
		if (bCommit && Accepted) Undetermined.clear();
		Display(Accepted && Accepted->IsFinite() ? *Accepted : Original);
		if (!Undetermined.empty()) DisplayValue->SetText(Undetermined);
	}

	auto MNumericDrag::AcceptText(const std::string& Text) -> bool
	{
		const auto End = Text.data() + Text.size();
		const auto Next = Value.Visit([&](auto Number) -> std::optional<FNumericValue> {
			const auto Result = std::from_chars(Text.data(), End, Number);
			if (Result.ec != std::errc{} || Result.ptr != End || !FNumericValue(Number).IsFinite()) return {};
			return Number;
		});
		if (!Next) return false;
		Original = Proposed = Value;
		if (!Preview(*Next, EMonaEdit::PreviewText)) return false;
		Finish(true);
		return true;
	}

	auto MNumericDrag::Stepped(double Steps) const -> FNumericValue
	{
		return Original.Visit([&]<typename T>(T Start) -> FNumericValue {
			if constexpr (std::floating_point<T>) return Start + Steps * Format.Step.AsDouble();
			else
			{
				// Unsigned distances span the entire signed range, even across zero.
				const uint64 Step = Format.Step.AsInteger<uint64>().value();
				const auto Count = FNumericValue(std::abs(Steps)).AsInteger<uint64>();
				const T Limit = Steps < 0 ? std::numeric_limits<T>::lowest() : std::numeric_limits<T>::max();
				const uint64 Room = Steps < 0 ? uint64(Start) - uint64(Limit) : uint64(Limit) - uint64(Start);
				if (!Count || *Count > Room / Step) return Limit;
				const uint64 Delta = *Count * Step;
				return static_cast<T>(Steps < 0 ? uint64(Start) - Delta : uint64(Start) + Delta);
			}
		});
	}

	auto MNumericDrag::OnInput(const FMonaInput& Event) -> FMonaReply
	{
		if (IsEditingText()) return {};
		if (!bEditing && Event.IsSubmit() && !Event.bRepeat)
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
				if (Undetermined.empty() && Format.AllowSpin) Preview(Stepped(Delta));
				if (bEditing && Event.Type == EMonaInput::Up)
				{
					const bool Click = !bChanged && Delta == 0 && Event.Geometry.Clip.Contains(Event.Position);
					Finish(true);
					if (Click) ShowEditor();
				}
				return {.bHandled = true, .bRelease = !bEditing};
			}
			if (Event.Type == EMonaInput::CaptureLost || Event.Type == EMonaInput::FocusLost
				|| Event.IsCancel())
			{
				Finish(false);
				return {.bHandled = true, .bRelease = true};
			}
			return {};
		}
		if (Undetermined.empty() && Format.AllowSpin && Event.Type == EMonaInput::KeyDown && (Event.Key == EKey::Left || Event.Key == EKey::Right))
		{
			Proposed = Original = Value;
			bEditing = true;
			Preview(Stepped(Event.Key == EKey::Left ? -1 : 1));
			if (bEditing) Finish(true);
			return {.bHandled = true};
		}
		return {};
	}

	auto MNumericDrag::OnPaint(FMonaWindowElementList& Out, FMonaRect Bounds, FMonaRect Clip) const -> void
	{
		PaintControl(Out, Bounds, Clip, Frame, *this, bEditing);
		const auto& Min = Format.SliderMinimum ? Format.SliderMinimum : Format.Minimum;
		const auto& Max = Format.SliderMaximum ? Format.SliderMaximum : Format.Maximum;
		if (Undetermined.empty() && Format.AllowSpin && Min && Max && *Max > *Min)
		{
			const double Span = Max->AsDouble() - Min->AsDouble();
			if (Span <= 0 || !std::isfinite(Span)) return;
			const float Ratio = static_cast<float>(std::clamp((Value.AsDouble() - Min->AsDouble()) / Span, 0., 1.));
			FMonaRect Bar = Bounds;
			Bar.Max.x = Bar.Min.x + (Bar.Max.x - Bar.Min.x) * Ratio;
			if (Ratio > 0) Range.PaintBottom(Out, Bar, Clip);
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
		const auto& Children = GetChildren();
		auto RowBounds = [&](size_t I) {
			auto Row = Bounds;
			const float Origin = Bounds.Min.y - Offset;
			Row.Min.y = Origin + (I ? RowEnds[I - 1] : 0.f);
			Row.Max.y = Origin + RowEnds[I];
			return Row;
		};
		if (auto* Child = Arrange.Query)
		{
			const auto It = std::ranges::find(Children, Child, &std::shared_ptr<MWidget>::get);
			if (It != Children.end()) Arrange(*Child, RowBounds(It - Children.begin()));
			return;
		}
		const float Height = Bounds.Max.y - Bounds.Min.y;
		if (auto Index = std::exchange(RequestedRow, {}); Index && *Index < RowEnds.size())
		{
			const float Top = *Index ? RowEnds[*Index - 1] : 0;
			Offset = std::min(Top, std::max(Offset, RowEnds[*Index] - Height));
		}
		Offset = std::min(Offset, std::max(0.f, GetCachedDesiredSize().y - Height));
		const auto Clip = GetArrangedClip();
		const auto First = std::ranges::upper_bound(RowEnds, Clip.Min.y - (Bounds.Min.y - Offset));
		for (size_t I = First - RowEnds.begin(); I < RowEnds.size(); ++I)
		{
			const auto Row = RowBounds(I);
			if (Row.Min.y >= Clip.Max.y) break;
			if (Row.Max.y > Row.Min.y) Arrange(*Children[I], Row);
		}
	}

	auto MScrollBox::RevealRect(FMonaRect Target) -> float
	{
		const float Before = Offset;
		ScrollBy(RevealDelta(Target, RevealPadding));
		return Offset - Before;
	}

	auto MScrollBox::OnInput(const FMonaInput& Event) -> FMonaReply
	{
		if (Event.Type != EMonaInput::Wheel) return {};
		const float Before = Offset;
		ScrollBy(-Event.WheelDelta * 36);
		return {.bHandled = Offset != Before};
	}
}
