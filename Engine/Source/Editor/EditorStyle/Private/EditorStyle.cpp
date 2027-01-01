#include "EditorStyle.h"
#include "Styling/MonaBrush.h"
#include "Styling/MonaButtonStyle.h"
#include "Styling/MonaComboStyle.h"
#include "Styling/MonaDockStyle.h"
#include "Styling/MonaEditableStyle.h"
#include "Styling/MonaFrameStyle.h"
#include "Styling/MonaIconStyle.h"
#include "Styling/MonaNamedStyleSet.h"
#include "Styling/MonaSplitterStyle.h"
#include "Styling/MonaTableStyle.h"
#include "Styling/MonaTextStyle.h"
#include "Styling/MonaCoreStyle.h"
#include "Styling/MonaWindowStyle.h"
#include "Styling/MonaStyleRegistry.h"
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

	auto FEditorStyle::Shutdown() -> void
	{
		if (Source && this == &Get()) MonaStyleRegistry::Unregister(Source->Current);
		Source.reset();
		Active.reset();
	}

	auto FEditorStyle::Publish(const FEditorTheme& Theme) -> bool
	{
		if (Active == Theme) return true;
		if (!std::isfinite(Theme.Spacing) || Theme.Spacing < 0 || !std::isfinite(Theme.RowHeight)
			|| !std::isfinite(Theme.Visuals.Scale) || Theme.Visuals.Scale <= 0 || !(Theme.FocusWidth > 0)) return false;

		FMonaWindowStyle WindowStyle{Theme.Panel};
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
		FMonaLabelStyle LabelStyle = Label(Theme.Body, Theme.Spacing, Theme.Foreground);
		FMonaLabelStyle HeadingStyle = Label(Theme.Heading, Theme.Spacing, Theme.Foreground);
		FMonaLabelStyle SecondaryTextStyle = Label(Theme.Compact, (Theme.RowHeight - Theme.Compact.LineHeight) * 0.5f, Theme.SecondaryText);
		FMonaLabelStyle CaptionStyle = Label(Theme.Caption, Theme.Spacing, Theme.Muted);
		FMonaLabelStyle ShortcutStyle = Label(Theme.Shortcut, Theme.Spacing, Theme.Muted);
		FMonaLabelStyle StatusStyle = Label(Theme.Caption, Theme.Spacing, Theme.Foreground);
		FMonaLabelStyle AlertStyle = Label(Theme.Body, Theme.Spacing, Theme.Warning);
		FMonaLabelStyle ErrorTextStyle = Label(Theme.Body, Theme.Spacing, Theme.Error);
		FMonaLabelStyle OverlayTextStyle = Label(Theme.Body, Theme.Spacing, Theme.Foreground);
		FMonaFrameStyle BorderStyle = Frame(Theme.Panel, Theme.CornerRadius);
		FMonaButtonStyle ButtonStyle = {LabelStyle, Frame(Theme.Raised, Theme.CornerRadius)};
		ButtonStyle.Label.Padding = (Theme.ControlHeight - Theme.Body.LineHeight) * 0.5f;
		ButtonStyle.Label.HorizontalPadding = 2 * Theme.Spacing;
		ButtonStyle.CaptionAlignment = EMonaAlign::Center;
		FMonaButtonStyle PrimaryStyle = ButtonStyle;
		PrimaryStyle.Frame.Background = FMonaBrush::Rounded(Theme.Selection, Theme.CornerRadius);
		PrimaryStyle.Frame.Hovered = FMonaBrush::Rounded(Theme.Selection, Theme.CornerRadius, 1, Theme.Focus);
		FMonaCheckBoxStyle CheckBoxStyle;
		CheckBoxStyle.Button = ButtonStyle;
		CheckBoxStyle.Button.Frame.Background = FMonaBrush::Solid(0);
		CheckBoxStyle.Indicator = {EditorIcon(EEditorIcon::Unchecked, Theme.Muted),
			EditorIcon(EEditorIcon::Checked, Theme.Focus), Theme.Disabled};
		CheckBoxStyle.Undetermined = EditorIcon(EEditorIcon::Mixed, Theme.Foreground);
		FMonaComboStyle ComboStyle;
		ComboStyle.Button = ButtonStyle;
		ComboStyle.Arrow = {EditorIcon(EEditorIcon::Collapse, Theme.Muted), EditorIcon(EEditorIcon::Up, Theme.Foreground), Theme.Disabled};
		FMonaIconStyle TreeExpanderStyle = {EditorIcon(EEditorIcon::Expand, Theme.Muted), EditorIcon(EEditorIcon::Collapse, Theme.Foreground), Theme.Disabled};
		ComboStyle.PopupShadow = PopupShadow();
		auto& Option = ComboStyle.Option;
		Option.Label = ButtonStyle.Label;
		Option.Label.Padding = (Theme.RowHeight - Theme.Body.LineHeight) * 0.5f;
		Option.Frame = Frame(Theme.Popup, 0);
		Option.Highlight = FMonaBrush::Solid(Theme.Selection);
		Option.Selected = FMonaBrush::Solid(Theme.Focus, {2, 0});
		FMonaButtonStyle ToolStyle = ButtonStyle;
		ToolStyle.Frame.Background = ToolStyle.Frame.Disabled = FMonaBrush::Solid(0);
		FMonaButtonStyle CheckedToolStyle = ToolStyle;
		CheckedToolStyle.Frame.Background = FMonaBrush::Rounded(Theme.TreeSelection, Theme.CornerRadius, 1, Theme.Selection);
		CheckedToolStyle.Frame.Hovered = FMonaBrush::Rounded(Theme.TreeSelection, Theme.CornerRadius, 1, Theme.Focus);
		FMonaComboStyle MenuStyle = ComboStyle;
		MenuStyle.Button = ToolStyle;
		MenuStyle.Button.Label = SecondaryTextStyle;
		MenuStyle.Button.Label.HorizontalPadding = 2.5f * Theme.Spacing;
		MenuStyle.Option.Frame.Disabled = MenuStyle.Option.Frame.Background;
		FMonaBrush MenuBarStyle = FMonaBrush::Solid(Theme.Input);
		FMonaBrush SuccessMarkStyle = FMonaBrush::Solid(Theme.Success);
		FMonaBrush InfoMarkStyle = FMonaBrush::Solid(Theme.Info);
		FMonaBrush WarningMarkStyle = FMonaBrush::Solid(Theme.Warning);
		FMonaBrush ErrorMarkStyle = FMonaBrush::Solid(Theme.Error);
		FMonaBrush ToolBarStyle = FMonaBrush::Rounded(Theme.Panel, Theme.CornerRadius + 1);
		FMonaBrush SeparatorStyle = FMonaBrush::Solid(Theme.Handle, {1, 14});
		FMonaBrush RunningOutlineStyle = FMonaBrush::Rounded(0, 0, 2, Theme.Running);
		FMonaBrush PausedOutlineStyle = FMonaBrush::Rounded(0, 0, 2, Theme.Warning);
		FMonaDockStyle DockStyle;
		auto& Dock = DockStyle;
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
		FMonaEditableStyle EditableStyle;
		EditableStyle.Label = ButtonStyle.Label;
		EditableStyle.Frame = Frame(Theme.Input, Theme.CornerRadius);
		EditableStyle.Frame.Background = FMonaBrush::Rounded(Theme.Input, Theme.CornerRadius, 1, Theme.Separator);
		EditableStyle.Frame.Hovered = FMonaBrush::Rounded(Theme.Input, Theme.CornerRadius, 1, Theme.Handle);
		EditableStyle.ReadOnly = FMonaBrush::Solid(Theme.Muted, {2, 0});
		EditableStyle.Error = FMonaBrush::Solid(Theme.Error, {0, 2});
		EditableStyle.Selection = FMonaBrush::Solid(Theme.Selection);
		EditableStyle.Caret = FMonaBrush::Solid(Theme.Foreground, {1, 0});
		FMonaNumericStyle NumericStyle;
		NumericStyle.Field = EditableStyle;
		NumericStyle.Range = FMonaBrush::Solid(Theme.Focus, {0, 2});
		NumericStyle.Field.Label = Label(Theme.Numeric, (Theme.ControlHeight - Theme.Numeric.LineHeight) * 0.5f, Theme.Foreground);
		NumericStyle.Field.Label.HorizontalPadding = Theme.Spacing;
		FMonaSplitterStyle SplitterStyle;
		SplitterStyle.Normal = MenuBarStyle;
		SplitterStyle.Hovered = FMonaBrush::Solid(Theme.Handle);
		SplitterStyle.Active = FMonaBrush::Solid(Theme.Focus);
		FMonaTableScrollBarStyle TableScrollBarStyle;
		TableScrollBarStyle.Track = FMonaBrush::Solid(Theme.Panel);
		TableScrollBarStyle.Thumb = FMonaBrush::Rounded(Theme.Handle, Theme.CornerRadius);
		TableScrollBarStyle.Hovered = FMonaBrush::Rounded(Theme.Muted, Theme.CornerRadius);
		TableScrollBarStyle.Active = FMonaBrush::Rounded(Theme.Focus, Theme.CornerRadius);
		FMonaTableRowStyle TableRowStyle;
		TableRowStyle.Even = TableRowStyle.Odd = FMonaBrush::Solid(Theme.Panel);
		TableRowStyle.Hovered = FMonaBrush::Solid(Theme.Hover);
		TableRowStyle.Active = FMonaBrush::Solid(Theme.Selection);
		TableRowStyle.Inactive = FMonaBrush::Solid(Theme.InactiveSelection);
		TableRowStyle.Selector = FMonaBrush::Solid(Theme.Focus, {2, 2});
		TableRowStyle.DropAbove = TableRowStyle.DropBelow = FMonaBrush::Solid(Theme.Focus, {0, 2});
		TableRowStyle.DropOnto = FMonaBrush::Rounded(0, Theme.CornerRadius, Theme.FocusWidth, Theme.Focus);

		FMonaTableRowStyle TreeRowStyle = TableRowStyle;
		TreeRowStyle.BackgroundInset = {4, 1};
		TreeRowStyle.Even = TreeRowStyle.Odd = {};
		TreeRowStyle.Selector = {};
		TreeRowStyle.Hovered = FMonaBrush::Rounded(Theme.Raised, Theme.CornerRadius);
		TreeRowStyle.Active = FMonaBrush::Rounded(Theme.Selection, Theme.CornerRadius);
		TreeRowStyle.Inactive = FMonaBrush::Rounded(Theme.TreeSelection, Theme.CornerRadius);
		FMonaSplitterStyle TreeSplitterStyle = SplitterStyle;
		TreeSplitterStyle.Thickness = 1;
		TreeSplitterStyle.Normal = FMonaBrush::Solid(Theme.TreeGuide);
		TreeSplitterStyle.Hovered = FMonaBrush::Solid(Theme.Muted);
		FMonaBrush TreeGuideStyle = FMonaBrush::Solid(Theme.TreeGuide, {1, 0});
		auto Folder = [&](uint32 Tint) {
			return FMonaIconStyle{EditorIcon(EEditorIcon::Folder, Tint),
				EditorIcon(EEditorIcon::DirectoryOpen, Tint), Theme.Disabled};
		};
		FMonaIconStyle FolderStyle = Folder(Theme.Folder);
		FMonaIconStyle SharedFolderStyle = Folder(Theme.SharedFolder);

		FMonaStyleSetBuilder Builder("EditorStyle", MonaCoreStyle::Get());
		if (!Builder.Add("Window", std::move(WindowStyle))) return false;
		if (!Builder.Add("Label", std::move(LabelStyle))) return false;
		if (!Builder.Add("Heading", std::move(HeadingStyle))) return false;
		if (!Builder.Add("SecondaryText", std::move(SecondaryTextStyle))) return false;
		if (!Builder.Add("Caption", std::move(CaptionStyle))) return false;
		if (!Builder.Add("Shortcut", std::move(ShortcutStyle))) return false;
		if (!Builder.Add("Status", std::move(StatusStyle))) return false;
		if (!Builder.Add("Alert", std::move(AlertStyle))) return false;
		if (!Builder.Add("ErrorText", std::move(ErrorTextStyle))) return false;
		if (!Builder.Add("OverlayText", std::move(OverlayTextStyle))) return false;
		if (!Builder.Add("Border", std::move(BorderStyle))) return false;
		if (!Builder.Add("Button", std::move(ButtonStyle))) return false;
		if (!Builder.Add("Primary", std::move(PrimaryStyle))) return false;
		if (!Builder.Add("CheckBox", std::move(CheckBoxStyle))) return false;
		if (!Builder.Add("Combo", std::move(ComboStyle))) return false;
		if (!Builder.Add("TreeExpander", std::move(TreeExpanderStyle))) return false;
		if (!Builder.Add("Tool", std::move(ToolStyle))) return false;
		if (!Builder.Add("CheckedTool", std::move(CheckedToolStyle))) return false;
		if (!Builder.Add("Menu", std::move(MenuStyle))) return false;
		if (!Builder.Add("MenuBar", std::move(MenuBarStyle))) return false;
		if (!Builder.Add("SuccessMark", std::move(SuccessMarkStyle))) return false;
		if (!Builder.Add("InfoMark", std::move(InfoMarkStyle))) return false;
		if (!Builder.Add("WarningMark", std::move(WarningMarkStyle))) return false;
		if (!Builder.Add("ErrorMark", std::move(ErrorMarkStyle))) return false;
		if (!Builder.Add("ToolBar", std::move(ToolBarStyle))) return false;
		if (!Builder.Add("Separator", std::move(SeparatorStyle))) return false;
		if (!Builder.Add("RunningOutline", std::move(RunningOutlineStyle))) return false;
		if (!Builder.Add("PausedOutline", std::move(PausedOutlineStyle))) return false;
		if (!Builder.Add("Dock", std::move(DockStyle))) return false;
		if (!Builder.Add("Editable", std::move(EditableStyle))) return false;
		if (!Builder.Add("Numeric", std::move(NumericStyle))) return false;
		if (!Builder.Add("Splitter", std::move(SplitterStyle))) return false;
		if (!Builder.Add("TableScrollBar", std::move(TableScrollBarStyle))) return false;
		if (!Builder.Add("TableRow", std::move(TableRowStyle))) return false;
		if (!Builder.Add("TreeRow", std::move(TreeRowStyle))) return false;
		if (!Builder.Add("TreeSplitter", std::move(TreeSplitterStyle))) return false;
		if (!Builder.Add("TreeGuide", std::move(TreeGuideStyle))) return false;
		if (!Builder.Add("Folder", std::move(FolderStyle))) return false;
		if (!Builder.Add("SharedFolder", std::move(SharedFolderStyle))) return false;
		auto Candidate = Builder.Build();
		if (!Candidate || !Candidate->GetFallbackKeys().IsEmpty()) return false;
		if (this == &Get())
		{
			const bool Published = Source ? MonaStyleRegistry::Replace(Source->Current, Candidate)
				: MonaStyleRegistry::Register(Candidate);
			if (!Published) return false;
		}
		if (!Source) Source = std::make_shared<FMonaStyleSource>();
		Source->Current = std::move(Candidate);
		Active = Theme;
		return true;
	}
}
