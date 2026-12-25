#pragma once

#include "CoreMinimal.h"
#include "Materials/MaterialRenderProxy.h"

#include "Rendering/StaticMeshSceneProxy.h"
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

	enum class ESplineMeshUpdate : uint8 { Rejected, Parameters, Raster, Binding };

	// Couples static-mesh resources with owned spline deformation and material state.
	class FSplineMeshSceneProxy : public FStaticMeshSceneProxy
	{
	public:
		ENGINE_API FSplineMeshSceneProxy(const FStaticMeshRenderData* InRenderData,
			std::vector<FMaterialRenderProxy*> InMaterialProxies,
			FSplineMeshRenderDynamicData InDynamicData);
		auto GetKind() const -> EPrimitiveSceneProxyKind override { return EPrimitiveSceneProxyKind::SplineMesh; }
		auto GetDynamicData() const -> const FSplineMeshRenderDynamicData& { return DynamicData; }
		auto GetAcceptedDynamicUpdateCount() const -> uint64 { return AcceptedDynamicUpdateCount; }
		auto GetLocalBounds() const -> FBox override { return DynamicData.LocalBounds; }
		ENGINE_API void CreateRenderThreadResources(FRHICommandListBase& Commands);
		static auto ComputeDeformationRaster(const FSplineMeshParams& Params) -> FMeshDeformationRasterState;
		auto GetDeformationRaster() const -> FMeshDeformationRasterState { return DeformationRaster; }
		ENGINE_API auto UpdateDynamicData_RenderThread(FRHICommandListBase& Commands, FSplineMeshRenderDynamicData InDynamicData) -> ESplineMeshUpdate;
		ENGINE_API auto ResolveGeometryRecord_RenderThread(uint32 LODIndex,
			const FMeshGeometryRecord& Geometry) const
			-> std::shared_ptr<const FMeshGeometryRecord>;

		ENGINE_API auto DrawStaticElements(FStaticPrimitiveDrawInterface* PDI) const -> void override;

	protected:
		ENGINE_API auto GetMeshElement(uint32 LODIndex, uint32 SectionIndex, FMeshBatch& Out) const -> bool override;
		ENGINE_API auto GetShadowMeshElement(uint32 LODIndex, FMeshBatch& Out) const -> bool override;

	private:
		auto BindSpline(uint32 LODIndex, FMeshBatch& Out) const -> bool;
		FSplineMeshRenderDynamicData DynamicData;
		FMeshDeformationRasterState DeformationRaster;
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
