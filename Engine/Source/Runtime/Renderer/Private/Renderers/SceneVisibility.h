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
	struct FViewInfo;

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

		RENDERER_API void GatherAndSortLights(std::span<const FLightSceneInfo* const> Lights, std::span<const FViewInfo> Views);
		RENDERER_API void SortLights();
		auto GetLocalLights() const { return std::span(SortedLights).first(LocalLightsEnd); }
		auto GetDirectionalLights() const { return std::span(SortedLights).subspan(LocalLightsEnd); }
	};

	struct FMeshViewPreparationFact
	{
		FProjectedScreenSizeResult Projected;
		std::optional<FPreparedMeshLODSelection> LOD;
		RENDERER_API void SelectLOD(std::span<const FMeshLODSelectionEntry> LODs, bool bForceLOD0);
	};

	enum class ERenderPreparationMode : uint8;
	struct FDrawCommandRelevancePacket;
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
		bool bAllowInstanceRanges = true;
		uint64 PublicationRevision = 0;
		std::vector<FPublishedMeshBuildRequest> UncachedMeshes;
		FMeshViewPreparationFact ViewFact;
		std::shared_ptr<const FMeshBatchCollector> Dynamic;

		auto NeedsMeshBuild() const -> bool { return Flags.bDynamicRelevance || !UncachedMeshes.empty(); }
	};

	// Borrowed until frame construction consumes this view's gathered elements.
	struct FMeshBuildRequest
	{
		const FPrimitiveSceneInfo* Info;
		FPrimitiveViewWork* Relevance;
		FPrimitiveSceneInfoRef Owner;
	};

	// Primitive maps use the packed scene index.
	struct FSceneVisibilityResult
	{
		FSceneViewVisibilityStatistics Counts;
		FSceneViewGeometryStatistics StaticMesh;
		FSceneViewGeometryStatistics SplineMesh;
		std::shared_ptr<const struct FHZBOcclusionFrame> Occlusion;
		std::shared_ptr<struct FHZBBoundsBatch> PendingTests;
		std::vector<uint64> FrustumVisibilityMap;
		std::vector<uint64> PrimitiveVisibilityMap;
		std::vector<FPrimitiveViewWork> PrimitiveViewRelevanceMap;
		std::vector<FMeshBuildRequest> BuildRequests;
		size_t NumDynamicPrimitives = 0;
		std::vector<std::shared_ptr<FDrawCommandRelevancePacket>> CommandPackets;
		uint64 PersistentRevision = 0;
		RENDERER_API auto AppendStaticCommands(FScene& Scene, FGPUSceneDynamicContext& Submission, FMeshDrawCommandPassSet& View,
			std::optional<std::array<float, 3>> Bias = {}) -> bool;
	};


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

		RENDERER_API void LaunchVisibilityTasks(const FScene& Scene, std::span<FViewInfo> Views,
			const FSceneViewRenderOptions& Options, bool bAllowTasks = true);
		RENDERER_API auto FinishLightVisibility() -> bool;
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
		bool bHasCasters = false;

		RENDERER_API void AddPrimitive(const FPrimitiveSceneInfo& Info, const FSceneView& View,
			FProjectedScreenSizeResult Projected, bool bAllowInstanceRanges);
		// Selection borrows Builds until the cascade has consumed its requests.
		RENDERER_API bool AppendToSelection(const FSceneView& View, FSceneVisibilityResult& Selection);
	};

	RENDERER_API auto GatherDynamicMeshElements(const FPrimitiveSceneInfo& Info, const FSceneView& View,
		FPrimitiveViewWork& Relevance,
		EMeshCollectionPurpose Purpose = EMeshCollectionPurpose::Receiver) -> size_t;
} // namespace Durin
