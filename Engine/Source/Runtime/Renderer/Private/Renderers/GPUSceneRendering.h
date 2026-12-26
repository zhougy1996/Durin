#pragma once

#include "CoreMinimal.h"
#include "RendererAPI.h"
#include "GPUScene.h"
#include "Rendering/MeshBatch.h"
#include "Rendering/PrimitiveCustomData.h"
#include "PrimitiveSceneShaderData.h"
#include "InstanceUniformShaderParameters.h"
#include "RDG/RDG.h"

namespace Durin
{
	class FPrimitiveSceneInfo;
	class FGPUSceneDynamicContext;
	// Owned by the author of a single scene graph, including standalone captures.
	class FSceneUniformBuffer
	{
	public:
		auto Set(const FGPUScene& Scene) -> void
		{
			require(!GPUScene);
			GPUScene = &Scene;
		}
		auto IsFor(const FGPUScene& Scene) const -> bool { return GPUScene == &Scene; }
		RENDERER_API auto GetBuffer(FRDGBuilder& GraphBuilder) -> TRDGUniformBufferRef<FGPUSceneResourceParameters>;
	private:
		friend struct FSceneUniformBufferTestAccess;
		const FGPUScene* GPUScene = nullptr;
		TRDGUniformBufferRef<FGPUSceneResourceParameters> Buffer;
	};

	struct FGPUScenePrimitiveData
	{
		uint32 InstanceId = INDEX_NONE_U32;
		// Snapshot the allocation extent with its base. For validated subsets
		// this bounds the runs, while only dense draws use it as a draw count.
		uint32 SceneInstanceCount = 0;
		std::shared_ptr<const FMeshInstanceRuns> Runs;
		auto HasInstanceId() const -> bool { return InstanceId != INDEX_NONE_U32; }
		auto GetInstanceCountOverride() const -> uint32 { return Runs ? Runs->NumInstances : SceneInstanceCount; }
		auto ForEachInstanceRange(auto&& Visit) const -> void
		{
			if (!Runs) Visit(InstanceId, std::max(1u, SceneInstanceCount));
			else Runs->ForEachRun([&](const FMeshInstanceRun& Run) {
				Visit(InstanceId + Run.FirstRelativeInstance, Run.GetNumInstances());
			});
		}
		auto FitsInstanceCount(uint32 Count) const -> bool
		{
			if (InstanceId >= Count) return false;
			if (!Runs) return SceneInstanceCount <= Count - InstanceId;
			if (SceneInstanceCount && SceneInstanceCount <= Count - InstanceId) return true;
			for (const auto& Page : Runs->Pages)
				for (const auto& Run : Page.GetRuns(Runs->Sign))
					if (Run.LastRelativeInstance < Run.FirstRelativeInstance || Run.LastRelativeInstance >= Count - InstanceId) return false;
			return true;
		}
	};

	enum class EInstanceSelectionError : uint8 { Empty, Stale, InvalidAddress };
	using FResolvedSceneInstance = std::expected<FGPUScenePrimitiveData, EInstanceSelectionError>;

	// Only the submission owns allocations. Passes copy IDs and retain immutable relative runs.
	struct FGPUSceneView
	{
		FGPUSceneDynamicContext* Context = nullptr;
		uint64 PersistentRevision = 0;
		uint32 FirstDynamicInstance = INDEX_NONE_U32;
		uint32 NumDynamicInstances = 0;

		RENDERER_API auto GetPersistentInstance(const FPrimitiveSceneInfo& Info, const FMeshBatch& Mesh) const -> FResolvedSceneInstance;
		RENDERER_API auto MatchesSubmission(const FGPUSceneDynamicContext& Expected) const -> bool;
		RENDERER_API auto Bind(FGPUSceneDynamicContext& Submission, uint64 Revision, size_t NumDynamic = 0) -> bool;
		RENDERER_API auto WriteDynamicPrimitive(const FDynamicMeshBatch& Batch) -> FGPUScenePrimitiveData;
	};
	// A submission-scoped upload owner for dynamic/unpublished mesh facts. Scene
	// members reuse persistent attributes; ID lists belong to this submission.
	class FGPUSceneDynamicContext
	{
	public:
		RENDERER_API explicit FGPUSceneDynamicContext(std::shared_ptr<FGPUScene> InGPUScene = {});
		RENDERER_API ~FGPUSceneDynamicContext();
		FGPUSceneDynamicContext(const FGPUSceneDynamicContext&) = delete;
		auto operator=(const FGPUSceneDynamicContext&) -> FGPUSceneDynamicContext& = delete;
		RENDERER_API auto RegisterGraphUse(const FRDGBuilder& Graph) -> bool;
		RENDERER_API auto UploadInstanceIds(FRDGBuilder& Graph, std::span<const uint32> Ids) -> FRDGBufferRef;
		void TrackInstanceIdUpload(FRDGPassHandle Pass, uint32 Bytes, bool CreatesBuffer)
		{ InstanceIdUploads.push_back({Pass, Bytes, CreatesBuffer}); }
		auto GetAttributeUploadRanges() const -> uint32 { return PendingUpdate.UploadRanges; }
		auto GetGPUScene() const -> FGPUScene& { return *GPUScene; }
		auto IsUsingPersistentGPUScene() const -> bool { return !bStandaloneScene; }
		RENDERER_API auto Upload(FRDGBuilder& Graph) -> bool;

	private:
		friend struct FGPUSceneView;
		uint64 BoundRevision = 0;
		uint32 PendingInstances = 0;
		std::shared_ptr<FGPUScene> GPUScene;
		std::vector<FGPUSceneDynamicAllocation> Allocations;
		bool bStandaloneScene = false;
		enum class ECollectionState : uint8 { Empty, Collecting, Frozen };
		ECollectionState CollectionState = ECollectionState::Empty;
		FGPUSceneUpdateResult PendingUpdate;
		struct FInstanceIdUpload { FRDGPassHandle Pass; uint32 Bytes; bool CreatesBuffer; };
		std::vector<FInstanceIdUpload> InstanceIdUploads;
	};

}
