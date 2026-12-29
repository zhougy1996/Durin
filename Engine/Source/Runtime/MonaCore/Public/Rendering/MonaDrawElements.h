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

	// Column vectors. A * B maps a point through B first, then A.
	struct FMonaTransform
	{
		FVector2f X{1, 0}, Y{0, 1}, Translation{};
		auto operator==(const FMonaTransform&) const -> bool = default;
		auto Vector(FVector2f P) const -> FVector2f { return X * P.x + Y * P.y; }
		auto Point(FVector2f P) const -> FVector2f { return Vector(P) + Translation; }
		auto operator*(const FMonaTransform& B) const -> FMonaTransform
		{
			return {Vector(B.X), Vector(B.Y), Point(B.Translation)};
		}
		auto Around(FVector2f Center) const -> FMonaTransform
		{
			return {X, Y, Translation + (Center - Vector(Center))};
		}
		auto IsFinite() const -> bool
		{
			return std::isfinite(X.x) && std::isfinite(X.y) && std::isfinite(Y.x) && std::isfinite(Y.y)
				&& std::isfinite(Translation.x) && std::isfinite(Translation.y);
		}
		auto Inverse() const -> std::optional<FMonaTransform>
		{
			const float Det = X.x * Y.y - X.y * Y.x;
			if (!std::isfinite(Det) || std::abs(Det) < 1.e-8f) return {};
			FMonaTransform Result{{Y.y / Det, -X.y / Det}, {-Y.x / Det, X.x / Det}};
			Result.Translation = Result.Vector(Translation) * -1.f;
			if (!Result.IsFinite()) return {};
			return Result;
		}
		auto BoundsOf(FMonaRect R) const -> FMonaRect
		{
			const auto A = Point(R.Min), B = Point(R.Max);
			const auto C = Point({R.Max.x, R.Min.y}), D = Point({R.Min.x, R.Max.y});
			return {{std::min({A.x, B.x, C.x, D.x}), std::min({A.y, B.y, C.y, D.y})},
				{std::max({A.x, B.x, C.x, D.x}), std::max({A.y, B.y, C.y, D.y})}};
		}
	};

	// Axis aligned intersections travel as scissors. Keep exact rotated edges for input and batching.
	struct FMonaClipZone
	{
		FMonaRect Bounds;
		FMonaTransform Inverse;
		std::shared_ptr<const FMonaClipZone> Parent;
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

	struct FMonaLineElement
	{
		std::vector<FVector2f> Points;
		float Thickness = 1;
	};

	// Indexed triangle list in paint space. The element supplies tint and transform.
	struct FMonaCustomVertsElement
	{
		std::vector<FVector2f> Vertices;
		std::vector<uint32> Indices;
	};

	enum class EMonaDrawEffect : uint8 { None, DisabledEffect };

	struct FMonaDrawElement
	{
		FMonaRect Bounds;
		FMonaRect Clip;
		uint32 Color;
		// A solid box has no source. Viewport lifetime ends at the producer, even on a cache hit.
		using FViewport = std::weak_ptr<IViewportDisplaySource>;
		using FText = std::shared_ptr<const FMonaTextLayout>;
		using FArtwork = std::shared_ptr<const FMonaImageData>;
		using FLines = std::shared_ptr<const FMonaLineElement>;
		using FCustomVerts = std::shared_ptr<const FMonaCustomVertsElement>;
		std::variant<std::monostate, FViewport, FText, FArtwork, FLines, FCustomVerts> Payload;
		FMonaRect UV{{0, 0}, {1, 1}};
		FMonaBoxShape Shape{};
		FMonaTransform Transform{};
		std::shared_ptr<const FMonaClipZone> ClipZone;
		FVector2f ClipOffset{};

		int32 LayerId = 0;
		EMonaDrawEffect Effect = EMonaDrawEffect::None;
		// Widget paint phases form ordered groups. Layers within a group are stable.
		bool bStartsLayerGroup = false;

		auto GetViewport() const -> const FViewport* { return std::get_if<FViewport>(&Payload); }
		auto GetText() const -> const FText&
		{
			static const FText Empty;
			const auto* Value = std::get_if<FText>(&Payload);
			return Value ? *Value : Empty;
		}
		auto GetArtwork() const -> const FArtwork&
		{
			static const FArtwork Empty;
			const auto* Value = std::get_if<FArtwork>(&Payload);
			return Value ? *Value : Empty;
		}

		auto TranslateOutput(FVector2f Delta) -> void
		{
			if (Transform == FMonaTransform{} && !std::holds_alternative<FLines>(Payload) && !std::holds_alternative<FCustomVerts>(Payload))
			{
				Bounds.Min += Delta;
				Bounds.Max += Delta;
			}
			else Transform.Translation += Delta;
			Clip.Min += Delta;
			Clip.Max += Delta;
			if (ClipZone) ClipOffset += Delta;
		}
	};

	using FMonaWindowElementList = std::vector<FMonaDrawElement>;

	// Slot within the original paint revision. Scrolling can move a clean list.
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
	};

	struct FMonaCachedElementData
	{
		std::shared_ptr<const FMonaWindowElementList> Snapshot;
		std::vector<FMonaCachedElementList> Lists;
		bool bRetained = false;
	};
}
