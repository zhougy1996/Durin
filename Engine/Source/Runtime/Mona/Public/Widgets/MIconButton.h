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
		explicit MIconButton(std::function<void()> InClick) : Click(std::move(InClick)) {}

		static auto Create(FMonaBrush Icon, const char* Name, std::function<void()> OnClick, FTint Tint = nullptr)
			-> std::shared_ptr<MIconButton>
		{
			auto Button = std::make_shared<MIconButton>(std::move(OnClick));
			Button->SetName(FName(Name));
			Button->SetToolTipText(Name);
			Button->Initialize();
			Button->SetIcon(std::move(Icon), Tint);
			Button->SetCaption("");
			return Button;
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
		auto Initialize(FMonaLabelStyle FMonaStyles::* TextRole = nullptr, TAttribute<float> Gap = 4.f) -> void
		{
			LabelRole = TextRole;
			Row->AddChild(Image, {}, {.Vertical = EMonaAlign::Center});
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
		std::shared_ptr<MHorizontalBox> Row = std::make_shared<MHorizontalBox>();
		std::shared_ptr<MImage> Image = std::make_shared<MImage>();
		std::shared_ptr<MLabel> Label = std::make_shared<MLabel>("");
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
