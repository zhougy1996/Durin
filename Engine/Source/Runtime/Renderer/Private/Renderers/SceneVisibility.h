#pragma once

#include "CoreMinimal.h"

#include "RendererAPI.h"
#include "Renderers/ViewPreparationMath.h"

#include "SceneView.h"
#include "ViewRenderStatistics.h"
#include "PrimitiveBounds.h"
#include "GPUScene.h"
#include "Rendering/MeshBatch.h"
#include "Rendering/PrimitiveRenderParticipation.h"
#include "StaticMesh/StaticMeshLODSelection.h"
#include "Tasks/Task.h"

namespace Durin
{
	class FGPUSceneDynamicContext;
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

	struct FSceneVisibilityClassification
	{
		std::vector<EPrimitiveVisibilityClassification> Primitives;
		size_t TaskCount = 0;
	};
	// All classification tasks join before the borrowed bounds can be mutated.
	RENDERER_API auto ClassifySceneVisibility(std::span<const FPrimitiveBounds> Inputs,
		std::span<const FPrimitiveFlagsCompact> Flags,
		const FSceneView& View, bool bAllowTasks = true) -> FSceneVisibilityClassification;

	struct FMeshViewPreparationFact
	{
		FProjectedScreenSizeResult Projected;
		std::optional<FPreparedMeshLODSelection> LOD;
		RENDERER_API void SelectLOD(std::span<const FMeshLODSelectionEntry> LODs, bool bForceLOD0);
	};

	struct FDynamicMeshElements
	{
		std::vector<FDynamicMeshBatch> Batches;
		bool bResourceFailure = false;
	};
	enum class ERenderPreparationMode : uint8;
	struct FDrawCommandRelevancePacket;
	struct FStaticMeshRenderObservations;
	struct FMeshDrawCommandPassSet;
	struct FPublishedMeshBuildRequest
	{
		uint32 MeshIndex;
		uint64 PassMask;
		bool bExpandRows = false;
	};

	struct FPrimitiveViewWork
	{
		FPrimitiveViewRelevance Flags;
		bool bHasCachedCommands = false;
		bool bAllowInstanceRanges = true;
		uint64 PublicationRevision = 0;
		std::vector<FPublishedMeshBuildRequest> UncachedMeshes;
		FMeshViewPreparationFact ViewFact;
		std::shared_ptr<FDynamicMeshElements> Dynamic;
	};

	// Borrowed until frame construction consumes this view's gathered elements.
	struct FMeshBuildRequest
	{
		const FPrimitiveSceneInfo* Info;
		FPrimitiveViewWork* Relevance;
		FPrimitiveSceneInfoRef Owner;
	};

	// All primitive maps use the packed scene index. Only PrepareSceneVisibility returns ordered SceneInfos.
	struct FSceneVisibilityResult
	{
		FSceneViewVisibilityStatistics Counts;
		std::shared_ptr<const struct FHZBOcclusionFrame> Occlusion;
		std::shared_ptr<struct FHZBBoundsBatch> PendingTests;
		std::vector<uint64> FrustumVisibilityMap;
		std::vector<uint64> PrimitiveVisibilityMap;
		std::vector<uint64> PrimitiveDefinitelyUnoccludedMap;
		std::vector<FPrimitiveViewWork> PrimitiveViewRelevanceMap;
		std::vector<FMeshBuildRequest> BuildRequests;
		size_t NumDynamicPrimitives = 0;
		std::vector<std::shared_ptr<FDrawCommandRelevancePacket>> CommandPackets;
		uint64 PersistentRevision = 0;
		RENDERER_API auto AppendStaticCommands(FScene& Scene, FGPUSceneDynamicContext& Submission, FMeshDrawCommandPassSet& View,
			std::optional<std::array<float, 3>> Bias = {}) -> bool;
		std::vector<FPrimitiveVisibilityRecord> PrimitiveRecords;
		std::vector<const FPrimitiveSceneInfo*> SceneInfos;
	};

	struct FViewInfo;

	// One family owns the packets until all scene readers retire, including on early returns.
	auto GatherAuxiliaryView(const FScene& Scene, const FSceneView& View, ERenderPreparationMode Mode,
		Tasks::FTask Publication)
		-> FSceneVisibilityResult;

	class FVisibilityTaskData final
	{
	public:
		RENDERER_API explicit FVisibilityTaskData(Tasks::FTask Publication = {});
		RENDERER_API ~FVisibilityTaskData();
		FVisibilityTaskData(const FVisibilityTaskData&) = delete;
		auto operator=(const FVisibilityTaskData&) -> FVisibilityTaskData& = delete;

		RENDERER_API void LaunchVisibilityTasks(const FScene& Scene, std::span<FViewInfo> Views, bool bAllowTasks = true);
		RENDERER_API auto FinishLightVisibility() -> bool;
		RENDERER_API auto GetFrustumTask(size_t ViewIndex) const -> Tasks::FTask;
		RENDERER_API auto GetRelevanceTask(size_t ViewIndex, size_t RangeIndex) const -> Tasks::FTask;
		RENDERER_API auto ProcessRenderThreadTasks(size_t ViewIndex) -> bool;
		RENDERER_API void Finish();

	private:
		struct FViewPacket;
		std::unique_ptr<FViewPacket[]> Packets;
		size_t NumViews = 0;
		Tasks::FTask Publication;
	};

	// One packed primitive range for one projection. Only frame builds retain relevance.
	struct FShadowCasterPacket
	{
		std::weak_ptr<FGPUScene> GPUScene;
		uint64 PersistentRevision = 0;
		std::shared_ptr<FDrawCommandRelevancePacket> Commands;
		std::vector<std::pair<const FPrimitiveSceneInfo*, FPrimitiveViewWork>> Builds;
		size_t NumDynamicPrimitives = 0;
		size_t Members = 0;
		size_t InvalidBoundsFallbacks = 0;

		RENDERER_API void AddPrimitive(const FPrimitiveSceneInfo& Info, const FSceneView& View,
			FProjectedScreenSizeResult Projected, uint16 CachedPasses, bool bAllowInstanceRanges);
		// Selection borrows Builds until the cascade has consumed its requests.
		RENDERER_API bool AppendToSelection(const FSceneView& View, FSceneVisibilityResult& Selection);
	};

	RENDERER_API auto GatherDynamicMeshElements(const FPrimitiveSceneInfo& Info, const FSceneView& View,
		FPrimitiveViewWork& Relevance,
		EMeshCollectionPurpose Purpose = EMeshCollectionPurpose::Receiver) -> size_t;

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
