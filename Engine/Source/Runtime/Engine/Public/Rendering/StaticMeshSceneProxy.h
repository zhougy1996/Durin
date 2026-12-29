#pragma once

#include "CoreMinimal.h"

#include "Rendering/PrimitiveSceneProxy.h"
#include "Rendering/StaticMeshBatchPublication.h"

namespace Durin
{
	struct FStaticMeshRenderData;
	struct FMeshBatch;
	struct FDynamicMeshBatch;

	// Couples static-mesh render resources with ordered per-slot material bindings.
	class FStaticMeshSceneProxy : public FPrimitiveSceneProxy
	{
	public:
		ENGINE_API explicit FStaticMeshSceneProxy(
			const FStaticMeshRenderData* InRenderData,
			std::vector<FMaterialRenderBinding*> InMaterialBindings);

		ENGINE_API auto GetRenderData() const -> const FStaticMeshRenderData*;
		auto GetViewRelevance(const FSceneView& View) const -> FPrimitiveViewRelevance override
		{
			auto Result = FPrimitiveSceneProxy::GetViewRelevance(View);
			Result.bStaticRelevance = true;
			Result.bDynamicRelevance = false;
			return Result;
		}
		ENGINE_API auto DrawStaticElements(FStaticPrimitiveDrawInterface* PDI) const -> void override;
		auto GetUsedMaterials() const -> std::span<FMaterialRenderBinding* const> override { return Materials; }
		auto GetKind() const -> EPrimitiveSceneProxyKind override { return EPrimitiveSceneProxyKind::StaticMesh; }
		ENGINE_API auto GetLocalBounds() const -> FBox override;
		ENGINE_API auto CanBeOccluded() const -> bool override;
		ENGINE_API auto CaptureLODSelection_RenderThread() const -> std::optional<FMeshLODSelectionSnapshot> override;

		ENGINE_API auto GetMaterialRenderBinding(uint32 SlotIndex) const
			-> FMaterialRenderBinding*;

		ENGINE_API auto CollectMeshBatches(const FMeshCollectionContext& Context,
			FMeshBatchCollector& Collector) const -> void override;

	protected:
		ENGINE_API auto HasStableOpaqueDepth_RenderThread() const -> bool;

		ENGINE_API virtual auto SubmitDynamicMeshElement(const FMeshCollectionContext& Context,
			FDynamicMeshBatch Batch, FMeshBatchCollector& Collector) const -> void;
		ENGINE_API virtual auto GetMeshElement(uint32 LODIndex, uint32 SectionIndex, FMeshBatch& OutMeshBatch) const -> bool;
		ENGINE_API virtual auto GetShadowMeshElement(uint32 LODIndex, FMeshBatch& OutMeshBatch) const -> bool;

	private:
		template<typename F> auto EnumerateLOD(uint32 LODIndex, F&& Submit) const -> void;

		// Non-owning borrow bounded by the component render-state lifetime. The
		// component removes this proxy before the asset retires the render data.
		const FStaticMeshRenderData* RenderData = nullptr;
		std::vector<FMaterialRenderBinding*> Materials;
	};
}
