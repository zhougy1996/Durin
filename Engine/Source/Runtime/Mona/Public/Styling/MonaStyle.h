#pragma once

#include "CoreMinimal.h"
#include "MonaAPI.h"
#include "Styling/MonaBrush.h"
#include "Widgets/MWidget.h"

namespace Durin
{
	struct FMonaTextStyle
	{
		std::string Family = "Segoe UI";
		float FontSize = 16;
		uint32 Foreground = 0xfff6f3ed;
		bool bUseGlyphAtlas = true;
		uint16 Weight = 400;
		float LineHeight = 0, Baseline = 0; // Zero pair preserves natural face metrics.
		auto IsValid() const -> bool
		{
			return std::isfinite(FontSize) && FontSize > 0 && Weight >= 1 && Weight <= 999
				&& std::isfinite(LineHeight) && std::isfinite(Baseline)
				&& ((LineHeight == 0 && Baseline == 0) || (Baseline > 0 && Baseline <= LineHeight));
		}
		auto SameMetrics(const FMonaTextStyle& Other) const -> bool
		{
			return FontSize == Other.FontSize && Family == Other.Family && Weight == Other.Weight
				&& LineHeight == Other.LineHeight && Baseline == Other.Baseline && bUseGlyphAtlas == Other.bUseGlyphAtlas;
		}
		auto operator==(const FMonaTextStyle&) const -> bool = default;
	};

	struct FMonaFrameStyle
	{
		FMonaBrush Background = FMonaBrush::Solid(0xff392d24);
		FMonaBrush Focus = FMonaBrush::Solid(0xffedc36a, {3, 2});
		FMonaBrush Pressed = FMonaBrush::Solid(0xff786138);
		FMonaBrush Hovered = FMonaBrush::Solid(0xff544330);
		FMonaBrush Disabled = FMonaBrush::Solid(0xff302b29);
		auto PaintFocus(FMonaWindowElementList& Out, FMonaRect Bounds, FMonaRect Clip, bool Bottom = false) const -> void
		{
			if (Focus.Shape.OutlineWidth > 0) Focus.Paint(Out, Bounds, Clip);
			else if (Bottom) Focus.PaintBottom(Out, Bounds, Clip);
			else Focus.PaintLeft(Out, Bounds, Clip);
		}
		auto Resolve(const MWidget& Widget, bool PressedInside = false) const -> const FMonaBrush&
		{
			if (!Widget.IsEffectivelyEnabled()) return Disabled;
			if (PressedInside) return Pressed;
			return Widget.IsHovered() ? Hovered : Background;
		}
		auto Brushes() const -> std::array<const FMonaBrush*, 5>
		{
			return {&Background, &Focus, &Pressed, &Hovered, &Disabled};
		}
		MONA_API auto IsValid() const -> bool;
		auto operator==(const FMonaFrameStyle&) const -> bool = default;
	};

	struct FMonaLabelStyle
	{
		FMonaTextStyle Text;
		float Padding = 8;
		uint32 Disabled = 0xff999999;
		FMonaOptionalSize HorizontalPadding;
		auto Insets() const -> FVector2f { return {HorizontalPadding.GetOr(Padding), Padding}; }
		// Compound controls apply label padding once around the entire content slot.
		auto TakePadding() -> FMonaMargin
		{
			const auto Pad = Insets();
			HorizontalPadding = {};
			Padding = 0;
			return {Pad.x, Pad.y, Pad.x, Pad.y};
		}
		auto IsValid() const -> bool
		{
			return Text.IsValid() && std::isfinite(Padding) && Padding >= 0
				&& HorizontalPadding.IsValid();
		}
		auto operator==(const FMonaLabelStyle&) const -> bool = default;
	};

	struct FMonaButtonStyle
	{
		FMonaLabelStyle Label;
		FMonaFrameStyle Frame;
		EMonaAlign CaptionAlignment = EMonaAlign::Fill;
		auto IsValid() const -> bool { return Label.IsValid() && Frame.IsValid(); }
		auto operator==(const FMonaButtonStyle&) const -> bool = default;
	};

	struct FMonaIconStyle
	{
		FMonaBrush Normal, Alternate;
		uint32 DisabledTint = 0xff999999;
		MONA_API static auto Check() -> FMonaIconStyle;
		MONA_API static auto Arrow() -> FMonaIconStyle;
		MONA_API static auto TreeArrow() -> FMonaIconStyle;
		MONA_API auto IsValid() const -> bool;
		auto Extent() const -> FVector2f
		{
			return {std::max(Normal.Size.x, Alternate.Size.x), std::max(Normal.Size.y, Alternate.Size.y)};
		}
		auto operator==(const FMonaIconStyle&) const -> bool = default;
	};

	struct FMonaCheckBoxStyle
	{
		FMonaButtonStyle Button;
		FMonaIconStyle Indicator = FMonaIconStyle::Check();
		FMonaBrush Undetermined = FMonaBrush::Solid(0xfff6f3ed, {10, 3});
		MONA_API auto IsValid() const -> bool;
		auto operator==(const FMonaCheckBoxStyle&) const -> bool = default;
	};

