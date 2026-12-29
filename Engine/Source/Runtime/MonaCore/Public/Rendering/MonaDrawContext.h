#pragma once

#include "Rendering/MonaDrawElements.h"

namespace Durin
{
	// Records a paint phase. Clip transforms are captured at push time, independently of later draws.
	class FMonaDrawContext
	{
	public:
		FMonaDrawContext(FMonaWindowElementList& InList, FMonaRect Clip) : List(InList), Current{Clip} {}

		auto PushClip(FMonaRect Bounds, FMonaTransform Transform = {}) -> void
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

		auto PopClip() -> void
		{
			check(!Stack.empty());
			Current = std::move(Stack.back());
			Stack.pop_back();
		}

		auto MakeBox(int32 Layer, FMonaRect Bounds, uint32 Color, FMonaBoxShape Shape = {}) -> void
		{
			Add(Layer, Bounds, Color).Shape = Shape;
		}

		auto MakeText(int32 Layer, FVector2f Origin, std::shared_ptr<const FMonaTextLayout> Run, uint32 Color) -> void
		{
			if (!Run || !Run->Mask) return;
			auto& Element = Add(Layer, {Origin, Origin + Run->Size}, Color);
			Element.Payload = std::move(Run);
		}

		auto MakeLines(int32 Layer, std::vector<FVector2f> Points, uint32 Color, float Thickness = 1) -> void
		{
			Add(Layer, {}, Color).Payload = std::make_shared<const FMonaLineElement>(std::move(Points), Thickness);
		}

		auto MakeCustomVerts(int32 Layer, std::vector<FVector2f> Vertices, std::vector<uint32> Indices, uint32 Color) -> void
		{
			Add(Layer, {}, Color).Payload = std::make_shared<const FMonaCustomVertsElement>(
				std::move(Vertices), std::move(Indices));
		}

		FMonaTransform Transform{};
		EMonaDrawEffect Effect = EMonaDrawEffect::None;

	private:
		auto Add(int32 Layer, FMonaRect Bounds, uint32 Color) -> FMonaDrawElement&
		{
			auto& Element = List.emplace_back(Bounds, Current.Bounds, Color);
			Element.LayerId = Layer;
			Element.Transform = Transform;
			Element.Effect = Effect;
			Element.ClipZone = Current.Zone;
			return Element;
		}

		struct FClip
		{
			FMonaRect Bounds;
			std::shared_ptr<const FMonaClipZone> Zone;
		};
		FMonaWindowElementList& List;
		FClip Current;
		std::vector<FClip> Stack;
	};
}
