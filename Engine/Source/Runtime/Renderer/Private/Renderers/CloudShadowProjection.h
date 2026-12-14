#pragma once

#include "CoreMinimal.h"
#include "Math/DurinMath.h"

namespace Durin
{
	// Orthographic light plane in translated world space. W stores the snapped
	// center along each unit axis. Layer holds min/max Z, map width and its inverse.
	struct alignas(16) FCloudShadowProjection
	{
		FVector4f AxisU{};
		FVector4f AxisV{};
		FVector4f Layer{};
	};
	static_assert(sizeof(FCloudShadowProjection) == 48);
}