	struct FMonaOptionStyle
	{
		FMonaLabelStyle Label;
		FMonaFrameStyle Frame;
		FMonaBrush Highlight = FMonaBrush::Solid(0xff624834);
		FMonaBrush Selected = FMonaBrush::Solid(0xffdcb88a, {3, 0});
		MONA_API auto IsValid() const -> bool;
		auto operator==(const FMonaOptionStyle&) const -> bool = default;
	};

	struct FMonaComboStyle
	{
		FMonaButtonStyle Button;
		FMonaOptionStyle Option;
		FMonaIconStyle Arrow = FMonaIconStyle::Arrow();
		FMonaBrush PopupShadow;
		MONA_API auto IsValid() const -> bool;
		auto operator==(const FMonaComboStyle&) const -> bool = default;
	};

	struct FMonaEditableStyle
	{
		FMonaLabelStyle Label;
		FMonaFrameStyle Frame;
		FMonaBrush Selection = FMonaBrush::Solid(0xff744930);
		FMonaBrush Error = FMonaBrush::Solid(0xff7777ff, {0, 2});
		FMonaBrush Caret = FMonaBrush::Solid(0xfff6f3ed, {1, 0});
		FMonaBrush ReadOnly = FMonaBrush::Solid(0xff999999, {3, 0});
		auto Brushes() const -> std::array<const FMonaBrush*, 4> { return {&Selection, &Error, &Caret, &ReadOnly}; }
		MONA_API auto IsValid() const -> bool;
		auto operator==(const FMonaEditableStyle&) const -> bool = default;
	};

	struct FMonaNumericStyle
	{
		FMonaEditableStyle Field;
		FMonaBrush Range = FMonaBrush::Solid(0xffedc36a, {0, 2});
		MONA_API auto IsValid() const -> bool;
		auto operator==(const FMonaNumericStyle&) const -> bool = default;
	};

	struct FMonaSplitterStyle
	{
		float Thickness = 5;
		float HitWidth = 9;
		FMonaBrush Normal = FMonaBrush::Solid(0xff392d24);
		FMonaBrush Hovered = FMonaBrush::Solid(0xff544330);
		FMonaBrush Active = FMonaBrush::Solid(0xffedc36a);
		auto Brushes() const -> std::array<const FMonaBrush*, 3> { return {&Normal, &Hovered, &Active}; }
		MONA_API auto IsValid() const -> bool;
		auto operator==(const FMonaSplitterStyle&) const -> bool = default;
	};

	struct FMonaTableScrollBarStyle
	{
		float Thickness = 12;
		float MinimumThumb = 16;
		FMonaBrush Track = FMonaBrush::Solid(0xff302b29);
		FMonaBrush Thumb = FMonaBrush::Solid(0xff786138);
		FMonaBrush Hovered = FMonaBrush::Solid(0xffa58a55);
		FMonaBrush Active = FMonaBrush::Solid(0xffedc36a);
		auto Brushes() const -> std::array<const FMonaBrush*, 4> { return {&Track, &Thumb, &Hovered, &Active}; }
		MONA_API auto IsValid() const -> bool;
		auto operator==(const FMonaTableScrollBarStyle&) const -> bool = default;
	};

	struct FMonaTableRowStyle
	{
		FVector2f BackgroundInset{};
		FMonaBrush Even, Odd;
		FMonaBrush Hovered = FMonaBrush::Solid(0xff544330);
		FMonaBrush Active = FMonaBrush::Solid(0xff786138);
		FMonaBrush Inactive = FMonaBrush::Solid(0xff504537);
		FMonaBrush Selector = FMonaBrush::Solid(0xffedc36a, {3, 2});
		FMonaBrush DropAbove = FMonaBrush::Solid(0xffedc36a, {0, 2});
		FMonaBrush DropOnto = FMonaBrush::Solid(0x55edc36a);
		FMonaBrush DropBelow = FMonaBrush::Solid(0xffedc36a, {0, 2});
		auto Background(bool Selected, bool Focused, bool IsHovered, bool IsOdd = false) const -> const FMonaBrush&
		{
			if (Selected) return Focused ? Active : Inactive;
			if (IsHovered) return Hovered;
			return IsOdd ? Odd : Even;
		}
		auto Brushes() const -> std::array<const FMonaBrush*, 9>
		{
			return {&Even, &Odd, &Hovered, &Active, &Inactive, &Selector, &DropAbove, &DropOnto, &DropBelow};
		}
		MONA_API auto IsValid() const -> bool;
		auto operator==(const FMonaTableRowStyle&) const -> bool = default;
	};

