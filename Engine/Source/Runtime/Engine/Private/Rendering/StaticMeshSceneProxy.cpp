#include "Rendering/StaticMeshSceneProxy.h"
#include "Rendering/StaticMeshBatchCollection.h"
#include "Rendering/PrimitiveSceneTransform.h"
#include "Materials/MaterialShaderMap.h"
#include "InstanceUniformShaderParameters.h"

#include "StaticMesh/StaticMeshResources.h"
#include "Threading/RunnableThread.h"

namespace Durin
{
	FStaticMeshSceneProxy::FStaticMeshSceneProxy(
		const FStaticMeshRenderData* InRenderData,
		std::vector<FMaterialRenderProxyRef> InMaterialProxies, FStaticMeshRenderInstances InInstances)
		: RenderData(InRenderData)
		, Materials(std::move(InMaterialProxies))
	{
		requiref(SetRenderInstances(std::move(InInstances)), "StaticMesh proxy requires valid render instances.");
	}

	auto FStaticMeshSceneProxy::SetRenderInstances(FStaticMeshRenderInstances InInstances) -> bool
	{
		if (InInstances && !ValidateStaticMeshRenderInstances(*InInstances)) return false;
		Instances = std::move(InInstances);
		InstanceSceneData.reset();
		InstanceGroups = {};
		if (Instances)
		{
			auto Snapshot = std::make_shared<FInstanceSceneDataBuffers>();
			Snapshot->Instances.reserve(Instances->size());
			for (const auto& Instance : *Instances)
				Snapshot->Instances.push_back({{Instance.Id}, Instance.LocalToPrimitive,
					RenderData ? RenderData->LocalBounds : FBox{}, Instance.CustomData});
			InstanceSceneData = std::move(Snapshot);

			std::vector<size_t> Indices;
			Indices.reserve(Instances->size());
			for (size_t Index = 0; Index < Instances->size(); ++Index) Indices.push_back(Index);
			std::ranges::sort(Indices, {}, [&](size_t Index) { return (*Instances)[Index].Id; });

			std::array<FMeshInstanceRuns, 2> Groups;
			std::optional<bool> PreviousReversed;
			for (size_t Index : Indices)
			{
				const auto& Instance = (*Instances)[Index];
				if (!FPrimitiveSceneTransform(Instance.LocalToPrimitive).bValid) return true;
				const bool bReversed = Math::LinearDeterminant(Instance.LocalToPrimitive) < 0.0;
				auto& Group = Groups[bReversed];
				if (Group.Runs.empty()) InstanceGroups[bReversed].Representative = Index;
				if (PreviousReversed != bReversed) Group.Runs.push_back({{Instance.Id}, 0});
				++Group.Runs.back().NumInstances;
				++Group.NumInstances;
				PreviousReversed = bReversed;
			}
			for (size_t Index = 0; Index < Groups.size(); ++Index)
				if (Groups[Index].NumInstances) InstanceGroups[Index].Runs = std::make_shared<const FMeshInstanceRuns>(std::move(Groups[Index]));
		}
		return true;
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
		if (!RenderData) return {};
		if (!Instances) return RenderData->LocalBounds;
		FBox Bounds;
		for (const auto& Instance : *Instances)
		{
			const auto Transformed = TransformPrimitiveBounds(RenderData->LocalBounds, Instance.LocalToPrimitive);
			if (Transformed.bIsValid) { Bounds.AddPoint(Transformed.Min); Bounds.AddPoint(Transformed.Max); }
		}
		return Bounds;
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
		CheckRenderingThread();
		if (Update.SlotIndex >= Materials.size()) return false;
		Materials[Update.SlotIndex] = Update.MaterialProxy;
		RecordMaterialBindingUpdate();
		return true;
	}

	auto FStaticMeshBatchCaptureContext::ResolveMaterial(const FMaterialRenderProxyRef& Proxy) -> const FMaterialRenderData&
	{
		CheckRenderingThread();
		const auto Key = Proxy.GetReference();
		if (const auto Found = Materials.find(Key); Found != Materials.end()) return Found->second;
		return Materials.emplace(Key, QueryMeshMaterial_RenderThread(Proxy)).first->second;
	}

