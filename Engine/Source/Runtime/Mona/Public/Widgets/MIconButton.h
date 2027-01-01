#pragma once

#include "CoreMinimal.h"
#include "Styling/MonaBrush.h"
#include "Styling/MonaButtonStyle.h"
#include "Styling/MonaTextStyle.h"

#include "Styling/MonaCoreStyle.h"
#include "Widgets/MLabel.h"
#include "Widgets/MPressable.h"

namespace Durin
{
	// A toolbar action can show just the artwork, a caption or a changing count.
	// The owner supplies the artwork and the checked state.
	class MIconButton : public MPressable
	{
	public:
		struct FArguments
		{
			FMonaBrush Icon;
			const char* Name = "";
			std::function<void()> OnClick;
			FName Tint = {};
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
				SetStyleName(Checked ? "CheckedTool" : "Tool");
			});
		}
		auto SetCount(size_t Count, bool Checked) -> void
		{
			SetCaption(std::to_string(Count));
			SetChecked(Checked);
		}
		auto SetStyleName(FName Value) -> void
		{
			if (!CanChange() || Value.IsNone() || StyleName == Value) return;
			StyleName = Value;
			OnStyleChanged();
		}

	protected:
		auto SetCompact(bool Compact) -> void
		{
			Label->SetCollapsed((Compact || GetCaption().empty()) && Icon.Draw != EMonaBrushDraw::None);
		}
		auto Initialize(std::function<void()> OnClick, FName TextRole = {},
			TAttribute<float> Gap = 4.f) -> void
		{
			Click = std::move(OnClick);
			LabelRole = TextRole;
			Row->AddSlot({.Content = Image, .Layout = {.Vertical = EMonaAlign::Center}});
			auto CaptionSlot = std::move(Gap).Transform([](float Width) -> MHorizontalBox::FSlotSettings {
				return {{}, {.Padding = {.Left = Width}, .Vertical = EMonaAlign::Center}};
			});
			Row->AddSlot({.Content = Label, .Binding = std::move(CaptionSlot)});
			OnStyleChanged();
		}
		auto SetIcon(FMonaBrush Value, FName Tint = {}) -> void
		{
			TintRole = Tint;
			Icon = std::move(Value);
			Image->SetCollapsed(Icon.Draw == EMonaBrushDraw::None);
			OnStyleChanged();
		}
		auto OnStyleChanged() -> void override
		{
			ApplyStyle(MonaCoreStyle::Resolve(GetStyleSet()).GetWidgetStyle<FMonaButtonStyle>(StyleName));
		}

	private:
		TMonaAttribute<bool, EMonaInvalidateWidgetReason::None> CheckedState;
		std::function<void()> Click;
		FMonaBrush Icon;
		FName TintRole = {};
		FName LabelRole = {};
		std::shared_ptr<MHorizontalBox> Row = MNew<MHorizontalBox>({});
		std::shared_ptr<MImage> Image = MNew<MImage>({});
		std::shared_ptr<MLabel> Label = MNew<MLabel>({.Text = ""});
		auto Activate(EMonaInputSource) -> void override { if (Click) Click(); }
		auto ApplyStyle(const FMonaButtonStyle& Style) -> void
		{
			ApplyFrame(Style.Frame);
			const auto& Palette = MonaCoreStyle::Resolve(GetStyleSet());
			auto Text = !LabelRole.IsNone() ? Palette.GetWidgetStyle<FMonaLabelStyle>(LabelRole) : Style.Label;
			const auto Padding = Text.TakePadding();
			Label->SetStyle(Text);
			auto Brush = Icon;
			Brush.Tint = IsEnabled() ? (!TintRole.IsNone() ? Palette.GetWidgetStyle<FMonaBrush>(TintRole).Tint : Text.Text.Foreground) : Text.Disabled;
			Image->SetBrush(std::move(Brush));
			SetContent(Row, {.Padding = Padding, .Vertical = EMonaAlign::Center});
		}
		FName StyleName = "Tool";
	};
}
