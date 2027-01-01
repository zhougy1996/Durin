#include "Framework/Commands/UICommandList.h"
#include "Widgets/MListViewBase.h"
#include "Styling/MonaBrush.h"
#include "Styling/MonaButtonStyle.h"
#include "Styling/MonaComboStyle.h"
#include "Styling/MonaEditableStyle.h"
#include "Styling/MonaFrameStyle.h"
#include "Styling/MonaIconStyle.h"
#include "Styling/MonaTableStyle.h"
#include "Styling/MonaCoreStyle.h"
#include "Math/NumericValue.h"
#include "Widgets/MBorder.h"
#include "Widgets/MButton.h"
#include "Widgets/MCheckBox.h"
#include "Widgets/MComboBox.h"
#include "Widgets/MEditableText.h"
#include "Widgets/MFilterButton.h"
#include "Widgets/MLabel.h"
#include "Widgets/MModalLayer.h"
#include "Widgets/MNumericDrag.h"
#include "Widgets/MPressable.h"
#include "Widgets/MScrollBox.h"
#include "Widgets/MTableRow.h"
#include "Widgets/SComboButton.h"
#include "Widgets/SMenuAnchor.h"
#include "Misc/StringHelper.h"
#include "Framework/Application/MenuStack.h"
#include "Framework/MultiBox/MultiBoxBuilder.h"
#include "Widgets/MMultiBoxWidget.h"
#include "Fonts/MonaTextMetrics.h"

namespace Durin
{
	namespace
	{
		auto PaintControl(FMonaWindowElementList& Out, FMonaRect Bounds, FMonaRect Clip,
			const FMonaFrameStyle& Style, const MWidget& Widget, bool PressedInside) -> void
		{
			Style.Resolve(Widget, PressedInside).Paint(Out, Bounds, Clip);
			if (Widget.ShouldShowFocusWithin()) Style.PaintFocus(Out, Bounds, Clip);
		}
	}

	auto MModalLayer::Open(const std::shared_ptr<MWidget>& Content, const std::shared_ptr<MWidget>& InitialFocus,
		const std::shared_ptr<MWidget>& Background, const std::shared_ptr<MWidget>& ReturnFocus) -> void
	{
		if (!Content || !Background || !InitialFocus || !ReturnFocus) return;
		auto Card = MNew<MBorder>({});
		if (!Card->SetContent(Content, {.Padding = {8, 8, 8, 8}}) || !ReplaceContent(Card)) return;
		PendingFocus = InitialFocus;
		ReturnTarget = FMonaFocusReturn(ReturnFocus);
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
		ReturnTarget.Restore();
		if (OnClosed) OnClosed();
	}

