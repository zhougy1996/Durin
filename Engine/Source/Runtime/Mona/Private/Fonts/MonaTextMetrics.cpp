#include "Fonts/MonaTextMetrics.h"
#include "Fonts/MonaFontServices.h"
#include "Styling/MonaStyle.h"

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

	auto FTextLine::Shape(const std::string& Text, const FMonaTextStyle& Style, float Scale) -> void
	{
		Run = FMonaFontServices::Shape(Text, Style, Scale, &Stops);
		if (Stops.empty() || Stops.back().Byte != Text.size())
		{
			Stops = {{0, 0, 0, 0}};
			for (size_t I = 0; I < Text.size();)
			{
				I = NextScalar(Text, I);
				const float X = Stops.back().Trailing, End = X + Style.FontSize * .6f;
				Stops.push_back({I, X, End, End});
			}
		}
		Size = Run ? Run->Size : FVector2f{Stops.back().Advance, Style.FontSize};
	}

	auto FTextLine::Stop(size_t Byte) const -> std::vector<FCaretStop>::const_iterator
	{
		const auto It = std::ranges::lower_bound(Stops, Byte, {}, &FCaretStop::Byte);
		return It == Stops.end() ? std::prev(It) : It;
	}

	auto FTextLine::Caret(FTextLocation Location) const -> float
	{
		if (Stops.empty()) return 0;
		const auto It = Stop(Location.Byte);
		if (Location.Leading && std::next(It) != Stops.end()) return std::next(It)->Leading;
		return It->Trailing;
	}

	auto FTextLine::HitTest(float X) const -> FTextLocation
	{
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

	auto FTextLine::MoveVisual(FTextLocation From, bool Right) const -> FTextLocation
	{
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

	auto SelectionSpans(std::span<const FCaretStop> Stops, size_t First, size_t Last) -> std::vector<FTextSpan>
	{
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

	auto FTextLayout::Reflow(const std::string& Text, const FMonaTextStyle& Style, float Scale, float Width) -> void
	{
		Lines.clear();
		Size = {};
		auto Append = [&](size_t Begin, FTextLine Line) {
			Line.Begin = Begin;
			Line.Top = Size.y;
			Size.x = std::max(Size.x, Line.Size.x);
			Size.y += Line.Size.y;
			Lines.push_back(std::move(Line));
		};
		for (size_t Begin = 0;;)
		{
			const auto End = Text.find_first_of("\r\n", Begin);
			const auto Paragraph = Text.substr(Begin, End - Begin);
			FTextLine Full;
			Full.Shape(Paragraph, Style, Scale);
			size_t Start = 0;
			const auto& Stops = Full.Stops;
			if (Width > 0)
			{
				for (size_t I = 1; I < Stops.size(); ++I)
				{
					if (I == Start + 1 || Stops[I].Advance - Stops[Start].Advance <= Width) continue;
					FTextLine Part;
					Part.Shape(Paragraph.substr(Stops[Start].Byte, Stops[I - 1].Byte - Stops[Start].Byte), Style, Scale);
					Append(Begin + Stops[Start].Byte, std::move(Part));
					Start = I - 1;
				}
			}
			const auto Offset = Stops[Start].Byte;
			if (Start) Full.Shape(Paragraph.substr(Offset), Style, Scale);
			Append(Begin + Offset, std::move(Full));
			if (End == std::string::npos) break;
			Begin = End + 1;
			if (Text[End] == '\r' && Begin < Text.size() && Text[Begin] == '\n') ++Begin;
		}
	}

	auto FTextLayout::HitTest(FVector2f Point) const -> FTextLocation
	{
		for (const auto& Line : Lines)
		{
			if (Point.y >= Line.Top + Line.Size.y && &Line != &Lines.back()) continue;
			auto Location = Line.HitTest(Point.x);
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
			if (Previous.Begin + Previous.Stops.back().Byte == It->Begin) --It;
		}
		Location.Byte -= It->Begin;
		return {It->Caret(Location), It->Top};
	}
}
