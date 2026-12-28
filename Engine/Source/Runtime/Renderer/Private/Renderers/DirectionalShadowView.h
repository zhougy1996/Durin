#pragma once

#include "CoreMinimal.h"

#include "RendererAPI.h"
#include "PrimitiveBounds.h"

#include "Rendering/LightSceneProxy.h"
#include "Renderers/DirectionalShadowResources.h"
#include "Renderers/MeshDrawCommandPassSet.h"
#include "Renderers/SceneVisibility.h"
#include "RDG/RDGDefinitions.h"
#include "SceneView.h"
#include "Tasks/Task.h"

namespace Durin
{
	struct FDirectionalShadowRenderTelemetry;
	struct FRHISamplerDesc;
	class FPrimitiveSceneInfo;
	inline constexpr uint32 MaxDirectionalShadowCascades = DirectionalShadow::MaxCascades;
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
		// Open toward the light. Only the downstream Z plane rejects casters.
		FVector2 MinimumXY{0.0};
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

	// One fitted cascade owns its caster input and depth work through recording.
	struct FProjectedShadowInfo
	{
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
		std::vector<FShadowCasterPacket> Casters;
		FRDGPassHandle DepthPass;
		FMeshDrawCommandPassSet Passes;
	};

	// The view owns one atlas and its projections per shadow-casting light.
	struct FDirectionalShadow
	{
		const FDirectionalLightSceneProxy* Light = nullptr;
		float ContactShadowLength = 0.0f;
		uint32 Resolution = FSceneViewDirectionalShadowSettings::DefaultResolution;
		std::array<double, MaxDirectionalShadowCascades + 1> SplitDepths{};
		FVector4 ViewDepthTransform{0.0};
		FVector3 LightDirection{0.0, 0.0, -1.0};
		EDirectionalShadowDiagnosticMode DiagnosticMode =
			EDirectionalShadowDiagnosticMode::Lit;
		FDirectionalShadowTarget Target;
		std::vector<FProjectedShadowInfo> Cascades;

		auto NumCascades() const -> uint32 { return static_cast<uint32>(Cascades.size()); }
		bool HasAtlas() const { return Target.Depth != nullptr; }
	};

	RENDERER_API auto TryPrepareDirectionalShadowView(
		const FSceneView& View,
		const FDirectionalLightSceneProxy& Light,
		FDirectionalShadow& OutShadow,
		uint32 MaxTextureDimension = std::numeric_limits<uint32>::max()) -> bool;

	// All fitted directional lights in this view share a single traversal.
	RENDERER_API auto GatherShadowPrimitives(std::span<const FPrimitiveSceneInfo* const> Primitives,
		std::span<const FPrimitiveBounds> Bounds, std::span<const FPrimitiveFlagsCompact> Flags,
		std::span<FDirectionalShadow> Lights,
		FDirectionalShadowRenderTelemetry& Stats, bool bAllowInstanceRanges, const Tasks::FTask& Publication = {}) -> Tasks::TTask<bool>;

	RENDERER_API auto MakeDirectionalShadowSamplerDesc() -> FRHISamplerDesc;
	RENDERER_API auto PrepareDirectionalShadowFilter(
		EDirectionalShadowFilterQuality Quality) -> FDirectionalShadowFilter;
	RENDERER_API auto CalculateDirectionalShadowBias(
		const FVector2& TexelWorldSize,
		const FDirectionalLightShadowBiasSettings& Settings = {}) -> FDirectionalShadowBias;
}
