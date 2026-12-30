#pragma once

#include "CoreMinimal.h"
#include "RendererAPI.h"
#include "GPUScene.h"
#include "Rendering/MeshBatch.h"

namespace Durin
{
	class FPrimitiveSceneInfo;

	struct FGPUScenePrimitiveData
	{
		uint32 InstanceId = INDEX_NONE_U32;
		// Snapshot the allocation extent with its base. For validated subsets
		// this bounds the runs, while only dense draws use it as a draw count.
		uint32 SceneInstanceCount = 0;
		std::shared_ptr<const FMeshInstanceRuns> Runs;
		bool bSceneRow = false;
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

	enum class EInstanceSelectionError : uint8 { Empty, InvalidAddress };
	using FResolvedSceneInstance = std::expected<FGPUScenePrimitiveData, EInstanceSelectionError>;

	struct FGPUSceneInstanceRange
	{
		uint32 Offset = 0, Count = 0;
	};

	// Primitive IDs restart each submission. Instance spans stay reserved until teardown.
	class FGPUSceneDynamicContext
	{
	public:
		RENDERER_API explicit FGPUSceneDynamicContext(std::shared_ptr<FGPUScene> InGPUScene = {});
		RENDERER_API ~FGPUSceneDynamicContext();
		FGPUSceneDynamicContext(const FGPUSceneDynamicContext&) = delete;
		auto operator=(const FGPUSceneDynamicContext&) -> FGPUSceneDynamicContext& = delete;
		auto GetGPUScene() const -> FGPUScene& { return *GPUScene; }

	private:
		friend class FGPUScenePrimitiveCollector;
		friend class FGPUScene;
		std::shared_ptr<FGPUScene> GPUScene;
		struct FDynamicPrimitive
		{
			uint32 PrimitiveId, InstanceId;
			FPrimitiveSceneShaderData Primitive;
			FPrimitiveCustomData Payload;
		};
		std::vector<FDynamicPrimitive> DynamicPrimitives;
		std::vector<FGPUSceneInstanceRange> InstanceRanges;
		uint32 NumDynamicPrimitives = 0;
		bool bCommitted = false;
	};

	// One view builds its pass inputs here. Only resolved addresses reach mesh passes.
	class FGPUScenePrimitiveCollector
	{
	public:
		RENDERER_API FGPUScenePrimitiveCollector(FGPUSceneDynamicContext& Context, size_t Count);
		FGPUScenePrimitiveCollector(const FGPUScenePrimitiveCollector&) = delete;
		auto operator=(const FGPUScenePrimitiveCollector&) -> FGPUScenePrimitiveCollector& = delete;
		RENDERER_API auto GetPersistentInstance(const FPrimitiveSceneInfo& Info, const FMeshBatch& Mesh) const -> FResolvedSceneInstance;
		RENDERER_API auto WriteDynamicPrimitive(const FDynamicMeshBatch& Batch) -> FGPUScenePrimitiveData;
		auto IsComplete() const -> bool { return Written == Instances.Count; }

	private:
		FGPUSceneDynamicContext& Context;
		FGPUSceneInstanceRange Instances;
		uint32 PrimitiveOffset = 0;
		uint32 Written = 0;
	};
}