	struct FMonaDockStyle
	{
		MONA_API static auto DefaultClose() -> FMonaBrush;
		FMonaFrameStyle Tab;
		FMonaFrameStyle Foreground{.Background = FMonaBrush::Solid(0xff504537)};
		FMonaBrush Body, Well, Close = DefaultClose();
		FMonaBrush Active = FMonaBrush::Solid(0xffedc36a, {0, 2});
		FMonaBrush Insertion = FMonaBrush::Solid(0xffedc36a, {3, 0});
		FMonaBrush Preview = FMonaBrush::Solid(0x884faaff);
		FMonaBrush Invalid = FMonaBrush::Rounded(0, 2, 2, 0xff7777ff);
		auto Brushes() const -> std::array<const FMonaBrush*, 7>
		{
			return {&Body, &Well, &Close, &Active, &Insertion, &Preview, &Invalid};
		}
		MONA_API auto IsValid() const -> bool;
		auto operator==(const FMonaDockStyle&) const -> bool = default;
	};

	struct FMonaStyles
	{
		std::optional<uint32> WindowBackground;
		FMonaLabelStyle Label;
		FMonaLabelStyle Heading, SecondaryText, Caption, Shortcut, Status, Alert, ErrorText, OverlayText;
		FMonaFrameStyle Border;
		FMonaButtonStyle Button;
		FMonaButtonStyle Primary;
		FMonaButtonStyle Tool, CheckedTool;
		FMonaComboStyle Menu;
		FMonaBrush MenuBar, ToolBar, Separator;
		FMonaBrush SuccessMark = FMonaBrush::Solid(0xff58b73a);
		FMonaBrush InfoMark = FMonaBrush::Solid(0xffe48c23);
		FMonaBrush WarningMark = FMonaBrush::Solid(0xff218aff);
		FMonaBrush ErrorMark = FMonaBrush::Solid(0xff3842ea);
		FMonaBrush RunningOutline, PausedOutline;
		FMonaDockStyle Dock;
		FMonaCheckBoxStyle CheckBox;
		FMonaComboStyle Combo;
		FMonaEditableStyle Editable;
		FMonaNumericStyle Numeric;
		FMonaSplitterStyle Splitter;
		FMonaTableRowStyle TableRow;
		FMonaTableScrollBarStyle TableScrollBar;
		FMonaIconStyle TreeExpander = FMonaIconStyle::TreeArrow();
		FMonaTableRowStyle TreeRow;
		FMonaSplitterStyle TreeSplitter;
		FMonaBrush TreeGuide;
		FMonaIconStyle Folder, SharedFolder;
	};

	// Copy a parent's Values, edit typed roles, then publish a validated immutable set.
	// No parent chain or borrowed brush addresses survive publication.
	class FMonaStyleSet final
	{
	public:
		MONA_API static auto Create(FMonaStyles Values = {}) -> std::shared_ptr<const FMonaStyleSet>;
		MONA_API static auto Resolve(const FMonaStyleSet* Set) -> const FMonaStyles&;
		MONA_API auto GetResources() const -> std::vector<std::shared_ptr<const FMonaImageData>>;
		const FMonaStyles Values;
		const std::vector<std::string_view> FallbackRoles;

	private:
		FMonaStyleSet(FMonaStyles Styles, std::vector<std::string_view> Errors)
			: Values(std::move(Styles)), FallbackRoles(std::move(Errors)) {}
	};

	// Local overrides pin one complete typed role, even when equal to the current inherited value.
	template<typename Base, auto Role>
	class TMonaStyled : public Base
	{
	public:
		using FStyle = std::remove_cvref_t<decltype(FMonaStyles{}.*Role)>;
		auto SetStyleRole(FStyle FMonaStyles::* Value) -> void
		{
			if (!this->CanChange() || !Value || SelectedRole == Value) return;
			SelectedRole = Value;
			if (!Local) OnStyleChanged();
		}
		auto SetStyle(FStyle Value) -> void
		{
			if (!this->CanChange() || (Local && *Local == Value) || !Value.IsValid()) return;
			if (!Local) Local = std::make_unique<FStyle>(std::move(Value));
			else *Local = std::move(Value);
			ApplyStyle(*Local);
		}
		auto ClearStyle() -> void
		{
			if (!this->CanChange()) return;
			Local.reset();
			OnStyleChanged();
		}

	protected:
		using Base::Base;
		auto InitializeStyle(std::optional<FStyle> Value, FStyle FMonaStyles::* InitialRole = nullptr) -> void
		{
			if (InitialRole) SelectedRole = InitialRole;
			if (Value && Value->IsValid()) Local = std::make_unique<FStyle>(std::move(*Value));
			OnStyleChanged();
		}
		auto OnStyleChanged() -> void override
		{
			ApplyStyle(Local ? *Local : FMonaStyleSet::Resolve(this->GetStyleSet()).*SelectedRole);
		}
		virtual auto ApplyStyle(const FStyle& Style) -> void = 0;

	private:
		FStyle FMonaStyles::* SelectedRole = Role;
		std::unique_ptr<FStyle> Local;
	};
}
