#pragma once

#include "CoreMinimal.h"
#include "MonaAPI.h"
#include "Widgets/MWidget.h"

namespace Durin
{
	struct FMonaTextStyle
	{
		static auto StyleTypeName() -> FName { return "Mona.Text"; }

		std::string Family = "Segoe UI";
		float FontSize = 16;
		uint32 Foreground = 0xfff6f3ed;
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
				&& LineHeight == Other.LineHeight && Baseline == Other.Baseline;
		}
		auto operator==(const FMonaTextStyle&) const -> bool = default;
	};

	struct FMonaLabelStyle
	{
		static auto StyleTypeName() -> FName { return "Mona.Label"; }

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
}
