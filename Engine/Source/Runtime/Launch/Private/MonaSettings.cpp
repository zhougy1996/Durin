#include "MonaSettings.h"
#include "Widgets/MSplitter.h"

#if !DURIN_BUILD_SHIPPING
namespace Durin::MonaSample
{
	auto SettingsTheme() -> std::shared_ptr<const FMonaStyleSet>
	{
		FMonaStyles Styles;
		Styles.Heading.Text.FontSize = 24;
		Styles.Heading.Padding = 14;
		Styles.Caption.Text.Foreground = 0xffe6c087;
		Styles.Caption.Padding = 12;
		Styles.Numeric.Field.Label.Padding = 12;
		Styles.Primary.Label.Padding = 12;
		Styles.Primary.Frame.Background = FMonaBrush::Solid(0xff695128);
		return FMonaStyleSet::Create(std::move(Styles));
	}

	auto BuildSettings(const FMonaStyles& Styles) -> std::shared_ptr<MWidget>
	{
		auto Form = std::make_shared<MScrollBox>();

		Form->AddChild(std::make_shared<MLabel>("文字设置   Typography", &FMonaStyles::Heading));
		Form->AddChild(std::make_shared<MLabel>("拖动或按 ← → 调整    Tab 切换控件", &FMonaStyles::Caption));
		auto Preview = std::make_shared<MLabel>("山间日出   Sunrise 06:30", &FMonaStyles::Heading);
		struct FSettings
		{
			int32 Size = 24;
			int32 Opacity = 90;
		};
		auto Settings = std::make_shared<FSettings>();
		auto Refresh = [Settings, Preview, Title = Styles.Heading] {
			auto Style = Title;
			Style.Text.FontSize = static_cast<float>(Settings->Size);
			Style.Text.Foreground = 0x00ffffffu | (static_cast<uint32>(Settings->Opacity * 255 / 100) << 24);
			Preview->SetStyle(std::move(Style));
		};
		Refresh();
		auto Size = MNumericDrag::Create(Settings->Size, 12, 32,
			[Settings, Refresh](EMonaEdit, int32 Value) {
				Settings->Size = Value;
				Refresh();
			});
		auto Opacity = MNumericDrag::Create(Settings->Opacity, 20, 100,
			[Settings, Refresh](EMonaEdit, int32 Value) {
				Settings->Opacity = Value;
				Refresh();
			});
		auto Fields = std::make_shared<MGridPanel>();
		Fields->SetColumnFill(0, 1);
		Fields->SetColumnFill(1, 1);
		Fields->AddChild(std::make_shared<MLabel>("字号   Font size", &FMonaStyles::Caption), {0, 0});
		Fields->AddChild(Size, {1, 0});
		Fields->AddChild(std::make_shared<MLabel>("不透明度   Opacity (%)", &FMonaStyles::Caption), {0, 1});
		Fields->AddChild(Opacity, {1, 1});
		auto Reset = MButton::Create("恢复默认   Reset",
			[Settings, Size, Opacity, Refresh] {
				*Settings = {};
				Size->SetValue(Settings->Size);
				Opacity->SetValue(Settings->Opacity);
				Refresh();
			});
		Reset->SetStyleRole(&FMonaStyles::Primary);
		Form->AddChild(Fields);
		Form->AddChild(std::make_shared<MBox>(FVector2f{1, 16}, 0));
		Form->AddChild(Reset);
		Form->AddChild(std::make_shared<MLabel>("Esc 取消拖动   •   Enter 确认按钮", &FMonaStyles::Caption));
		return MSplitter::Create(EMonaOrientation::Vertical, {{Form, 3.f, 120}, {Preview, 1.f, 48}});
	}
}
#endif
