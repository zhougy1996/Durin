#pragma once

#include "Widgets/MWidget.h"

namespace Durin::PropertyEditor
{
	inline constexpr FMonaMargin DetailControlPadding{2, 1, 2, 2};
	inline constexpr float DetailContentInset = 9;
	inline constexpr float DetailTwoColumnWidth = 280;
	inline constexpr float DetailArrowInset = 4;
	inline constexpr float DetailArrowGap = 2;
	inline constexpr float DetailIndentStep = 16;

	// A group heading sits alongside its siblings in the parent, including leaf properties.
	inline constexpr auto DetailGroupLevel(size_t Depth) -> size_t
	{
		return Depth ? Depth - 1 : 0;
	}

	inline constexpr auto DetailCompactInset(size_t Depth, bool HasArrow, bool Favorite) -> float
	{
		if (!HasArrow && Depth == 1) return DetailContentInset;
		return Favorite ? 0.f : DetailArrowInset + 8.f * std::min<size_t>(Depth, 4);
	}

	inline constexpr FMonaMargin DetailSingleColumnPadding{
		DetailContentInset, DetailControlPadding.Top, DetailContentInset, DetailControlPadding.Bottom};
	inline constexpr FMonaMargin DetailHorizontalPadding{.Left = DetailContentInset, .Right = DetailContentInset};
	inline constexpr float DetailRowGap = DetailControlPadding.Top + DetailControlPadding.Bottom;
	inline constexpr FMonaMargin DetailListItemPadding{.Top = DetailRowGap, .Bottom = DetailRowGap};
}
