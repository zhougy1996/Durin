#pragma once

#include "CoreMinimal.h"
#include "Containers/ArrayView.h"
#include "MonaAPI.h"
#include "Widgets/MWidget.h"

namespace Durin
{
	enum class EMonaBrushDraw { None, Solid, Image, Box };

	// Immutable CPU artwork. An absent or stale payload preserves label and extent.
	class FMonaIconResource final
	{
	public:
		using FLevels = std::array<std::shared_ptr<const FMonaImageData>, 4>;
		MONA_API static auto Load(std::string_view Label, uint64 Revision, uint16 LogicalSize,
			TConstArrayView64<uint8> Bytes) -> std::shared_ptr<const FMonaIconResource>;
		auto Resolve(float Scale) const -> const std::shared_ptr<const FMonaImageData>&
		{
			return Levels[Scale <= 1 ? 0 : Scale <= 1.25f ? 1 : Scale <= 1.5f ? 2 : 3];
		}
		const std::string Label;
		const uint64 Revision;
		const uint16 LogicalSize;
		const FLevels Levels;

	private:
		FMonaIconResource(std::string_view Text, uint64 Version, uint16 Side, FLevels Data)
			: Label(Text), Revision(Version), LogicalSize(Side), Levels(std::move(Data)) {}
	};

	struct FMonaBrush
	{
		static auto StyleTypeName() -> FName { return "Mona.Brush"; }
		MONA_API auto GetResources() const -> std::vector<std::shared_ptr<const FMonaImageData>>;

		EMonaBrushDraw Draw = EMonaBrushDraw::None;
		uint32 Tint = 0xffffffff; // 0xAABBGGRR, multiplied by the sampled RGBA channels.
		std::shared_ptr<const FMonaImageData> Image;
		FVector2f Size{}; // Logical extent of the selected region.
		FMonaRect UV{{0, 0}, {1, 1}};
		FMonaMargin Margin{};
		FMonaBoxShape Shape{};
		std::shared_ptr<const FMonaIconResource> IconSource;

		auto ScaleTintOpacity(float Factor) -> void
		{
			const auto Alpha = static_cast<uint32>((Tint >> 24) * std::clamp(Factor, 0.f, 1.f));
			Tint = (Tint & 0x00ffffff) | (Alpha << 24);
		}

		static auto Icon(std::shared_ptr<const FMonaIconResource> Resource, uint32 Color) -> FMonaBrush
		{
			if (!Resource) return {};
			const float Side = Resource->LogicalSize;
			return {.Draw = EMonaBrushDraw::Image, .Tint = Color, .Size = {Side, Side}, .IconSource = std::move(Resource)};
		}

		static auto Solid(uint32 Color, FVector2f Size = {}) -> FMonaBrush
		{
			return {.Draw = EMonaBrushDraw::Solid, .Tint = Color, .Size = Size};
		}
		static auto Rounded(uint32 Fill, float Radius, float OutlineWidth = 0, uint32 OutlineColor = 0) -> FMonaBrush
		{
			return {.Draw = EMonaBrushDraw::Solid, .Tint = Fill, .Shape = {Radius, OutlineWidth, OutlineColor}};
		}
		auto PaintLeft(FMonaWindowElementList& Out, FMonaRect Bounds, FMonaRect Clip) const -> void
		{
			Bounds.Max.x = std::min(Bounds.Max.x, Bounds.Min.x + Size.x);
			Paint(Out, Bounds, Clip);
		}
		auto PaintBottom(FMonaWindowElementList& Out, FMonaRect Bounds, FMonaRect Clip) const -> void
		{
			Bounds.Min.y = std::max(Bounds.Min.y, Bounds.Max.y - Size.y);
			Paint(Out, Bounds, Clip);
		}
		auto operator==(const FMonaBrush&) const -> bool = default;
		MONA_API auto HasValidGeometry() const -> bool;
		MONA_API auto IsValid() const -> bool;
		MONA_API auto Paint(FMonaWindowElementList& Out, FMonaRect Bounds, FMonaRect Clip, float Scale = 1) const -> void;
	};

	class MImage : public MLeafWidget
	{
	public:
		struct FArguments { TAttribute<FMonaBrush> Brush; };
		auto Construct(FArguments Args) -> void { SetBrush(std::move(Args.Brush)); }
		MONA_API auto SetBrush(TAttribute<FMonaBrush> Value) -> void;
		auto GetAccessibleText() const -> std::string_view
		{
			return Brush.IconSource ? std::string_view(Brush.IconSource->Label) : std::string_view{};
		}

	protected:
		auto ComputeDesiredSize() const -> FVector2f override { return Brush.Size; }
		auto OnPaint(FMonaWindowElementList& Out, FMonaRect Bounds, FMonaRect Clip) const -> void override
		{
			Brush.Paint(Out, Bounds, Clip, GetSurfaceScale());
		}

	private:
		FMonaBrush Brush;
	};
}
