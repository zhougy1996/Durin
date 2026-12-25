#include "Rendering/StaticMeshSceneProxy.h"
#include "Materials/MaterialRenderProxy.h"
#include "Materials/MaterialInterface.h"
#include "Rendering/SceneInterface.h"
#include "Rendering/MeshBatch.h"
#include "Materials/MaterialShaderMap.h"

#include "StaticMesh/StaticMeshResources.h"
#include "Threading/RunnableThread.h"

namespace Durin
{
	FStaticMeshSceneProxy::FStaticMeshSceneProxy(
		const FStaticMeshRenderData* InRenderData,
		std::vector<FMaterialRenderProxy*> InMaterialProxies)
		: RenderData(InRenderData)
		, Materials(std::move(InMaterialProxies))
	{
	}

	auto FStaticMeshSceneProxy::GetRenderData() const -> const FStaticMeshRenderData*
	{
		return RenderData;
	}

	auto FStaticMeshSceneProxy::CaptureLODSelection_RenderThread() const -> std::optional<FMeshLODSelectionSnapshot>
	{
		CheckRenderingThread();
		return CaptureStaticMeshLODSelection(RenderData ? std::span<const FStaticMeshLODResources>(RenderData->LODResources)
			: std::span<const FStaticMeshLODResources>{});
	}

	auto FStaticMeshSceneProxy::GetLocalBounds() const -> FBox
	{
		return RenderData ? RenderData->LocalBounds : FBox{};
	}

	auto FStaticMeshSceneProxy::GetMaterialRenderProxy(uint32 SlotIndex) const
		-> FMaterialRenderProxy*
	{
		return SlotIndex < Materials.size() ? Materials[SlotIndex] : nullptr;
	}

	auto FStaticMeshBatchCaptureContext::ResolveMaterial(const FMaterialRenderProxy* Key) -> const FMaterialRenderProxy*
	{
		CheckRenderingThread();
		if (const auto Found = Materials.find(Key); Found != Materials.end()) return Found->second;
		const auto* Requested = Key;
		if (!Requested)
		{
			Requested = FMaterialRenderProxy::GetDefaultMaterial_RenderThread(FSceneInterface::GetDefaultFeatureLevel());
			require(Requested);
		}
		const FMaterialRenderProxy* Selected = nullptr;
		Requested->GetMaterialWithFallback(Requested->GetFeatureLevel(), Selected);
		Materials.emplace(Key, Selected);
		return Selected;
	}

	auto FStaticMeshSceneProxy::CanBeOccluded() const -> bool
	{
		CheckRenderingThread();
		return typeid(*this) == typeid(FStaticMeshSceneProxy) && HasStableOpaqueDepth_RenderThread();
	}

	auto FStaticMeshSceneProxy::HasStableOpaqueDepth_RenderThread() const -> bool
	{
		return RenderData && RenderData->HasValidLODLayout() && std::ranges::all_of(RenderData->GetReferencedMaterialSlots_RenderThread(), [&](uint32 MaterialSlotIndex) {
			const auto& MaterialProxy = GetMaterialRenderProxy(MaterialSlotIndex);
			return MaterialProxy && MaterialProxy->HasStableOpaqueDepth_RenderThread();
		});
	}

	namespace
	{
		auto SupportsUnifiedShadowMesh(FMaterialRenderProxy* MaterialProxy, ERHIFeatureLevel FeatureLevel, uint8 RequiredGeometryUsage) -> bool
		{
			if (!MaterialProxy || !MaterialProxy->HasStableOpaqueDepth_RenderThread()) return false;
			const auto* Material = MaterialProxy->GetMaterialNoFallback(FeatureLevel);
			if (!Material) return false;
			const auto& ShaderMap = *Material->GetRenderingThreadShaderMap();
			constexpr uint8 ShadowPassUsage = 4;
			return ShaderMap.GetCompilationOutput().FeatureLevel == FeatureLevel
				&& ShaderMap.GetCompilationOutput().Domain == EMaterialDomain::Surface
				&& !Material->IsTwoSided()
				&& Material->GetShadingModel() != EMaterialShadingModel::SingleLayerWater
				&& (ShaderMap.GetCompilationOutput().StaticProperties.GeometryUsage & RequiredGeometryUsage) != 0
				&& (ShaderMap.GetCompilationOutput().StaticProperties.PassUsage & ShadowPassUsage) != 0;
		}

		auto SetStaticMeshBatchGeometry(FMeshBatch& MeshBatch, const FMeshGeometryRecord::FRef& Geometry,
			uint32 SegmentIndex, uint32 LODIndex, uint32 LODCount) -> void
		{
			MeshBatch.GeometryRecord = Geometry;
			MeshBatch.Binding = Geometry->GetBinding();
			MeshBatch.FactoryKey = MeshBatch.Binding->GetFactoryKey();
			MeshBatch.LayoutKey = MeshBatch.Binding->GetLayoutKey();
			MeshBatch.SegmentIndex = SegmentIndex;
			MeshBatch.RequestedLOD = MeshBatch.SelectedLOD = LODIndex;
			MeshBatch.LODCount = LODCount;
			MeshBatch.PrimitiveIdMode = EPrimitiveIdMode::PrimID_FromPrimitiveSceneInfo;
		}
	}

	auto FStaticMeshSceneProxy::GetMeshElement(uint32 LODIndex, uint32 SectionIndex, FMeshBatch& OutMeshBatch) const -> bool
	{
		const auto& Geometry = RenderData->LODResources[LODIndex].GeometryRecord;
		SetStaticMeshBatchGeometry(OutMeshBatch, Geometry, SectionIndex, LODIndex, static_cast<uint32>(RenderData->LODResources.size()));
		OutMeshBatch.CastShadow = GetRenderParticipation().bCastShadow;
		return true;
	}

