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
		auto SameMetrics(const FMonaTextStyle& Other) const -> bool
		{
			return FontSize == Other.FontSize && Family == Other.Family && bUseGlyphAtlas == Other.bUseGlyphAtlas;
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
		auto IsValid() const -> bool
		{
			return std::isfinite(Text.FontSize) && Text.FontSize > 0 && std::isfinite(Padding) && Padding >= 0;
		}
		auto operator==(const FMonaLabelStyle&) const -> bool = default;
	};

	struct FMonaButtonStyle
	{
		FMonaLabelStyle Label;
		FMonaFrameStyle Frame;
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
		auto IsValid() const -> bool { return Button.IsValid() && Indicator.IsValid(); }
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
		auto IsValid() const -> bool
		{
			return Button.IsValid() && Option.IsValid() && Arrow.IsValid();
		}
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
		FMonaBrush Even, Odd;
		FMonaBrush Hovered = FMonaBrush::Solid(0xff544330);
		FMonaBrush Active = FMonaBrush::Solid(0xff786138);
		FMonaBrush Inactive = FMonaBrush::Solid(0xff504537);
		FMonaBrush Selector = FMonaBrush::Solid(0xffedc36a, {3, 2});
		FMonaBrush DropAbove = FMonaBrush::Solid(0xffedc36a, {0, 2});
		FMonaBrush DropOnto = FMonaBrush::Solid(0x55edc36a);
		FMonaBrush DropBelow = FMonaBrush::Solid(0xffedc36a, {0, 2});
		auto Brushes() const -> std::array<const FMonaBrush*, 9>
		{
			return {&Even, &Odd, &Hovered, &Active, &Inactive, &Selector, &DropAbove, &DropOnto, &DropBelow};
		}
		MONA_API auto IsValid() const -> bool;
		auto operator==(const FMonaTableRowStyle&) const -> bool = default;
	};

	struct FMonaStyles
	{
		FMonaLabelStyle Label;
		FMonaLabelStyle Heading, Caption;
		FMonaFrameStyle Border;
		FMonaButtonStyle Button;
		FMonaButtonStyle Primary;
		FMonaCheckBoxStyle CheckBox;
		FMonaComboStyle Combo;
		FMonaEditableStyle Editable;
		FMonaNumericStyle Numeric;
		FMonaSplitterStyle Splitter;
		FMonaTableRowStyle TableRow;
		FMonaTableScrollBarStyle TableScrollBar;
		FMonaIconStyle TreeExpander = FMonaIconStyle::TreeArrow();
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
		auto InitializeStyle(std::optional<FStyle> Value) -> void
		{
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
