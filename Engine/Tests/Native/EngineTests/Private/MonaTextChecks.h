#pragma once

#include "Rendering/MonaDrawElements.h"
#include "Rendering/MonaElementBatcher.h"
#include "gtest/gtest.h"

namespace Durin::Tests
{
	// Read untinted text in raster coordinates before clipping. Ignore atlas padding,
	// allocation order and the batcher's choice of direct or composed submission.
	inline auto TextCoverage(const FMonaWindowElementList& Elements) -> std::shared_ptr<const FMonaTextMask>
	{
		FMonaWindowElementList Paint;
		for (const auto& Element : Elements)
		{
			if (Element.GetShapedText()) Mona::FMonaElementBatcher::ResolveShapedText(Element, Paint);
			else if (Element.GetText()) Paint.push_back(Element);
		}
		auto Result = std::make_shared<FMonaTextMask>();
		FVector2f Origin{std::numeric_limits<float>::max(), std::numeric_limits<float>::max()};
		for (const auto& Box : Paint)
		{
			if (!Box.GetText()) continue;
			Origin.x = std::min(Origin.x, Box.Bounds.Min.x);
			Origin.y = std::min(Origin.y, Box.Bounds.Min.y);
		}
		auto Offset = [&](const auto& Box) {
			const auto& Run = *Box.GetText();
			return (Box.Bounds.Min - Origin) * (Run.Size == Run.PixelSize ? 1.f : Run.Scale);
		};
		for (const auto& Box : Paint)
		{
			if (const auto& Run = Box.GetText())
			{
				const auto End = Offset(Box) + Run->PixelSize;
				Result->Width = std::max(Result->Width, uint32(std::round(End.x)));
				Result->Height = std::max(Result->Height, uint32(std::round(End.y)));
			}
		}
		EXPECT_GT(Result->Width, 0u);
		Result->Pixels.resize(size_t(Result->Width) * Result->Height);
		for (const auto& Box : Paint)
		{
			const auto& Run = Box.GetText();
			if (!Run) continue;
			const auto Start = Offset(Box);
			auto Blit = [&](const FMonaTextMask& Source, FVector2f Min, FVector2f Size, FVector2f UV) {
				const uint32 X = uint32(std::round(Start.x + Min.x)), Y = uint32(std::round(Start.y + Min.y));
				const uint32 U = uint32(std::round(UV.x * Source.Width)), V = uint32(std::round(UV.y * Source.Height));
				ASSERT_LE(X + uint32(Size.x), Result->Width);
				ASSERT_LE(Y + uint32(Size.y), Result->Height);
				ASSERT_LE(U + uint32(Size.x), Source.Width);
				ASSERT_LE(V + uint32(Size.y), Source.Height);
				for (uint32 Row = 0; Row < uint32(Size.y); ++Row)
					for (uint32 Col = 0; Col < uint32(Size.x); ++Col)
					{
						const auto Alpha = Source.Pixels[(V + Row) * Source.Width + U + Col];
						auto& Dest = Result->Pixels[(Y + Row) * Result->Width + X + Col];
						Dest = uint8(255 - ((255 - Alpha) * (255 - Dest) + 127) / 255);
					}
			};
			if (Run->Mask) Blit(*Run->Mask, {}, Run->PixelSize, {});
			for (const auto& Span : Run->PageRuns)
				for (const auto& Glyph : Span.Glyphs)
					Blit(*Span.Page, Glyph.Bounds.Min, Glyph.Bounds.Max - Glyph.Bounds.Min, Glyph.UV.Min);
		}
		return Result;
	}
}
