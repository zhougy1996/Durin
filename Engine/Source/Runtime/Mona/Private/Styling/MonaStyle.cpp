#include "Styling/MonaStyle.h"

namespace Durin
{
	static auto ValidBrush(const FMonaBrush& Brush) -> bool
	{
		return Brush.IsValid() && (Brush.Draw == EMonaBrushDraw::None || Brush.Draw == EMonaBrushDraw::Solid
			|| Brush.Image || Brush.IconSource);
	}

	// White, straight-alpha masks. Keep RGB white in transparent texels for linear filtering.
	static auto Icon(std::array<uint16, 16> Rows) -> FMonaBrush
	{
		std::array<uint8, 16 * 16 * 4> Pixels;
		Pixels.fill(255);
		for (int Y = 0; Y < 16; ++Y)
			for (int X = 0; X < 16; ++X)
				if (!(Rows[Y] & (0x8000 >> X))) Pixels[(Y * 16 + X) * 4 + 3] = 0;
		return {EMonaBrushDraw::Image, 0xfff6f3ed, FMonaImageData::Create(16, 16, Pixels), {16, 16}};
	}

	auto FMonaIconStyle::Check() -> FMonaIconStyle
	{
		static const FMonaIconStyle Style{
			Icon({0xffff, 0xffff, 0xc003, 0xc003, 0xc003, 0xc003, 0xc003, 0xc003,
				0xc003, 0xc003, 0xc003, 0xc003, 0xc003, 0xc003, 0xffff, 0xffff}),
			Icon({0xffff, 0xffff, 0xc003, 0xc003, 0xc01b, 0xc03b, 0xc073, 0xcce3,
				0xdfc3, 0xcf83, 0xc703, 0xc203, 0xc003, 0xc003, 0xffff, 0xffff})};
		return Style;
	}

	auto FMonaIconStyle::Arrow() -> FMonaIconStyle
	{
		static const FMonaIconStyle Style{
			Icon({0, 0, 0, 0, 0, 0x1ff8, 0x1ff8, 0x07e0, 0x07e0, 0x0180, 0x0180}),
			Icon({0, 0, 0, 0, 0, 0x0180, 0x0180, 0x07e0, 0x07e0, 0x1ff8, 0x1ff8})};
		return Style;
	}

	auto FMonaIconStyle::TreeArrow() -> FMonaIconStyle
	{
		static const FMonaIconStyle Style{
			Icon({0, 0, 0x0600, 0x0700, 0x0780, 0x07c0, 0x07e0, 0x07f0,
				0x07f0, 0x07e0, 0x07c0, 0x0780, 0x0700, 0x0600}),
			Arrow().Normal};
		return Style;
	}

	auto FMonaIconStyle::IsValid() const -> bool
	{
		return ValidBrush(Normal) && ValidBrush(Alternate);
	}

	auto FMonaCheckBoxStyle::IsValid() const -> bool
	{
		return Button.IsValid() && Indicator.IsValid() && ValidBrush(Undetermined);
	}

	auto FMonaComboStyle::IsValid() const -> bool
	{
		return Button.IsValid() && Option.IsValid() && Arrow.IsValid() && ValidBrush(PopupShadow);
	}

	auto FMonaOptionStyle::IsValid() const -> bool
	{
		return Label.IsValid() && Frame.IsValid() && ValidBrush(Highlight) && ValidBrush(Selected);
	}

	auto FMonaEditableStyle::IsValid() const -> bool
	{
		return Label.IsValid() && Frame.IsValid()
			&& std::ranges::all_of(Brushes(), [](const auto* Brush) { return ValidBrush(*Brush); });
	}

	auto FMonaDockStyle::DefaultClose() -> FMonaBrush
	{
		static const auto Cross = Icon({0, 0, 0, 0x1008, 0x0810, 0x0420, 0x0240, 0x0180,
			0x0180, 0x0240, 0x0420, 0x0810, 0x1008});
		return Cross;
	}