	auto FStaticMeshSceneProxy::CanBeOccluded() const -> bool
	{
		CheckRenderingThread();
		if (typeid(*this) != typeid(FStaticMeshSceneProxy) || !RenderData) return false;
		return RenderData->HasValidLODLayout() && std::ranges::all_of(RenderData->GetReferencedMaterialSlots_RenderThread(), [&](uint32 MaterialSlotIndex) {
			const auto& MaterialProxy = GetMaterialRenderProxy(MaterialSlotIndex);
			return MaterialProxy && MaterialProxy->HasStableOpaqueDepth_RenderThread();
		});
	}

	namespace
	{
		auto SupportsUnifiedShadowMesh(const FMaterialRenderProxyRef& MaterialProxy, ERHIFeatureLevel FeatureLevel) -> bool
		{
			if (!MaterialProxy || !MaterialProxy->HasStableOpaqueDepth_RenderThread()) return false;
			const auto& Material = *MaterialProxy->GetMaterialNoFallback();
			const auto& ShaderMap = *Material.ShaderMap;
			constexpr uint8 LocalVertexFactoryUsage = 1;
			constexpr uint8 ShadowPassUsage = 4;
			return Material.ShaderMap->GetCompilationOutput().FeatureLevel == FeatureLevel
				&& ShaderMap.GetCompilationOutput().Domain == EMaterialDomain::Surface
				&& !Material.PlanningPassIdentity.bTwoSided
				&& Material.PlanningPassIdentity.ShaderMap.ShadingModel != EMaterialShadingModel::SingleLayerWater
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
		if (Instances || !RenderData || !RenderData->HasValidLODLayout()) return;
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
		if (!Instances) return CollectStaticMeshAssetBatches(*this, RenderData, Context, Collector);
		if (!RenderData) return;
		if (Context.bAllowInstanceRanges && Context.PreparedLOD && Context.WorldBounds.bIsValid
			&& Context.PreparedLOD->Selected < RenderData->LODResources.size()
			&& std::ranges::any_of(InstanceGroups, [](const auto& Group) { return Group.Runs && Group.Runs->NumInstances > 1; }))
		{
			const auto& Geometry = RenderData->LODResources[Context.PreparedLOD->Selected].GeometryRecord;
			if (Geometry && std::ranges::all_of(Geometry->GetElements(), [&](const auto& Section) {
				const auto Material = QueryMeshMaterial_RenderThread(GetMaterialRenderProxy(Section.MaterialSlotIndex));
				return Material.PlanningPassIdentity.ShaderMap.BlendMode == EMaterialBlendMode::Opaque
					&& Material.PlanningPassIdentity.ShaderMap.ShadingModel != EMaterialShadingModel::SingleLayerWater
					&& Section.Draw.bIndexed && Section.InstanceStreams.empty() && Section.Draw.InstanceCount == 1;
			}))
			{
				for (const auto& Group : InstanceGroups)
				{
					if (!Group.Runs) continue;
					const auto& Instance = (*Instances)[Group.Representative];
					auto GroupContext = Context;
					GroupContext.BatchId = Instance.Id;
					GroupContext.InstanceSceneDataId = {Instance.Id};
					GroupContext.LocalToWorld = Context.LocalToWorld * Instance.LocalToPrimitive;
					GroupContext.InstanceRuns = Group.Runs;
					CollectStaticMeshAssetBatches(*this, RenderData, GroupContext, Collector);
				}
				return;
			}
		}
		for (const auto& Instance : *Instances)
		{
			auto InstanceContext = Context;
			InstanceContext.BatchId = Instance.Id;
			InstanceContext.InstanceSceneDataId = {Instance.Id};
			InstanceContext.CustomInstanceData = Instance.CustomData;
			InstanceContext.LocalToWorld = Context.LocalToWorld * Instance.LocalToPrimitive;
			InstanceContext.WorldBounds = TransformPrimitiveBounds(RenderData->LocalBounds, InstanceContext.LocalToWorld);
			CollectStaticMeshAssetBatches(*this, RenderData, InstanceContext, Collector);
		}
	}
}
