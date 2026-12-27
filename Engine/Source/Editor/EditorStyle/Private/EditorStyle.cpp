#include "EditorStyle.h"
#include "EditorIcons.h"

namespace Durin
{
	static auto PopupShadow() -> FMonaBrush
	{
		// One white alpha mask with a one-texel stretch center.
		static const auto Shadow = [] {
			constexpr int Pad = 8, Side = Pad * 2 + 1;
			std::array<uint8, Side * Side * 4> Pixels;
			Pixels.fill(255);
			for (int Y = 0; Y < Side; ++Y)
				for (int X = 0; X < Side; ++X)
				{
					const float Distance = std::hypot(float(X - Pad), float(Y - Pad));
					const float Fade = std::max(0.f, 1.f - Distance / Pad);
					Pixels[(Y * Side + X) * 4 + 3] = uint8(255 * Fade * Fade);
				}
			constexpr float Edge = float(Pad) / Side;
			return FMonaBrush{.Draw = EMonaBrushDraw::Box, .Tint = 0x99000000,
				.Image = FMonaImageData::Create(Side, Side, Pixels), .Size = {Side, Side},
				.Margin = {Edge, Edge, Edge, Edge}};
		}();
		return Shadow;
	}

	auto FEditorTheme::ForPreferences(bool Light, float Scale) -> FEditorTheme
	{
		FEditorTheme Theme;
		if (Light)
		{
			Theme.Panel = 0xffdedbd8;
			Theme.Raised = 0xfff4f2f0;
			Theme.Popup = 0xffefedeb;
			Theme.Input = 0xffffffff;
			Theme.Separator = 0xff96918d;
			Theme.Foreground = 0xff0b0908;
			Theme.Muted = 0xff282320;
			Theme.Disabled = 0xff635d59;
			Theme.Hover = 0xffe2c9ae;
			Theme.Pressed = 0xffcb9660;
			Theme.InactiveSelection = 0xffc3b9ae;
			Theme.Selection = 0xffe59950;
			Theme.Focus = 0xff8c3203;
			Theme.Warning = 0xff06258a;
			Theme.Running = 0xff124606;
		}
		for (auto* Face : {&Theme.Body, &Theme.Heading, &Theme.Caption, &Theme.Numeric, &Theme.Shortcut})
		{
			Face->Size *= Scale;
			Face->LineHeight *= Scale;
			Face->Baseline *= Scale;
		}
		Theme.Spacing *= Scale;
		Theme.ControlHeight *= Scale;
		Theme.RowHeight *= Scale;
		return Theme;
	}

	auto FEditorStyle::Get() -> FEditorStyle&
	{
		static FEditorStyle Application;
		return Application;
	}

