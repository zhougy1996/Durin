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
			// CTLine draws one baseline. Wrapped labels supply explicit line breaks,
			// while caret queries always measure a single editable line.
			auto MakeLine = [&](CFRange Range) {
				if (Range.length == Length) return AdoptCF(CTLineCreateWithAttributedString(Attributed.get()));
				const auto Part = AdoptCF(CFAttributedStringCreateWithSubstring(nullptr, Attributed.get(), Range));
				return AdoptCF(CTLineCreateWithAttributedString(Part.get()));
			};
			const bool Multiline = !Stops && Text.find('\n') != std::string::npos;
			auto Next = [&](CFIndex Start) {
				CFRange Break{};
				if (Multiline && CFStringFindWithOptions(Content.get(), CFSTR("\n"), CFRangeMake(Start, Length - Start), 0, &Break))
					return Break.location;
				return Length;
			};
			double Left = 0, Width = 0, Height = 0;
			auto Measure = [&](CTLineRef Run) {
				CGFloat Ascent = 0, Descent = 0, Leading = 0;
				const double Advance = CTLineGetTypographicBounds(Run, &Ascent, &Descent, &Leading);
				auto Ink = CTLineGetBoundsWithOptions(Run, kCTLineBoundsUseGlyphPathBounds);
				if (CGRectIsNull(Ink)) Ink = CGRectZero;
				Left = std::max(Left, std::ceil(-CGRectGetMinX(Ink)));
				Width = std::max({Width, Advance, CGRectGetMaxX(Ink)});
				const double Baseline = std::max(Style.LineHeight ? Style.Baseline : Ascent, CGRectGetMaxY(Ink));
				const double Offset = Height + Baseline;
				const double LineHeight = Style.LineHeight ? Style.LineHeight : Ascent + Descent + Leading;
				Height += std::ceil(std::max(LineHeight > 0 ? LineHeight : Style.FontSize, Baseline - CGRectGetMinY(Ink)));
				return Offset;
			};
			auto End = Next(0);
			const auto Line = MakeLine(CFRangeMake(0, End));
			if (!Line) return {};
			const double Baseline = Measure(Line.get());
			using FLine = std::remove_const_t<decltype(Line)>;
			std::vector<std::pair<FLine, double>> Remaining;
			while (End < Length && Height < 1024)
			{
				const auto Start = End + 1;
				End = Next(Start);
				auto Run = MakeLine(CFRangeMake(Start, End - Start));
				if (!Run) return {};
				const auto Offset = Measure(Run.get());
				Remaining.emplace_back(std::move(Run), Offset);
			}
			auto Result = std::make_shared<FMonaTextLayout>();
			Result->Size = {std::clamp(float(std::ceil(Left + Width)), 1.f, 4096.f),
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
			for (const auto& [Run, Offset] : Remaining)
			{
				CGContextSetTextPosition(Context.get(), Left, Mask->Height / Raster - Offset);
				CTLineDraw(Run.get(), Context.get());
			}
			Result->Mask = std::move(Mask);
			if (Stops)
			{
				// Core Text uses UTF-16 indices. Editing operates on UTF-8 grapheme boundaries.
				size_t Byte = 0;
				Stops->push_back({0, float(Left), float(Left), 0});
				const auto Runs = CTLineGetGlyphRuns(Line.get());
				for (CFIndex Index = 0; Index < Length;)
				{
					const auto Cluster = CFStringGetRangeOfComposedCharactersAtIndex(Content.get(), Index);
					CFIndex Bytes = 0;
					CFStringGetBytes(Content.get(), Cluster, kCFStringEncodingUTF8, 0, false, nullptr, 0, &Bytes);
					Byte += Bytes;
					bool RTL = false;
					for (CFIndex I = 0; I < CFArrayGetCount(Runs); ++I)
					{
						const auto Run = static_cast<CTRunRef>(CFArrayGetValueAtIndex(Runs, I));
						const auto Range = CTRunGetStringRange(Run);
						if (Index < Range.location || Index >= Range.location + Range.length) continue;
						RTL = (CTRunGetStatus(Run) & kCTRunStatusRightToLeft) != 0;
						break;
					}
					CGFloat AltStart = 0, AltEnd = 0;
					const CGFloat Start = CTLineGetOffsetForStringIndex(Line.get(), Index, &AltStart);
					const CGFloat End = CTLineGetOffsetForStringIndex(Line.get(), Index + Cluster.length, &AltEnd);
					// Resolve the two possible offsets at a direction boundary using
					// the shortest interval with this run's direction.
					float A = Left + Start, B = Left + End;
					CGFloat Best = std::numeric_limits<CGFloat>::max();
					for (auto From : {Start, AltStart})
						for (auto To : {End, AltEnd})
						{
							const auto Advance = RTL ? From - To : To - From;
							if (Advance <= 0 || Advance >= Best) continue;
							A = Left + From;
							B = Left + To;
							Best = Advance;
						}
					if (!Index) Stops->front().Leading = Stops->front().Trailing = A;
					Stops->push_back({Byte, A, B, Stops->back().Advance + std::abs(B - A)});
					Index += Cluster.length;
				}
			}
			return Result;
		}
	}
}
