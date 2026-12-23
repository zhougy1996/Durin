#include "Styling/MonaBrush.h"

namespace Durin
{
	namespace
	{
		auto HasArea(FMonaRect Rect) -> bool
		{
			const auto Extent = Rect.Max - Rect.Min;
			return Extent.x > 0 && Extent.y > 0 && std::isfinite(Extent.x) && std::isfinite(Extent.y);
		}

		auto Split(float Min, float Max, float Source, float Before, float After) -> std::array<float, 4>
		{
			const float Sum = Before + After;
			if (Sum > 0 && Source * Sum >= Max - Min)
			{
				const float Middle = std::lerp(Min, Max, Before / Sum);
				return {Min, Middle, Middle, Max};
			}
			const float First = std::min(Max, Min + Source * Before);
			return {Min, First, std::max(First, Max - Source * After), Max};
		}
	}

	auto FMonaBrush::IsValid() const -> bool
	{
		if (!std::isfinite(Size.x) || !std::isfinite(Size.y) || Size.x < 0 || Size.y < 0) return false;
		if (Draw == EMonaBrushDraw::None || Draw == EMonaBrushDraw::Solid) return !Image;
		if (Draw != EMonaBrushDraw::Image && Draw != EMonaBrushDraw::Box) return false;
		return Size.x > 0 && Size.y > 0 && HasArea(UV)
			&& UV.Min.x >= 0 && UV.Min.y >= 0 && UV.Max.x <= 1 && UV.Max.y <= 1
			&& Margin.Left >= 0 && Margin.Top >= 0 && Margin.Right >= 0 && Margin.Bottom >= 0
			&& Margin.Left + Margin.Right <= 1 && Margin.Top + Margin.Bottom <= 1;
	}

	auto FMonaBrush::Paint(FMonaPaintList& Out, FMonaRect Bounds, FMonaRect Clip) const -> void
	{
		if (Draw == EMonaBrushDraw::None || !(Tint >> 24) || !HasArea(Bounds) || !HasArea(Clip) || !IsValid()) return;
		if (Draw == EMonaBrushDraw::Solid)
		{
			Out.push_back({Bounds, Clip, Tint});
			return;
		}
		if (!Image) return;
		if (Draw == EMonaBrushDraw::Image || Margin == FMonaMargin{})
		{
			Out.push_back({.Bounds = Bounds, .Clip = Clip, .Color = Tint, .UV = UV, .Artwork = Image});
			return;
		}

		const auto X = Split(Bounds.Min.x, Bounds.Max.x, Size.x, Margin.Left, Margin.Right);
		const auto Y = Split(Bounds.Min.y, Bounds.Max.y, Size.y, Margin.Top, Margin.Bottom);
		const auto U = Split(UV.Min.x, UV.Max.x, UV.Max.x - UV.Min.x, Margin.Left, Margin.Right);
		const auto V = Split(UV.Min.y, UV.Max.y, UV.Max.y - UV.Min.y, Margin.Top, Margin.Bottom);
		for (int Row = 0; Row < 3; ++Row)
			for (int Col = 0; Col < 3; ++Col)
			{
				if (X[Col] >= X[Col + 1] || Y[Row] >= Y[Row + 1]) continue;
				Out.push_back({.Bounds = {{X[Col], Y[Row]}, {X[Col + 1], Y[Row + 1]}}, .Clip = Clip, .Color = Tint,
					.UV = {{U[Col], V[Row]}, {U[Col + 1], V[Row + 1]}}, .Artwork = Image});
			}
	}

	auto MImage::SetBrush(FMonaBrush Value) -> void
	{
		if (!CanChange() || !Value.IsValid() || Brush == Value) return;
		const bool Resize = Brush.Size != Value.Size;
		Brush = std::move(Value);
		Invalidate(Resize ? EMonaDirty::MeasureLeaf : EMonaDirty::Paint);
	}
}
