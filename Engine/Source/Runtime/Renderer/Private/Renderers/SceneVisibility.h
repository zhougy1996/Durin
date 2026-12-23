#pragma once

#include "CoreMinimal.h"

#include "RendererAPI.h"
#include "Renderers/ViewPreparationMath.h"

#include "SceneView.h"
#include "ViewRenderStatistics.h"
#include "PrimitiveBounds.h"
#include "Rendering/MeshBatch.h"
#include "Rendering/PrimitiveRenderParticipation.h"
#include "StaticMesh/StaticMeshLODSelection.h"
#include "Tasks/Task.h"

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
	struct FPrimitiveViewRelevance
	{
		uint8 bDrawRelevance : 1 = false;
		uint8 bStaticRelevance : 1 = false;
		uint8 bDynamicRelevance : 1 = false;
		uint8 bRenderInMainPass : 1 = false;
		uint8 bShadowRelevance : 1 = false;
		// Mesh indices are local to the primitive's published batch list.
		uint32 FirstStaticMesh = INDEX_NONE_U32;
		std::vector<uint32> UncachedMeshes;
		FMeshViewPreparationFact ViewFact;
		std::shared_ptr<FDynamicMeshElements> Dynamic;
	};

	// Borrowed until frame construction consumes this view's gathered elements.
	struct FMeshBuildRequest
	{
		const FPrimitiveSceneInfo* Info;
		FPrimitiveViewRelevance* Relevance;
	};

	// All primitive maps use the packed scene index. SceneInfos preserves that order.
	struct FSceneVisibilityResult
	{
		FSceneViewVisibilityStatistics Counts;
		std::shared_ptr<const struct FHZBOcclusionFrame> Occlusion;
		std::shared_ptr<struct FHZBBoundsBatch> PendingTests;
		std::vector<uint64> FrustumVisibilityMap;
		std::vector<uint64> PrimitiveVisibilityMap;
		std::vector<uint64> PrimitiveDefinitelyUnoccludedMap;
		std::vector<FPrimitiveViewRelevance> PrimitiveViewRelevanceMap;
		std::vector<uint64> StaticMeshVisibilityMap;
		std::vector<FMeshBuildRequest> BuildRequests;
		std::vector<std::shared_ptr<FDrawCommandRelevancePacket>> CommandPackets;
		uint64 PersistentRevision = 0;
		bool bForwardLit = false, bDeferredLit = false;
		RENDERER_API auto AppendStaticCommands(FScene& Scene, FMeshDrawCommandPassSet& View,
			std::optional<std::array<float, 3>> Bias = {}) -> bool;
		void SelectShadowCommands(const FPrimitiveSceneInfo& Info, const FSceneView& View,
			FPrimitiveViewRelevance& Relevance);
		bool bHasReceiverPackets = false;
		std::vector<FPrimitiveVisibilityRecord> PrimitiveRecords;
		std::vector<const FPrimitiveSceneInfo*> SceneInfos;
	};

	struct FViewInfo;

	// One family owns the packets until all scene readers retire, including on early returns.
	auto GatherAuxiliaryView(const FScene& Scene, const FSceneView& View, ERenderPreparationMode Mode)
		-> FSceneVisibilityResult;

	class FVisibilityTaskData final
	{
	public:
		RENDERER_API explicit FVisibilityTaskData(Tasks::FTask Publication = {}, bool bAllowInstanceRanges = false);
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
		bool bAllowInstanceRanges;
	};

	enum class EShadowGatherPolicy : uint8 { Auto, Inline, Tasks };
	// One stable address per cascade until collection has drained. Only the
	// owner touches mutable providers, scene caches and material state.
	struct FShadowCasterPacket
	{
		const FSceneView& View;
		std::vector<const FPrimitiveSceneInfo*> Infos;
		std::vector<uint32> ThreadBoundIndices;
		std::vector<FPrimitiveViewRelevance> Relevance;
		FSceneVisibilityResult Selection;
		Tasks::FTask Ready;
		std::optional<std::array<float, 3>> RasterBias;
		bool bSucceeded = false;

		RENDERER_API FShadowCasterPacket(const FSceneView& InView, std::vector<const FPrimitiveSceneInfo*>&& InInfos,
			EShadowGatherPolicy Policy = EShadowGatherPolicy::Auto, const Tasks::FTask& Publication = {});
		FShadowCasterPacket(const FShadowCasterPacket&) = delete;
		RENDERER_API ~FShadowCasterPacket();
		RENDERER_API void GatherThreadBound();
	};

	RENDERER_API auto GatherDynamicMeshElements(const FPrimitiveSceneInfo& Info, const FSceneView& View,
		FPrimitiveViewRelevance& Relevance, bool bAllowInstanceRanges,
		EMeshCollectionPurpose Purpose = EMeshCollectionPurpose::Receiver) -> void;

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
