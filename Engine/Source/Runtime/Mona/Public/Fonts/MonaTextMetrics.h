#pragma once

#include "CoreMinimal.h"
#include "Math/Vector.h"
#include "MonaAPI.h"

namespace Durin
{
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

	struct FMonaFontContext;

	struct FShapedGlyphSequence;
	using FShapedGlyphSequencePtr = std::shared_ptr<const FShapedGlyphSequence>;
	MONA_API auto ShapeText(std::string_view Text, const FMonaTextStyle& Style) -> FShapedGlyphSequencePtr;

	// Logical text data on the shaping thread. Most labels never need caret positions.
	struct FShapedGlyphSequence
	{
		DURIN_NONCOPYABLE(FShapedGlyphSequence)
		FVector2f Size{}, InkMin{}, InkMax{};
		float Advance = 0, Baseline = 0;

		auto GetSourceText() const -> std::string_view { return Source; }
		// Half-open UTF-8 range. A partial cluster has no independent advance.
		MONA_API auto GetMeasuredWidth(size_t Begin, size_t End) const -> std::optional<float>;
		MONA_API auto IsCurrent() const -> bool;
		MONA_API auto GetCaretStops() const -> const std::vector<FCaretStop>&;
		MONA_API auto Stop(size_t Byte) const -> std::vector<FCaretStop>::const_iterator;
		MONA_API auto HitTest(float X) const -> FTextLocation;
		MONA_API auto MoveVisual(FTextLocation From, bool Right) const -> FTextLocation;
		MONA_API auto Caret(FTextLocation Location) const -> float;
		MONA_API auto SelectionSpans(size_t First, size_t Last) const -> std::vector<FTextSpan>;

	protected:
		FShapedGlyphSequence() = default;
		virtual ~FShapedGlyphSequence() = default;
		std::string Source;
		mutable std::vector<FCaretStop> Clusters;

	private:
		friend MONA_API auto ShapeText(std::string_view, const FMonaTextStyle&) -> FShapedGlyphSequencePtr;
		virtual auto BuildCaretStops() const -> void = 0;
		std::weak_ptr<FMonaFontContext> Owner;
	};

	struct FTextLine
	{
		FShapedGlyphSequencePtr Run;
		size_t Begin = 0;
		float Top = 0;

		MONA_API auto Shape(std::string_view Text, const FMonaTextStyle& Style) -> void;
	};

	MONA_API auto ToUTF16(std::string_view Text, size_t Byte) -> size_t;
	MONA_API auto FromUTF16(std::string_view Text, size_t Offset) -> size_t;

	struct FTextLayout
	{
		std::vector<FTextLine> Lines;
		FVector2f Size{};
		MONA_API auto Reflow(const std::string& Text, const FMonaTextStyle& Style, float Width = 0) -> void;
		MONA_API auto HitTest(FVector2f Point) const -> FTextLocation;
		MONA_API auto GetLocationAt(FTextLocation Location) const -> FVector2f;
	};
}
