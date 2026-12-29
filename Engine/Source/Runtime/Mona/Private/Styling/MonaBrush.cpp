#include "Styling/MonaBrush.h"

namespace Durin
{
	namespace
	{
		auto HasArea(FMonaRect Rect) -> bool
		{
			const auto Extent = Rect.Max - Rect.Min;
			return Extent.x > 0 && Extent.y > 0 && std::isfinite(Extent.x) && std::isfinite(Extent.y);
		}

		auto Split(float Min, float Max, float Source, float Before, float After) -> std::array<float, 4>
		{
			const float Sum = Before + After;
			if (Sum > 0 && Source * Sum >= Max - Min)
			{
				const float Middle = std::lerp(Min, Max, Before / Sum);
				return {Min, Middle, Middle, Max};
			}
			const float First = std::min(Max, Min + Source * Before);
			return {Min, First, std::max(First, Max - Source * After), Max};
		}
	}

	auto FMonaIconResource::Load(std::string_view Label, uint64 Revision, uint16 LogicalSize,
		std::span<const uint8> Bytes) -> std::shared_ptr<const FMonaIconResource>
	{
		if (Label.empty() || !LogicalSize || LogicalSize > 256) return {};
		FLevels Levels;
		// Big-endian revision, then four tightly packed square RGBA8 levels.
		uint64 Stored = 0;
		if (Bytes.size() >= sizeof(Stored))
		{
			for (uint8 Byte : Bytes.first(sizeof(Stored))) Stored = (Stored << 8) | Byte;
			Bytes = Bytes.subspan(sizeof(Stored));
		}
		if (Stored == Revision && Revision)
		{
			size_t Index = 0;
			for (uint32 QuarterScale : {4u, 5u, 6u, 8u})
			{
				const uint32 Side = (LogicalSize * QuarterScale + 3) / 4;
				const size_t Count = Side * Side * 4;
				if (Bytes.size() < Count) break;
				Levels[Index++] = FMonaImageData::Create(Side, Side, Bytes.first(Count));
				Bytes = Bytes.subspan(Count);
			}
			if (Index != Levels.size() || !Bytes.empty()) Levels = {};
		}
		return std::shared_ptr<const FMonaIconResource>(new FMonaIconResource(Label, Revision, LogicalSize, std::move(Levels)));
	}

	auto FMonaBrush::IsValid() const -> bool
	{
		if (IconSource && (Draw != EMonaBrushDraw::Image || Image || Size != FVector2f(float(IconSource->LogicalSize)))) return false;
		if (!std::isfinite(Size.x) || !std::isfinite(Size.y) || Size.x < 0 || Size.y < 0) return false;
		if (Draw == EMonaBrushDraw::Solid) return !Image && Shape.IsValid();
		if (Shape != FMonaBoxShape{}) return false;
		if (Draw == EMonaBrushDraw::None) return !Image;
		if (Draw != EMonaBrushDraw::Image && Draw != EMonaBrushDraw::Box) return false;
		return Size.x > 0 && Size.y > 0 && HasArea(UV)
			&& UV.Min.x >= 0 && UV.Min.y >= 0 && UV.Max.x <= 1 && UV.Max.y <= 1
			&& Margin.Left >= 0 && Margin.Top >= 0 && Margin.Right >= 0 && Margin.Bottom >= 0
			&& Margin.Left + Margin.Right <= 1 && Margin.Top + Margin.Bottom <= 1;
	}

	auto FMonaBrush::Paint(FMonaWindowElementList& Out, FMonaRect Bounds, FMonaRect Clip, float Scale) const -> void
	{
		if (Draw == EMonaBrushDraw::None || !HasArea(Bounds) || !HasArea(Clip) || !IsValid()) return;
		if (!(Tint >> 24) && !(Shape.OutlineWidth > 0 && (Shape.OutlineColor >> 24))) return;
		if (Draw == EMonaBrushDraw::Solid)
		{
			Out.push_back({.Bounds = Bounds, .Clip = Clip, .Color = Tint, .Shape = Shape});
			return;
		}
		const auto& Pixels = IconSource ? IconSource->Resolve(Scale) : Image;
		if (!Pixels) return;
		if (Draw == EMonaBrushDraw::Image || Margin == FMonaMargin{})
		{
			Out.push_back({.Bounds = Bounds, .Clip = Clip, .Color = Tint, .Payload = Pixels, .UV = UV});
			return;
		}

		const auto X = Split(Bounds.Min.x, Bounds.Max.x, Size.x, Margin.Left, Margin.Right);
		const auto Y = Split(Bounds.Min.y, Bounds.Max.y, Size.y, Margin.Top, Margin.Bottom);
		const auto U = Split(UV.Min.x, UV.Max.x, UV.Max.x - UV.Min.x, Margin.Left, Margin.Right);
		const auto V = Split(UV.Min.y, UV.Max.y, UV.Max.y - UV.Min.y, Margin.Top, Margin.Bottom);
		for (int Row = 0; Row < 3; ++Row)
			for (int Col = 0; Col < 3; ++Col)
			{
				if (X[Col] >= X[Col + 1] || Y[Row] >= Y[Row + 1]) continue;
				Out.push_back({.Bounds = {{X[Col], Y[Row]}, {X[Col + 1], Y[Row + 1]}}, .Clip = Clip, .Color = Tint,
					.Payload = Image, .UV = {{U[Col], V[Row]}, {U[Col + 1], V[Row + 1]}}});
			}
	}

	auto MImage::GetAttributeDescriptor() const -> const FMonaAttributeDescriptor&
	{
		using F = FMonaAttributeDescriptor;
		static const F Descriptor(MLeafWidget::GetAttributeDescriptor(), {F::Member<&MImage::Brush>({"Brush"})});
		return Descriptor;
	}

	auto MImage::SetBrush(TAttribute<FMonaBrush> Value) -> void
	{
		AssignAttribute(&Brush, std::move(Value), [this](FMonaBrush Next) {
			if (Brush == Next || !Next.IsValid()) return;
			const bool Resize = Brush.Size != Next.Size;
			Brush = std::move(Next);
			Invalidate(Resize ? EMonaInvalidateWidgetReason::MeasureLeaf : EMonaInvalidateWidgetReason::Paint);
		});
	}
}
