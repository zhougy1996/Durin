#pragma once

#include "Widgets/MControls.h"

namespace Durin
{
	// A toolbar action can show just the artwork, a caption or a changing count.
	// The owner supplies the artwork and the checked state.
	class MIconButton : public TMonaStyled<MPressable, &FMonaStyles::Tool>
	{
	public:
		using FTint = FMonaBrush FMonaStyles::*;

		struct FArguments
		{
			FMonaBrush Icon;
			const char* Name = "";
			std::function<void()> OnClick;
			FTint Tint = nullptr;
		};
		auto Construct(FArguments Args) -> void
		{
			SetName(FName(Args.Name));
			SetToolTipText(Args.Name);
			Initialize(std::move(Args.OnClick));
			SetIcon(std::move(Args.Icon), Args.Tint);
			SetCaption("");
		}

		auto GetCaption() const -> const std::string& { return Label->GetText(); }
		auto SetCaption(std::string Text, bool Compact = false) -> void
		{
			Label->SetText(std::move(Text));
			SetCompact(Compact);
		}
		auto SetChecked(TAttribute<bool> Value) -> void
		{
			CheckedState.Assign(*this, std::move(Value), [this](bool Checked) {
				SetStyleRole(Checked ? &FMonaStyles::CheckedTool : &FMonaStyles::Tool);
			});
		}
		auto SetCount(size_t Count, bool Checked) -> void
		{
			SetCaption(std::to_string(Count));
			SetChecked(Checked);
		}
	protected:
		auto SetCompact(bool Compact) -> void
		{
			Label->SetCollapsed((Compact || GetCaption().empty()) && Icon.Draw != EMonaBrushDraw::None);
		}
		auto Initialize(std::function<void()> OnClick, FMonaLabelStyle FMonaStyles::* TextRole = nullptr,
			TAttribute<float> Gap = 4.f) -> void
		{
			Click = std::move(OnClick);
			LabelRole = TextRole;
			Row->AddSlot({.Content = Image, .Layout = {.Vertical = EMonaAlign::Center}});
			auto CaptionSlot = std::move(Gap).Transform([](float Width) -> MHorizontalBox::FSlotSettings {
				return {{}, {.Padding = {.Left = Width}, .Vertical = EMonaAlign::Center}};
			});
			Row->AddSlot({.Content = Label, .Binding = std::move(CaptionSlot)});
			InitializeStyle({});
		}
		auto SetIcon(FMonaBrush Value, FTint Tint = nullptr) -> void
		{
			TintRole = Tint;
			Icon = std::move(Value);
			Image->SetCollapsed(Icon.Draw == EMonaBrushDraw::None);
			OnStyleChanged();
		}
	private:
		TMonaAttribute<bool, EMonaInvalidateWidgetReason::None> CheckedState;
		std::function<void()> Click;
		FMonaBrush Icon;
		FTint TintRole = nullptr;
		FMonaLabelStyle FMonaStyles::* LabelRole = nullptr;
		std::shared_ptr<MHorizontalBox> Row = MNew<MHorizontalBox>({});
		std::shared_ptr<MImage> Image = MNew<MImage>({});
		std::shared_ptr<MLabel> Label = MNew<MLabel>({.Text = ""});
		auto Activate(EMonaInputSource) -> void override { if (Click) Click(); }
		auto ApplyStyle(const FMonaButtonStyle& Style) -> void override
		{
			ApplyFrame(Style.Frame);
			const auto& Palette = FMonaStyleSet::Resolve(GetStyleSet());
			auto Text = LabelRole ? Palette.*LabelRole : Style.Label;
			const auto Padding = Text.TakePadding();
			Label->SetStyle(Text);
			auto Brush = Icon;
			Brush.Tint = IsEnabled() ? (TintRole ? (Palette.*TintRole).Tint : Text.Text.Foreground) : Text.Disabled;
			Image->SetBrush(std::move(Brush));
			SetContent(Row, {.Padding = Padding, .Vertical = EMonaAlign::Center});
		}
	};
}
