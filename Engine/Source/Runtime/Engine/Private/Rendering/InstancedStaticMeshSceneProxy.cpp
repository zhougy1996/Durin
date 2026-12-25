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
	namespace
	{
		constexpr size_t InstancesPerBoundsBlock = 64;
		static_assert(MaximumStaticMeshRenderInstances <= 64 * InstancesPerBoundsBlock);
	}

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

	auto FInstanceSceneDataBuffers::FindRelativeId(FPrimitiveInstanceId Id) const -> std::optional<uint32>
	{
		const auto Found = std::ranges::lower_bound(Order, Id.Id, {}, [&](uint32 Index) { return Rows[Index].Id.Id; });
		if (Found == Order.end() || Rows[*Found].Id != Id) return {};
		return static_cast<uint32>(Found - Order.begin());
	}

	auto FInstanceSceneDataBuffers::UpdateTransform(size_t Index, const FMatrix& LocalToWorld) -> void
	{
		const auto& Row = Rows[Index];
		auto& Instance = World[Index];
		Instance.LocalToWorld = LocalToWorld * Row.LocalToPrimitive;
		Instance.Winding = GetMeshWinding(Instance.LocalToWorld);
		Instance.Bounds = TransformPrimitiveBounds(Row.LocalBounds, Instance.LocalToWorld);
	}

	auto FInstanceSceneDataBuffers::UpdateTransforms(const FMatrix& LocalToWorld) -> void
	{
		World.resize(Rows.size());
		for (size_t Index = 0; Index < Rows.size(); ++Index) UpdateTransform(Index, LocalToWorld);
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
		const FStaticMeshRenderData* InRenderData, std::vector<FMaterialRenderProxy*> InMaterialProxies,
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

	auto FInstancedStaticMeshSceneProxy::UpdateTransforms_RenderThread(std::span<const FInstanceTransformUpdate> Updates)
		-> std::vector<uint32>
	{
		CheckRenderingThread();
		std::vector<uint32> Changed;
		Changed.reserve(Updates.size());
		uint64 DirtyBlocks = 0;
		for (const auto& Update : Updates)
		{
			const auto Relative = InstanceSceneData.FindRelativeId(Update.Id);
			if (!Relative) continue;
			const auto Index = InstanceSceneData.Order[*Relative];
			auto& Matrix = InstanceSceneData.Rows[Index].LocalToPrimitive;
			if (Matrix == Update.LocalToPrimitive || !IsValidInstanceTransform(Update.LocalToPrimitive)) continue;
			Matrix = Update.LocalToPrimitive;
			InstanceSceneData.UpdateTransform(Index, GetLocalToWorld());
			DirtyBlocks |= uint64(1) << (Index / InstancesPerBoundsBlock);
			Changed.push_back(*Relative);
		}
		if (DirtyBlocks) RefreshLocalBounds(DirtyBlocks);
		return Changed;
	}

	auto FInstancedStaticMeshSceneProxy::UpdateCustomData_RenderThread(const FInstanceCustomDataUpdate& Update) -> bool
	{
		CheckRenderingThread();
		const auto Relative = InstanceSceneData.FindRelativeId(Update.Id);
		if (!Relative || !Update.Data.IsValid()) return false;
		auto& Data = InstanceSceneData.Rows[InstanceSceneData.Order[*Relative]].CustomData;
		if (Data == Update.Data) return false;
		Data = Update.Data;
		return true;
	}

	auto FInstancedStaticMeshSceneProxy::SetRenderInstances(FStaticMeshRenderInstances InInstances) -> void
	{
		InstanceSceneData.Rows = std::move(InInstances.Rows);
		InstanceSceneData.BuildOrder();
		const auto* RenderData = GetRenderData();
		for (auto& Row : InstanceSceneData.Rows) Row.LocalBounds = RenderData ? RenderData->LocalBounds : FBox{};
		LocalBoundsBlocks.resize((InstanceSceneData.Rows.size() + InstancesPerBoundsBlock - 1) / InstancesPerBoundsBlock);
		RefreshLocalBounds(UINT64_MAX);
	}

	// Recompute touched blocks so moving an extremal row inward can shrink the aggregate.
	auto FInstancedStaticMeshSceneProxy::RefreshLocalBounds(uint64 DirtyBlocks) -> void
	{
		LocalBounds = {};
		for (size_t Block = 0; Block < LocalBoundsBlocks.size(); ++Block)
		{
			auto& Bounds = LocalBoundsBlocks[Block];
			if (DirtyBlocks & (uint64(1) << Block))
			{
				Bounds = {};
				const size_t End = std::min((Block + 1) * InstancesPerBoundsBlock, InstanceSceneData.Rows.size());
				for (size_t Index = Block * InstancesPerBoundsBlock; Index < End; ++Index)
				{
					const auto& Row = InstanceSceneData.Rows[Index];
					Bounds.AddBox(TransformPrimitiveBounds(Row.LocalBounds, Row.LocalToPrimitive));
				}
			}
			LocalBounds.AddBox(Bounds);
		}
	}

	auto FInstancedStaticMeshSceneProxy::OnTransformChanged() -> void
	{
		InstanceSceneData.UpdateTransforms(GetLocalToWorld());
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
		auto InstanceContext = Context;
		const auto Collect = [&](size_t Index, std::shared_ptr<const FMeshInstanceRuns> Runs = {}) {
			const auto& Instance = InstanceSceneData.Rows[Index];
			const auto& World = InstanceSceneData.World[Index];
			InstanceContext.BatchId = Instance.Id.Id;
			InstanceContext.InstanceSceneDataId = Runs || InstanceContext.bFetchInstanceCountFromScene
				? FPrimitiveInstanceId{} : Instance.Id;
			InstanceContext.LocalToWorld = World.LocalToWorld;
			InstanceContext.Winding = World.Winding;
			if (!Runs && !InstanceContext.bFetchInstanceCountFromScene)
			{
				InstanceContext.CustomInstanceData = Instance.CustomData;
				InstanceContext.WorldBounds = World.Bounds;
			}
			CollectStaticMeshAssetBatches(*this, RenderData, InstanceContext, Collector, std::move(Runs));
		};

		const auto& Groups = Context.InstanceGroups;
		if (Context.bAllowInstanceRanges && (Groups || Context.bFetchInstanceCountFromScene)
			&& Context.PreparedLOD && Context.WorldBounds.bIsValid
			&& Context.PreparedLOD->Selected < RenderData->LODResources.size())
		{
			const auto& Geometry = RenderData->LODResources[Context.PreparedLOD->Selected].GeometryRecord;
			// A range changes instance addressing only. Masked and WPO sections
			// still select their own material shaders in each pass.
			const auto SupportsRuns = [&](const auto& Section) {
				if (!Section.SupportsSceneInstanceRange()) return false;
				const auto* Proxy = GetMaterialRenderProxy(Section.MaterialSlotIndex);
				if (!Proxy) return false;
				const FMaterialRenderProxy* Selected = nullptr;
				const auto& Material = Proxy->GetMaterialWithFallback(GetFeatureLevel(), Selected);
				const auto Blend = Material.GetBlendMode();
				return (Blend == EMaterialBlendMode::Opaque || Blend == EMaterialBlendMode::Masked)
					&& Material.GetShadingModel() != EMaterialShadingModel::SingleLayerWater;
			};
			if (Geometry && std::ranges::all_of(Geometry->GetElements(), SupportsRuns))
			{
				if (Context.bFetchInstanceCountFromScene)
				{
					Collect(InstanceSceneData.Order.front());
					return;
				}
				for (const auto& Group : *Groups)
				{
					if (!Group.NumInstances) continue;
					const uint32 First = Group.FirstRelativeInstance;
					Collect(InstanceSceneData.Order[First], std::shared_ptr<const FMeshInstanceRuns>(Groups, &Group));
				}
				return;
			}
		}
		InstanceContext.bFetchInstanceCountFromScene = false;
		for (size_t Index = 0; Index < InstanceSceneData.Rows.size(); ++Index)
			Collect(Index);
	}
}
