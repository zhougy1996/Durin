#include "Rendering/InstancedStaticMeshSceneProxy.h"
#include "Materials/MaterialRenderProxy.h"
#include "Materials/MaterialInterface.h"
#include "InstanceUniformShaderParameters.h"
#include "Rendering/PrimitiveSceneTransform.h"
#include "Rendering/StaticMeshBatchCollection.h"
#include "StaticMesh/StaticMeshResources.h"
#include "Threading/RunnableThread.h"

namespace Durin
{
	FInstancedStaticMeshSceneProxy::FInstancedStaticMeshSceneProxy(
		const FStaticMeshRenderData* InRenderData, std::vector<FMaterialRenderProxyRef> InMaterialProxies,
		FStaticMeshRenderInstances InInstances)
		: FStaticMeshSceneProxy(InRenderData, std::move(InMaterialProxies))
	{
		requiref(SetRenderInstances(std::move(InInstances)), "ISM proxy requires valid render instances.");
	}

	auto FInstancedStaticMeshSceneProxy::UpdateInstances_RenderThread(FStaticMeshRenderInstances InInstances) -> bool
	{
		CheckRenderingThread();
		return SetRenderInstances(std::move(InInstances));
	}

	auto FInstancedStaticMeshSceneProxy::SetRenderInstances(FStaticMeshRenderInstances InInstances) -> bool
	{
		if (InInstances && !ValidateStaticMeshRenderInstances(*InInstances)) return false;
		Instances = InInstances ? std::move(InInstances) : std::make_shared<const std::vector<FStaticMeshRenderInstance>>();
		const auto* RenderData = GetRenderData();
		InstanceGroups = {};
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
		return true;
	}

	auto FInstancedStaticMeshSceneProxy::GetLocalBounds() const -> FBox
	{
		const auto* RenderData = GetRenderData();
		if (!RenderData) return {};
		FBox Bounds;
		for (const auto& Instance : *Instances)
		{
			const auto Transformed = TransformPrimitiveBounds(RenderData->LocalBounds, Instance.LocalToPrimitive);
			if (Transformed.bIsValid) { Bounds.AddPoint(Transformed.Min); Bounds.AddPoint(Transformed.Max); }
		}
		return Bounds;
	}

	auto FInstancedStaticMeshSceneProxy::DrawStaticElements(FStaticPrimitiveDrawInterface*) const -> void
	{
		CheckRenderingThread();
	}

	auto FInstancedStaticMeshSceneProxy::CanBeOccluded() const -> bool
	{
		CheckRenderingThread();
		return typeid(*this) == typeid(FInstancedStaticMeshSceneProxy) && HasStableOpaqueDepth_RenderThread();
	}

	auto FInstancedStaticMeshSceneProxy::CollectMeshBatches(const FMeshCollectionContext& Context,
		FMeshBatchCollector& Collector) const -> void
	{
		const auto* RenderData = GetRenderData();
		if (!RenderData) return;
		if (Context.bAllowInstanceRanges && Context.PreparedLOD && Context.WorldBounds.bIsValid
			&& Context.PreparedLOD->Selected < RenderData->LODResources.size()
			&& std::ranges::any_of(InstanceGroups, [](const auto& Group) { return Group.Runs && Group.Runs->NumInstances > 1; }))
		{
			const auto& Geometry = RenderData->LODResources[Context.PreparedLOD->Selected].GeometryRecord;
			if (Geometry && std::ranges::all_of(Geometry->GetElements(), [&](const auto& Section) {
				const auto& Proxy = GetMaterialRenderProxy(Section.MaterialSlotIndex);
				if (!Proxy) return false;
				const FMaterialRenderProxy* Selected = nullptr;
				const auto& Material = Proxy->GetMaterialWithFallback(GetFeatureLevel(), Selected);
				return Material.GetBlendMode() == EMaterialBlendMode::Opaque
					&& Material.GetShadingModel() != EMaterialShadingModel::SingleLayerWater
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
