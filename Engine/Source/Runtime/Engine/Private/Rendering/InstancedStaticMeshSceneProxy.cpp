#include "Rendering/InstancedStaticMeshSceneProxy.h"
#include "Materials/MaterialRenderProxy.h"
#include "Materials/MaterialInterface.h"
#include "InstanceUniformShaderParameters.h"
#include "PrimitiveSceneShaderData.h"
#include "Rendering/StaticMeshBatchCollection.h"
#include "StaticMesh/StaticMeshResources.h"
#include "Threading/RunnableThread.h"

namespace Durin
{
	auto FStaticMeshRenderInstances::TryCreate(std::span<const FStaticMeshRenderInstance> Instances)
		-> std::optional<FStaticMeshRenderInstances>
	{
		if (!BuildStaticMeshInstanceIndex(Instances)) return {};
		FStaticMeshRenderInstances Result;
		Result.Rows.reserve(Instances.size());
		for (const auto& Row : Instances)
			Result.Rows.push_back({{Row.Id}, Row.LocalToPrimitive, {}, Row.CustomData});
		return Result;
	}

	auto FInstanceSceneDataBuffers::BuildOrder() -> void
	{
		Order.resize(Rows.size());
		std::iota(Order.begin(), Order.end(), 0u);
		std::ranges::sort(Order, {}, [&](uint32 Index) { return Rows[Index].Id.Id; });
	}

	auto FInstanceSceneDataBuffers::UpdateTransforms(const FMatrix& LocalToWorld) -> void
	{
		World.resize(Rows.size());
		for (size_t Index = 0; Index < Rows.size(); ++Index)
		{
			const auto& Row = Rows[Index];
			auto& Instance = World[Index];
			Instance.LocalToWorld = LocalToWorld * Row.LocalToPrimitive;
			Instance.Winding = GetMeshWinding(Instance.LocalToWorld);
			Instance.Bounds = TransformPrimitiveBounds(Row.LocalBounds, Instance.LocalToWorld);
		}
	}

	auto FInstanceSceneDataBuffers::TryCreate(std::span<const FInstanceSceneData> Instances)
		-> std::optional<FInstanceSceneDataBuffers>
	{
		if (Instances.size() > MaximumStaticMeshRenderInstances) return {};
		FInstanceSceneDataBuffers Result;
		Result.Rows.assign(Instances.begin(), Instances.end());
		Result.BuildOrder();
		uint32 Previous = 0;
		for (uint32 Index : Result.Order)
		{
			const auto& Row = Result.Rows[Index];
			if (Row.Id.Id == Previous || !Row.CustomData.IsValid()) return {};
			Previous = Row.Id.Id;
		}
		Result.UpdateTransforms(FMatrix(1.0));
		return Result;
	}

	FInstancedStaticMeshSceneProxy::FInstancedStaticMeshSceneProxy(
		const FStaticMeshRenderData* InRenderData, std::vector<FMaterialRenderProxyRef> InMaterialProxies,
		FStaticMeshRenderInstances InInstances)
		: FStaticMeshSceneProxy(InRenderData, std::move(InMaterialProxies))
	{
		SetRenderInstances(std::move(InInstances));
	}

	auto FInstancedStaticMeshSceneProxy::UpdateInstances_RenderThread(FStaticMeshRenderInstances InInstances) -> void
	{
		CheckRenderingThread();
		SetRenderInstances(std::move(InInstances));
		OnTransformChanged();
	}

	auto FInstancedStaticMeshSceneProxy::UpdateCustomData_RenderThread(const FInstanceCustomDataUpdate& Update) -> bool
	{
		CheckRenderingThread();
		const auto& Order = InstanceSceneData.Order;
		auto& Rows = InstanceSceneData.Rows;
		const auto Found = std::ranges::lower_bound(Order, Update.Id.Id, {}, [&](uint32 Index) { return Rows[Index].Id.Id; });
		if (Found == Order.end() || Rows[*Found].Id != Update.Id || !Update.Data.IsValid()) return false;
		auto& Data = Rows[*Found].CustomData;
		if (Data == Update.Data) return false;
		Data = Update.Data;
		return true;
	}

	auto FInstancedStaticMeshSceneProxy::SetRenderInstances(FStaticMeshRenderInstances InInstances) -> void
	{
		InstanceSceneData.Rows = std::move(InInstances.Rows);
		InstanceSceneData.BuildOrder();
		const auto* RenderData = GetRenderData();
		LocalBounds = {};
		for (auto& Row : InstanceSceneData.Rows)
		{
			Row.LocalBounds = RenderData ? RenderData->LocalBounds : FBox{};
			const auto Box = TransformPrimitiveBounds(Row.LocalBounds, Row.LocalToPrimitive);
			if (Box.bIsValid)
			{
				LocalBounds.AddPoint(Box.Min);
				LocalBounds.AddPoint(Box.Max);
			}
		}
	}

	auto FInstancedStaticMeshSceneProxy::OnTransformChanged() -> void
	{
		InstanceSceneData.UpdateTransforms(GetLocalToWorld());
		InstanceGroups = {};
		std::array<FMeshInstanceRuns, 2> Groups;
		std::optional<bool> PreviousReversed;
		for (uint32 Index : InstanceSceneData.Order)
		{
			const auto& Instance = InstanceSceneData.Rows[Index];
			const auto Winding = InstanceSceneData.World[Index].Winding;
			if (!Winding) return;
			const bool bReversed = Winding < 0;
			auto& Group = Groups[bReversed];
			if (Group.Runs.empty()) InstanceGroups[bReversed].Representative = Index;
			if (PreviousReversed != bReversed) Group.Runs.push_back({Instance.Id, 0});
			++Group.Runs.back().NumInstances;
			++Group.NumInstances;
			PreviousReversed = bReversed;
		}
		for (size_t Index = 0; Index < Groups.size(); ++Index)
			if (Groups[Index].NumInstances) InstanceGroups[Index].Runs = std::make_shared<const FMeshInstanceRuns>(std::move(Groups[Index]));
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
		// Scene attachment supplies the parent transform for the first publication.
		if (!RenderData || InstanceSceneData.World.empty()) return;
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
					const auto& Instance = InstanceSceneData.Rows[Group.Representative];
					auto GroupContext = Context;
					GroupContext.BatchId = Instance.Id.Id;
					GroupContext.InstanceSceneDataId = Instance.Id;
					const auto& World = InstanceSceneData.World[Group.Representative];
					GroupContext.LocalToWorld = World.LocalToWorld;
					GroupContext.Winding = World.Winding;
					GroupContext.InstanceRuns = Group.Runs;
					CollectStaticMeshAssetBatches(*this, RenderData, GroupContext, Collector);
				}
				return;
			}
		}
		for (size_t Index = 0; Index < InstanceSceneData.Rows.size(); ++Index)
		{
			const auto& Instance = InstanceSceneData.Rows[Index];
			auto InstanceContext = Context;
			InstanceContext.BatchId = Instance.Id.Id;
			InstanceContext.InstanceSceneDataId = Instance.Id;
			InstanceContext.CustomInstanceData = Instance.CustomData;
			const auto& World = InstanceSceneData.World[Index];
			InstanceContext.LocalToWorld = World.LocalToWorld;
			InstanceContext.Winding = World.Winding;
			InstanceContext.WorldBounds = World.Bounds;
			CollectStaticMeshAssetBatches(*this, RenderData, InstanceContext, Collector);
		}
	}
}
