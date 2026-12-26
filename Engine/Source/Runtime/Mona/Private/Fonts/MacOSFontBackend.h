#pragma once

#include "CoreMinimal.h"
#include "Fonts/MonaFontServices.h"
#include "Styling/MonaStyle.h"
#include <CoreText/CoreText.h>

namespace Durin::Mona
{
	namespace
	{
		template<typename T>
		auto AdoptCF(T Value)
		{
			return std::unique_ptr<std::remove_pointer_t<T>, decltype(&CFRelease)>(Value, CFRelease);
		}

		auto MakeString(std::string_view Text)
		{
			return AdoptCF(CFStringCreateWithBytes(nullptr, reinterpret_cast<const UInt8*>(Text.data()),
				Text.size(), kCFStringEncodingUTF8, false));
		}

		auto ShapeMacOSText(const std::string& Text, const FMonaTextStyle& Style, float Scale,
			std::vector<FCaretStop>* Stops) -> std::shared_ptr<const FMonaTextLayout>
		{
			if (!Style.IsValid() || !std::isfinite(Scale) || Scale <= 0) return {};
			const auto Content = MakeString(Text);
			const auto Family = MakeString(Style.Family);
			if (!Content || !Family) return {};
			auto Font = AdoptCF(Style.Family == "Segoe UI" || Style.Family.empty()
				? CTFontCreateUIFontForLanguage(kCTFontUIFontSystem, Style.FontSize, nullptr)
				: CTFontCreateWithName(Family.get(), Style.FontSize, nullptr));
			if (!Font) return {};
			if (Style.Weight >= 600)
			{
				auto Bold = AdoptCF(CTFontCreateCopyWithSymbolicTraits(Font.get(), 0, nullptr, kCTFontBoldTrait, kCTFontBoldTrait));
				if (Bold) Font = std::move(Bold);
			}
			const auto Attributed = AdoptCF(CFAttributedStringCreateMutable(nullptr, 0));
			CFAttributedStringReplaceString(Attributed.get(), CFRangeMake(0, 0), Content.get());
			const auto Length = CFStringGetLength(Content.get());
			CFAttributedStringSetAttribute(Attributed.get(), CFRangeMake(0, Length), kCTFontAttributeName, Font.get());
			const auto Line = AdoptCF(CTLineCreateWithAttributedString(Attributed.get()));
			if (!Line) return {};
			CGFloat Ascent = 0, Descent = 0, Leading = 0;
			const double Width = CTLineGetTypographicBounds(Line.get(), &Ascent, &Descent, &Leading);
			auto Ink = CTLineGetBoundsWithOptions(Line.get(), kCTLineBoundsUseGlyphPathBounds);
			if (CGRectIsNull(Ink)) Ink = CGRectZero;
			const double Left = std::ceil(std::max(0., -CGRectGetMinX(Ink)));
			const double Baseline = std::max(Style.LineHeight ? Style.Baseline : Ascent, CGRectGetMaxY(Ink));
			const double Height = std::max(Style.LineHeight ? Style.LineHeight : Ascent + Descent + Leading,
				Baseline - CGRectGetMinY(Ink));
			auto Result = std::make_shared<FMonaTextLayout>();
			Result->Size = {std::clamp(float(std::ceil(Left + std::max(Width, CGRectGetMaxX(Ink)))), 1.f, 4096.f),
				std::clamp(float(std::ceil(Height)), 1.f, 1024.f)};
			Result->Scale = Scale;
			const float Raster = Scale > 1 && Result->Size.x * Scale <= 4096 && Result->Size.y * Scale <= 1024 ? Scale : 1;
			Result->PixelSize = {std::ceil(Result->Size.x * Raster), std::ceil(Result->Size.y * Raster)};
			auto Mask = std::make_shared<FMonaTextMask>();
			Mask->Width = static_cast<uint32>(Result->PixelSize.x);
			Mask->Height = static_cast<uint32>(Result->PixelSize.y);
			Mask->Pixels.resize(Mask->Width * Mask->Height);
			const auto Context = AdoptCF(CGBitmapContextCreate(Mask->Pixels.data(), Mask->Width, Mask->Height,
				8, Mask->Width, nullptr, kCGImageAlphaOnly));
			if (!Context) return {};
			CGContextScaleCTM(Context.get(), Raster, Raster);
			CGContextSetTextPosition(Context.get(), Left, Mask->Height / Raster - Baseline);
			CTLineDraw(Line.get(), Context.get());
			Result->Mask = std::move(Mask);
			if (Stops)
			{
				// Core Text uses UTF-16 indices. Editing operates on UTF-8 grapheme boundaries.
				size_t Byte = 0;
				for (CFIndex Index = 0;;)
				{
					Stops->push_back({Byte, float(Left + CTLineGetOffsetForStringIndex(Line.get(), Index, nullptr))});
					if (Index == Length) break;
					const auto Cluster = CFStringGetRangeOfComposedCharactersAtIndex(Content.get(), Index);
					CFIndex Bytes = 0;
					CFStringGetBytes(Content.get(), Cluster, kCFStringEncodingUTF8, 0, false, nullptr, 0, &Bytes);
					Byte += Bytes;
					Index += Cluster.length;
				}
			}
			return Result;
		}
	}
}
