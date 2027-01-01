#include "Rendering/MonaDrawElements.h"

#include "Misc/AssertionMacros.h"

namespace Durin
{
	auto FMonaImageData::Create(uint32 Width, uint32 Height, TConstArrayView64<uint8> Bytes)
		-> std::shared_ptr<const FMonaImageData>
	{
		if (!Width || !Height || Width > UINT32_MAX / 4 || uint64(Width) * 4 * Height != Bytes.size()) return {};
		return std::shared_ptr<const FMonaImageData>(new FMonaImageData(Width, Height, Bytes));
	}

	FMonaImageData::FMonaImageData(uint32 W, uint32 H, TConstArrayView64<uint8> Bytes)
		: Width(W), Height(H), Pixels(Bytes.begin(), Bytes.end()) {}

	auto FMonaWindowElementList::PushClip(FMonaRect Bounds, FMonaTransform Transform) -> void
	{
		Stack.push_back(Current);
		const auto Inverse = Transform.Inverse();
		if (!Inverse || Bounds.Max.x <= Bounds.Min.x || Bounds.Max.y <= Bounds.Min.y)
		{
			Current.Bounds = {};
			return;
		}
		const auto Box = Transform.BoundsOf(Bounds);
		auto& Clip = Current.Bounds;
		Clip.Min = {std::max(Box.Min.x, Clip.Min.x), std::max(Box.Min.y, Clip.Min.y)};
		Clip.Max = {std::min(Box.Max.x, Clip.Max.x), std::min(Box.Max.y, Clip.Max.y)};
		if (Transform.X.y != 0 || Transform.Y.x != 0)
			Current.Zone = std::make_shared<FMonaClipZone>(Bounds, *Inverse, Current.Zone);
	}

	auto FMonaWindowElementList::PopClip() -> void
	{
		check(!Stack.empty());
		Current = std::move(Stack.back());
		Stack.pop_back();
	}

	auto FMonaWindowElementList::Add(int32 Layer, const FMonaPaintGeometry& Geometry, uint32 Color,
		EMonaDrawEffect Effect) -> FMonaDrawElement&
	{
		auto& Element = Elements.emplace_back(Geometry.Bounds, Current.Bounds, Color);
		Element.LayerId = Layer;
		Element.Transform = Geometry.Transform;
		Element.Effect = Effect;
		Element.ClipZone = Current.Zone;
		return Element;
	}

	auto FMonaDrawElement::MakeBox(FMonaWindowElementList& Out, int32 Layer, const FMonaPaintGeometry& Geometry,
		uint32 Color, FMonaBoxShape Shape, EMonaDrawEffect Effect) -> void
	{
		Out.Add(Layer, Geometry, Color, Effect).Shape = Shape;
	}

	auto FMonaDrawElement::MakeLines(FMonaWindowElementList& Out, int32 Layer, const FMonaPaintGeometry& Geometry,
		std::vector<FVector2f> Points, uint32 Color, float Thickness, EMonaDrawEffect Effect) -> void
	{
		Out.Add(Layer, Geometry, Color, Effect).Payload = std::make_shared<const FMonaLineElement>(std::move(Points), Thickness);
	}

	auto FMonaDrawElement::MakeShapedText(FMonaWindowElementList& Out, int32 Layer, const FMonaPaintGeometry& Geometry,
		const std::shared_ptr<const Mona::FShapedGlyphSequence>& Sequence, EMonaDrawEffect Effect, uint32 Color) -> void
	{
		if (Sequence && std::isfinite(Geometry.Scale) && Geometry.Scale > 0)
			Out.Add(Layer, Geometry, Color, Effect).Payload = FShapedText{Sequence, Geometry.Scale};
	}
}