	auto FMonaDockStyle::IsValid() const -> bool
	{
		return Tab.IsValid() && Foreground.IsValid() && Active.Size.y > 0 && Insertion.Size.x > 0
			&& std::ranges::all_of(Brushes(), [](const auto* Brush) { return ValidBrush(*Brush); });
	}

	auto FMonaFrameStyle::IsValid() const -> bool
	{
		return std::ranges::all_of(Brushes(), [](const auto* Brush) { return ValidBrush(*Brush); });
	}

	auto FMonaTableScrollBarStyle::IsValid() const -> bool
	{
		return std::isfinite(Thickness) && Thickness > 0 && std::isfinite(MinimumThumb) && MinimumThumb > 0
			&& std::ranges::all_of(Brushes(), [](const auto* Brush) { return ValidBrush(*Brush); });
	}

	auto FMonaTableRowStyle::IsValid() const -> bool
	{
		return std::isfinite(BackgroundInset.x) && BackgroundInset.x >= 0
			&& std::isfinite(BackgroundInset.y) && BackgroundInset.y >= 0
			&& std::ranges::all_of(Brushes(), [](const auto* Brush) { return ValidBrush(*Brush); });
	}

	auto FMonaSplitterStyle::IsValid() const -> bool
	{
		return std::isfinite(Thickness) && Thickness >= 0 && std::isfinite(HitWidth) && HitWidth > 0 && HitWidth >= Thickness
			&& std::ranges::all_of(Brushes(), [](const auto* Brush) { return ValidBrush(*Brush); });
	}

	auto FMonaNumericStyle::IsValid() const -> bool
	{
		return Field.IsValid() && ValidBrush(Range);
	}

	auto FMonaStyleSet::Resolve(const FMonaStyleSet* Set) -> const FMonaStyles&
	{
		static const FMonaStyles Defaults;
		return Set ? Set->Values : Defaults;
	}

	auto FMonaStyleSet::Create(FMonaStyles Values) -> std::shared_ptr<const FMonaStyleSet>
	{
		std::vector<std::string_view> Errors;
		auto Validate = [&](auto Member, std::string_view Name) {
			if ((Values.*Member).IsValid()) return;
			Values.*Member = Resolve(nullptr).*Member;
			Errors.push_back(Name);
		};
		Validate(&FMonaStyles::Label, "Label");
		Validate(&FMonaStyles::Heading, "Heading");
		Validate(&FMonaStyles::SecondaryText, "SecondaryText");
		Validate(&FMonaStyles::Caption, "Caption");
		Validate(&FMonaStyles::Shortcut, "Shortcut");
		Validate(&FMonaStyles::Status, "Status");
		Validate(&FMonaStyles::Alert, "Alert");
		Validate(&FMonaStyles::ErrorText, "ErrorText");
		Validate(&FMonaStyles::OverlayText, "OverlayText");
		Validate(&FMonaStyles::Border, "Border");
		Validate(&FMonaStyles::Button, "Button");
		Validate(&FMonaStyles::Primary, "Primary");
		Validate(&FMonaStyles::Tool, "Tool");
		Validate(&FMonaStyles::CheckedTool, "CheckedTool");
		Validate(&FMonaStyles::Menu, "Menu");
		Validate(&FMonaStyles::MenuBar, "MenuBar");
		Validate(&FMonaStyles::ToolBar, "ToolBar");
		Validate(&FMonaStyles::Separator, "Separator");
		Validate(&FMonaStyles::SuccessMark, "SuccessMark");
		Validate(&FMonaStyles::InfoMark, "InfoMark");
		Validate(&FMonaStyles::WarningMark, "WarningMark");
		Validate(&FMonaStyles::ErrorMark, "ErrorMark");
		Validate(&FMonaStyles::RunningOutline, "RunningOutline");
		Validate(&FMonaStyles::PausedOutline, "PausedOutline");
		Validate(&FMonaStyles::Dock, "Dock");
		Validate(&FMonaStyles::CheckBox, "CheckBox");
		Validate(&FMonaStyles::Combo, "Combo");
		Validate(&FMonaStyles::Editable, "Editable");
		Validate(&FMonaStyles::Numeric, "Numeric");
		Validate(&FMonaStyles::Splitter, "Splitter");
		Validate(&FMonaStyles::TableRow, "TableRow");
		Validate(&FMonaStyles::TableScrollBar, "TableScrollBar");
		Validate(&FMonaStyles::TreeExpander, "TreeExpander");
		Validate(&FMonaStyles::TreeRow, "TreeRow");
		Validate(&FMonaStyles::TreeSplitter, "TreeSplitter");
		Validate(&FMonaStyles::TreeGuide, "TreeGuide");
		Validate(&FMonaStyles::Folder, "Folder");
		Validate(&FMonaStyles::SharedFolder, "SharedFolder");
		return std::shared_ptr<const FMonaStyleSet>(new FMonaStyleSet(std::move(Values), std::move(Errors)));
	}

