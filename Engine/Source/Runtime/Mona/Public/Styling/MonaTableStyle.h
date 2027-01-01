#pragma once

#include "CoreMinimal.h"
#include "MonaAPI.h"
#include "Styling/MonaBrush.h"

namespace Durin
{
	struct FMonaTableScrollBarStyle
	{
		static auto StyleTypeName() -> FName { return "Mona.TableScrollBar"; }
		MONA_API auto GetResources() const -> std::vector<std::shared_ptr<const FMonaImageData>>;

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
		static auto StyleTypeName() -> FName { return "Mona.TableRow"; }
		MONA_API auto GetResources() const -> std::vector<std::shared_ptr<const FMonaImageData>>;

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
}
