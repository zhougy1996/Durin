#pragma once

#include "CoreMinimal.h"
#include "Materials/MaterialRenderProxy.h"

#include "Rendering/PrimitiveSceneProxy.h"
#include "Spline/SplineTypes.h"

namespace Durin
{
	struct FStaticMeshRenderData;
	class FUniformBuffer;
	class FRHICommandListBase;
	class FMeshGeometryRecord;
	class FVertexFactoryInputBinding;

	// Captures owned spline deformation state copied for render-thread use.
	struct FSplineMeshRenderDynamicData
	{
		FSplineMeshParams Params;
		FBox LocalBounds;
	};

	// Couples static-mesh resources with owned spline deformation and material state.
	class FSplineMeshSceneProxy final : public FPrimitiveSceneProxy
	{
	public:
		ENGINE_API FSplineMeshSceneProxy(const FStaticMeshRenderData* InRenderData,
			std::vector<FMaterialRenderProxyRef> InMaterialProxies,
			FSplineMeshRenderDynamicData InDynamicData);
		auto GetUsedMaterials() const -> std::span<const FMaterialRenderProxyRef> override { return Materials; }
		auto GetKind() const -> EPrimitiveSceneProxyKind override { return EPrimitiveSceneProxyKind::SplineMesh; }
		auto GetRenderData() const -> const FStaticMeshRenderData* { return RenderData; }
		auto GetDynamicData() const -> const FSplineMeshRenderDynamicData& { return DynamicData; }
		auto GetAcceptedDynamicUpdateCount() const -> uint64 { return AcceptedDynamicUpdateCount; }
		auto GetLocalBounds() const -> FBox override { return DynamicData.LocalBounds; }
		ENGINE_API auto CaptureLODSelection_RenderThread() const -> std::optional<FMeshLODSelectionSnapshot> override;
		ENGINE_API auto GetMaterialRenderProxy(uint32 SlotIndex) const -> const FMaterialRenderProxyRef&;
		ENGINE_API auto UpdateMaterialBinding_RenderThread(const FMaterialRenderProxyBindingUpdate& Update) -> bool override;
		ENGINE_API void CreateRenderThreadResources(FRHICommandListBase& Commands);
		ENGINE_API auto UpdateDynamicData_RenderThread(FRHICommandListBase& Commands, FSplineMeshRenderDynamicData InDynamicData) -> bool;
		ENGINE_API auto ResolveGeometryRecord_RenderThread(uint32 LODIndex,
			const FMeshGeometryRecord& Geometry) const
			-> std::shared_ptr<const FMeshGeometryRecord>;

		ENGINE_API auto CollectMeshBatches(const FMeshCollectionContext& Context,
			FMeshBatchCollector& Collector) const -> void override;

	private:
		const FStaticMeshRenderData* RenderData = nullptr;
		std::vector<FMaterialRenderProxyRef> Materials;

		FSplineMeshRenderDynamicData DynamicData;
		std::shared_ptr<FUniformBuffer> UniformBuffer;
		uint64 AcceptedDynamicUpdateCount = 0;
		struct FCachedBinding
		{
			uint64 GeometryRecordId = 0;
			std::shared_ptr<const FMeshGeometryRecord> Record;
		};
		// Render-thread only; at most one current deformation binding per asset LOD.
		mutable std::vector<FCachedBinding> GeometryBindings;
	};
}
