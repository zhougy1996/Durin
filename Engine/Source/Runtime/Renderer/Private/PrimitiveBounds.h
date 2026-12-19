#pragma once

#include "CoreMinimal.h"
#include "Math/Box.h"

namespace Durin
{
	struct FBoxSphereBounds
	{
		FVector3 Origin{0.0};
		FVector3 BoxExtent{0.0};
		double SphereRadius = -1.0;

		FBoxSphereBounds() = default;
		explicit FBoxSphereBounds(const FBox& Box)
		{
			if (!Box.bIsValid || !Math::IsFinite(Box.Min) || !Math::IsFinite(Box.Max)
				|| Math::AnyGreaterThan(Box.Min, Box.Max)) return;
			// Halve first so finite endpoints cannot overflow the sum or difference.
			Origin = Box.Min * 0.5 + Box.Max * 0.5;
			BoxExtent = Box.Max * 0.5 - Box.Min * 0.5;
			SphereRadius = std::hypot(BoxExtent.x, BoxExtent.y, BoxExtent.z);
		}

		auto IsValid() const -> bool { return SphereRadius >= 0.0; }
	};

	// Both arrays use the same packed index as FScene::Primitives.
	struct FPrimitiveBounds
	{
		FBoxSphereBounds BoxSphereBounds;
	};

	struct FPrimitiveFlagsCompact
	{
		uint8 bVisible : 1 = false;
		uint8 bCanBeOccluded : 1 = false;
		uint8 bHasStableDepth : 1 = false;
		uint8 bRenderInMainPass : 1 = false;
		uint8 bCastShadow : 1 = false;
		uint8 bHasStaticMeshes : 1 = false;
	};
}
