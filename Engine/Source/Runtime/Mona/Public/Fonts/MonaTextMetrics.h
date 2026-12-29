#pragma once

#include "CoreMinimal.h"
#include "Math/Vector.h"
#include "MonaAPI.h"

namespace Durin
{
	struct FMonaTextLayout;
	struct FMonaTextStyle;
}

namespace Durin::Mona
{
	// Ordered by UTF-8 byte. Leading and trailing are the visual edges of the
	// preceding cluster. Advance is cumulative even when a run reads right to left.
	struct FCaretStop
	{
		size_t Byte;
		float Leading, Trailing, Advance;
	};
	// At a bidi boundary the leading edge of the next cluster may be far
	// from the trailing edge of the previous one at the same byte offset.
	struct FTextLocation
	{
		size_t Byte = 0;
		bool Leading = false;
	};
	struct FTextSpan { float Left, Right; };

	struct FTextLine
	{
		std::shared_ptr<const FMonaTextLayout> Run;
		std::vector<FCaretStop> Stops;
		FVector2f Size{};
		size_t Begin = 0;
		float Top = 0;

		MONA_API auto Shape(const std::string& Text, const FMonaTextStyle& Style, float Scale) -> void;
		MONA_API auto Stop(size_t Byte) const -> std::vector<FCaretStop>::const_iterator;
		MONA_API auto HitTest(float X) const -> FTextLocation;
		MONA_API auto MoveVisual(FTextLocation From, bool Right) const -> FTextLocation;
		MONA_API auto Caret(FTextLocation Location) const -> float;
	};

	MONA_API auto SelectionSpans(std::span<const FCaretStop> Stops, size_t First, size_t Last) -> std::vector<FTextSpan>;
	MONA_API auto ToUTF16(std::string_view Text, size_t Byte) -> size_t;
	MONA_API auto FromUTF16(std::string_view Text, size_t Offset) -> size_t;

	struct FTextLayout
	{
		std::vector<FTextLine> Lines;
		FVector2f Size{};
		MONA_API auto Reflow(const std::string& Text, const FMonaTextStyle& Style, float Scale, float Width = 0) -> void;
		MONA_API auto HitTest(FVector2f Point) const -> FTextLocation;
		MONA_API auto GetLocationAt(FTextLocation Location) const -> FVector2f;
	};
}
