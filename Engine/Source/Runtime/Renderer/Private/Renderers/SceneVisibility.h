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

	struct FVisibleLightViewInfo
	{
		bool bVisible = false;
	};

	class FLightSceneInfo;

	// Durin batches point and spot records together and handles directionals separately.
	struct FSortedLightSceneInfo
	{
		enum class ESortKey : uint8 { Point, Spot, Directional };

		RENDERER_API explicit FSortedLightSceneInfo(const FLightSceneInfo* InLightSceneInfo);

		const FLightSceneInfo* LightSceneInfo;
		ESortKey SortKey;
		bool bClusteredDeferredNotSupported = false;
	};

	struct FSortedLightSetSceneInfo
	{
		std::vector<FSortedLightSceneInfo> SortedLights;
		size_t ClusteredSupportedEnd = 0;
		size_t LocalLightsEnd = 0;

		RENDERER_API void SortLights();
		auto GetLocalLights() const { return std::span(SortedLights).first(LocalLightsEnd); }
		auto GetDirectionalLights() const { return std::span(SortedLights).subspan(LocalLightsEnd); }
	};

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
