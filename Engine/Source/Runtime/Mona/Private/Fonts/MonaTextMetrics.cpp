#include "Fonts/MonaTextMetrics.h"
#include "Styling/MonaTextStyle.h"

namespace Durin::Mona
{
	static auto NextScalar(std::string_view Text, size_t Byte) -> size_t
	{
		do { ++Byte; } while (Byte < Text.size() && (Text[Byte] & 0xc0) == 0x80);
		return Byte;
	}

	auto ToUTF16(std::string_view Text, size_t Byte) -> size_t
	{
		size_t Units = 0;
		for (size_t I = 0; I < std::min(Text.size(), Byte); I = NextScalar(Text, I))
			Units += static_cast<uint8>(Text[I]) >= 0xf0 ? 2 : 1;
		return Units;
	}

	auto FromUTF16(std::string_view Text, size_t Offset) -> size_t
	{
		size_t Byte = 0;
		while (Byte < Text.size() && Offset)
		{
			const size_t Units = static_cast<uint8>(Text[Byte]) >= 0xf0 ? 2 : 1;
			if (Offset < Units) break;
			Offset -= Units;
			Byte = NextScalar(Text, Byte);
		}
		return Byte;
	}

	auto FTextLine::Shape(std::string_view Text, const FMonaTextStyle& Style) -> void
	{
		Run = ShapeText(Text, Style);
		if (Run) return;

		// Editing still needs valid UTF-8 boundaries if the font provider is unavailable.
		struct FFallbackLine final : FShapedGlyphSequence
		{
			FFallbackLine(std::string_view Text, float Em)
			{
				Source = Text;
				Size.y = Em;
				Advance = Size.x = GetCaretStops().back().Advance;
			}
			auto BuildCaretStops() const -> void override {}
		};
		Run = std::make_shared<FFallbackLine>(Text, Style.FontSize);
	}

	auto FShapedGlyphSequence::GetCaretStops() const -> const std::vector<FCaretStop>&
	{
		if (!Clusters.empty()) return Clusters;
		BuildCaretStops();
		if (Clusters.empty() || Clusters.back().Byte != Source.size())
		{
			Clusters = {{0, 0, 0, 0}};
			for (size_t I = 0; I < Source.size();)
			{
				I = NextScalar(Source, I);
				const float X = Clusters.back().Trailing, End = X + Size.y * .6f;
				Clusters.push_back({I, X, End, End});
			}
		}
		return Clusters;
	}

	auto FShapedGlyphSequence::Stop(size_t Byte) const -> std::vector<FCaretStop>::const_iterator
	{
		const auto& Stops = GetCaretStops();
		const auto It = std::ranges::lower_bound(Stops, Byte, {}, &FCaretStop::Byte);
		return It == Stops.end() ? std::prev(It) : It;
	}

	auto FShapedGlyphSequence::GetMeasuredWidth(size_t Begin, size_t End) const -> std::optional<float>
	{
		if (Begin > End || End > Source.size()) return {};
		if (!Begin && End == Source.size()) return Advance;
		const auto First = Stop(Begin), Last = Stop(End);
		if (First->Byte != Begin || Last->Byte != End) return {};
		return Last->Advance - First->Advance;
	}

	auto FShapedGlyphSequence::Caret(FTextLocation Location) const -> float
	{
		const auto& Stops = GetCaretStops();
		const auto It = Stop(Location.Byte);
		if (Location.Leading && std::next(It) != Stops.end()) return std::next(It)->Leading;
		return It->Trailing;
	}

	auto FShapedGlyphSequence::HitTest(float X) const -> FTextLocation
	{
		const auto& Stops = GetCaretStops();
		float Best = std::numeric_limits<float>::max();
		FTextLocation Result;
		for (size_t I = 1; I < Stops.size(); ++I)
		{
			const auto& S = Stops[I];
			const float A = std::abs(S.Leading - X), B = std::abs(S.Trailing - X);
			const bool Inside = (S.Leading - X) * (S.Trailing - X) < 0;
			if (!Inside && std::min(A, B) >= Best) continue;
			Result = A < B ? FTextLocation{Stops[I - 1].Byte, true} : FTextLocation{S.Byte};
			if (Inside) break;
			Best = std::min(A, B);
		}
		return Result;
	}

