#pragma once

#include "SceneView.h"

namespace Durin
{
	// A click selects the center of the displayed pixel in the unscaled source rectangle.
	inline auto GetBufferVisualizationPixel(FSceneViewRect Display, FSceneViewRect Source, FIntPoint Mouse,
		uint32 Border = 0, uint32 LabelHeight = 0) -> std::optional<FIntPoint>
	{
		if (Mouse.x < 0 || Mouse.y < 0 || !Source.Width || !Source.Height) return {};
		const uint32 X = uint32(Mouse.x) - Display.X, Y = uint32(Mouse.y) - Display.Y;
		if (X >= Display.Width || Y >= Display.Height || X < Border || Y < Border ||
			Display.Width - X <= Border || Display.Height - Y <= std::max(Border, LabelHeight)) return {};
		return FIntPoint{int32((2ull * X + 1) * Source.Width / (2ull * Display.Width)),
			int32((2ull * Y + 1) * Source.Height / (2ull * Display.Height))};
	}

	// Partition using shared edges so odd extents have neither cracks nor overlap.
	inline auto GetBufferVisualizationTileRect(FSceneViewRect Rect, size_t Slot) -> FSceneViewRect
	{
		if (Slot >= 16) return {};
		const uint32 X = Slot % 4, Y = Slot / 4;
		const uint32 Left = X * Rect.Width / 4, Top = Y * Rect.Height / 4;
		return {Rect.X + Left, Rect.Y + Top,
			(X + 1) * Rect.Width / 4 - Left, (Y + 1) * Rect.Height / 4 - Top};
	}
}
