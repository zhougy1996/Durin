#pragma once

#include "CoreMinimal.h"
#include "Rendering/InstanceSceneDataBuffers.h"
#include "Rendering/StaticMeshSceneProxy.h"

namespace Durin
{
	struct FMeshInstanceRuns;

	class FInstancedStaticMeshSceneProxy : public FStaticMeshSceneProxy
	{
	public:
		ENGINE_API FInstancedStaticMeshSceneProxy(const FStaticMeshRenderData* InRenderData,
			std::vector<FMaterialRenderProxyRef> InMaterialProxies, FStaticMeshRenderInstances InInstances);
		ENGINE_API auto UpdateInstances_RenderThread(FStaticMeshRenderInstances InInstances) -> void;
		ENGINE_API auto UpdateCustomData_RenderThread(const FInstanceCustomDataUpdate& Update) -> bool;
		auto GetInstanceSceneDataBuffers() const -> const FInstanceSceneDataBuffers* override { return &InstanceSceneData; }

		auto GetLocalBounds() const -> FBox override { return LocalBounds; }
		ENGINE_API auto DrawStaticElements(FStaticPrimitiveDrawInterface* PDI) const -> void override;
		ENGINE_API auto CanBeOccluded() const -> bool override;
		ENGINE_API auto CollectMeshBatches(const FMeshCollectionContext& Context, FMeshBatchCollector& Collector) const -> void override;

	private:
		ENGINE_API auto OnTransformChanged() -> void override;
		auto SetRenderInstances(FStaticMeshRenderInstances InInstances) -> void;

		struct FInstanceGroup
		{
			std::shared_ptr<const FMeshInstanceRuns> Runs;
			size_t Representative = 0;
		};
		std::array<FInstanceGroup, 2> InstanceGroups;
		FInstanceSceneDataBuffers InstanceSceneData;
		FBox LocalBounds;
	};
}
