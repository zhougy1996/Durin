#pragma once

#include "CoreMinimal.h"
#include "Styling/MonaTextStyle.h"
#include "Fonts/FontFormatCache.h"
#include "Fonts/MonaTextMetrics.h"
#include "Rendering/MonaDrawElements.h"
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

		struct FMacOSTextRun final : FShapedGlyphSequence
		{
			struct FLine
			{
				decltype(AdoptCF(CTLineRef{})) Run;
				double Baseline, Bottom;
			};
			std::vector<FLine> Lines;
			double Left = 0;

			auto BuildCaretStops() const -> void override;
		};

		auto FMacOSTextRun::BuildCaretStops() const -> void
		{
			if (Lines.size() != 1) return;
			const auto Content = MakeString(Source);
			if (!Content) return;
			const auto Length = CFStringGetLength(Content.get());
			// Core Text uses UTF-16 indices. Editing operates on UTF-8 grapheme boundaries.
			size_t Byte = 0;
			Clusters.push_back({0, float(Left), float(Left), 0});
			const auto& Line = Lines.front().Run;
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
				if (!Index) Clusters.front().Leading = Clusters.front().Trailing = A;
				Clusters.push_back({Byte, A, B, Clusters.back().Advance + std::abs(B - A)});
				Index += Cluster.length;
			}
		}

		class FMacOSFontBackend
		{
			TFontFormatCache<decltype(AdoptCF(CTFontRef{}))> Formats;

			auto ResolveFont(const FMonaTextStyle& Style) -> CTFontRef
			{
				if (const auto* Cached = Formats.Find(Style)) return Cached->get();
				const auto Family = MakeString(Style.Family);
				if (!Family) return nullptr;
				auto Font = AdoptCF(Style.Family == "Segoe UI" || Style.Family.empty()
					? CTFontCreateUIFontForLanguage(kCTFontUIFontSystem, Style.FontSize, nullptr)
					: CTFontCreateWithName(Family.get(), Style.FontSize, nullptr));
				if (!Font) return nullptr;
				if (Style.Weight >= 600)
				{
					auto Bold = AdoptCF(CTFontCreateCopyWithSymbolicTraits(Font.get(), 0, nullptr, kCTFontBoldTrait, kCTFontBoldTrait));
					if (Bold) Font = std::move(Bold);
				}
				return Formats.Add(Style, std::move(Font)).get();
			}

		public:
			auto Rasterize(const FMacOSTextRun& Sequence, float Raster, FVector2f PixelOffset, FMonaTextLayout& Out) const -> bool
			{
				auto Mask = std::make_shared<FMonaTextMask>();
				Mask->Width = static_cast<uint32>(Out.PixelSize.x);
				Mask->Height = static_cast<uint32>(Out.PixelSize.y);
				Mask->Pixels.resize(Mask->Width * Mask->Height);
				const auto Context = AdoptCF(CGBitmapContextCreate(Mask->Pixels.data(), Mask->Width, Mask->Height,
					8, Mask->Width, nullptr, kCGImageAlphaOnly));
				if (!Context) return false;
				CGContextTranslateCTM(Context.get(), -PixelOffset.x, PixelOffset.y);
				CGContextScaleCTM(Context.get(), Raster, Raster);
				const double Top = PixelOffset.y / Raster;
				const double Bottom = (PixelOffset.y + Mask->Height) / Raster;
				const auto& Lines = Sequence.Lines;
				auto Line = std::ranges::upper_bound(Lines, Top, {}, &FMacOSTextRun::FLine::Bottom);
				for (; Line != Lines.end(); ++Line)
				{
					CGContextSetTextPosition(Context.get(), Sequence.Left, Mask->Height / Raster - Line->Baseline);
					CTLineDraw(Line->Run.get(), Context.get());
					if (Line->Bottom >= Bottom) break;
				}
				Out.Mask = std::move(Mask);
				return true;
			}

			auto IsReady() const -> bool { return true; }
			auto Shape(std::string_view Text, const FMonaTextStyle& Style) -> std::shared_ptr<FShapedGlyphSequence>;
		};

		auto FMacOSFontBackend::Shape(std::string_view Text, const FMonaTextStyle& Style) -> std::shared_ptr<FShapedGlyphSequence>
		{
			if (!Style.IsValid()) return {};
			const auto Content = MakeString(Text);
			const auto Font = ResolveFont(Style);
			if (!Content || !Font) return {};
			const auto Attributed = AdoptCF(CFAttributedStringCreateMutable(nullptr, 0));
			if (!Attributed) return {};
			CFAttributedStringReplaceString(Attributed.get(), CFRangeMake(0, 0), Content.get());
			const auto Length = CFStringGetLength(Content.get());
			CFAttributedStringSetAttribute(Attributed.get(), CFRangeMake(0, Length), kCTFontAttributeName, Font);
			// CTLine draws one baseline. Wrapped labels supply explicit line breaks,
			// while caret queries always measure a single editable line.
			auto MakeLine = [&](CFRange Range) {
				if (Range.length == Length) return AdoptCF(CTLineCreateWithAttributedString(Attributed.get()));
				const auto Part = AdoptCF(CFAttributedStringCreateWithSubstring(nullptr, Attributed.get(), Range));
				return AdoptCF(Part ? CTLineCreateWithAttributedString(Part.get()) : nullptr);
			};
			const bool Multiline = Text.find('\n') != std::string::npos;
			auto Next = [&](CFIndex Start) {
				CFRange Break{};
				if (Multiline && CFStringFindWithOptions(Content.get(), CFSTR("\n"), CFRangeMake(Start, Length - Start), 0, &Break))
					return Break.location;
				return Length;
			};
			auto Result = std::make_shared<FMacOSTextRun>();
			auto& Left = Result->Left;
			double Width = 0, Height = 0;
			CGRect Bounds = CGRectNull;
			auto Measure = [&](CTLineRef Run) {
				CGFloat Ascent = 0, Descent = 0, Leading = 0;
				const double Advance = CTLineGetTypographicBounds(Run, &Ascent, &Descent, &Leading);
				auto Ink = CTLineGetBoundsWithOptions(Run, kCTLineBoundsUseGlyphPathBounds);
				if (CGRectIsNull(Ink)) Ink = CGRectZero;
				Left = std::max(Left, std::ceil(-CGRectGetMinX(Ink)));
				Width = std::max({Width, Advance, CGRectGetMaxX(Ink)});
				const double Baseline = std::max(Style.LineHeight ? Style.Baseline : Ascent, CGRectGetMaxY(Ink));
				const double Offset = Height + Baseline;
				Result->Advance = std::max(Result->Advance, float(Advance));
				Bounds = CGRectUnion(Bounds, CGRectMake(CGRectGetMinX(Ink), Offset - CGRectGetMaxY(Ink),
					CGRectGetWidth(Ink), CGRectGetHeight(Ink)));
				const double LineHeight = Style.LineHeight ? Style.LineHeight : Ascent + Descent + Leading;
				Height += std::ceil(std::max(LineHeight > 0 ? LineHeight : Style.FontSize, Baseline - CGRectGetMinY(Ink)));
				return Offset;
			};
			auto End = Next(0);
			auto First = MakeLine(CFRangeMake(0, End));
			if (!First) return {};
			const double Baseline = Measure(First.get());
			Result->Baseline = float(Baseline);
			Result->Lines.push_back({std::move(First), Baseline, Height});
			while (End < Length)
			{
				const auto Start = End + 1;
				End = Next(Start);
				auto Run = MakeLine(CFRangeMake(Start, End - Start));
				if (!Run) return {};
				const auto Offset = Measure(Run.get());
				Result->Lines.push_back({std::move(Run), Offset, Height});
			}
			Result->InkMin = {float(Left + CGRectGetMinX(Bounds)), float(CGRectGetMinY(Bounds))};
			Result->InkMax = {float(Left + CGRectGetMaxX(Bounds)), float(CGRectGetMaxY(Bounds))};
			Result->Size = {std::max(float(std::ceil(Left + Width)), 1.f),
				std::max(float(std::ceil(Height)), 1.f)};
			return Result;
		}
	}
}
