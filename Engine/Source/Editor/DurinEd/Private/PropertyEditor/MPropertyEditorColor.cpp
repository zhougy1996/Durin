#include "PropertyEditor/MPropertyEditorColor.h"
#include "DObject/Property.h"
#include "Math/Color.h"
#include "Styling/MonaBrush.h"
#include "Widgets/MControls.h"

namespace Durin::PropertyEditor
{
	namespace
	{
		auto Swatch(FColor Color) -> FMonaBrush
		{
			return FMonaBrush::Solid(0xff000000u | Color.R | (uint32(Color.G) << 8) | (uint32(Color.B) << 16), {24, 16});
		}

		auto HexRGB(FColor Color) -> std::string
		{
			return std::format("#{:02X}{:02X}{:02X}", Color.R, Color.G, Color.B);
		}
	}

	auto MakeColorEditor(const std::shared_ptr<IPropertyHandle>& Handle,
		const FDetailWidgetContext& Context, FDetailBindingSet& Rows) -> std::shared_ptr<MWidget>
	{
		auto Binding = std::make_shared<TDiscretePropertyEdit<FLinearColor>>(Handle, *Handle->GetProperty());
		const auto Initial = Binding->ReadState();
		auto Box = std::make_shared<MVerticalBox>();
		if (Initial.Access != FPropertyAccess::Success)
		{
			Box->AddChild(std::make_shared<MLabel>(Initial.IsMixed() ? "Multiple Values" : "Unavailable"));
			Rows.Bind(Handle, [Binding, Access = Initial.Access](bool) { return Binding->ReadState().Access == Access; });
			return Box;
		}

		// RGB presets and six-digit input preserve the original linear alpha, including hidden alpha.
		const bool UseAlpha = Handle->GetProperty()->GetMetaData("HideAlpha") != "true";
		auto Submit = [Binding, Prepare = Context.PrepareWrite, Report = Context.ReportError](FColor Color, bool ReplaceAlpha) {
			if (!Prepare()) return false;
			const auto Current = Binding->Read();
			if (!Current || !Binding->IsEditable()) return false;
			auto Next = FLinearColor::FromSRGBColor(Color);
			if (!ReplaceAlpha) Next.A = Current->A;
			std::string Error;
			if (Binding->Submit(Next, Error)) return true;
			Report(std::move(Error));
			return false;
		};
		auto Palette = std::make_shared<MHorizontalBox>();
		Palette->SetCollapsed(true);
		auto Toggle = std::make_shared<MButton>([Palette] { Palette->SetCollapsed(!Palette->IsCollapsed()); });
		Toggle->SetName("DetailsColor");
		auto Preview = std::make_shared<MImage>();
		Toggle->SetContent(Preview);
		auto Input = std::make_shared<MEditableText>("", [Submit, UseAlpha](std::string_view Text, EMonaTextCommit) {
			if (Text.starts_with('#')) Text.remove_prefix(1);
			if (Text.size() != 6 && !(UseAlpha && Text.size() == 8)) return false;
			uint32 Bits = 0;
			const auto End = Text.data() + Text.size();
			const auto Parsed = std::from_chars(Text.data(), End, Bits, 16);
			if (Parsed.ec != std::errc{} || Parsed.ptr != End) return false;
			if (Text.size() == 6) Bits = (Bits << 8) | 255;
			return Submit(FColor(uint8(Bits >> 24), uint8(Bits >> 16), uint8(Bits >> 8), uint8(Bits)), Text.size() == 8);
		});
		Input->SetName("ColorHex");
		auto Display = [Preview, Input, UseAlpha](const FLinearColor& Current) {
			const auto Color = Current.ToFColorSRGB();
			Preview->SetBrush(Swatch(Color));
			Input->SetText(HexRGB(Color) + (UseAlpha ? std::format("{:02X}", Color.A) : ""));
		};
		Display(Initial.Value);
		Rows.Bind(Handle, [Binding, Display](bool) {
			const auto Current = Binding->Read();
			if (!Current) return false;
			Display(*Current);
			return true;
		});
		auto Line = std::make_shared<MHorizontalBox>();
		Line->AddChild(Toggle, FMonaBoxSize::Fill());
		Line->AddChild(std::make_shared<MLabel>("sRGB"));
		Line->AddChild(Input, FMonaBoxSize::Fill());
		Box->AddChild(Line);
		Box->AddChild(Palette);
		for (const FColor Color : {FColor(0, 0, 0), FColor(255, 255, 255), FColor(255, 0, 0), FColor(255, 255, 0),
			FColor(0, 255, 0), FColor(0, 255, 255), FColor(0, 0, 255), FColor(255, 0, 255)})
		{
			auto Button = std::make_shared<MButton>([Submit, Color] { Submit(Color, false); });
			Button->SetName(FName(HexRGB(Color)));
			Button->SetContent(std::make_shared<MImage>(Swatch(Color)));
			Palette->AddChild(Button, FMonaBoxSize::Fill());
		}
		Box->SetEnabled(!Context.bReadOnly && Binding->IsEditable());
		return Box;
	}
}
