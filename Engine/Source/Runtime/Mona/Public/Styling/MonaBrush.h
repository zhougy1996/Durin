#pragma once

#include "CoreMinimal.h"
#include "MonaAPI.h"
#include "Widgets/MWidget.h"

namespace Durin
{
	enum class EMonaBrushDraw { None, Solid, Image, Box };

	struct FMonaBrush
	{
		EMonaBrushDraw Draw = EMonaBrushDraw::None;
		uint32 Tint = 0xffffffff; // 0xAABBGGRR, multiplied by the sampled RGBA channels.
		std::shared_ptr<const FMonaImageData> Image;
		FVector2f Size{}; // Logical extent of the selected region.
		FMonaRect UV{{0, 0}, {1, 1}};
		FMonaMargin Margin{};

		static auto Solid(uint32 Color, FVector2f Size = {}) -> FMonaBrush
		{
			return {.Draw = EMonaBrushDraw::Solid, .Tint = Color, .Size = Size};
		}
		auto PaintLeft(FMonaPaintList& Out, FMonaRect Bounds, FMonaRect Clip) const -> void
		{
			Bounds.Max.x = std::min(Bounds.Max.x, Bounds.Min.x + Size.x);
			Paint(Out, Bounds, Clip);
		}
		auto PaintBottom(FMonaPaintList& Out, FMonaRect Bounds, FMonaRect Clip) const -> void
		{
			Bounds.Min.y = std::max(Bounds.Min.y, Bounds.Max.y - Size.y);
			Paint(Out, Bounds, Clip);
		}
		auto operator==(const FMonaBrush&) const -> bool = default;
		MONA_API auto IsValid() const -> bool;
		MONA_API auto Paint(FMonaPaintList& Out, FMonaRect Bounds, FMonaRect Clip) const -> void;
	};

	class MImage final : public MLeafWidget
	{
	public:
		explicit MImage(FMonaBrush Value = {}) { SetBrush(std::move(Value)); }
		MONA_API auto SetBrush(FMonaBrush Value) -> void;

	protected:
		auto ComputeDesiredSize() const -> FVector2f override { return Brush.Size; }
		auto OnPaint(FMonaPaintList& Out, FMonaRect Bounds, FMonaRect Clip) const -> void override
		{
			Brush.Paint(Out, Bounds, Clip);
		}

	private:
		FMonaBrush Brush;
	};
}
