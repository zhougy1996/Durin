#include "Rendering/StaticMeshSceneProxy.h"
#include "Materials/MaterialRenderProxy.h"
#include "Materials/MaterialInterface.h"
#include "Rendering/SceneInterface.h"
#include "Rendering/StaticMeshBatchCollection.h"
#include "Materials/MaterialShaderMap.h"

#include "StaticMesh/StaticMeshResources.h"
#include "Threading/RunnableThread.h"

namespace Durin
{
	FStaticMeshSceneProxy::FStaticMeshSceneProxy(
		const FStaticMeshRenderData* InRenderData,
		std::vector<FMaterialRenderProxyRef> InMaterialProxies)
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
		-> const FMaterialRenderProxyRef&
	{
		static const FMaterialRenderProxyRef EmptyProxy;
		return SlotIndex < Materials.size() ? Materials[SlotIndex] : EmptyProxy;
	}

	auto FStaticMeshSceneProxy::UpdateMaterialBinding_RenderThread(
		const FMaterialRenderProxyBindingUpdate& Update) -> bool
	{
		return Update.ApplyTo(Materials);
	}

	auto FStaticMeshBatchCaptureContext::ResolveMaterial(const FMaterialRenderProxy* Key) -> const FMaterialRenderProxy*
	{
		CheckRenderingThread();
		if (const auto Found = Materials.find(Key); Found != Materials.end()) return Found->second.GetReference();
		const auto* Requested = Key;
		if (!Requested)
		{
			RecordMaterialFallbackReason(EMaterialFallbackReason::MissingProxy);
			Requested = FMaterialRenderProxy::GetDefaultMaterial_RenderThread(FSceneInterface::GetDefaultFeatureLevel());
			if (!Requested) return nullptr;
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
		auto SupportsUnifiedShadowMesh(const FMaterialRenderProxyRef& MaterialProxy, ERHIFeatureLevel FeatureLevel) -> bool
		{
			if (!MaterialProxy || !MaterialProxy->HasStableOpaqueDepth_RenderThread()) return false;
			const auto* Material = MaterialProxy->GetMaterialNoFallback(FeatureLevel);
			if (!Material) return false;
			const auto& ShaderMap = *Material->GetRenderingThreadShaderMap();
			constexpr uint8 LocalVertexFactoryUsage = 1;
			constexpr uint8 ShadowPassUsage = 4;
			return ShaderMap.GetCompilationOutput().FeatureLevel == FeatureLevel
				&& ShaderMap.GetCompilationOutput().Domain == EMaterialDomain::Surface
				&& !Material->IsTwoSided()
				&& Material->GetShadingModel() != EMaterialShadingModel::SingleLayerWater
				&& (ShaderMap.GetCompilationOutput().StaticProperties.GeometryUsage & LocalVertexFactoryUsage) != 0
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

	auto FStaticMeshSceneProxy::GetMeshElement(uint32 LODIndex, uint32 SectionIndex, FMeshBatch& OutMeshBatch) const -> void
	{
		const auto& Geometry = RenderData->LODResources[LODIndex].GeometryRecord;
		SetStaticMeshBatchGeometry(OutMeshBatch, Geometry, SectionIndex, LODIndex, static_cast<uint32>(RenderData->LODResources.size()));
		OutMeshBatch.MaterialRenderProxy = GetMaterialRenderProxy(Geometry->GetElements()[SectionIndex].MaterialSlotIndex);
		OutMeshBatch.CastShadow = GetRenderParticipation().bCastShadow;
	}

	auto FStaticMeshSceneProxy::GetShadowMeshElement(uint32 LODIndex, FMeshBatch& OutMeshBatch) const -> bool
	{
		const auto& LOD = RenderData->LODResources[LODIndex];
		if (!GetRenderParticipation().bCastShadow || !LOD.ShadowGeometryRecord) return false;
		for (const auto& Section : LOD.GeometryRecord->GetElements())
		{
			if (!SupportsUnifiedShadowMesh(GetMaterialRenderProxy(Section.MaterialSlotIndex), GetFeatureLevel()))
				return false;
		}
		SetStaticMeshBatchGeometry(OutMeshBatch, LOD.ShadowGeometryRecord, 0, LODIndex, static_cast<uint32>(RenderData->LODResources.size()));
		OutMeshBatch.MaterialRenderProxy = GetMaterialRenderProxy(LOD.ShadowGeometryRecord->GetElements().front().MaterialSlotIndex);
		OutMeshBatch.bUseForMaterial = false;
		OutMeshBatch.CastShadow = true;
		return true;
	}

	auto FStaticMeshSceneProxy::DrawStaticElements(FStaticPrimitiveDrawInterface* PDI) const -> void
	{
		CheckRenderingThread();
		if (!RenderData || !RenderData->HasValidLODLayout()) return;
		for (uint32 LODIndex = 0; LODIndex < RenderData->LODResources.size(); ++LODIndex)
		{
			const auto& LOD = RenderData->LODResources[LODIndex];
			if (!LOD.IsReadyForRendering() || !LOD.GeometryRecord) continue;
			FMeshBatch ShadowMeshBatch;
			const bool bUseUnifiedMeshForShadow = GetShadowMeshElement(LODIndex, ShadowMeshBatch);
			if (bUseUnifiedMeshForShadow) PDI->DrawMesh(ShadowMeshBatch, LOD.ScreenSize);

			for (uint32 SectionIndex = 0; SectionIndex < LOD.GeometryRecord->GetElements().size(); ++SectionIndex)
			{
				FMeshBatch MeshBatch;
				GetMeshElement(LODIndex, SectionIndex, MeshBatch);
				MeshBatch.CastShadow &= !bUseUnifiedMeshForShadow;
				PDI->DrawMesh(MeshBatch, LOD.ScreenSize);
			}
		}
	}

	auto FStaticMeshSceneProxy::CollectMeshBatches(const FMeshCollectionContext& Context,
		FMeshBatchCollector& Collector) const -> void
	{
		CollectStaticMeshAssetBatches(*this, RenderData, Context, Collector);
	}
}
