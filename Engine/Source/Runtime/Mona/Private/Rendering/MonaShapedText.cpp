#include "Rendering/MonaElementBatcher.h"

#include "Fonts/MonaFontServices.h"

namespace Durin::Mona
{
	auto FMonaElementBatcher::ResolveShapedText(const FMonaDrawElement& Element, FMonaWindowElementList& Out) -> void
	{
		const auto* Text = Element.GetShapedText();
		if (!Text || !Text->Sequence) return;
		const auto& Sequence = Text->Sequence;
		const auto Scale = Text->Scale;
		const auto Origin = Element.Bounds.Min;
		const auto Size = Sequence->Size;
		const float Raster = std::max(1.f, Scale);
		auto Emit = [&](FVector2f Offset, FVector2f Pixels, FVector2f Extent) {
			auto Coverage = Mona::ResolveTextCoverage(Sequence, Scale, Offset, Pixels, Extent);
			if (!Coverage || !Coverage->HasInk()) return;
			const auto Start = Origin + Offset / Raster;
			auto& Tile = Out.emplace_back(Element);
			Tile.Bounds = {Start, Start + Extent};
			Tile.Payload = std::move(Coverage);
		};

		constexpr uint32 MaxWidth = 4096, MaxHeight = 1024;
		const FVector2f Pixels{std::ceil(Size.x * Raster), std::ceil(Size.y * Raster)};
		if (Pixels.x <= MaxWidth && Pixels.y <= MaxHeight)
			return Emit({}, Pixels, Size);

		// Rasterize the original layout at integer device offsets. Round outwards
		// and include a filtering margin without ever allocating the full run.
		const auto Inverse = Element.Transform.Inverse();
		if (!Inverse || Element.Clip.Min.x >= Element.Clip.Max.x || Element.Clip.Min.y >= Element.Clip.Max.y) return;
		const auto Clip = Inverse->BoundsOf(Element.Clip);
		if (Clip.Min.x >= Clip.Max.x || Clip.Min.y >= Clip.Max.y) return;
		const auto Min = (Clip.Min - Origin) * Raster;
		const auto Max = (Clip.Max - Origin) * Raster;
		const float Left = std::max(0.f, std::floor(Min.x) - 1);
		const float Top = std::max(0.f, std::floor(Min.y) - 1);
		const float Right = std::min(Pixels.x, std::ceil(Max.x) + 1);
		const float Bottom = std::min(Pixels.y, std::ceil(Max.y) + 1);
		// Only the visible span needs to fit the renderer's pixel coordinates.
		const float Width = Right - Left, Height = Bottom - Top;
		if (!(Width > 0 && Width < float(UINT32_MAX) && Height > 0 && Height < float(UINT32_MAX))) return;
		for (uint64 Y = 0; Y < uint32(Height); Y += MaxHeight)
			for (uint64 X = 0; X < uint32(Width); X += MaxWidth)
			{
				const FVector2f Tile{std::min(float(MaxWidth), Width - float(X)), std::min(float(MaxHeight), Height - float(Y))};
				Emit({Left + float(X), Top + float(Y)}, Tile, Tile / Raster);
			}
	}
}
