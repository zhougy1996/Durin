#pragma once

#include "CoreMinimal.h"

#include "RendererAPI.h"

#include "Math/Box.h"
#include "PrimitiveBounds.h"
#include "SceneView.h"
#include "StaticMesh/StaticMeshLODSelection.h"

namespace Durin
{
	// Identifies how a finite world AABB relates to all six view-frustum planes.
	enum class EViewBoundsClassification : uint8
	{
		Inside,
		Intersecting,
		Outside,
		InvalidBounds,
	};

	// Explains whether projected size came from ordinary finite projection or a conservative fallback.
	enum class EProjectedScreenSizeStatus : uint8
	{
		Valid,
		NearPlaneOrCameraCrossing,
		InvalidBounds,
		InvalidView,
	};

	// Stores normalized inward-facing world-space planes for one immutable view.
	struct FViewFrustum
	{
		std::array<FVector4, 6> Planes;
	};

	// Resolved once for the fitted main view. An unusable frustum keeps all bounds visible.
	struct FMainViewCullingPolicy
	{
		bool bEnabled = false;
		std::optional<FViewFrustum> Frustum;
	};

	RENDERER_API auto ResolveMainViewCullingPolicy(const FSceneView& View) -> FMainViewCullingPolicy;

	// Carries the normalized projected diameter and the reason for any maximum-detail fallback.
	struct FProjectedScreenSizeResult
	{
		float NormalizedScreenSize = 1.0f;
		EProjectedScreenSizeStatus Status =
			EProjectedScreenSizeStatus::InvalidView;
	};

	// Borrows an immutable view for a batch of world bounds.
	class FBoxScreenSizeProjection
	{
	public:
		explicit FBoxScreenSizeProjection(const FSceneView& InView);
		auto Project(const FBox& Bounds) const -> FProjectedScreenSizeResult;

	private:
		auto ProjectOrthographic(const FBox& Bounds) const -> std::optional<FProjectedScreenSizeResult>;

		const FSceneView& View;
		FVector3 AbsoluteX{}, AbsoluteY{}, AbsoluteZ{};
		double MaxAxisSum = 0.0;
		double MaxTranslation = 0.0;
		bool bValid = false;
		bool bUnitW = false;
	};

	// Extracts Vulkan-depth clip planes from a finite world-to-clip matrix transactionally.
	RENDERER_API auto TryBuildViewFrustum(
		const FMatrix& ViewProjectionMatrix,
		FViewFrustum& OutFrustum) -> bool;

	// Rejects non-finite or unsupported projection snapshots before extraction.
	RENDERER_API auto TryBuildViewFrustum(
		const FSceneView& View,
		FViewFrustum& OutFrustum) -> bool;

	inline constexpr double PlaneTouchRelativeEpsilon = 1.0e-9;

	// Classifies a world AABB conservatively; exact and epsilon-scale plane contact remains visible.
	RENDERER_API auto ClassifyWorldBounds(
		const FViewFrustum& Frustum,
		const FBox& WorldBounds) -> EViewBoundsClassification;

	auto ClassifyPrimitiveBounds(const FViewFrustum& Frustum,
		const FBoxSphereBounds& Bounds) -> EViewBoundsClassification;

	// Measures projected AABB diameter relative to the fitted content viewport's smaller dimension.
	RENDERER_API auto ComputeProjectedScreenSize(
		const FSceneView& View,
		const FBox& WorldBounds) -> FProjectedScreenSizeResult;

	// Builds strictly descending per-LOD thresholds with an exact zero final fallback.
	RENDERER_API auto MakeDefaultStaticMeshLODScreenSizes(uint32 NumLODs)
		-> std::vector<float>;

	RENDERER_API auto ValidateStaticMeshLODScreenSizes(
		std::span<const float> ScreenSizes) -> bool;

} // namespace Durin
