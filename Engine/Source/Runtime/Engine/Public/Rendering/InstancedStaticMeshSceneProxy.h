#pragma once

#include "CoreMinimal.h"
#include "Rendering/InstanceSceneDataBuffers.h"
#include "Rendering/StaticMeshSceneProxy.h"

namespace Durin
{
	class FInstancedStaticMeshSceneProxy : public FStaticMeshSceneProxy
	{
	public:
		ENGINE_API FInstancedStaticMeshSceneProxy(const FStaticMeshRenderData* InRenderData,
			std::vector<FMaterialRenderProxy*> InMaterialProxies, FStaticMeshRenderInstances InInstances);
		ENGINE_API auto UpdateInstances_RenderThread(FStaticMeshRenderInstances InInstances) -> void;
		ENGINE_API auto UpdateTransforms_RenderThread(std::span<const FInstanceTransformUpdate> Updates) -> std::vector<uint32>;
		ENGINE_API auto UpdateCustomData_RenderThread(const FInstanceCustomDataUpdate& Update) -> bool;
		auto GetInstanceSceneDataBuffers() const -> const FInstanceSceneDataBuffers* override { return &InstanceSceneData; }

		auto GetLocalBounds() const -> FBox override { return LocalBounds; }
		auto GetViewRelevance(const FSceneView& View) const -> FPrimitiveViewRelevance override
		{ return FPrimitiveSceneProxy::GetViewRelevance(View); }
		ENGINE_API auto DrawStaticElements(FStaticPrimitiveDrawInterface* PDI) const -> void override;
		ENGINE_API auto CanBeOccluded() const -> bool override;
		ENGINE_API auto CollectMeshBatches(const FMeshCollectionContext& Context, FMeshBatchCollector& Collector) const -> void override;

	private:
		ENGINE_API auto OnTransformChanged() -> void override;
		auto SetRenderInstances(FStaticMeshRenderInstances InInstances) -> void;
		auto RefreshLocalBounds(uint64 DirtyBlocks) -> void;

		FInstanceSceneDataBuffers InstanceSceneData;
		std::vector<FBox> LocalBoundsBlocks;
		FBox LocalBounds;
	};
}