	auto FShapedGlyphSequence::MoveVisual(FTextLocation From, bool Right) const -> FTextLocation
	{
		const auto& Stops = GetCaretStops();
		const float X = Caret(From);
		float Best = std::numeric_limits<float>::max();
		auto Result = From;
		for (size_t I = 1; I < Stops.size(); ++I)
		{
			const auto& S = Stops[I];
			// Cross the nearest cluster in the requested direction, retaining its affinity.
			const bool Leading = (S.Leading > S.Trailing) == Right;
			const float Edge = Leading ? S.Leading : S.Trailing;
			const float Delta = Right ? Edge - X : X - Edge;
			if (Delta <= .001f || Delta >= Best) continue;
			Best = Delta;
			Result = Leading ? FTextLocation{Stops[I - 1].Byte, true} : FTextLocation{S.Byte};
		}
		return Result;
	}

	auto FShapedGlyphSequence::SelectionSpans(size_t First, size_t Last) const -> std::vector<FTextSpan>
	{
		const auto& Stops = GetCaretStops();
		if (First == Last) return {};
		if (First > Last) std::swap(First, Last);
		std::vector<FTextSpan> Spans;
		for (size_t I = 1; I < Stops.size() && Stops[I - 1].Byte < Last; ++I)
		{
			const auto& S = Stops[I];
			if (S.Byte <= First) continue;
			Spans.push_back({std::min(S.Leading, S.Trailing), std::max(S.Leading, S.Trailing)});
		}
		std::ranges::sort(Spans, {}, &FTextSpan::Left);
		size_t Used = 0;
		for (const auto Span : Spans)
		{
			if (Used && Span.Left <= Spans[Used - 1].Right + .01f)
				Spans[Used - 1].Right = std::max(Spans[Used - 1].Right, Span.Right);
			else Spans[Used++] = Span;
		}
		Spans.resize(Used);
		return Spans;
	}

	auto FTextLayout::Reflow(const std::string& Text, const FMonaTextStyle& Style, float Width) -> void
	{
		Lines.clear();
		Size = {};
		auto Append = [&](size_t Begin, FTextLine Line) {
			Line.Begin = Begin;
			Line.Top = Size.y;
			Size.x = std::max(Size.x, Line.Run->Size.x);
			Size.y += Line.Run->Size.y;
			Lines.push_back(std::move(Line));
		};
		for (size_t Begin = 0;;)
		{
			const auto End = Text.find_first_of("\r\n", Begin);
			const auto Paragraph = std::string_view(Text).substr(Begin, End - Begin);
			FTextLine Full;
			Full.Shape(Paragraph, Style);
			if (!(Width > 0) || Full.Run->Size.x <= Width || Paragraph.empty())
				Append(Begin, std::move(Full));
			else
			{
				const auto& Stops = Full.Run->GetCaretStops();
				for (size_t First = 0; First + 1 < Stops.size();)
				{
					// Measure in paragraph context. Always keep at least one complete cluster.
					size_t Last = First + 1;
					while (Last + 1 < Stops.size() && Stops[Last + 1].Advance - Stops[First].Advance <= Width)
						++Last;

					// Native layouts cannot be sliced into independently drawable glyphs.
					// Reuse a cached line by its exact bytes. Recheck overhang and joining
					// after the new boundary, which can change the width of the final glyph.
					FTextLine Part;
					const auto Start = Stops[First].Byte;
					for (;; --Last)
					{
						if (!First && Last + 1 == Stops.size()) Part.Run = Full.Run;
						else Part.Shape(Paragraph.substr(Start, Stops[Last].Byte - Start), Style);
						if (Last == First + 1 || Part.Run->Size.x <= Width) break;
					}
					Append(Begin + Start, std::move(Part));
					First = Last;
				}
			}
			if (End == std::string::npos) break;
			Begin = End + 1;
			if (Text[End] == '\r' && Begin < Text.size() && Text[Begin] == '\n') ++Begin;
		}
	}

	auto FTextLayout::HitTest(FVector2f Point) const -> FTextLocation
	{
		for (const auto& Line : Lines)
		{
			if (Point.y >= Line.Top + Line.Run->Size.y && &Line != &Lines.back()) continue;
			auto Location = Line.Run->HitTest(Point.x);
			Location.Byte += Line.Begin;
			if (&Line != &Lines.front() && Location.Byte == Line.Begin) Location.Leading = true;
			return Location;
		}
		return {};
	}

	auto FTextLayout::GetLocationAt(FTextLocation Location) const -> FVector2f
	{
		if (Lines.empty()) return {};
		auto It = std::ranges::upper_bound(Lines, Location.Byte, {}, &FTextLine::Begin);
		if (It != Lines.begin()) --It;
		if (It != Lines.begin() && !Location.Leading && It->Begin == Location.Byte)
		{
			const auto& Previous = *std::prev(It);
			if (Previous.Begin + Previous.Run->GetCaretStops().back().Byte == It->Begin) --It;
		}
		Location.Byte -= It->Begin;
		return {It->Run->Caret(Location), It->Top};
	}
}
