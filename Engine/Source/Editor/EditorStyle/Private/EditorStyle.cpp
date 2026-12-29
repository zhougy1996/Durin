#include "EditorStyle.h"
#include "EditorIcons.h"
#include "Misc/Paths.h"
#include "Styling/MonaColor.h"
#include "Yaml/Yaml.h"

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
		auto& Visuals = Theme.Visuals;
		Visuals.Scale = Scale;
		if (Light)
		{
			Visuals.ViewportText.a = .92f;
			Visuals.Warning = {.68f, .38f, .04f, 1.f};
			Visuals.Info = {.08f, .43f, .70f, 1.f};
			Visuals.Success = {.12f, .50f, .22f, 1.f};
			Theme.Panel = 0xffdedbd8;
			Theme.Raised = 0xfff4f2f0;
			Theme.Popup = 0xffefedeb;
			Theme.Input = 0xffffffff;
			Theme.Separator = 0xff96918d;
			Theme.Foreground = 0xff0b0908;
			Theme.SecondaryText = 0xff1a1614;
			Theme.Muted = 0xff282320;
			Theme.Disabled = 0xff635d59;
			Theme.Hover = 0xffe2c9ae;
			Theme.Pressed = 0xffcb9660;
			Theme.InactiveSelection = 0xffc3b9ae;
			Theme.Folder = 0xff371804;
			Theme.SharedFolder = 0xff291b0d;
			Theme.TreeGuide = 0xffaba39c;
			Theme.TreeSelection = 0xffd4b289;
			Theme.Selection = 0xffe59950;
			Theme.Focus = 0xff8c3203;
			Theme.Success = 0xff124606;
			Theme.Info = 0xff8c3203;
			Theme.Warning = 0xff031860;
			Theme.Error = 0xff090989;
			Theme.Running = 0xff124606;
		}
		FYamlDocument Config;
		const auto File = Light ? "DurinEditorTheme.Light.yaml" : "DurinEditorTheme.Dark.yaml";
		if (Config.LoadFromFile(FPaths::EngineDir() + "Configs/" + File))
		{
			const auto Widgets = Config.GetRootView().GetView("Widgets");
			auto Widget = [&](std::string_view Name, uint32& Target) {
				if (auto Value = ParseMonaTint(Widgets.GetView(Name).GetString())) Target = *Value;
				else DURIN_WARN("Invalid or missing widget color '{}' in '{}', using default.", Name, File);
			};
			Widget("Panel", Theme.Panel);
			Widget("Raised", Theme.Raised);
			Widget("Popup", Theme.Popup);
			Widget("Input", Theme.Input);
			Widget("Separator", Theme.Separator);
			Widget("Foreground", Theme.Foreground);
			Widget("SecondaryText", Theme.SecondaryText);
			Widget("Muted", Theme.Muted);
			Widget("Disabled", Theme.Disabled);
			Widget("Hover", Theme.Hover);
			Widget("Pressed", Theme.Pressed);
			Widget("InactiveSelection", Theme.InactiveSelection);
			Widget("Folder", Theme.Folder);
			Widget("SharedFolder", Theme.SharedFolder);
			Widget("TreeGuide", Theme.TreeGuide);
			Widget("TreeSelection", Theme.TreeSelection);
			Widget("Handle", Theme.Handle);
			Widget("Selection", Theme.Selection);
			Widget("Focus", Theme.Focus);
			Widget("Success", Theme.Success);
			Widget("Info", Theme.Info);
			Widget("Warning", Theme.Warning);
			Widget("Error", Theme.Error);
			Widget("Running", Theme.Running);

			const auto Colors = Config.GetRootView().GetView("Visuals");
			auto Visual = [&](std::string_view Name, FVector4f& Target) {
				if (auto Value = ParseMonaColor(Colors.GetView(Name).GetString())) Target = *Value;
				else DURIN_WARN("Invalid or missing visual color '{}' in '{}', using default.", Name, File);
			};
			Visual("Warning", Visuals.Warning);
			Visual("Info", Visuals.Info);
			Visual("Success", Visuals.Success);
			Visual("AxisX", Visuals.AxisX);
			Visual("AxisY", Visuals.AxisY);
			Visual("AxisZ", Visuals.AxisZ);
			Visual("ViewportText", Visuals.ViewportText);
			Visual("SelectionPrimary", Visuals.SelectionPrimary);
			Visual("SelectionSecondary", Visuals.SelectionSecondary);
		}
		for (auto* Face : {&Theme.Body, &Theme.Heading, &Theme.Compact, &Theme.Caption, &Theme.Numeric, &Theme.Shortcut})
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

	auto FEditorStyle::GetVisuals() const -> const FEditorVisualStyle&
	{
		static const FEditorVisualStyle Defaults;
		return Active ? Active->Visuals : Defaults;
	}

	auto FEditorStyle::Publish(const FEditorTheme& Theme) -> bool
	{
		if (Active == Theme) return true;
		if (!std::isfinite(Theme.Spacing) || Theme.Spacing < 0 || !std::isfinite(Theme.RowHeight)
			|| !std::isfinite(Theme.Visuals.Scale) || Theme.Visuals.Scale <= 0 || !(Theme.FocusWidth > 0)) return false;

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
		Styles.SecondaryText = Label(Theme.Compact, (Theme.RowHeight - Theme.Compact.LineHeight) * 0.5f, Theme.SecondaryText);
		Styles.Caption = Label(Theme.Caption, Theme.Spacing, Theme.Muted);
		Styles.Shortcut = Label(Theme.Shortcut, Theme.Spacing, Theme.Muted);
		Styles.Status = Label(Theme.Caption, Theme.Spacing, Theme.Foreground);
		Styles.Alert = Label(Theme.Body, Theme.Spacing, Theme.Warning);
		Styles.ErrorText = Label(Theme.Body, Theme.Spacing, Theme.Error);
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
		Styles.CheckedTool = Styles.Tool;
		Styles.CheckedTool.Frame.Background = FMonaBrush::Rounded(Theme.TreeSelection, Theme.CornerRadius, 1, Theme.Selection);
		Styles.CheckedTool.Frame.Hovered = FMonaBrush::Rounded(Theme.TreeSelection, Theme.CornerRadius, 1, Theme.Focus);
		Styles.Menu = Styles.Combo;
		Styles.Menu.Button = Styles.Tool;
		Styles.Menu.Button.Label = Styles.SecondaryText;
		Styles.Menu.Button.Label.HorizontalPadding = 2.5f * Theme.Spacing;
		Styles.Menu.Option.Frame.Disabled = Styles.Menu.Option.Frame.Background;
		Styles.MenuBar = FMonaBrush::Solid(Theme.Input);
		Styles.SuccessMark = FMonaBrush::Solid(Theme.Success);
		Styles.InfoMark = FMonaBrush::Solid(Theme.Info);
		Styles.WarningMark = FMonaBrush::Solid(Theme.Warning);
		Styles.ErrorMark = FMonaBrush::Solid(Theme.Error);
		Styles.ToolBar = FMonaBrush::Rounded(Theme.Panel, Theme.CornerRadius + 1);
		Styles.Separator = FMonaBrush::Solid(Theme.Handle, {1, 14});
		Styles.RunningOutline = FMonaBrush::Rounded(0, 0, 2, Theme.Running);
		Styles.PausedOutline = FMonaBrush::Rounded(0, 0, 2, Theme.Warning);
		auto& Dock = Styles.Dock;
		Dock.Body = FMonaBrush::Rounded(Theme.Panel, Theme.CornerRadius);
		Dock.Well = FMonaBrush::Solid(Theme.Input, {0, 1});
		Dock.Tab = Frame(0, Theme.CornerRadius);
		Dock.Foreground = Dock.Tab;
		Dock.Close = EditorIcon(EEditorIcon::Close, Theme.Muted);
		Dock.Active = FMonaBrush::Solid(Theme.Focus, {2, 2});
		Dock.Insertion = FMonaBrush::Solid(Theme.Focus, {3, 0});
		Dock.Preview = FMonaBrush::Rounded((Theme.Focus & 0xffffff) | 0x44000000, Theme.CornerRadius,
			Theme.FocusWidth, Theme.Focus);
		Dock.Invalid = FMonaBrush::Rounded(0, Theme.CornerRadius, Theme.FocusWidth, Theme.Error);
		Styles.Editable.Label = Styles.Button.Label;
		Styles.Editable.Frame = Frame(Theme.Input, Theme.CornerRadius);
		Styles.Editable.Frame.Background = FMonaBrush::Rounded(Theme.Input, Theme.CornerRadius, 1, Theme.Separator);
		Styles.Editable.Frame.Hovered = FMonaBrush::Rounded(Theme.Input, Theme.CornerRadius, 1, Theme.Handle);
		Styles.Editable.ReadOnly = FMonaBrush::Solid(Theme.Muted, {2, 0});
		Styles.Editable.Error = FMonaBrush::Solid(Theme.Error, {0, 2});
		Styles.Editable.Selection = FMonaBrush::Solid(Theme.Selection);
		Styles.Editable.Caret = FMonaBrush::Solid(Theme.Foreground, {1, 0});
		Styles.Numeric.Field = Styles.Editable;
		Styles.Numeric.Range = FMonaBrush::Solid(Theme.Focus, {0, 2});
		Styles.Numeric.Field.Label = Label(Theme.Numeric, (Theme.ControlHeight - Theme.Numeric.LineHeight) * 0.5f, Theme.Foreground);
		Styles.Numeric.Field.Label.HorizontalPadding = Styles.Button.Label.HorizontalPadding;
		Styles.Splitter.Normal = Styles.MenuBar;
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

		Styles.TreeRow = Styles.TableRow;
		Styles.TreeRow.BackgroundInset = {4, 1};
		Styles.TreeRow.Even = Styles.TreeRow.Odd = {};
		Styles.TreeRow.Selector = {};
		Styles.TreeRow.Hovered = FMonaBrush::Rounded(Theme.Raised, Theme.CornerRadius);
		Styles.TreeRow.Active = FMonaBrush::Rounded(Theme.Selection, Theme.CornerRadius);
		Styles.TreeRow.Inactive = FMonaBrush::Rounded(Theme.TreeSelection, Theme.CornerRadius);
		Styles.TreeSplitter = Styles.Splitter;
		Styles.TreeSplitter.Thickness = 1;
		Styles.TreeSplitter.Normal = FMonaBrush::Solid(Theme.TreeGuide);
		Styles.TreeSplitter.Hovered = FMonaBrush::Solid(Theme.Muted);
		Styles.TreeGuide = FMonaBrush::Solid(Theme.TreeGuide, {1, 0});
		auto Folder = [&](uint32 Tint) {
			return FMonaIconStyle{EditorIcon(EEditorIcon::Folder, Tint),
				EditorIcon(EEditorIcon::DirectoryOpen, Tint), Theme.Disabled};
		};
		Styles.Folder = Folder(Theme.Folder);
		Styles.SharedFolder = Folder(Theme.SharedFolder);

		auto Candidate = FMonaStyleSet::Create(std::move(Styles));
		if (!Candidate->FallbackRoles.empty()) return false;
		if (!Source) Source = std::make_shared<FMonaStyleSource>();
		Source->Current = std::move(Candidate);
		Active = Theme;
		return true;
	}
}