	auto FMonaStyleSet::GetResources() const -> std::vector<std::shared_ptr<const FMonaImageData>>
	{
		std::vector<std::shared_ptr<const FMonaImageData>> Images;
		auto AddImage = [&](const auto& Image) {
			if (Image && std::ranges::find(Images, Image) == Images.end()) Images.push_back(Image);
		};
		auto Add = [&](const FMonaBrush& Brush) {
			AddImage(Brush.Image);
			if (Brush.IconSource)
				for (const auto& Image : Brush.IconSource->Levels) AddImage(Image);
		};
		for (const auto* Frame : {&Values.Border, &Values.Button.Frame, &Values.Primary.Frame, &Values.CheckBox.Button.Frame,
			&Values.Dock.Tab, &Values.Dock.Foreground,
			&Values.Tool.Frame, &Values.CheckedTool.Frame, &Values.Menu.Button.Frame, &Values.Menu.Option.Frame,
			&Values.Combo.Button.Frame, &Values.Combo.Option.Frame, &Values.Editable.Frame, &Values.Numeric.Field.Frame})
			for (const auto* Brush : Frame->Brushes()) Add(*Brush);
		for (const auto* IconStyle : {&Values.CheckBox.Indicator, &Values.Combo.Arrow, &Values.Menu.Arrow,
			&Values.TreeExpander, &Values.Folder, &Values.SharedFolder})
		{
			Add(IconStyle->Normal);
			Add(IconStyle->Alternate);
		}
		for (const auto* Edit : {&Values.Editable, &Values.Numeric.Field})
			for (const auto* Brush : Edit->Brushes()) Add(*Brush);
		Add(Values.CheckBox.Undetermined);
		for (const auto* Menu : {&Values.Combo, &Values.Menu})
		{
			Add(Menu->Option.Highlight);
			Add(Menu->Option.Selected);
			Add(Menu->PopupShadow);
		}
		Add(Values.Numeric.Range);
		Add(Values.MenuBar);
		Add(Values.ToolBar);
		Add(Values.Separator);
		Add(Values.TreeGuide);
		for (const auto* Brush : Values.TreeRow.Brushes()) Add(*Brush);
		for (const auto* Brush : Values.TreeSplitter.Brushes()) Add(*Brush);
		Add(Values.SuccessMark);
		Add(Values.InfoMark);
		Add(Values.WarningMark);
		Add(Values.ErrorMark);
		Add(Values.RunningOutline);
		Add(Values.PausedOutline);
		for (const auto* Brush : Values.Dock.Brushes()) Add(*Brush);
		for (const auto* Brush : Values.Splitter.Brushes()) Add(*Brush);
		for (const auto* Brush : Values.TableRow.Brushes()) Add(*Brush);
		for (const auto* Brush : Values.TableScrollBar.Brushes()) Add(*Brush);
		return Images;
	}
}
