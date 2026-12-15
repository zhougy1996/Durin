#pragma once

#include "CoreMinimal.h"
#include "RendererAPI.h"
#include "GPUScene.h"
#include "PrimitiveSceneShaderData.h"
#include "InstanceUniformShaderParameters.h"
#include "RDG/RDG.h"

namespace Durin
{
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

	struct FGPUSceneInstanceRange
	{
		uint32 FirstInstance;
		uint32 NumInstances;
	};
	struct FGPUScenePrimitiveData
	{
		uint32 InstanceId = INDEX_NONE_U32;
		uint32 InstanceIdOffset = INDEX_NONE_U32;
		std::vector<FGPUSceneInstanceRange> InstanceRanges;
		uint32 RangeInstanceCount = 0;
		auto HasInstanceId() const -> bool { return InstanceId != INDEX_NONE_U32; }
		auto FitsInstanceCount(uint32 Count) const -> bool
		{
			return InstanceId < Count && std::ranges::all_of(InstanceRanges, [Count](const auto& Range) {
				return uint64(Range.FirstInstance) + Range.NumInstances <= Count;
			});
		}
	};
	// Borrowed for the owning renderer or standalone submission only.
	struct FGPUScenePrimitiveCollection
	{
		FGPUSceneDynamicContext* Context = nullptr;
		std::vector<FGPUScenePrimitiveData> Records;

		auto MatchesSubmission(const FGPUSceneDynamicContext& Expected) const -> bool
		{
			if (Context) return Context == &Expected;
			return std::ranges::none_of(Records, &FGPUScenePrimitiveData::HasInstanceId);
		}
	};
	struct FPreparedStaticMeshView;
	class FGPUScenePrimitiveCollector
	{
	public:
		explicit FGPUScenePrimitiveCollector(const FPreparedStaticMeshView& View) : Prepared(View) {}
		auto Add(uint32 Index) -> void { Indices.push_back(Index); }
		auto Commit(FGPUSceneDynamicContext& Context, std::span<FGPUScenePrimitiveData> Results) const -> bool;
	private:
		const FPreparedStaticMeshView& Prepared;
		std::vector<uint32> Indices;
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
		auto GetAttributeUploadRanges() const -> uint32 { return PendingUpdate.UploadRanges; }
		auto GetGPUScene() const -> FGPUScene& { return *GPUScene; }
		auto IsUsingPersistentGPUScene() const -> bool { return !bStandaloneScene; }
		auto CommitPrimitives(FGPUScenePrimitiveCollection& Results, std::span<const uint32> Counts,
			const FGPUScenePrimitiveCollector& Dynamic, std::vector<uint32>* DirectIds) -> bool;
		RENDERER_API auto Upload(FRDGBuilder& Graph) -> bool;

	private:
		friend class FGPUScenePrimitiveCollector;
		std::shared_ptr<FGPUScene> GPUScene;
		std::vector<FGPUSceneDynamicAllocation> Allocations;
		bool bStandaloneScene = false;
		enum class ECollectionState : uint8 { Empty, Collecting, Frozen };
		ECollectionState CollectionState = ECollectionState::Empty;
		FGPUSceneUpdateResult PendingUpdate;
		std::vector<std::pair<FRDGPassHandle, uint32>> InstanceIdUploads;
	};

}
