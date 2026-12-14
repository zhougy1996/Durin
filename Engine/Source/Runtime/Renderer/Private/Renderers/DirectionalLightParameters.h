#pragma once

#include "CoreMinimal.h"

#include "Math/DurinMath.h"
#include "Rendering/LightSceneProxy.h"

namespace Durin
{
	struct alignas(16) FDirectionalLightParameters
	{
		FVector4f Direction{0.0f};
		FVector4f ColorIntensity{0.0f};
	};
	static_assert(sizeof(FDirectionalLightParameters) == 32);

	inline auto PackDirectionalLight(const FDirectionalLightSceneProxy& Proxy) -> FDirectionalLightParameters
	{
		const auto& Light = Proxy.GetData();
		return {FVector4f(FVector3f(Light.Direction), 0.0f), FVector4f(Light.Color, Light.Intensity)};
	}
}
