#pragma once

#include "CoreMinimal.h"

#include "Rendering/LightSceneProxy.h"
#include "RHIResources.h"
#include "PipelineStateCache.h"
#include "RendererAPI.h"
#include "Rendering/LightComponentId.h"
#include "Math/Box.h"

namespace Durin
{
	class FRDGBuilder;
	struct FViewInfo;
	struct FPreparedDirectionalShadowView;
	struct FSceneView;
	struct FViewFrustum;

	inline constexpr float LocalLightNearDistance = 0.05f;

	class FLightSceneInfo;

	struct FLocalLightGatherCounts
	{
		size_t Submitted = 0;
		size_t Rejected = 0;
		size_t FrustumCulled = 0;

		auto Visible() const -> size_t { return Submitted - Rejected - FrustumCulled; }
	};

	// Durin batches point and spot records together and handles directionals separately.
	struct FSortedLightSceneInfo
	{
		enum class ESortKey : uint8 { Point, Spot, Directional };

		RENDERER_API explicit FSortedLightSceneInfo(const FLightSceneInfo* InLightSceneInfo);

		const FLightSceneInfo* LightSceneInfo;
		ESortKey SortKey;
	};

	struct FSortedLightSetSceneInfo
	{
		std::vector<FSortedLightSceneInfo> SortedLights;
		size_t LocalLightsEnd = 0;

		RENDERER_API void SortLights();
		auto GetLocalLights() const { return std::span(SortedLights).first(LocalLightsEnd); }
		auto GetDirectionalLights() const { return std::span(SortedLights).subspan(LocalLightsEnd); }
		RENDERER_API auto FindMainDirectionalLight(uint8 ViewLightingChannelMask) const -> const FDirectionalLightSceneProxy*;
		size_t SubmittedDirectional = 0;
		size_t RejectedDirectional = 0;
		FLocalLightGatherCounts Point;
		FLocalLightGatherCounts Spot;
	};

	struct alignas(16) FForwardDirectionalLightUniform
	{
		FVector4f Direction{0.0f};
		FVector4f ColorIntensity{0.0f};
	};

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
		// xyz = raster terms, w = normalized raster separation.
		FVector4f RasterBias{0.0f};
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
		alignas(16) std::array<uint32, 4> Counts{};
		FForwardDirectionalLightUniform Directional;
		FForwardDirectionalShadowUniform DirectionalShadow;
		FVector4f EnvironmentRotation{0,0,0,1};
		FVector4f EnvironmentControl{0,7,0,0};

		auto GetNumDirectionalLights() const -> uint32 { return Counts[0]; }
	};

	static_assert(sizeof(FForwardDirectionalLightUniform) == 32);
	static_assert(sizeof(FForwardLocalLightUniform) == 64);
	static_assert(sizeof(FForwardDirectionalShadowCascadeUniform) == 128);
	static_assert(offsetof(FForwardDirectionalShadowCascadeUniform, TexelBias) == 64);
	static_assert(offsetof(FForwardDirectionalShadowCascadeUniform, RasterBias) == 80);
	static_assert(offsetof(FForwardDirectionalShadowCascadeUniform, Filter) == 96);
	static_assert(offsetof(FForwardDirectionalShadowCascadeUniform, ValidRegion) == 112);
	static_assert(sizeof(FForwardDirectionalShadowUniform) == 448);
	static_assert(offsetof(FForwardDirectionalShadowUniform, Cascades) == 64);
	static_assert(sizeof(FViewLightingUniform) == 544);
	static_assert(alignof(FViewLightingUniform) == 16);
	static_assert(offsetof(FViewLightingUniform, DirectionalShadow) == 64);
	static_assert(offsetof(FViewLightingUniform, EnvironmentRotation) == 512);

	struct FPackedLocalLights
	{
		std::vector<FForwardLocalLightUniform> Records;
		std::vector<FVector4> BoundingSpheres; // Camera-relative center and radius, in record order.
		size_t NumPointLights = 0;
		FLocalLightGatherCounts Point;
		FLocalLightGatherCounts Spot;
	};

	RENDERER_API auto BuildLocalLightRecords(const FSortedLightSetSceneInfo& Lights, const FSceneView& View,
		const FViewFrustum* ViewFrustum = nullptr) -> FPackedLocalLights;

	struct FLocalLightGrid
	{
		FByteBuffer Upload;
		uint32 BufferBytes = 0;
		std::array<uint32, 3> Groups{};
	};

	// Upload contains projected bounds and records. Compute writes the cell headers and indices.
	RENDERER_API auto BuildLocalLightGrid(const FSceneView& View, const FPackedLocalLights& Lights,
		uint32 MaxBytes) -> FLocalLightGrid;

	auto PrepareLightGridPipeline() -> FComputePipelineStateRef;
	void AddLightGridPass(FRDGBuilder& Graph, FViewInfo& View);

	RENDERER_API auto BuildViewLightingUniform(
		const FDirectionalLightSceneProxy* MainDirectionalLight,
		const FSceneView& View,
		const FPreparedDirectionalShadowView* Shadow = nullptr)
		-> FViewLightingUniform;
}