	auto MModalLayer::OnArrangeChildren(FMonaRect Bounds, const FArrangeChild& Arrange) const -> void
	{
		if (GetChildren().Num() == 0) return;
		auto& Card = *GetChildren().GetChildAt(0);
		auto Size = Card.GetCachedDesiredSize();
		Size.x = std::min(Size.x, Bounds.Max.x - Bounds.Min.x);
		Size.y = std::min(Size.y, Bounds.Max.y - Bounds.Min.y);
		const auto Min = (Bounds.Min + Bounds.Max - Size) * 0.5f;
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

	auto MModalLayer::OnMouseButtonDown(const FMonaGeometry& Geometry, const FMonaPointerEvent& Event) -> FMonaReply
	{
		if (Event.Button != EMouseButton::Left) return FMonaReply::Unhandled();
		if (!GetChildren().GetChildAt(0)->GetArrangedGeometry().Contains(Event.Position)) Close();
		return FMonaReply::Handled();
	}

	auto MModalLayer::OnKeyDown(const FMonaGeometry& Geometry, const FMonaKeyEvent& Event) -> FMonaReply
	{
		if (!Event.IsCancel()) return FMonaReply::Unhandled();
		Close();
		return FMonaReply::Handled();
	}

	auto MModalLayer::OnContextMenu(const FMonaGeometry& Geometry, const FMonaPointerEvent& Event) -> FMonaReply
	{
		if (!GetChildren().GetChildAt(0)->GetArrangedGeometry().Contains(Event.Position)) Close();
		return FMonaReply::Handled();
	}

	auto MTableRow::ApplyStyle(const FMonaTableRowStyle& Value) -> void
	{
		if (Style == Value) return;
		Style = Value;
		Invalidate(EMonaInvalidateWidgetReason::Paint);
	}

	auto MTableRow::OnPaint(FMonaWindowElementList& Out, FMonaRect Bounds, FMonaRect Clip) const -> void
	{
		auto List = GetOwnerList();
		if (!List) return;
		Bounds.Min += Style.BackgroundInset;
		Bounds.Max -= Style.BackgroundInset;
		if (Bounds.Min.x >= Bounds.Max.x || Bounds.Min.y >= Bounds.Max.y) return;
		const bool Selected = IsItemSelected();
		Style.Background(Selected, Selected && List->HasFocusWithin(),
			IsHovered() && IsEffectivelyEnabled() && IsItemSelectable(), *GetIndexInList() % 2 != 0).Paint(Out, Bounds, Clip);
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
			Style.DropOnto.Paint(Out, {Bounds.Min + Style.BackgroundInset, Bounds.Max - Style.BackgroundInset}, Clip);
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
		Invalidate(EMonaInvalidateWidgetReason::Paint);
	}

	auto MBorder::OnPaint(FMonaWindowElementList& Out, FMonaRect Bounds, FMonaRect Clip) const -> void
	{
		PaintControl(Out, Bounds, Clip, Frame, *this, IsPressed() && IsHovered());
	}

	auto MButton::Construct(FArguments Args) -> void
	{
		if (Args.Caption)
		{
			require(!Args.Content);
			auto Label = MNew<MLabel>({.Text = std::move(*Args.Caption)});
			CaptionLabel = Label;
			Args.Content = std::move(Label);
		}
		require(SetContent(Args.Content, Args.Layout));
		Click = std::move(Args.OnClick);
		HoverChanged = std::move(Args.OnHoverChanged);
		InitializeStyle(std::move(Args.Style));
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

	auto MButton::GetCaption() const -> std::string
	{
		if (auto Label = CaptionLabel.lock()) return Label->GetText();
		return {};
	}

	auto MButton::SetText(TAttribute<std::string> Caption) -> void
	{
		if (auto Label = CaptionLabel.lock()) Label->SetText(std::move(Caption));
	}

	auto MPressable::OnMouseButtonDown(const FMonaGeometry& Geometry, const FMonaPointerEvent& Event) -> FMonaReply
	{
		if (Event.Button != EMouseButton::Left) return FMonaReply::Unhandled();
		bPressed = true;
		Invalidate(EMonaInvalidateWidgetReason::Paint);
		return FMonaReply::Handled().SetUserFocus(shared_from_this()).CaptureMouse(shared_from_this());
	}

	auto MPressable::OnMouseButtonUp(const FMonaGeometry& Geometry, const FMonaPointerEvent& Event) -> FMonaReply
	{
		if (Event.Button != EMouseButton::Left || !HasCapture()) return FMonaReply::Unhandled();
		if (!bPressed) return FMonaReply::Handled().ReleaseMouseCapture();
		bPressed = false;
		Invalidate(EMonaInvalidateWidgetReason::Paint);
		if (Geometry.Contains(Event.Position)) Activate(Event.Source);
		return FMonaReply::Handled().ReleaseMouseCapture();
	}

	auto MPressable::OnKeyDown(const FMonaGeometry& Geometry, const FMonaKeyEvent& Event) -> FMonaReply
	{
		if (bPressed && Event.IsCancel())
		{
			CancelPress();
			return FMonaReply::Handled().ReleaseMouseCapture();
		}
		if (Event.GetAction() != EMonaAction::Accept) return FMonaReply::Unhandled();
		if (!Event.bRepeat && !bPressed) Activate(Event.Source);
		return FMonaReply::Handled();
	}

	auto MPressable::OnMouseCaptureLost(const FMonaCaptureLostEvent& Event) -> void
	{
		CancelPress();
	}

	auto MPressable::OnFocusLost(const FMonaFocusEvent& Event) -> void
	{
		CancelPress();
	}

	auto MPressable::CancelPress() -> void
	{
		if (!bPressed) return;
		bPressed = false;
		Invalidate(EMonaInvalidateWidgetReason::Paint);
	}

	// Reserve the largest state so even an undetermined mark only repaints.
	class MStateImage final : public MLeafWidget
	{
		auto GetClipping() const -> EMonaClipping override { return EMonaClipping::OnDemand; }

	public:
		struct FArguments { std::optional<bool> Alternate = false; };
		auto Construct(FArguments Args) -> void
		{
			Alternate = Args.Alternate;
		}

		auto SetStyle(const FMonaIconStyle& Value, const FMonaBrush& Mixed = {}) -> void
		{
			if (Style == Value && Undetermined == Mixed) return;
			const auto Previous = ComputeDesiredSize();
			Style = Value;
			Undetermined = Mixed;
			Invalidate(Previous != ComputeDesiredSize() ? EMonaInvalidateWidgetReason::MeasureLeaf : EMonaInvalidateWidgetReason::Paint);
		}

		auto SetAlternate(std::optional<bool> Value) -> void
		{
			if (Alternate == Value) return;
			Alternate = Value;
			Invalidate(EMonaInvalidateWidgetReason::Paint);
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
		std::optional<bool> Alternate;
	};

	auto MCheckBox::Construct(FArguments Args) -> void
	{
		if (Args.Caption)
		{
			require(!Args.Content);
			Args.Content = MAssignNew(CaptionLabel, {.Text = std::move(*Args.Caption)});
		}
		require(Args.Content);
		Change = std::move(Args.OnChanged);
		Indicator = MNew<MStateImage>({});
		Row = MNew<MHorizontalBox>({.Slots = {
			{Indicator}, {Args.Content, FMonaBoxSize::Fill(), {.Vertical = EMonaAlign::Center}}
		}});
		SetChecked(std::move(Args.IsChecked));
		InitializeStyle(std::move(Args.Style));
	}

	auto MCheckBox::ApplyStyle(const FMonaCheckBoxStyle& Style) -> void
	{
		ApplyFrame(Style.Button.Frame);
		Indicator->SetStyle(Style.Indicator, Style.Undetermined);
		auto Text = Style.Button.Label;
		const auto Pad = Text.TakePadding();
		if (CaptionLabel) CaptionLabel->SetStyle(std::move(Text));
		Row->SetSlot({.Content = Indicator, .Layout = {.Padding = {.Right = Pad.Right}, .Vertical = EMonaAlign::Center}});
		SetContent(Row, {.Padding = Pad});
	}

	auto MCheckBox::SetChecked(TAttribute<std::optional<bool>> Value) -> void
	{
		Checked.Assign(*this, std::move(Value), [this](std::optional<bool> Current) {
			Indicator->SetAlternate(Current);
		});
	}

	auto MFilterButton::Construct(const FArguments& Args) -> void
	{
		require(!Args._Labels.empty());
		Artwork = Args._Icon;
		FilterCount = Args._Labels.size();
		for (const auto& Label : Args._Labels) Options.push_back({Label});
		if (!Args._ResetLabel.empty())
			Options.push_back({Args._ResetLabel, {.CanExecute = [CanReset = Args._CanReset] { return CanReset.Get(); }}});
		Select = [Count = FilterCount, Choose = Args._OnSelect](size_t Index) {
			if (Choose) Choose(Index == Count ? std::nullopt : std::optional(Index));
		};
		Row = MNew<MHorizontalBox>({});
		Image = MNew<MImage>({});
		ValueLabel = MNew<MEllipsisLabel>({.Text = ""});
		Arrow = MNew<MStateImage>({});
		Row->AddSlot({.Content = Image, .Layout = {.Vertical = EMonaAlign::Center}});
		Row->AddSlot({.Content = ValueLabel, .Placement = FMonaBoxSize::Fill(), .Layout = {.Padding = {.Left = 4}, .Vertical = EMonaAlign::Center}});
		Row->AddSlot({.Content = Arrow});
		auto UpdateLabel = [this] {
			ValueLabel->SetCollapsed(Compact.Get() || !Selected.Get().value_or(0));
		};
		auto Selection = Args._Selection.Transform([Count = FilterCount](size_t Index) {
			return std::optional<size_t>{Index < Count ? Index : 0};
		});
		Selected.Assign(*this, std::move(Selection), [this, UpdateLabel](std::optional<size_t> Index) {
			DismissPopup();
			const auto& Label = Options[*Index].Label.Get();
			ValueLabel->SetText(Label);
			SetToolTipText(Label);
			UpdateLabel();
			OnStyleChanged();
		});
		Compact.Assign(*this, Args._Compact, [UpdateLabel](bool) { UpdateLabel(); });
	}

	auto MFilterButton::ApplyStyle(const FMonaComboStyle& Value) -> void
	{
		auto Style = Value;
		if (Selected.Get().value_or(0)) Style.Button = MonaCoreStyle::Resolve(GetStyleSet()).GetWidgetStyle<FMonaButtonStyle>("CheckedTool");
		SMenuAnchor::ApplyStyle(Style);
		auto Brush = Artwork;
		Brush.Tint = Style.Button.Label.Text.Foreground;
		Image->SetBrush(std::move(Brush));
	}

	auto MComboBox::Construct(FArguments Args) -> void
	{
		for (auto& Text : Args._Options) Options.push_back({std::move(Text)});
		Select = std::move(Args._OnSelect);
		Row = MNew<MHorizontalBox>({});
		Caption = MNew<MLabel>({.Text = std::move(Args._Caption)});
		ValueLabel = MNew<MEllipsisLabel>({.Text = ""});
		Arrow = MNew<MStateImage>({});
		Caption->SetCollapsed(Caption->GetText().empty());
		Row->AddSlot({.Content = Caption});
		Row->AddSlot({.Content = ValueLabel, .Placement = FMonaBoxSize::Fill()});
		Row->AddSlot({.Content = Arrow});
		InitializeStyle(std::move(Args._Style));
		SetSelection(std::move(Args._Selection), std::move(Args._FallbackText));
	}

	auto MComboBox::SetFitOptions(bool Enabled) -> void
	{
		if (!CanChange() || Enabled == bFitOptions) return;
		bFitOptions = Enabled;
		Invalidate(EMonaInvalidateWidgetReason::Layout);
	}

	auto MComboBox::ComputeDesiredSize() const -> FVector2f
	{
		auto Desired = MContainerWidget::ComputeDesiredSize();
		if (!bFitOptions) return Desired;
		const auto& Text = GetComboStyle().Button.Label.Text;
		float Width = 0;
		for (const auto& Option : Options)
			if (auto Layout = Mona::ShapeText(Option.Label.Get(), Text))
				Width = std::max(Width, Layout->Size.x);
		// The row already measured its arrow, caption and style insets.
		Desired.x += std::max(0.f, Width - ValueLabel->GetCachedDesiredSize().x);
		return Desired;
	}

	auto MComboBox::SetSelection(TAttribute<std::optional<size_t>> Index, TAttribute<std::string> FallbackText) -> void
	{
		auto Valid = [Count = Options.size()](std::optional<size_t> Next) {
			return Next && *Next < Count ? Next : std::nullopt;
		};
		Selected.Assign(*this, std::move(Index).Transform(Valid), [this](auto Next) {
			DismissPopup();
			ValueLabel->SetText(Next ? Options[*Next].Label.Get() : Fallback.Get());
		});
		Fallback.Assign(*this, std::move(FallbackText), [this](const auto& Text) {
			if (!Selected.Get()) ValueLabel->SetText(Text);
		});
	}

	auto FMenuEntryBlock::FromCommand(std::weak_ptr<const FUICommandList> List, std::shared_ptr<const FUICommandInfo> Command,
		std::function<bool()> Prepare) -> FMenuEntryBlock
	{
		if (!Command) return {"Unavailable", {.CanExecute = [] { return false; }}};
		FMenuEntryBlock Entry;
		Entry.Command = std::move(Command);
		Entry.CommandList = std::move(List);
		Entry.Prepare = std::move(Prepare);
		return Entry;
	}

	auto FMenuEntryBlock::GetState() const -> FUIActionState
	{
		if (IsRegistered && !IsRegistered()) return {.bVisible = false};
		if (Command)
		{
			if (auto List = CommandList.lock()) return List->QueryActionState(Command);
			return {};
		}
		return Action.QueryState();
	}

	auto FMenuEntryBlock::Execute(const FUICommandList::FGuard& Current) const -> void
	{
		auto Live = [this, &Current] { return (!Current || Current()) && (!IsRegistered || IsRegistered()); };
		if (!Live()) return;
		if (Command)
		{
			if (auto Actions = CommandList.lock(); Actions && (!Prepare || Prepare()))
				Actions->Dispatch(Command, Live);
		}
		else if (Action.Execute)
		{
			if ((!Action.IsVisible || Action.IsVisible()) && Action.IsEnabled()) Action.Execute();
		}
	}

	auto FMenuEntryBlock::GetLabel(bool Checked) const -> std::string
	{
		return UsesCommandLabel() ? Command->GetLabel(Checked) : Label.Get();
	}

	auto SMenuAnchor::Construct(FArguments Args) -> void
	{
		require(!Args.OnGetEntries || Args.Entries.empty());
		Options = std::move(Args.Entries);
		OnGetEntries = std::move(Args.OnGetEntries);
		bCommandMenu = true;
		Caption = MNew<MLabel>({.Text = std::move(Args.Caption)});
		Capture = std::move(Args.Capture);
		SetStyleName("Menu");
	}

	class SMenuPanel final : public MScrollBox
	{
	public:
		std::weak_ptr<SMenuAnchor> Host;
		std::shared_ptr<const FUICommandList> Commands;
		std::weak_ptr<SMenuEntryBlock> ParentOption;
		TMonaAttribute<bool, EMonaInvalidateWidgetReason::None> TargetCurrent{true};
		SMenuAnchor::FSelect Select;
		std::optional<size_t> Selected;
		size_t Highlight = 0;
		FMonaComboStyle Style;

		struct FArguments
		{
			std::shared_ptr<SMenuAnchor> Anchor;
			std::span<const FMenuEntryBlock> Entries;
			bool bCommandMenu = true;
			std::shared_ptr<const FUICommandList> Commands;
			std::weak_ptr<SMenuEntryBlock> ParentOption;
		};
		auto Construct(FArguments Args) -> void;
		auto ApplyStyle(const FMonaComboStyle& Value) -> void;
		auto Advance(int Direction) -> void;
		auto Choose(size_t Index, bool Hover = false) -> void;
		auto Option(size_t Index) const -> std::shared_ptr<SMenuEntryBlock>;
		auto Deepest() -> std::shared_ptr<SMenuPanel>;
		auto RefreshSections() -> void;
		auto SupportsKeyboardFocus() const -> bool override { return ParentOption.expired(); }
		auto OnKeyDown(const FMonaGeometry& Geometry, const FMonaKeyEvent& Event) -> FMonaReply override;
		auto OnStyleChanged() -> void override
		{
			if (Host.expired()) ApplyStyle(MonaCoreStyle::Resolve(GetStyleSet()).GetWidgetStyle<FMonaComboStyle>("Menu"));
		}

	private:
		auto OnPaint(FMonaWindowElementList& Out, FMonaRect Bounds, FMonaRect) const -> void override
		{
			const auto& Shadow = Style.PopupShadow;
			if (Shadow.Draw != EMonaBrushDraw::None)
			{
				const auto& M = Shadow.Margin;
				FMonaRect Extent{Bounds.Min - Shadow.Size * FVector2f{M.Left, M.Top},
					Bounds.Max + Shadow.Size * FVector2f{M.Right, M.Bottom}};
				Shadow.Paint(Out, Extent, Extent);
			}
			Style.Option.Frame.Background.Paint(Out, Bounds, Bounds);
		}
	};

	class SMenuEntryBlock final : public MHorizontalBox
	{
	public:
		using MWidget::DismissPopup;
		using MWidget::ShowPopup;
		auto GetOpenPopupEffect() const -> FPopupTransitionEffect override { return FPopupTransitionEffect::SubMenu; }
		auto Child() const -> std::shared_ptr<SMenuPanel> { return std::dynamic_pointer_cast<SMenuPanel>(GetOpenPopup()); }

		FMenuEntryBlock Entry;
		std::shared_ptr<const FMenuEntries> Branch;
		auto HasBranch() const -> bool { return Branch || Entry.BuildSubMenu; }
		auto Available() const -> bool { return Entry.Type == EMultiBlockType::MenuEntry && State.Get().bEnabled && State.Get().bVisible; }

		auto IsCurrent() -> bool
		{
			auto List = Owner.lock();
			if (!List || !Available()) return false;
			if (auto Parent = List->ParentOption.lock(); Parent && !Parent->IsCurrent()) return false;
			const auto Live = Entry.GetState();
			if (Live.bEnabled && Live.bVisible) return true;
			DismissPopup();
			return false;
		}

		struct FArguments
		{
			std::shared_ptr<SMenuPanel> Owner;
			size_t Index;
			FMenuEntryBlock Entry;
			bool bCommandMenu;
		};
		auto Construct(FArguments Args) -> void
		{
			Owner = Args.Owner;
			Index = Args.Index;
			Entry = std::move(Args.Entry);
			if (Entry.Type != EMultiBlockType::MenuEntry)
			{
				SetEnabled(false);
				if (Entry.Type == EMultiBlockType::Heading)
					AddSlot({.Content = MNew<MEllipsisLabel>({.Text = Entry.Label, .Role = "Caption"}), .Placement = FMonaBoxSize::Fill(), .Layout = {.Padding = {.Left = 8}}});
				return;
			}
			Branch = Entry.SubMenu.Get();
			SetToolTipText(Entry.ToolTip.Get());
			Label = MNew<MEllipsisLabel>({.Text = "", .Style = Args.Owner->Style.Option.Label});
			AddSlot({.Content = Label, .Placement = {.Rule = EMonaSizeRule::StretchContent}});
			if (Args.bCommandMenu)
			{
				Hint = MNew<MEllipsisLabel>({.Text = "", .Role = "Shortcut"});
				BranchIcon = MNew<MStateImage>({});
				AddSlot({.Content = BranchIcon, .Layout = {.Padding = {.Left = 12, .Right = 6}, .Vertical = EMonaAlign::Center}});
				AddSlot({.Content = Hint, .Placement = {.Rule = EMonaSizeRule::StretchContent, .Grow = 0}, .Layout = {.Padding = {.Left = 20, .Right = 6}, .Vertical = EMonaAlign::Center}});
				BranchIcon->SetCollapsed(!HasBranch());
				Hint->SetCollapsed(true);
				auto SetHint = [this](const std::string& Text) {
					Hint->SetText(Text);
					Hint->SetCollapsed(Text.empty());
				};
				if (Entry.Command)
					Chord.Assign(*this, TAttribute<FInputChord>::CreateLambda([this] { return Entry.Command->ActiveChord; }),
						[SetHint](FInputChord Value) { SetHint(Value.ToString()); });
				else if (!HasBranch()) Shortcut.Assign(*this, Entry.Shortcut, SetHint);
			}
			const bool Empty = (Branch && Branch->empty()) || (!Branch && Entry.SubMenu.IsBound());
			const auto Initial = Empty ? FUIActionState{} : Entry.GetState();
			if (Entry.UsesCommandLabel()) Label->SetText(Entry.GetLabel(Initial.bChecked));
			else Label->SetText(Entry.Label);
			auto Apply = [this](const FUIActionState& Next) {
				SetEnabled(Next.bEnabled);
				SetCollapsed(!Next.bVisible);
				if (Entry.UsesCommandLabel()) Label->SetText(Entry.GetLabel(Next.bChecked));
				Invalidate(EMonaInvalidateWidgetReason::Paint);
				if (!Available()) CancelPendingSubMenu();
				if (auto List = Owner.lock(); IsMounted() && List)
				{
					List->RefreshSections();
					if (!List->Option(List->Highlight)->Available()) List->Advance(1);
				}
			};
			State.Assign(*this, Initial, Apply);
			if (!Empty && Entry.HasDynamicState())
				State.Assign(*this, TAttribute<FUIActionState>::CreateLambda([this] { return Entry.GetState(); }), Apply);
			OnStyleChanged();
		}
		std::shared_ptr<MLabel> Label;

	private:
		TMonaAttribute<FUIActionState, EMonaInvalidateWidgetReason::None, true> State{FUIActionState{true}};
		TMonaAttribute<FInputChord, EMonaInvalidateWidgetReason::None> Chord;
		TMonaAttribute<std::string, EMonaInvalidateWidgetReason::None> Shortcut;
		std::shared_ptr<MLabel> Hint;
		std::shared_ptr<MStateImage> BranchIcon;
		FMonaBrush Mark;
		auto OnStyleChanged() -> void override
		{
			if (!Hint) return;
			const auto& Styles = MonaCoreStyle::Resolve(GetStyleSet());
			BranchIcon->SetStyle(Styles.GetWidgetStyle<FMonaIconStyle>("TreeExpander"));
			const auto& Next = Styles.GetWidgetStyle<FMonaCheckBoxStyle>("CheckBox").Indicator.Alternate;
			if (Mark == Next) return;
			Mark = Next;
			SetSlot({.Content = Label, .Placement = {.Rule = EMonaSizeRule::StretchContent}, .Layout = {.Padding = {.Left = Mark.Size.x + 4}}});
			Invalidate(EMonaInvalidateWidgetReason::Paint);
		}
		auto ComputeDesiredSize() const -> FVector2f override
		{
			if (Entry.Type == EMultiBlockType::Separator) return {1, 5};
			auto Size = MHorizontalBox::ComputeDesiredSize();
			if (auto Anchor = Owner.lock())
			{
				const auto& Text = Anchor->Style.Option.Label;
				Size.y = std::max(Size.y, std::max(Text.Text.LineHeight, Text.Text.FontSize) + 2 * Text.Padding);
			}
			return Size;
		}
		auto OnArrangeChildren(FMonaRect Bounds, const FArrangeChild& Arrange) const -> void override
		{
			// Keep the action readable when its shortcut cannot fit beside it.
			if (Hint && !Hint->IsCollapsed() && GetCachedDesiredSize().x > Bounds.Max.x - Bounds.Min.x)
				return Arrange(*Label, Align(*Label, Bounds));
			MHorizontalBox::OnArrangeChildren(Bounds, Arrange);
		}
		auto OnPaint(FMonaWindowElementList& Out, FMonaRect Bounds, FMonaRect Clip) const -> void override
		{
			if (auto Combo = Owner.lock())
			{
				if (Entry.Type == EMultiBlockType::Separator)
				{
					const float Y = (Bounds.Min.y + Bounds.Max.y) * .5f;
					MonaCoreStyle::Resolve(GetStyleSet()).GetWidgetStyle<FMonaBrush>("Separator").Paint(Out, {{Bounds.Min.x, Y}, {Bounds.Max.x, Y + 1}}, Clip);
					return;
				}
				if (Entry.Type == EMultiBlockType::Heading) return;
				const auto& Option = Combo->Style.Option;
				const bool Active = Pressed && IsHovered();
				const auto& Brush = IsEffectivelyEnabled() && !Active && Combo->Highlight == Index
					? Option.Highlight : Option.Frame.Resolve(*this, Active);
				Brush.Paint(Out, Bounds, Clip);
				if (Combo->Selected == Index) Option.Selected.PaintLeft(Out, Bounds, Clip);
				const auto& Icon = State.Get().bChecked ? Mark : Entry.Icon;
				if (Icon.Draw != EMonaBrushDraw::None)
				{
					const auto Size = State.Get().bChecked ? Mark.Size : FVector2f{Mark.Size.x, Mark.Size.x};
					const FVector2f Min{Bounds.Min.x + 4, (Bounds.Min.y + Bounds.Max.y - Size.y) * .5f};
					Icon.Paint(Out, {Min, Min + Size}, Clip, GetSurfaceScale());
				}
			}
		}

		auto OnMouseButtonDoubleClick(const FMonaGeometry& Geometry, const FMonaPointerEvent& Event) -> FMonaReply override
		{
			return OnMouseButtonDown(Geometry, Event);
		}

		auto OnMouseButtonDown(const FMonaGeometry& Geometry, const FMonaPointerEvent& Event) -> FMonaReply override
		{
			if (Event.Button != EMouseButton::Left) return FMonaReply::Unhandled();
			if (Owner.expired()) return FMonaReply::Unhandled();
			Pressed = true;
			return FMonaReply::Handled().CaptureMouse(shared_from_this());
		}

		auto OnMouseButtonUp(const FMonaGeometry& Geometry, const FMonaPointerEvent& Event) -> FMonaReply override
		{
			if (Event.Button != EMouseButton::Left || !HasCapture()) return FMonaReply::Unhandled();
			if (!Pressed) return FMonaReply::Handled().ReleaseMouseCapture();
			Pressed = false;
			if (auto Combo = Owner.lock(); Combo && Geometry.Contains(Event.Position)) Combo->Choose(Index);
			return FMonaReply::Handled().ReleaseMouseCapture();
		}

		auto OnMouseMove(const FMonaGeometry& Geometry, const FMonaPointerEvent& Event) -> FMonaReply override
		{
			auto Combo = Owner.lock();
			if (!Combo) return FMonaReply::Unhandled();
			const bool Inside = Geometry.Contains(Event.Position);
			if (Inside && !Pressed)
			{
				if (HasBranch() || Combo->Option(Combo->Highlight)->Child())
					RequestSubMenuToggle();
				else Combo->Choose(Index, true);
			}
			return FMonaReply::Unhandled();
		}

		auto OnKeyDown(const FMonaGeometry& Geometry, const FMonaKeyEvent& Event) -> FMonaReply override
		{
			if (Pressed && Event.IsCancel())
			{
				Pressed = false;
				return FMonaReply::Handled().ReleaseMouseCapture();
			}
			if (Event.GetAction() != EMonaAction::Accept) return FMonaReply::Unhandled();
			if (auto Combo = Owner.lock(); Combo && !Event.bRepeat && !Pressed) Combo->Choose(Index);
			return FMonaReply::Handled();
		}

		auto OnMouseCaptureLost(const FMonaCaptureLostEvent& Event) -> void override
		{
			if (std::exchange(Pressed, false)) FinishMenuAction(false, {});
		}

		auto OnFocusLost(const FMonaFocusEvent& Event) -> void override
		{
			Pressed = false;
		}

		auto OnHoverChanged(bool Hovered) -> void override
		{
			if (!Hovered) CancelPendingSubMenu();
		}

		auto OnSubMenuToggle() -> void override
		{
			if (auto List = Owner.lock()) List->Choose(Index, true);
		}

		std::weak_ptr<SMenuPanel> Owner;
		size_t Index;
		bool Pressed = false;
	};

	auto SMenuAnchor::ApplyStyle(const FMonaComboStyle& Value) -> void
	{
		ApplyFrame(Value.Button.Frame);
		if (Style == Value && GetChildren().Num() != 0) return;
		Style = Value;
		Invalidate(EMonaInvalidateWidgetReason::Paint);
		auto Text = Style.Button.Label;
		const auto Pad = Text.TakePadding();
		if (Caption) Caption->SetStyle(Text);
		if (auto List = GetMenu()) List->ApplyStyle(Style);
		if (!Row)
		{
			SetContent(Caption, {.Padding = Pad, .Vertical = EMonaAlign::Center});
			return;
		}
		if (ValueLabel) ValueLabel->SetStyle(Text);
		Arrow->SetStyle(Style.Arrow);
		if (Caption) Row->SetSlot({.Content = Caption, .Layout = {.Padding = {.Right = Pad.Right}, .Vertical = EMonaAlign::Center}});
		Row->SetSlot({.Content = Arrow, .Layout = {.Padding = {.Left = Pad.Left}, .Vertical = EMonaAlign::Center}});
		SetContent(Row, {.Padding = Pad});
	}

	auto SMenuAnchor::GetMenu() const -> std::shared_ptr<SMenuPanel>
	{
		return std::dynamic_pointer_cast<SMenuPanel>(GetOpenPopup());
	}

	auto SMenuPanel::Option(size_t Index) const -> std::shared_ptr<SMenuEntryBlock>
	{
		return std::static_pointer_cast<SMenuEntryBlock>(GetChildren().GetChildAt(Index));
	}

	auto SMenuPanel::Deepest() -> std::shared_ptr<SMenuPanel>
	{
		auto Level = std::static_pointer_cast<SMenuPanel>(shared_from_this());
		while (auto Child = Level->Option(Level->Highlight)->Child()) Level = Child;
		return Level;
	}

	auto SMenuPanel::ApplyStyle(const FMonaComboStyle& Value) -> void
	{
		Style = Value;
		for (size_t I = 0; I < GetChildren().Num(); ++I)
			if (auto Label = Option(I)->Label) Label->SetStyle(Style.Option.Label);
		if (auto Child = Option(Highlight)->Child()) Child->ApplyStyle(Value);
		Invalidate(EMonaInvalidateWidgetReason::Paint);
	}

	auto SMenuPanel::Construct(FArguments Args) -> void
	{
		require(!Args.Entries.empty());
		const auto& Anchor = Args.Anchor;
		Host = Anchor;
		ParentOption = std::move(Args.ParentOption);
		Commands = std::move(Args.Commands);
		if (Anchor && ParentOption.expired())
		{
			Selected = Anchor->Selected.Get();
			Select = Anchor->Select;
		}
		if (Anchor && ParentOption.expired() && Anchor->Current)
			TargetCurrent.Assign(*this, TAttribute<bool>::CreateLambda(Anchor->Current), [this](bool Valid) {
				if (auto Menu = Host.lock(); !Valid && Menu) Menu->DismissPopup();
			});
		Style = Anchor ? Anchor->Style : MonaCoreStyle::Resolve(GetStyleSet()).GetWidgetStyle<FMonaComboStyle>("Menu");
		auto Self = std::static_pointer_cast<SMenuPanel>(shared_from_this());
		for (size_t I = 0; I < Args.Entries.size(); ++I)
			require(AddSlot({.Content = MNew<SMenuEntryBlock>({Self, I, Args.Entries[I], Args.bCommandMenu})}));
		RefreshSections();
		Highlight = Selected.value_or(0);
		if (!Option(Highlight)->Available()) Advance(1);
		else RevealRow(Highlight);
	}

	auto SMenuPanel::Advance(int Direction) -> void
	{
		Option(Highlight)->DismissPopup();
		for (size_t I = 0; I < GetChildren().Num(); ++I)
		{
			Highlight = (Highlight + (Direction > 0 ? 1 : GetChildren().Num() - 1)) % GetChildren().Num();
			if (Option(Highlight)->Available()) break;
		}
		if (Option(Highlight)->Available()) RevealRow(Highlight);
		Invalidate(EMonaInvalidateWidgetReason::Paint);
	}

	auto SMenuPanel::Choose(size_t Index, bool Hover) -> void
	{
		auto Anchor = Host.lock();
		if (Anchor && Anchor->Current && !Anchor->Current()) return Anchor->DismissPopup();
		auto Row = Option(Index);
		if (Hover && Highlight == Index && (!Row->HasBranch() || Row->Child())) return;
		if (!Row->IsCurrent()) return;
		if (Highlight != Index)
		{
			Option(Highlight)->DismissPopup();
			Highlight = Index;
			Invalidate(EMonaInvalidateWidgetReason::Paint);
		}
		if (Row->HasBranch())
		{
			if (Row->Child() || (Hover && Row->Entry.bOpenOnClick)) return;
			auto Model = Row->Branch;
			if (Row->Entry.BuildSubMenu) Model = std::make_shared<const FMenuEntries>(Row->Entry.BuildSubMenu());
			if (!Model || Model->empty() || !Row->IsCurrent()) return;
			Row->ShowPopup(MNew<SMenuPanel>({.Anchor = Anchor, .Entries = *Model, .ParentOption = Row}));
		}
		else if (!Hover)
		{
			auto Current = Anchor ? Anchor->Current : FUICommandList::FGuard{};
			auto Run = [Entry = Row->Entry, Current, Select = Select, Index, Selected = Selected] {
				if (!Select) Entry.Execute(Current);
				else if (Index != Selected) Select(Index);
			};
			if (Row->Entry.bCloseAfterSelection) FinishMenuAction(Select || Row->Entry.bCloseSelfOnly, std::move(Run));
			else Run();
		}
	}

	auto SMenuPanel::RefreshSections() -> void
	{
		// Only a nonempty section contributes a heading. Between visible groups keep one divider.
		std::shared_ptr<SMenuEntryBlock> Heading, Separator;
		bool HaveAction = false;
		for (size_t I = 0; I < GetChildren().Num(); ++I)
		{
			auto Row = Option(I);
			switch (Row->Entry.Type)
			{
			case EMultiBlockType::Heading:
				if (Heading) Heading->SetCollapsed(true);
				Heading = Row;
				break;
			case EMultiBlockType::Separator:
				if (Heading) Heading->SetCollapsed(true);
				Heading.reset();
				if (Separator) Separator->SetCollapsed(true);
				Separator = Row;
				break;
			default:
				if (Row->IsCollapsed()) break;
				if (Heading) Heading->SetCollapsed(false);
				if (Separator) Separator->SetCollapsed(!HaveAction);
				Heading.reset();
				Separator.reset();
				HaveAction = true;
				break;
			}
		}
		if (Heading) Heading->SetCollapsed(true);
		if (Separator) Separator->SetCollapsed(true);
	}

	auto SMenuPanel::OnKeyDown(const FMonaGeometry& Geometry, const FMonaKeyEvent& Event) -> FMonaReply
	{
		const auto Direction = Event.GetNavigation();
		const auto Action = Event.GetAction();
		if (Direction == EMonaNavigation::None && Action == EMonaAction::None) return FMonaReply::Unhandled();
		auto Level = Deepest();
		if (Action == EMonaAction::Back || Direction == EMonaNavigation::Left)
		{
			if (auto Parent = Level->ParentOption.lock()) Parent->DismissPopup();
			else FinishMenuAction(false, {});
		}
		else if (Direction == EMonaNavigation::Down || Direction == EMonaNavigation::Up)
			Level->Advance(Direction == EMonaNavigation::Down ? 1 : -1);
		else if (Action == EMonaAction::Accept || (Direction == EMonaNavigation::Right && Level->Option(Level->Highlight)->HasBranch()))
			Level->Choose(Level->Highlight);
		return FMonaReply::Handled();
	}

	class SSearchableMenu final : public MVerticalBox
	{
	public:
		struct FArguments
		{
			std::string Title;
			std::function<std::shared_ptr<MWidget>(std::string_view)> Build;
		};
		auto Construct(FArguments Args) -> void
		{
			auto Search = MNew<MEditableText>({.Text = "", .OnCommit = MEditableText::FCommit{}});
			auto Results = MNew<MSizeBox>({});
			auto Update = [Weak = std::weak_ptr(std::static_pointer_cast<SSearchableMenu>(shared_from_this())),
				Results, Build = std::move(Args.Build)](std::string_view Query) {
				if (auto Self = Weak.lock())
				{
					auto Content = Build(Query);
					Self->Panel = std::dynamic_pointer_cast<SMenuPanel>(Content);
					Results->SetContent(Content);
				}
			};
			Update({});
			Search->SetOnTextChanged(std::move(Update));
			require(AddSlot({.Content = MNew<MLabel>({.Text = std::move(Args.Title), .Role = "Heading"})}));
			require(AddSlot({.Content = Search}));
			require(AddSlot({.Content = Results, .Placement = FMonaBoxSize::Fill()}));
		}

	private:
		std::weak_ptr<SMenuPanel> Panel;
		auto OnPaint(FMonaWindowElementList& Out, FMonaRect Bounds, FMonaRect Clip) const -> void override
		{
			MonaCoreStyle::Resolve(GetStyleSet()).GetWidgetStyle<FMonaComboStyle>("Menu").Option.Frame.Background.Paint(Out, Bounds, Clip);
		}
		auto OnPreviewKeyDown(const FMonaGeometry& Geometry, const FMonaKeyEvent& Event) -> FMonaReply override
		{
			if (Event.IsCancel())
			{
				FinishMenuAction(false, {});
				return FMonaReply::Handled();
			}
			const auto Direction = Event.GetNavigation();
			if (!Event.IsSubmit() && Direction != EMonaNavigation::Down && Direction != EMonaNavigation::Up) return FMonaReply::Unhandled();
			if (auto List = Panel.lock()) return List->OnKeyDown(Geometry, Event);
			return FMonaReply::Handled();
		}
	};

	auto FMenuBuilder::MakeWidget() const -> std::shared_ptr<MWidget>
	{
		if (!SearchTitle.empty())
		{
			return MNew<SSearchableMenu>({.Title = SearchTitle, .Build = [Source = *this](std::string_view Query) -> std::shared_ptr<MWidget> {
				FMenuBuilder Filtered(Source.bClose, Source.List, {}, Source.bSelfOnly);
				if (Source.OnSearch) Source.OnSearch(Filtered, Query);
				bool MatchSection = false;
				for (const auto& Entry : Source.Entries)
				{
					if (Entry.Type == EMultiBlockType::Heading)
						MatchSection = StringUtils::ContainsInsensitive(Entry.Label.Get(), Query);
					if (Query.empty() || MatchSection || Entry.Type != EMultiBlockType::MenuEntry
						|| StringUtils::ContainsInsensitive(Entry.GetLabel(false), Query)) Filtered.AddMenuEntry(Entry);
				}
				if (auto Panel = Filtered.MakeWidget()) return Panel;
				return MNew<MLabel>({.Text = Source.EmptyMessage, .Role = "Caption"});
			}});
		}
		if (std::ranges::none_of(Entries, [](const auto& Entry) {
			return Entry.Type == EMultiBlockType::MenuEntry && Entry.GetState().bVisible;
		})) return {};
		return MNew<SMenuPanel>({.Entries = Entries, .Commands = List});
	}

	auto SComboButton::Construct(FArguments Args) -> void
	{
		if (Args.Caption)
		{
			require(!Args.Content);
			Args.Content = MNew<MLabel>({.Text = std::move(*Args.Caption)});
		}
		Arrow = MNew<MStateImage>({});
		Row = MNew<MHorizontalBox>({.Slots = {
			{Args.Content, {}, {.Vertical = EMonaAlign::Center}}, {Arrow}
		}});
		SetOnGetMenuContent(std::move(Args.OnGetMenuContent));
		SetOnMenuOpenChanged(std::move(Args.OnMenuOpenChanged));
		InitializeStyle({});
	}

	auto SMenuAnchor::SetIsOpen(bool Open, bool FocusMenu, int32 User) -> void
	{
		if (Open == IsOpen()) return;
		if (Open) OpenMenu(FocusMenu, User);
		else DismissPopup();
	}

	auto SMenuAnchor::OnPopupOpened() -> void
	{
		if (Arrow) Arrow->SetAlternate(true);
		if (OnMenuOpenChanged) OnMenuOpenChanged(true);
	}

	auto MMultiBoxWidget::SwitchAdjacent(const SMenuAnchor& From, int Direction) -> bool
	{
		const auto& Items = GetCommands();
		const auto It = std::ranges::find(Items, &From, &std::shared_ptr<MWidget>::get);
		if (It == Items.end()) return false;
		size_t Index = It - Items.begin();
		for (size_t Step = 1; Step < Items.size(); ++Step)
		{
			Index = (Index + (Direction > 0 ? 1 : Items.size() - 1)) % Items.size();
			auto Menu = std::dynamic_pointer_cast<SMenuAnchor>(Items[Index]);
			if (!Menu || !Menu->IsEffectivelyEnabled() || !Menu->GetArrangedGeometry().IsArranged()) continue;
			Menu->OpenMenu();
			return true;
		}
		return false;
	}

	auto SMenuAnchor::GetMenuOwner() const -> std::shared_ptr<MWidget>
	{
		return MenuOwner.lock();
	}

	auto SMenuAnchor::OpenMenu(bool FocusMenu, int32 User) -> void
	{
		bOpenedByHover = false;
		if (Capture) Current = Capture();
		if (Current && !Current()) return;
		if (OnGetMenuContent)
		{
			auto Content = OnGetMenuContent();
			if (Content && (!Current || Current()))
				ShowPopup(Content, FocusMenu ? FMenuStack::FindFocus(Content) : nullptr, User);
			return;
		}
		if (!HasMenuContent()) return;
		auto Entries = OnGetEntries ? OnGetEntries() : FMenuEntries{};
		if (OnGetEntries && (Entries.empty() || (Current && !Current()))) return;
		auto List = MNew<SMenuPanel>({.Anchor = std::static_pointer_cast<SMenuAnchor>(shared_from_this()),
			.Entries = OnGetEntries ? Entries : Options, .bCommandMenu = OnGetEntries || bCommandMenu});
		ShowPopup(List, {}, User);
	}

	auto SMenuAnchor::OnPopupDismissed() -> void
	{
		Current = {};
		bOpenedByHover = false;
		if (Arrow) Arrow->SetAlternate(false);
		if (OnMenuOpenChanged) OnMenuOpenChanged(false);
	}

	auto SMenuAnchor::Activate(EMonaInputSource Source) -> void
	{
		auto List = GetMenu();
		if (!List)
		{
			if (IsOpen()) return DismissPopup();
			return OpenMenu();
		}
		if (Source == EMonaInputSource::Pointer)
		{
			// A click can follow the move which just switched to this heading.
			if (!std::exchange(bOpenedByHover, false)) DismissPopup();
			return;
		}
		auto Active = List->Deepest();
		Active->Choose(Active->Highlight);
	}

	auto SMenuAnchor::OnMouseButtonDown(const FMonaGeometry& Geometry, const FMonaPointerEvent& Event) -> FMonaReply
	{
		if (Event.Button != EMouseButton::Left) return FMonaReply::Unhandled();
		if (!HasMenuContent()) return FMonaReply::Unhandled();
		return MPressable::OnMouseButtonDown(Geometry, Event);
	}

	auto SMenuAnchor::OnMouseMove(const FMonaGeometry& Geometry, const FMonaPointerEvent& Event) -> FMonaReply
	{
		if (!HasMenuContent()) return FMonaReply::Unhandled();
		auto List = GetMenu();
		if (!List && IsHovered() && !IsPressed())
		{
			if (auto Bar = MenuOwner.lock(); Bar && Bar->GetOpenMenu())
			{
				OpenMenu();
				bOpenedByHover = true;
				return FMonaReply::Handled();
			}
		}
		return FMonaReply::Unhandled();
	}

	auto SMenuAnchor::OnMouseCaptureLost(const FMonaCaptureLostEvent& Event) -> void
	{
		const bool Cancel = IsPressed();
		MPressable::OnMouseCaptureLost(Event);
		if (Cancel && GetMenu()) DismissPopup();
	}

	auto SMenuAnchor::OnKeyDown(const FMonaGeometry& Geometry, const FMonaKeyEvent& Event) -> FMonaReply
	{
		if (!HasMenuContent()) return FMonaReply::Unhandled();
		auto List = GetMenu();
		const auto Direction = Event.GetNavigation();
		if (List && (Event.GetAction() == EMonaAction::Back || Direction == EMonaNavigation::Left))
		{
			if (auto Parent = List->Deepest()->ParentOption.lock()) Parent->DismissPopup();
			else if (auto Bar = MenuOwner.lock(); Direction == EMonaNavigation::Left && Bar)
				Bar->SwitchAdjacent(*this, -1);
			else DismissPopup();
			return FMonaReply::Handled().ReleaseMouseCapture();
		}
		if (List && Direction == EMonaNavigation::Right)
		{
			auto Active = List->Deepest();
			if (Active->Option(Active->Highlight)->HasBranch()) Active->Choose(Active->Highlight);
			else if (auto Bar = MenuOwner.lock()) Bar->SwitchAdjacent(*this, 1);
			return FMonaReply::Handled();
		}
		if (!IsPressed() && (Direction == EMonaNavigation::Down || Direction == EMonaNavigation::Up))
		{
			if (List) List->Deepest()->Advance(Direction == EMonaNavigation::Down ? 1 : -1);
			else OpenMenu();
			return FMonaReply::Handled();
		}
		return MPressable::OnKeyDown(Geometry, Event);
	}

	class MNumericDrag::MNumberEditor final : public MTextEntry
	{
	public:
		struct FArguments { std::weak_ptr<MNumericDrag> Owner; };
		auto Construct(FArguments Args) -> void
		{
			MTextEntry::Construct({}, {});
			Owner = std::move(Args.Owner);
		}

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

		auto OnKeyDown(const FMonaGeometry& Geometry, const FMonaKeyEvent& Event) -> FMonaReply override
		{
			const bool Editing = IsEditingText();
			auto Reply = MTextEntry::OnKeyDown(Geometry, Event);
			if (Editing && !IsEditingText())
				if (auto Field = Owner.lock()) Field->ShowDisplay(HasFocus());
			return Reply;
		}

		auto OnFocusLost(const FMonaFocusEvent& Event) -> void override
		{
			const bool Editing = IsEditingText();
			MTextEntry::OnFocusLost(Event);
			if (Editing && !IsEditingText())
				if (auto Field = Owner.lock()) Field->ShowDisplay(HasFocus());
		}

		auto OnMouseCaptureLost(const FMonaCaptureLostEvent& Event) -> void override
		{
			const bool Editing = IsEditingText();
			MTextEntry::OnMouseCaptureLost(Event);
			if (Editing && !IsEditingText())
				if (auto Field = Owner.lock()) Field->ShowDisplay(HasFocus());
		}

		std::weak_ptr<MNumericDrag> Owner;
	};

	auto MNumericDrag::Integer(TAttribute<int32> Initial, int32 Min, int32 Max, FEdit OnEdit,
		std::optional<FMonaNumericStyle> Style) -> FArguments
	{
		return {std::move(Initial).Transform([](int32 N) { return FNumericValue(N); }),
			FMonaNumber{.Minimum = Min, .Maximum = Max, .bInteger = true},
			[Handler = std::move(OnEdit)](EMonaEdit Phase, FNumericValue Next) {
				if (Handler) Handler(Phase, Next.AsInteger<int32>().value());
				return Next;
			}, std::move(Style)};
	}

	auto MNumericDrag::Construct(FArguments Args) -> void
	{
		Caption = MNew<MLabel>({});
		DisplayValue = MNew<MEllipsisLabel>({});
		Units = MNew<MLabel>({});
		Editor = MNew<MNumberEditor>({.Owner = std::static_pointer_cast<MNumericDrag>(shared_from_this())});
		Editor->SetCollapsed(true);
		Row = MNew<MHorizontalBox>({.Slots = {
			{Caption}, {DisplayValue, FMonaBoxSize::Fill()}, {Editor, FMonaBoxSize::Fill()}, {Units}
		}});
		InitializeStyle(std::move(Args.Style));
		Format = std::move(Args.Format);
		Caption->SetText(Format.Caption);
		Caption->SetCollapsed(Format.Caption.empty());
		Units->SetText(Format.Units);
		Units->SetCollapsed(Format.Units.empty());
		Edit = std::move(Args.OnEdit);
		if (Format.Minimum && !Format.Minimum->IsFinite()) Format.Minimum.reset();
		if (Format.Maximum && !Format.Maximum->IsFinite()) Format.Maximum.reset();
		if (Format.Minimum && Format.Maximum && *Format.Minimum > *Format.Maximum)
			std::swap(Format.Minimum, Format.Maximum);
		if (!Format.Step.IsFinite() || Format.Step <= 0 || (Format.bInteger && !Format.Step.AsInteger<uint64>())) Format.Step = 1;
		Format.Precision = std::clamp(Format.Precision, 0, 17);
		if (Args.Value.IsBound())
		{
			Display(Format.bInteger ? FNumericValue(0) : FNumericValue{});
			SetNumber(std::move(Args.Value));
		}
		else
		{
			AssignAttribute(Value, std::move(Args.Value), [this](FNumericValue Next) {
				Display(Next.IsFinite() ? Next : FNumericValue{});
			});
		}
	}

	auto MNumericDrag::ApplyStyle(const FMonaNumericStyle& Value) -> void
	{
		if (Frame != Value.Field.Frame || Range != Value.Range) Invalidate(EMonaInvalidateWidgetReason::Paint);
		Frame = Value.Field.Frame;
		Range = Value.Range;
		auto Text = Value.Field;
		const auto Pad = Text.Label.TakePadding();
		for (auto& Label : {Caption, DisplayValue, Units}) Label->SetStyle(Text.Label);
		Editor->SetStyle(std::move(Text));
		Row->SetSlot({.Content = Caption, .Layout = {.Padding = {.Right = Pad.Right}}});
		Row->SetSlot({.Content = Units, .Layout = {.Padding = {.Left = Pad.Left}}});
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

	auto MNumericDrag::GetValue() const -> int32
	{
		return static_cast<int32>(std::clamp<double>(Value.AsDouble(), std::numeric_limits<int32>::min(), std::numeric_limits<int32>::max()));
	}

	auto MNumericDrag::SetValue(int32 NewValue) -> void { SetNumber(NewValue); }

	auto MNumericDrag::SetNumber(TAttribute<FNumericValue> NewValue) -> void
	{
		if (!bEditing) AssignAttribute(Value, std::move(NewValue), [this](FNumericValue Next) { ApplyNumber(Next); });
	}

	auto MNumericDrag::ApplyNumber(FNumericValue Next) -> void
	{
		if (bEditing || !Next.IsFinite()) return;
		// Equal signed and unsigned values still have different editing limits.
		if (Undetermined.empty() && Value == Next)
		{
			auto Signed = [](auto Number) { return std::is_signed_v<decltype(Number)>; };
			if (!Format.bInteger || Value.Visit(Signed) == Next.Visit(Signed)) return;
		}
		Undetermined.clear();
		if (IsEditingText()) ShowDisplay(true);
		Display(Next);
	}

	auto MNumericDrag::SetOptionalNumber(TAttribute<std::optional<FNumericValue>> Source, std::string MixedLabel) -> void
	{
		if (bEditing || MixedLabel.empty()) return;
		AssignAttribute(Value, std::move(Source), [this, Label = std::move(MixedLabel)](std::optional<FNumericValue> Next) {
			if (Next) return ApplyNumber(*Next);
			if (bEditing || Undetermined == Label) return;
			if (IsEditingText()) ShowDisplay(true);
			Undetermined = Label;
			DisplayValue->SetText(Undetermined);
			Invalidate(EMonaInvalidateWidgetReason::PaintSelf);
		});
	}

	auto MNumericDrag::Display(FNumericValue Next) -> void
	{
		Value = Format.bInteger ? Next : FNumericValue(Next.AsDouble());
		DisplayValue->SetText(Value.ToString(Format.Precision));
		if (Format.AllowSpin && (Format.SliderMinimum || Format.Minimum) && (Format.SliderMaximum || Format.Maximum))
			Invalidate(EMonaInvalidateWidgetReason::PaintSelf);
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
		Invalidate(EMonaInvalidateWidgetReason::Paint);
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

	auto MNumericDrag::OnKeyDown(const FMonaGeometry& Geometry, const FMonaKeyEvent& Event) -> FMonaReply
	{
		if (IsEditingText()) return FMonaReply::Unhandled();
		if (!bEditing && Event.IsSubmit() && !Event.bRepeat)
		{
			ShowEditor();
			return FMonaReply::Handled();
		}
		if (bEditing)
		{
			if (!Event.IsCancel()) return FMonaReply::Unhandled();
			Finish(false);
			return FMonaReply::Handled().ReleaseMouseCapture();
		}
		if (Undetermined.empty() && Format.AllowSpin && (Event.Key == EKey::Left || Event.Key == EKey::Right))
		{
			Proposed = Original = Value;
			bEditing = true;
			Preview(Stepped(Event.Key == EKey::Left ? -1 : 1));
			if (bEditing) Finish(true);
			return FMonaReply::Handled();
		}
		return FMonaReply::Unhandled();
	}

	auto MNumericDrag::OnMouseButtonDown(const FMonaGeometry& Geometry, const FMonaPointerEvent& Event) -> FMonaReply
	{
		if (Event.Button != EMouseButton::Left) return FMonaReply::Unhandled();
		if (IsEditingText() || bEditing) return FMonaReply::Unhandled();
		Proposed = Original = Value;
		Origin = Geometry.Inverse.Point(Event.Position).x;
		bEditing = true;
		Invalidate(EMonaInvalidateWidgetReason::Paint);
		return FMonaReply::Handled().SetUserFocus(shared_from_this()).CaptureMouse(shared_from_this());
	}

	auto MNumericDrag::OnMouseMove(const FMonaGeometry& Geometry, const FMonaPointerEvent& Event) -> FMonaReply
	{
		if (!bEditing) return FMonaReply::Unhandled();
		UpdateSpin(Geometry, Event);
		if (!bEditing) return FMonaReply::Handled().ReleaseMouseCapture();
		return FMonaReply::Handled();
	}

	auto MNumericDrag::OnMouseButtonUp(const FMonaGeometry& Geometry, const FMonaPointerEvent& Event) -> FMonaReply
	{
		if (Event.Button != EMouseButton::Left || !HasCapture()) return FMonaReply::Unhandled();
		if (!bEditing) return FMonaReply::Handled().ReleaseMouseCapture();
		const auto Delta = UpdateSpin(Geometry, Event);
		if (bEditing)
		{
			const bool Click = !bChanged && Delta == 0 && Geometry.Contains(Event.Position);
			Finish(true);
			if (Click) ShowEditor();
		}
		return FMonaReply::Handled().ReleaseMouseCapture();
	}

	auto MNumericDrag::OnFocusLost(const FMonaFocusEvent& Event) -> void
	{
		if (bEditing) Finish(false);
	}

	auto MNumericDrag::OnMouseCaptureLost(const FMonaCaptureLostEvent& Event) -> void
	{
		if (bEditing) Finish(false);
	}

	auto MNumericDrag::UpdateSpin(const FMonaGeometry& Geometry, const FMonaPointerEvent& Event) -> double
	{
		const double Delta = std::round((double(Geometry.Inverse.Point(Event.Position).x) - Origin) / 4.0);
		if (Undetermined.empty() && Format.AllowSpin) Preview(Stepped(Delta));
		return Delta;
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
		Invalidate(EMonaInvalidateWidgetReason::Scroll);
	}

	auto MScrollBox::ScrollBy(float Delta) -> void
	{
		if (!CanChange() || !std::isfinite(Delta)) return;
		const auto Bounds = GetArrangedBounds();
		const float Limit = std::max(0.f, GetCachedDesiredSize().y - (Bounds.Max.y - Bounds.Min.y));
		const float Next = std::clamp(Offset + Delta, 0.f, Limit);
		if (Next == Offset) return;
		Offset = Next;
		Invalidate(EMonaInvalidateWidgetReason::Scroll);
	}

	auto MScrollBox::ComputeDesiredSize() const -> FVector2f
	{
		FVector2f Size{};
		RowEnds.clear();
		RowEnds.reserve(GetChildren().Num());
		for (size_t I = 0; I < GetChildren().Num(); ++I)
		{
			const auto& Child = GetChildren().GetChildAt(I);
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
			if (auto Index = Children.FindChildIndex(*Child)) Arrange(*Child, RowBounds(*Index));
			return;
		}
		const float Height = Bounds.Max.y - Bounds.Min.y;
		if (auto Index = std::exchange(RequestedRow, {}); Index && *Index < RowEnds.size())
		{
			const float Top = *Index ? RowEnds[*Index - 1] : 0;
			Offset = std::min(Top, std::max(Offset, RowEnds[*Index] - Height));
		}
		Offset = std::min(Offset, std::max(0.f, GetCachedDesiredSize().y - Height));
		const auto Geometry = GetArrangedGeometry();
		const auto Clip = Geometry.Inverse.BoundsOf(Geometry.Clip);
		const auto First = std::ranges::upper_bound(RowEnds, Clip.Min.y - (Bounds.Min.y - Offset));
		for (size_t I = First - RowEnds.begin(); I < RowEnds.size(); ++I)
		{
			const auto Row = RowBounds(I);
			if (Row.Min.y >= Clip.Max.y) break;
			if (Row.Max.y > Row.Min.y) Arrange(*Children.GetChildAt(I), Row);
		}
	}

	auto MScrollBox::RevealRect(FMonaRect Target) -> float
	{
		const float Before = Offset;
		ScrollBy(RevealDelta(Target, RevealPadding));
		return Offset - Before;
	}

	auto MScrollBox::OnMouseWheel(const FMonaGeometry& Geometry, const FMonaPointerEvent& Event) -> FMonaReply
	{
		const float Before = Offset;
		ScrollBy(-Event.WheelDelta * 36);
		return Offset != Before ? FMonaReply::Handled() : FMonaReply::Unhandled();
	}

	auto SMenuAnchor::SetStyleName(FName Value) -> void
	{
		if (!CanChange() || Value.IsNone() || StyleName == Value) return;
		StyleName = Value;
		if (!LocalStyle) OnStyleChanged();
	}

	auto SMenuAnchor::SetStyle(FMonaComboStyle Value) -> void
	{
		if (!CanChange() || !Value.IsValid() || (LocalStyle && *LocalStyle == Value)) return;
		LocalStyle = std::make_unique<FMonaComboStyle>(std::move(Value));
		ApplyStyle(*LocalStyle);
	}

	auto SMenuAnchor::ClearStyle() -> void
	{
		if (!CanChange() || !LocalStyle) return;
		LocalStyle.reset();
		OnStyleChanged();
	}

	auto SMenuAnchor::InitializeStyle(std::optional<FMonaComboStyle> Value) -> void
	{
		if (Value && Value->IsValid()) LocalStyle = std::make_unique<FMonaComboStyle>(std::move(*Value));
		OnStyleChanged();
	}

	auto SMenuAnchor::OnStyleChanged() -> void
	{
		ApplyStyle(LocalStyle ? *LocalStyle : MonaCoreStyle::Resolve(GetStyleSet()).GetWidgetStyle<FMonaComboStyle>(StyleName));
	}

	auto MTableRow::SetStyleName(FName Value) -> void
	{
		if (!CanChange() || Value.IsNone() || StyleName == Value) return;
		StyleName = Value;
		OnStyleChanged();
	}

	auto MTableRow::OnStyleChanged() -> void
	{
		ApplyStyle(MonaCoreStyle::Resolve(GetStyleSet()).GetWidgetStyle<FMonaTableRowStyle>(StyleName));
	}

	auto MNumericDrag::InitializeStyle(std::optional<FMonaNumericStyle> Value) -> void
	{
		if (Value && Value->IsValid()) LocalStyle = std::make_unique<FMonaNumericStyle>(std::move(*Value));
		OnStyleChanged();
	}

	auto MNumericDrag::OnStyleChanged() -> void
	{
		ApplyStyle(LocalStyle ? *LocalStyle : MonaCoreStyle::Resolve(GetStyleSet()).GetWidgetStyle<FMonaNumericStyle>("Numeric"));
	}

	auto MCheckBox::InitializeStyle(std::optional<FMonaCheckBoxStyle> Value) -> void
	{
		if (Value && Value->IsValid()) LocalStyle = std::make_unique<FMonaCheckBoxStyle>(std::move(*Value));
		OnStyleChanged();
	}

	auto MCheckBox::OnStyleChanged() -> void
	{
		ApplyStyle(LocalStyle ? *LocalStyle : MonaCoreStyle::Resolve(GetStyleSet()).GetWidgetStyle<FMonaCheckBoxStyle>("CheckBox"));
	}

	auto MButton::SetStyleName(FName Value) -> void
	{
		if (!CanChange() || Value.IsNone() || StyleName == Value) return;
		StyleName = Value;
		if (!LocalStyle) OnStyleChanged();
	}

	auto MButton::SetStyle(FMonaButtonStyle Value) -> void
	{
		if (!CanChange() || !Value.IsValid() || (LocalStyle && *LocalStyle == Value)) return;
		LocalStyle = std::make_unique<FMonaButtonStyle>(std::move(Value));
		ApplyStyle(*LocalStyle);
	}

	auto MButton::ClearStyle() -> void
	{
		if (!CanChange() || !LocalStyle) return;
		LocalStyle.reset();
		OnStyleChanged();
	}

	auto MButton::InitializeStyle(std::optional<FMonaButtonStyle> Value) -> void
	{
		if (Value && Value->IsValid()) LocalStyle = std::make_unique<FMonaButtonStyle>(std::move(*Value));
		OnStyleChanged();
	}

	auto MButton::OnStyleChanged() -> void
	{
		ApplyStyle(LocalStyle ? *LocalStyle : MonaCoreStyle::Resolve(GetStyleSet()).GetWidgetStyle<FMonaButtonStyle>(StyleName));
	}
}