	auto FStaticMeshSceneProxy::GetShadowMeshElement(uint32 LODIndex, FMeshBatch& OutMeshBatch) const -> bool
	{
		const auto& LOD = RenderData->LODResources[LODIndex];
		if (!GetRenderParticipation().bCastShadow || !LOD.ShadowGeometryRecord) return false;
		constexpr uint8 LocalUsage = 1, SplineUsage = 2;
		const auto Usage = GetKind() == EPrimitiveSceneProxyKind::SplineMesh ? SplineUsage : LocalUsage;
		for (const auto& Section : LOD.GeometryRecord->GetElements())
		{
			if (!SupportsUnifiedShadowMesh(GetMaterialRenderProxy(Section.MaterialSlotIndex), GetFeatureLevel(), Usage))
				return false;
		}
		SetStaticMeshBatchGeometry(OutMeshBatch, LOD.ShadowGeometryRecord, 0, LODIndex, static_cast<uint32>(RenderData->LODResources.size()));
		OutMeshBatch.bUseForMaterial = false;
		OutMeshBatch.CastShadow = true;
		return true;
	}

	template<typename F>
	auto FStaticMeshSceneProxy::EnumerateLOD(uint32 LODIndex, F&& Submit) const -> void
	{
		const auto& LOD = RenderData->LODResources[LODIndex];
		const auto Emit = [&](FMeshBatch& Batch) {
			const auto Slot = Batch.GeometryRecord->GetElements()[Batch.SegmentIndex].MaterialSlotIndex;
			Submit(Batch, GetMaterialRenderProxy(Slot));
		};
		FMeshBatch Shadow;
		const bool Unified = GetShadowMeshElement(LODIndex, Shadow);
		if (Unified) Emit(Shadow);
		for (uint32 Index = 0; Index < LOD.GeometryRecord->GetElements().size(); ++Index)
		{
			FMeshBatch Mesh;
			if (!GetMeshElement(LODIndex, Index, Mesh)) continue;
			Mesh.CastShadow &= !Unified;
			Emit(Mesh);
		}
	}

	auto FStaticMeshSceneProxy::DrawStaticElements(FStaticPrimitiveDrawInterface* PDI) const -> void
	{
		CheckRenderingThread();
		if (!RenderData || !RenderData->HasValidLODLayout()) return;
		for (uint32 Index = 0; Index < RenderData->LODResources.size(); ++Index)
		{
			const auto& LOD = RenderData->LODResources[Index];
			if (!LOD.IsReadyForRendering() || !LOD.GeometryRecord) continue;
			EnumerateLOD(Index, [&](FMeshBatch& Batch, const FMaterialRenderProxy* Material) {
				PDI->DrawMesh(Batch, LOD.ScreenSize, Material);
				// Both raster variants exist before the first instance or view arrives.
				if (Batch.bFetchInstanceCountFromScene)
				{
					Batch.Winding = -1;
					PDI->DrawMesh(Batch, LOD.ScreenSize, Material);
				}
			});
		}
	}

	auto FStaticMeshSceneProxy::CollectMeshBatches(const FMeshCollectionContext& Context,
		FMeshBatchCollector& Collector) const -> void
	{
		CheckRenderingThread();
		if (!RenderData || !RenderData->HasValidLODLayout())
			return Collector.RecordOutcome(EGeometrySubmissionOutcome::ResourceFailure);
		const auto& LODs = RenderData->LODResources;
		const uint32 Requested = Context.PreparedLOD ? Context.PreparedLOD->Requested
			: Context.bForceLOD0 ? 0u : SelectStaticMeshLOD(Context.NormalizedScreenSize, LODs);
		const uint32 Selected = Context.PreparedLOD ? Context.PreparedLOD->Selected : ResolveAvailableStaticMeshLOD(Requested, LODs);
		if (Requested >= LODs.size() || Selected >= LODs.size() || !LODs[Selected].IsReadyForRendering()
			|| !LODs[Selected].GeometryRecord)
			return Collector.RecordOutcome(EGeometrySubmissionOutcome::ResourceFailure);
		EnumerateLOD(Selected, [&](FMeshBatch& Element, FMaterialRenderProxy* Material) {
			if (Context.Purpose == EMeshCollectionPurpose::Shadow ? !Element.CastShadow : !Element.bUseForMaterial) return;
			FDynamicMeshBatch Batch{std::move(Element)};
			Batch.RequestedLOD = Requested;
			Batch.PrimitiveId = Context.PrimitiveId;
			Batch.BatchId = Context.BatchId + Batch.SegmentIndex;
			Batch.InstanceSceneDataId = Context.InstanceSceneDataId;
			Batch.CustomPrimitiveData = Context.CustomPrimitiveData;
			Batch.CustomInstanceData = Context.CustomInstanceData;
			Batch.LocalToWorld = Context.LocalToWorld;
			Batch.Winding = Context.Winding;
			Batch.WorldBounds = Context.WorldBounds;
			Batch.PublishedMaterials.push_back(Material);
			SubmitDynamicMeshElement(Context, std::move(Batch), Collector);
		});
	}

	auto FStaticMeshSceneProxy::SubmitDynamicMeshElement(const FMeshCollectionContext&,
		FDynamicMeshBatch Batch, FMeshBatchCollector& Collector) const -> void
	{
		Collector.Add(std::move(Batch));
	}
}
