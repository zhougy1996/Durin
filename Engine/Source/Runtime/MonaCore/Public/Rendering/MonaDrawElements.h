#pragma once

#include "CoreMinimal.h"
#include "Math/Vector.h"

namespace Durin
{
	struct FMonaRect
	{
		FVector2f Min{};
		FVector2f Max{};
		auto operator==(const FMonaRect&) const -> bool = default;

		auto Contains(FVector2f Point) const -> bool
		{
			return Point.x >= Min.x && Point.y >= Min.y && Point.x < Max.x && Point.y < Max.y;
		}
	};

	class IViewportDisplaySource;

	// Published glyph rectangles are immutable. The atlas appends into unused pixels.
	// Whole-row uploads must exclude concurrent writes to those unused pixels.
	struct FMonaTextMask
	{
		uint32 Width;
		uint32 Height;
		std::vector<uint8> Pixels; // R8 coverage, one byte per pixel.
		mutable std::mutex UploadMutex;
		uint32 Revision = 0;
		uint32 RowStart = 0;
		uint32 RowEnd = 0;
	};

	// The mask is either a complete line or the shared page for the glyph quads.
	struct FMonaTextLayout
	{
		struct FGlyph
		{
			FMonaRect Bounds;
			FMonaRect UV;
		};
		FVector2f Size{}; // Logical layout extent, independent of the target DPI.
		float Scale = 1;
		FVector2f PixelSize{}; // Raster extent and glyph bounds use physical pixels.
		std::shared_ptr<const FMonaTextMask> Mask;
		std::vector<FGlyph> Glyphs;
	};

	// Tightly packed, top-down RGBA8 UNORM with straight alpha. Copy on
	// publication so callers cannot mutate pixels via a retained writable span.
	class FMonaImageData final
	{
	public:
		static auto Create(uint32 Width, uint32 Height, std::span<const uint8> Bytes)
			-> std::shared_ptr<const FMonaImageData>
		{
			if (!Width || !Height || Width > UINT32_MAX / 4 || uint64(Width) * 4 * Height != Bytes.size()) return {};
			return std::shared_ptr<const FMonaImageData>(new FMonaImageData(Width, Height, Bytes));
		}

		const uint32 Width, Height;
		const std::vector<uint8> Pixels;

	private:
		FMonaImageData(uint32 W, uint32 H, std::span<const uint8> Bytes)
			: Width(W), Height(H), Pixels(Bytes.begin(), Bytes.end()) {}
	};

	struct FMonaBoxShape
	{
		float Radius = 0;
		float OutlineWidth = 0;
		uint32 OutlineColor = 0;
		auto IsValid() const -> bool
		{
			return std::isfinite(Radius) && Radius >= 0 && std::isfinite(OutlineWidth) && OutlineWidth >= 0;
		}
		auto IsPlain() const -> bool { return Radius == 0 && OutlineWidth == 0; }
		auto operator==(const FMonaBoxShape&) const -> bool = default;
	};

	struct FMonaDrawElement
	{
		FMonaRect Bounds;
		FMonaRect Clip;
		uint32 Color;
		// At most one source. No source means solid. An expired viewport skips drawing.
		std::optional<std::weak_ptr<IViewportDisplaySource>> Image{};
		FMonaRect UV{{0, 0}, {1, 1}};
		std::shared_ptr<const FMonaTextLayout> Text{};
		std::shared_ptr<const FMonaImageData> Artwork{};
		FMonaBoxShape Shape{};
	};

	using FMonaWindowElementList = std::vector<FMonaDrawElement>;

	// Slots follow paint order, including empty phases. Repainting revokes the old handle.
	struct FMonaCachedElementsHandle
	{
		size_t Slot;
		uint64 Revision;
		auto operator==(const FMonaCachedElementsHandle&) const -> bool = default;
	};

	// One nonempty widget phase. Its elements live in the immutable publication.
	struct FMonaCachedElementList
	{
		FMonaCachedElementsHandle Handle;
		size_t First, Count;

		// Both publication and compilation walk slots in increasing order.
		static auto Consume(std::span<const FMonaCachedElementList>& Remaining, size_t Slot) -> const FMonaCachedElementList*
		{
			while (!Remaining.empty() && Remaining.front().Handle.Slot < Slot) Remaining = Remaining.subspan(1);
			if (Remaining.empty() || Remaining.front().Handle.Slot != Slot) return nullptr;
			const auto* List = Remaining.data();
			Remaining = Remaining.subspan(1);
			return List;
		}
	};

	struct FMonaCachedElementData
	{
		std::shared_ptr<const FMonaWindowElementList> Snapshot;
		std::vector<FMonaCachedElementList> Lists;
		bool bRetained = false;
	};

	struct FMonaPaintStats
	{
		uint64 Visited = 0, Painted = 0;
		bool Full = false;
	};
}
