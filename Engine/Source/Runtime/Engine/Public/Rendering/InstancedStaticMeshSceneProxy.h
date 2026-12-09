#pragma once

#include "CoreMinimal.h"
#include "Rendering/InstancedStaticMeshRenderData.h"
#include "Rendering/StaticMeshSceneProxy.h"

namespace Durin
{
	struct FMeshInstanceRuns;

	class FInstancedStaticMeshSceneProxy : public FStaticMeshSceneProxy
	{
	public:
		ENGINE_API FInstancedStaticMeshSceneProxy(const FStaticMeshRenderData* InRenderData,
			std::vector<FMaterialRenderProxyRef> InMaterialProxies, FStaticMeshRenderInstances InInstances);
		ENGINE_API auto UpdateInstances_RenderThread(FStaticMeshRenderInstances InInstances) -> bool;
		auto GetInstanceSceneDataBuffers() const -> std::shared_ptr<const FInstanceSceneDataBuffers> override { return InstanceSceneData; }

		ENGINE_API auto GetLocalBounds() const -> FBox override;
		ENGINE_API auto DrawStaticElements(FStaticPrimitiveDrawInterface* PDI) const -> void override;
		ENGINE_API auto CanBeOccluded() const -> bool override;
		ENGINE_API auto CollectMeshBatches(const FMeshCollectionContext& Context, FMeshBatchCollector& Collector) const -> void override;

	private:
		auto SetRenderInstances(FStaticMeshRenderInstances InInstances) -> bool;

		struct FInstanceGroup
		{
			std::shared_ptr<const FMeshInstanceRuns> Runs;
			size_t Representative = 0;
		};
		std::array<FInstanceGroup, 2> InstanceGroups;
		FStaticMeshRenderInstances Instances;
		std::shared_ptr<const FInstanceSceneDataBuffers> InstanceSceneData;
	};
}