	auto FEditorStyle::Publish(const FEditorTheme& Theme) -> bool
	{
		if (Active == Theme) return true;
		if (!std::isfinite(Theme.Spacing) || Theme.Spacing < 0 || !std::isfinite(Theme.RowHeight)
			|| !(Theme.FocusWidth > 0)) return false;

		FMonaStyles Styles;
		Styles.WindowBackground = Theme.Panel;
		auto Label = [&](const FEditorTypeface& Type, float Padding, uint32 Tint) {
			return FMonaLabelStyle{.Text = {.Family = Type.Family, .FontSize = Type.Size, .Foreground = Tint,
				.Weight = Type.Weight, .LineHeight = Type.LineHeight, .Baseline = Type.Baseline},
				.Padding = Padding, .Disabled = Theme.Disabled};
		};
		auto Frame = [&](uint32 Background, float Radius) {
			return FMonaFrameStyle{
				.Background = FMonaBrush::Rounded(Background, Radius),
				.Focus = FMonaBrush::Rounded(0, Radius, Theme.FocusWidth, Theme.Focus),
				.Pressed = FMonaBrush::Rounded(Theme.Pressed, Radius),
				.Hovered = FMonaBrush::Rounded(Theme.Hover, Radius),
				.Disabled = FMonaBrush::Rounded(Theme.Panel, Radius)};
		};
		Styles.Label = Label(Theme.Body, Theme.Spacing, Theme.Foreground);
		Styles.Heading = Label(Theme.Heading, Theme.Spacing, Theme.Foreground);
		Styles.Caption = Label(Theme.Caption, Theme.Spacing, Theme.Muted);
		Styles.Shortcut = Label(Theme.Shortcut, Theme.Spacing, Theme.Muted);
		Styles.Status = Label(Theme.Caption, Theme.Spacing, Theme.Foreground);
		Styles.Alert = Label(Theme.Body, Theme.Spacing, Theme.Warning);
		Styles.OverlayText = Label(Theme.Body, Theme.Spacing, Theme.Foreground);
		Styles.Border = Frame(Theme.Panel, Theme.CornerRadius);
		Styles.Button = {Styles.Label, Frame(Theme.Raised, Theme.CornerRadius)};
		Styles.Button.Label.Padding = (Theme.ControlHeight - Theme.Body.LineHeight) * 0.5f;
		Styles.Button.Label.HorizontalPadding = 2 * Theme.Spacing;
		Styles.Button.CaptionAlignment = EMonaAlign::Center;
		Styles.Primary = Styles.Button;
		Styles.Primary.Frame.Background = FMonaBrush::Rounded(Theme.Selection, Theme.CornerRadius);
		Styles.Primary.Frame.Hovered = FMonaBrush::Rounded(Theme.Selection, Theme.CornerRadius, 1, Theme.Focus);
		Styles.CheckBox.Button = Styles.Button;
		Styles.CheckBox.Button.Frame.Background = FMonaBrush::Solid(0);
		Styles.CheckBox.Indicator = {EditorIcon(EEditorIcon::Unchecked, Theme.Muted),
			EditorIcon(EEditorIcon::Checked, Theme.Focus), Theme.Disabled};
		Styles.CheckBox.Undetermined = EditorIcon(EEditorIcon::Mixed, Theme.Foreground);
		Styles.Combo.Button = Styles.Button;
		Styles.Combo.Arrow = {EditorIcon(EEditorIcon::Collapse, Theme.Muted), EditorIcon(EEditorIcon::Up, Theme.Foreground), Theme.Disabled};
		Styles.TreeExpander = {EditorIcon(EEditorIcon::Expand, Theme.Muted), EditorIcon(EEditorIcon::Collapse, Theme.Foreground), Theme.Disabled};
		Styles.Combo.PopupShadow = PopupShadow();
		auto& Option = Styles.Combo.Option;
		Option.Label = Styles.Button.Label;
		Option.Label.Padding = (Theme.RowHeight - Theme.Body.LineHeight) * 0.5f;
		Option.Frame = Frame(Theme.Popup, 0);
		Option.Highlight = FMonaBrush::Solid(Theme.Selection);
		Option.Selected = FMonaBrush::Solid(Theme.Focus, {2, 0});
		Styles.Tool = Styles.Button;
		Styles.Tool.Frame.Background = Styles.Tool.Frame.Disabled = FMonaBrush::Solid(0);
		Styles.CheckedTool = Styles.Primary;
		Styles.Menu = Styles.Combo;
		Styles.Menu.Button = Styles.Tool;
		Styles.Menu.Option.Frame.Disabled = Styles.Menu.Option.Frame.Background;
		Styles.MenuBar = FMonaBrush::Solid(Theme.Input);
		Styles.ToolBar = FMonaBrush::Solid(Theme.Popup);
		Styles.Separator = FMonaBrush::Solid(Theme.Handle, {1, 16});
		Styles.RunningOutline = FMonaBrush::Rounded(0, 0, 2, Theme.Running);
		Styles.PausedOutline = FMonaBrush::Rounded(0, 0, 2, Theme.Warning);
		auto& Dock = Styles.Dock;
		Dock.Body = FMonaBrush::Solid(Theme.Panel);
		Dock.Well = FMonaBrush::Solid(Theme.Input);
		Dock.Tab = Frame(Theme.Input, 0);
		Dock.Foreground = Frame(Theme.Raised, 0);
		Dock.Close = EditorIcon(EEditorIcon::Close, Theme.Muted);
		Dock.Active = FMonaBrush::Solid(Theme.Focus, {0, 2});
		Dock.Insertion = FMonaBrush::Solid(Theme.Focus, {3, 0});
		Dock.Preview = FMonaBrush::Rounded((Theme.Focus & 0xffffff) | 0x44000000, Theme.CornerRadius,
			Theme.FocusWidth, Theme.Focus);
		Dock.Invalid = FMonaBrush::Rounded(0, Theme.CornerRadius, Theme.FocusWidth, Theme.Warning);
		Styles.Editable.Label = Styles.Button.Label;
		Styles.Editable.Frame = Frame(Theme.Input, Theme.CornerRadius);
		Styles.Editable.Frame.Background = FMonaBrush::Rounded(Theme.Input, Theme.CornerRadius, 1, Theme.Separator);
		Styles.Editable.Frame.Hovered = FMonaBrush::Rounded(Theme.Input, Theme.CornerRadius, 1, Theme.Handle);
		Styles.Editable.ReadOnly = FMonaBrush::Solid(Theme.Muted, {2, 0});
		Styles.Editable.Error = FMonaBrush::Solid(Theme.Warning, {0, 2});
		Styles.Editable.Selection = FMonaBrush::Solid(Theme.Selection);
		Styles.Editable.Caret = FMonaBrush::Solid(Theme.Foreground, {1, 0});
		Styles.Numeric.Field = Styles.Editable;
		Styles.Numeric.Range = FMonaBrush::Solid(Theme.Focus, {0, 2});
		Styles.Numeric.Field.Label = Label(Theme.Numeric, (Theme.ControlHeight - Theme.Numeric.LineHeight) * 0.5f, Theme.Foreground);
		Styles.Numeric.Field.Label.HorizontalPadding = Styles.Button.Label.HorizontalPadding;
		Styles.Splitter.Normal = FMonaBrush::Solid(Theme.Separator);
		Styles.Splitter.Hovered = FMonaBrush::Solid(Theme.Handle);
		Styles.Splitter.Active = FMonaBrush::Solid(Theme.Focus);
		Styles.TableScrollBar.Track = FMonaBrush::Solid(Theme.Panel);
		Styles.TableScrollBar.Thumb = FMonaBrush::Rounded(Theme.Handle, Theme.CornerRadius);
		Styles.TableScrollBar.Hovered = FMonaBrush::Rounded(Theme.Muted, Theme.CornerRadius);
		Styles.TableScrollBar.Active = FMonaBrush::Rounded(Theme.Focus, Theme.CornerRadius);
		Styles.TableRow.Even = Styles.TableRow.Odd = FMonaBrush::Solid(Theme.Panel);
		Styles.TableRow.Hovered = FMonaBrush::Solid(Theme.Hover);
		Styles.TableRow.Active = FMonaBrush::Solid(Theme.Selection);
		Styles.TableRow.Inactive = FMonaBrush::Solid(Theme.InactiveSelection);
		Styles.TableRow.Selector = FMonaBrush::Solid(Theme.Focus, {2, 2});
		Styles.TableRow.DropAbove = Styles.TableRow.DropBelow = FMonaBrush::Solid(Theme.Focus, {0, 2});
		Styles.TableRow.DropOnto = FMonaBrush::Rounded(0, Theme.CornerRadius, Theme.FocusWidth, Theme.Focus);

		auto Candidate = FMonaStyleSet::Create(std::move(Styles));
		if (!Candidate->FallbackRoles.empty()) return false;
		if (!Source) Source = std::make_shared<FMonaStyleSource>();
		Source->Current = std::move(Candidate);
		Active = Theme;
		return true;
	}
}
