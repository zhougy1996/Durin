#include "Rendering/InstancedStaticMeshSceneProxy.h"
#include "Materials/MaterialRenderProxy.h"
#include "Materials/MaterialInterface.h"
#include "InstanceUniformShaderParameters.h"
#include "PrimitiveSceneShaderData.h"
#include "Rendering/MeshBatch.h"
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

	auto FInstancedStaticMeshSceneProxy::GetMeshElement(uint32 LODIndex, uint32 SectionIndex, FMeshBatch& Out) const -> bool
	{
		if (!FStaticMeshSceneProxy::GetMeshElement(LODIndex, SectionIndex, Out)) return false;
		Out.bFetchInstanceCountFromScene = true;
		return true;
	}

	auto FInstancedStaticMeshSceneProxy::GetShadowMeshElement(uint32 LODIndex, FMeshBatch& Out) const -> bool
	{
		if (!FStaticMeshSceneProxy::GetShadowMeshElement(LODIndex, Out)) return false;
		const auto& Sections = GetRenderData()->LODResources[LODIndex].GeometryRecord->GetElements();
		const auto& Input = Out.Binding->GetInput();
		if (!Out.GeometryRecord->GetElements().front().SupportsSceneInstanceRange(Input)
			|| !std::ranges::all_of(Sections, [&](const auto& Section) { return Section.SupportsSceneInstanceRange(Input); })) return false;
		Out.bFetchInstanceCountFromScene = true;
		return true;
	}

	auto FInstancedStaticMeshSceneProxy::CanBeOccluded() const -> bool
	{
		CheckRenderingThread();
		return typeid(*this) == typeid(FInstancedStaticMeshSceneProxy) && HasStableOpaqueDepth_RenderThread();
	}

	auto FInstancedStaticMeshSceneProxy::SubmitDynamicMeshElement(const FMeshCollectionContext& Context,
		FDynamicMeshBatch Batch, FMeshBatchCollector& Collector) const -> void
	{
		// Explicitly dynamic providers can extend this proxy. Normal views select retained commands.
		if (InstanceSceneData.World.empty()) return;
		const auto& Groups = Context.InstanceGroups;
		const auto SupportsRanges = [&] {
			const auto* Proxy = Batch.MaterialRenderProxy;
			if (!Proxy) return false;
			const FMaterialRenderProxy* Selected = nullptr;
			const auto& Material = Proxy->GetMaterialWithFallback(GetFeatureLevel(), Selected);
			return Batch.GeometryRecord->GetElements()[Batch.SegmentIndex].SupportsSceneInstanceRangeFor(
				Batch.Binding->GetInput(), Material.GetEffectiveProperties());
		};
		const bool Range = Context.bAllowInstanceRanges && (Groups || Context.bFetchInstanceCountFromScene)
			&& Context.WorldBounds.bIsValid && SupportsRanges();
		Batch.bFetchInstanceCountFromScene = Range && Context.bFetchInstanceCountFromScene;
		const auto Collect = [&](size_t Index, std::shared_ptr<const FMeshInstanceRuns> Runs = {}) {
			const auto& Instance = InstanceSceneData.Rows[Index];
			const auto& World = InstanceSceneData.World[Index];
			// Batch identity is collector-local. Stable row identity remains in InstanceSceneDataId.
			Batch.BatchId = uint64(Batch.SegmentIndex) * InstanceSceneData.Rows.size() + Index;
			Batch.InstanceSceneDataId = Range ? FPrimitiveInstanceId{} : Instance.Id;
			Batch.InstanceRuns = std::move(Runs);
			Batch.LocalToWorld = World.LocalToWorld;
			Batch.Winding = World.Winding;
			if (!Range)
			{
				Batch.CustomInstanceData = Instance.CustomData;
				Batch.WorldBounds = World.Bounds;
			}
			Collector.Add(Batch);
		};
		if (!Range)
		{
			for (size_t Index = 0; Index < InstanceSceneData.Rows.size(); ++Index) Collect(Index);
		}
		else if (Batch.bFetchInstanceCountFromScene) Collect(InstanceSceneData.Order.front());
		else
		{
			for (const auto& Group : *Groups)
				if (Group.NumInstances)
					Collect(InstanceSceneData.Order[Group.FirstRelativeInstance], {Groups, &Group});
		}
	}
}
