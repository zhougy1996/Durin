#pragma once

#include "CoreMinimal.h"

#include "RendererAPI.h"
#include "PrimitiveBounds.h"

#include "Rendering/LightSceneProxy.h"
#include "Rendering/LightComponentId.h"
#include "SceneView.h"
#include "Tasks/Task.h"

namespace Durin
{
	struct FViewInfo;
	struct FRHISamplerDesc;
	class FPrimitiveSceneInfo;
	inline constexpr uint32 DirectionalShadowCascadeCount = 3;
	inline constexpr double DirectionalShadowCasterExtrusion = 256.0;
	inline constexpr double DirectionalShadowSplitLambda = 0.65;
	inline constexpr double DirectionalShadowTransitionFraction = 0.10;
	inline constexpr uint32 DirectionalShadowLowGuardTexels = 2;
	inline constexpr uint32 DirectionalShadowMediumGuardTexels = 2;
	inline constexpr uint32 DirectionalShadowHighGuardTexels = 3;
	inline constexpr float DirectionalShadowDepthBiasConstant = 1.25f;
	inline constexpr float DirectionalShadowDepthBiasSlope = 1.75f;
	inline constexpr float DirectionalShadowDepthBiasClamp = 4.0f;
	inline constexpr float DirectionalShadowMaximumNormalOffset = 0.08f;
	inline constexpr float DirectionalShadowComparisonDepthBias = 0.00005f;

	struct FDirectionalShadowBias
	{
		float RasterConstant = DirectionalShadowDepthBiasConstant;
		float RasterSlope = DirectionalShadowDepthBiasSlope;
		float RasterClamp = DirectionalShadowDepthBiasClamp;
		float NormalWorld = 0.0f;
		float ComparisonDepth = DirectionalShadowComparisonDepthBias;
		float NormalizedRasterSeparation = 0.0f;
		bool bUsedFallback = false;
		bool bTotalClamped = false;
	};

	struct FDirectionalShadowVolume
	{
		FVector3 Right{0.0};
		FVector3 Up{0.0};
		FVector3 Forward{0.0};
		FVector3 Minimum{0.0};
		FVector3 Maximum{0.0};
	};

	struct FDirectionalShadowFilter
	{
		EDirectionalShadowFilterQuality Quality =
			EDirectionalShadowFilterQuality::Low;
		uint32 ComparisonOperations = 1;
		uint32 GuardTexels = DirectionalShadowLowGuardTexels;
		float FootprintRadiusTexels = 0.5f;
		bool bUsedInvalidQualityFallback = false;
	};

	// Owns one independently fitted receiver slice and its caster-view contract.
	struct FProjectedShadowInfo
	{
		bool bEnabled = false;
		double NearDepth = 0.0;
		double FarDepth = 0.0;
		double TransitionStartDepth = 0.0;
		FMatrix WorldToShadowMatrix{1.0};
		FDirectionalShadowVolume CasterVolume;
		std::array<FVector3, 8> ReceiverCorners{};
		FVector2 TexelWorldSize{0.0};
		FDirectionalShadowBias Bias;
		FDirectionalShadowFilter Filter;
		FSceneView CasterView;
	};

	// Value-only result for one selected light and one immutable cascade candidate.
	struct FPreparedDirectionalShadowView
	{
		FLightComponentId LightId = InvalidLightComponentId;
		bool bEnabled = false;
		EDirectionalShadowCandidate Candidate =
			EDirectionalShadowCandidate::SingleMap;
		uint32 CascadeCount = 0;
		uint32 Resolution = FSceneViewDirectionalShadowSettings::DefaultResolution;
		std::array<double, DirectionalShadowCascadeCount + 1> SplitDepths{};
		FVector4 ViewDepthTransform{0.0};
		FVector3 LightDirection{0.0, 0.0, -1.0};
		EDirectionalShadowDiagnosticMode DiagnosticMode =
			EDirectionalShadowDiagnosticMode::Lit;
		std::array<FProjectedShadowInfo,
			DirectionalShadowCascadeCount> Cascades{};

		auto GetProjections() const -> std::span<const FProjectedShadowInfo>
		{
			check(CascadeCount <= Cascades.size());
			return std::span(Cascades).first(CascadeCount);
		}
	};

	inline constexpr size_t ShadowPrimitivesPerPacket = 256;

	RENDERER_API auto TryPrepareDirectionalShadowView(
		const FSceneView& View,
		FLightComponentId LightId,
		const FDirectionalLightSceneData& Light,
		FPreparedDirectionalShadowView& OutShadow,
		uint32 MaxResolution = FSceneViewDirectionalShadowSettings::MaximumResolution) -> bool;

	// All fitted directional lights in this view share a single traversal.
	RENDERER_API auto GatherShadowPrimitives(std::span<const FPrimitiveSceneInfo* const> Primitives,
		std::span<const FPrimitiveBounds> Bounds, std::span<const FPrimitiveFlagsCompact> Flags, FViewInfo& View,
		const Tasks::FTask& Publication = {}, bool bDisableCulling = false) -> Tasks::TTask<bool>;

	RENDERER_API auto MakeDirectionalShadowSamplerDesc() -> FRHISamplerDesc;
	RENDERER_API auto PrepareDirectionalShadowFilter(
		EDirectionalShadowFilterQuality Quality) -> FDirectionalShadowFilter;
	RENDERER_API auto CalculateDirectionalShadowBias(
		const FVector2& TexelWorldSize,
		const FDirectionalLightShadowBiasSettings& Settings = {}) -> FDirectionalShadowBias;
}
