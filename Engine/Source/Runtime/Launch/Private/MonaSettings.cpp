#include "MonaSettings.h"
#include "Styling/MonaBrush.h"
#include "Styling/MonaButtonStyle.h"
#include "Styling/MonaEditableStyle.h"
#include "Styling/MonaNamedStyleSet.h"
#include "Styling/MonaTextStyle.h"
#include "Styling/MonaCoreStyle.h"
#include "Widgets/MSplitter.h"
#include "Widgets/MButton.h"
#include "Widgets/MLabel.h"
#include "Widgets/MNumericDrag.h"
#include "Widgets/MScrollBox.h"

#if !DURIN_BUILD_SHIPPING
namespace Durin::MonaSample
{
	auto SettingsTheme() -> std::shared_ptr<const FMonaNamedStyleSet>
	{
		FMonaLabelStyle HeadingStyle;
		HeadingStyle.Text.FontSize = 24;
		HeadingStyle.Padding = 14;
		FMonaLabelStyle CaptionStyle;
		CaptionStyle.Text.Foreground = 0xffe6c087;
		CaptionStyle.Padding = 12;
		FMonaNumericStyle NumericStyle;
		NumericStyle.Field.Label.Padding = 12;
		FMonaButtonStyle PrimaryStyle;
		PrimaryStyle.Label.Padding = 12;
		PrimaryStyle.Frame.Background = FMonaBrush::Solid(0xff695128);

		FMonaStyleSetBuilder Builder("Mona.Settings", MonaCoreStyle::Get());
		require(Builder.Add("Heading", std::move(HeadingStyle)));
		require(Builder.Add("Caption", std::move(CaptionStyle)));
		require(Builder.Add("Numeric", std::move(NumericStyle)));
		require(Builder.Add("Primary", std::move(PrimaryStyle)));
		return Builder.Build();
	}

	auto BuildSettings(const FMonaNamedStyleSet& Styles) -> std::shared_ptr<MWidget>
	{
		auto Form = MNew<MScrollBox>({});

		Form->AddSlot({.Content = MNew<MLabel>({.Text = "文字设置   Typography", .Role = "Heading"})});
		Form->AddSlot({.Content = MNew<MLabel>({.Text = "拖动或按 ← → 调整    Tab 切换控件", .Role = "Caption"})});
		auto Preview = MNew<MLabel>({.Text = "山间日出   Sunrise 06:30", .Role = "Heading"});
		struct FSettings
		{
			int32 Size = 24;
			int32 Opacity = 90;
		};
		auto Settings = std::make_shared<FSettings>();
		auto Refresh = [Settings, Preview, Title = Styles.GetWidgetStyle<FMonaLabelStyle>("Heading")] {
			auto Style = Title;
			Style.Text.FontSize = static_cast<float>(Settings->Size);
			Style.Text.Foreground = 0x00ffffffu | (static_cast<uint32>(Settings->Opacity * 255 / 100) << 24);
			Preview->SetStyle(std::move(Style));
		};
		Refresh();
		auto Size = MNew<MNumericDrag>(MNumericDrag::Integer(Settings->Size, 12, 32,
			[Settings, Refresh](EMonaEdit, int32 Value) {
				Settings->Size = Value;
				Refresh();
			}));
		auto Opacity = MNew<MNumericDrag>(MNumericDrag::Integer(Settings->Opacity, 20, 100,
			[Settings, Refresh](EMonaEdit, int32 Value) {
				Settings->Opacity = Value;
				Refresh();
			}));
		auto Fields = MNew<MGridPanel>({.Slots = {
			{MNew<MLabel>({.Text = "字号   Font size", .Role = "Caption"}), {0, 0}},
			{Size, {1, 0}},
			{MNew<MLabel>({.Text = "不透明度   Opacity (%)", .Role = "Caption"}), {0, 1}},
			{Opacity, {1, 1}}
		}});
		Fields->SetColumnFill(0, 1);
		Fields->SetColumnFill(1, 1);
		auto Reset = MNew<MButton>({.Caption = "恢复默认   Reset",
			.OnClick = [Settings, Size, Opacity, Refresh] {
				*Settings = {};
				Size->SetValue(Settings->Size);
				Opacity->SetValue(Settings->Opacity);
				Refresh();
			}});
		Reset->SetStyleName("Primary");
		Form->AddSlot({.Content = Fields});
		Form->AddSlot({.Content = MNew<MBox>({.Size = FVector2f{1, 16}, .Color = 0})});
		Form->AddSlot({.Content = Reset});
		Form->AddSlot({.Content = MNew<MLabel>({.Text = "Esc 取消拖动   •   Enter 确认按钮", .Role = "Caption"})});
		return MNew<MSplitter>({.Orientation = EMonaOrientation::Vertical, .Panes = {{Form, 3.f, 120}, {Preview, 1.f, 48}}});
	}
}
#endif
