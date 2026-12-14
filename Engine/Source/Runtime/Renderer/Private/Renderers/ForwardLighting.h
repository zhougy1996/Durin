#pragma once

#include "CoreMinimal.h"

#include "Renderers/DirectionalLightParameters.h"
#include "Rendering/LightSceneProxy.h"
#include "RendererAPI.h"
#include "Rendering/LightComponentId.h"
#include "Math/Box.h"

namespace Durin
{
	struct FPreparedDirectionalShadowView;
	struct FDirectionalShadowMapLayout;
	struct FSceneView;
	struct FViewInfo;

	class FLightSceneInfo;
	struct FSortedLightSetSceneInfo;

	inline constexpr float LocalLightNearDistance = 0.05f;

	struct alignas(16) FForwardLocalLightUniform
	{
		FVector4f PositionInverseRange{0.0f};
		FVector4f DirectionType{0.0f};
		FVector4f ColorIntensity{0.0f};
		FVector4f SpotCone{0.0f};
	};

	struct alignas(16) FForwardDirectionalShadowCascadeUniform
	{
		FMatrix4f WorldToShadow{1.0f};
		// xy = texel world size, z = normalized comparison bias, w = normal world offset.
		FVector4f TexelBias{0.0f};
		// xy = atlas origin in texels, z = tile size, w = normalized raster separation.
		FVector4f MapInfo{0.0f};
		// xy = texture texel step, z = quality identity, w = footprint radius.
		FVector4f Filter{0.0f};
		// xy = minimum valid UV, zw = maximum valid UV.
		FVector4f ValidRegion{0.0f};
	};

	struct alignas(16) FForwardDirectionalShadowUniform
	{
		// x = enabled, y = diagnostic mode, z = cascade count, w = candidate.
		FVector4f Control{0.0f};
		// View-matrix forward row; its dot with world position is receiver depth.
		FVector4f ViewDepthTransform{0.0f};
		// Four ordered boundaries; unused entries repeat the far boundary.
		FVector4f SplitDepths{0.0f};
		// xyz = selected light travel direction, w = transition fraction.
		FVector4f LightTransition{0.0f};
		std::array<FForwardDirectionalShadowCascadeUniform,
			3> Cascades{};
	};

	// Shared constant layout for mesh and fullscreen lighting shaders.
	struct alignas(16) FViewLightingUniform
	{
		FVector4f ViewPosition{0.0f};
		uint32 HasDirectionalLight = 0;
		uint32 NumGridLights = 0;
		uint32 Padding[2]{};
		FDirectionalLightParameters Directional;
		FForwardDirectionalShadowUniform DirectionalShadow;
		FVector4f EnvironmentRotation{0,0,0,1};
		FVector4f EnvironmentControl{0,7,0,0};
	};

	static_assert(sizeof(FForwardLocalLightUniform) == 64);
	static_assert(sizeof(FForwardDirectionalShadowCascadeUniform) == 128);
	static_assert(offsetof(FForwardDirectionalShadowCascadeUniform, TexelBias) == 64);
	static_assert(offsetof(FForwardDirectionalShadowCascadeUniform, MapInfo) == 80);
	static_assert(offsetof(FForwardDirectionalShadowCascadeUniform, Filter) == 96);
	static_assert(offsetof(FForwardDirectionalShadowCascadeUniform, ValidRegion) == 112);
	static_assert(sizeof(FForwardDirectionalShadowUniform) == 448);
	static_assert(offsetof(FForwardDirectionalShadowUniform, Cascades) == 64);
	static_assert(sizeof(FViewLightingUniform) == 544);
	static_assert(offsetof(FViewLightingUniform, HasDirectionalLight) == 16);
	static_assert(offsetof(FViewLightingUniform, Directional) == 32);
	static_assert(alignof(FViewLightingUniform) == 16);
	static_assert(offsetof(FViewLightingUniform, DirectionalShadow) == 64);
	static_assert(offsetof(FViewLightingUniform, EnvironmentRotation) == 512);

	auto GetLocalLightParameters(const FSceneView& View, const FLightSceneInfo& Info) -> FForwardLocalLightUniform;

	struct FLocalLightGrid
	{
		FByteBuffer Upload;
		uint32 BufferBytes = 0;
		std::array<uint32, 3> Groups{};
	};

	// Upload contains projected bounds and records. Compute writes the cell headers and indices.
	RENDERER_API auto BuildLocalLightGrid(const FViewInfo& View, const FSortedLightSetSceneInfo& SortedLightSet,
		uint32 MaxBytes) -> FLocalLightGrid;

	auto PrecacheLightGridPipeline() -> bool;

	RENDERER_API auto BuildViewLightingUniform(
		const FDirectionalLightSceneProxy* MainDirectionalLight,
		const FSceneView& View) -> FViewLightingUniform;

	RENDERER_API auto BuildViewLightingUniform(
		const FDirectionalLightSceneProxy* MainDirectionalLight,
		const FSceneView& View,
		const FPreparedDirectionalShadowView& Shadow,
		const FDirectionalShadowMapLayout& Layout)
		-> FViewLightingUniform;
}
