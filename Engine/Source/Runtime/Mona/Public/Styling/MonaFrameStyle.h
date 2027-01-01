#pragma once

#include "CoreMinimal.h"
#include "MonaAPI.h"
#include "Styling/MonaBrush.h"
#include "Widgets/MWidget.h"

namespace Durin
{
	struct FMonaFrameStyle
	{
		static auto StyleTypeName() -> FName { return "Mona.Frame"; }
		MONA_API auto GetResources() const -> std::vector<std::shared_ptr<const FMonaImageData>>;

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
}
