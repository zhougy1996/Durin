#pragma once

#include "CoreMinimal.h"

#include "RendererAPI.h"
#include "Renderers/ViewPreparationMath.h"

#include "SceneView.h"
#include "Math/Box.h"

namespace Durin
{
	class FPrimitiveSceneInfo;
	class FScene;

	enum class EPrimitiveVisibilityClassification : uint8
	{
		Invalid,
		Hidden,
		VisibleInside,
		VisibleIntersecting,
		VisibleCullingDisabled,
		VisibleInvalidBoundsFallback,
		VisibleInvalidViewFallback,
		FrustumCulled,
	};

	struct FPrimitiveVisibilityRecord
	{
		const FPrimitiveSceneInfo* SceneInfo = nullptr;
		EPrimitiveVisibilityClassification Classification =
			EPrimitiveVisibilityClassification::Invalid;
	};

	struct FPrimitiveVisibilityInput
	{
		FBox WorldBounds;
		bool bVisible = false;
	};
	struct FSceneVisibilityClassification
	{
		std::vector<EPrimitiveVisibilityClassification> Primitives;
		size_t TaskCount = 0;
	};
	// Consumes owned values only; no worker retains or reads a scene pointer.
	RENDERER_API auto ClassifySceneVisibility(std::vector<FPrimitiveVisibilityInput> Inputs,
		const FSceneView& View, bool bAllowTasks = true) -> FSceneVisibilityClassification;

	struct FSceneVisibilityCounts
	{
		size_t SubmittedPrimitives = 0;
		size_t HiddenPrimitives = 0;
		size_t FrustumCulledPrimitives = 0;
		size_t InvalidBoundsFallbacks = 0;
		size_t InvalidViewFallbacks = 0;
	};

	// Candidate lists and optional diagnostics; storage can be reused between views.
	struct FSceneVisibilityResult
	{
		FSceneVisibilityCounts Counts;
		std::vector<FPrimitiveVisibilityRecord> PrimitiveRecords;
		std::vector<const FPrimitiveSceneInfo*> SceneInfos;
	};

	auto PrepareSceneVisibility(const FScene& Scene, const FMainViewCullingPolicy& Policy,
		FSceneVisibilityResult& Result, bool bCollectPrimitiveRecords = false) -> void;

	// Replaces the result while retaining capacity. Records are opt-in; pointers
	// borrow scene storage and must be consumed before the scene is mutated.
	RENDERER_API auto PrepareSceneVisibility(
		const FScene& Scene,
		const FSceneView& View,
		FSceneVisibilityResult& Result,
		bool bCollectPrimitiveRecords = false
	) -> void;

	// Convenience entry point for callers that do not retain scratch storage.
	RENDERER_API auto PrepareSceneVisibility(
		const FScene& Scene,
		const FSceneView& View
	) -> FSceneVisibilityResult;
} // namespace Durin
