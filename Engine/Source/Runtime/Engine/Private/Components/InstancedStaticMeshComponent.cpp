#include "Components/InstancedStaticMeshComponent.h"
#include "Engine/World.h"
#include "InstanceUniformShaderParameters.h"
#include "Rendering/InstanceSceneDataBuffers.h"
#include "Rendering/InstancedStaticMeshSceneProxy.h"
#include "Rendering/SceneInterface.h"
#include "Serialization/Archive.h"

namespace Durin
{
	namespace
	{
		auto ReadChannels(const FInstancedStaticMeshInstance& Row) -> FPrimitiveCustomData
		{
			FPrimitiveCustomData Data;
			std::ranges::copy(Row.CustomData, Data.Values.begin());
			return Data;
		}

		auto WriteChannels(FInstancedStaticMeshInstance& Row, const FPrimitiveCustomData& Data) -> void
		{
			const auto& Values = Data.Values;
			auto End = Values.end();
			while (End != Values.begin() && End[-1] == 0.f) --End;
			Row.CustomData.assign(Values.begin(), End);
		}

		auto ToRenderInstance(const FInstancedStaticMeshInstance& Row) -> FStaticMeshRenderInstance
		{
			return {Row.Id, FMatrix(Row.BasisX, Row.BasisY, Row.BasisZ, Row.Origin), ReadChannels(Row)};
		}
	}

	auto DInstancedStaticMeshComponent::FPrimitiveInstanceDataManager::Rebuild(
		std::span<const FStaticMeshRenderInstance> Instances) -> bool
	{
		auto Index = BuildStaticMeshInstanceIndex(Instances);
		if (!Index) return false;
		IdToIndex = std::move(*Index);
		ResetChanges();
		RowDirty.assign(Instances.size(), false);
		return true;
	}

	auto DInstancedStaticMeshComponent::FPrimitiveInstanceDataManager::FindIndex(FPrimitiveInstanceId Id) const
		-> std::optional<size_t>
	{
		const auto Found = IdToIndex.find(Id.Id);
		if (Found == IdToIndex.end()) return {};
		return Found->second;
	}

	auto DInstancedStaticMeshComponent::FPrimitiveInstanceDataManager::RemoveAt(
		size_t Index, std::vector<FInstancedStaticMeshInstance>& Rows) -> void
	{
		IdToIndex.erase(Rows[Index].Id);
		Rows.erase(Rows.begin() + Index);
		for (; Index < Rows.size(); ++Index) IdToIndex.at(Rows[Index].Id) = Index;
	}

	DInstancedStaticMeshComponent::DInstancedStaticMeshComponent(const FObjectInitializer& ObjectInitializer)
		: Super(ObjectInitializer)
	{
	}

	auto DInstancedStaticMeshComponent::GetStreamingBounds() const -> FBox
	{
		const auto Local = GetLocalStreamingBounds();
		const auto World = GetWorldTransform().ToMatrix();
		FBox Bounds;
		for (const auto& Row : PerInstanceData)
			Bounds.AddBox(Local.TransformBy(World * FMatrix(Row.BasisX, Row.BasisY, Row.BasisZ, Row.Origin)));
		return Bounds;
	}

	auto DInstancedStaticMeshComponent::ExportRenderInstances() const -> std::vector<FStaticMeshRenderInstance>
	{
		std::vector<FStaticMeshRenderInstance> Instances;
		Instances.reserve(PerInstanceData.size());
		for (const auto& Row : PerInstanceData) Instances.push_back(ToRenderInstance(Row));
		return Instances;
	}

	auto DInstancedStaticMeshComponent::BuildRenderInstances() const -> FStaticMeshRenderInstances
	{
		FStaticMeshRenderInstances Result;
		Result.Rows.reserve(PerInstanceData.size());
		for (const auto& Row : PerInstanceData)
			Result.Rows.push_back({{Row.Id}, FMatrix(Row.BasisX, Row.BasisY, Row.BasisZ, Row.Origin), {}, ReadChannels(Row)});
		return Result;
	}

	auto DInstancedStaticMeshComponent::CreateStaticMeshSceneProxy(const FStaticMeshRenderData* RenderData,
		std::vector<FMaterialRenderProxy*> MaterialProxies) -> std::unique_ptr<FPrimitiveSceneProxy>
	{
		CancelInstanceUpdates();
		return std::make_unique<FInstancedStaticMeshSceneProxy>(RenderData, std::move(MaterialProxies), BuildRenderInstances());
	}

	auto DInstancedStaticMeshComponent::FPrimitiveInstanceDataManager::ResetChanges() -> void
	{
		for (size_t Index : DirtyRows) RowDirty[Index] = false;
		DirtyRows.clear();
		bFullUpdate = false;
	}

	auto DInstancedStaticMeshComponent::MarkRenderInstancesDirty(std::optional<size_t> Row) -> void
	{
		auto* Scene = GetRenderScene();
		auto& Manager = InstanceDataManager;
		if (!Scene || !IsRegistered() || Manager.bFullUpdate) return;
		if (Manager.DirtyRows.empty()) Scene->GetWorld()->PendingInstanceUpdates.insert(this);
		// A removal may shift indices. Pending indices then only clear bits in the original bitmap.
		if (!Row) Manager.bFullUpdate = true;
		else if (!Manager.RowDirty[*Row])
		{
			Manager.RowDirty[*Row] = true;
			Manager.DirtyRows.push_back(*Row);
		}
	}

	auto DInstancedStaticMeshComponent::CancelInstanceUpdates() -> void
	{
		if (auto* Scene = GetRenderScene()) Scene->GetWorld()->PendingInstanceUpdates.erase(this);
		InstanceDataManager.ResetChanges();
	}

	auto DInstancedStaticMeshComponent::OnUnregister() -> void
	{
		CancelInstanceUpdates();
		Super::OnUnregister();
	}

	auto DInstancedStaticMeshComponent::SendRenderInstanceData() -> void
	{
		InvalidateHitProxies();
		auto& Manager = InstanceDataManager;
		if (Manager.bFullUpdate)
		{
			Manager.ResetChanges();
			GetRenderScene()->UpdatePrimitiveInstances(GetPrimitiveComponentId(), BuildRenderInstances());
			return;
		}

		std::vector<FInstanceCustomDataUpdate> Updates;
		Updates.reserve(Manager.DirtyRows.size());
		for (size_t Index : Manager.DirtyRows)
		{
			const auto& Row = PerInstanceData[Index];
			Updates.push_back({{Row.Id}, ReadChannels(Row)});
		}
		Manager.ResetChanges();
		GetRenderScene()->UpdatePrimitiveInstances(GetPrimitiveComponentId(), std::move(Updates));
	}

	auto DInstancedStaticMeshComponent::SetInstanceCustomData(uint32 Id, uint32 First, std::span<const float> Values) -> bool
	{
		const auto Index = InstanceDataManager.FindIndex({Id});
		if (!Index) return false;
		auto& Row = PerInstanceData[*Index];
		const auto Previous = ReadChannels(Row);
		auto Updated = Previous;
		if (!Updated.Set(First, Values)) return false;
		if (Updated == Previous) return true;
		WriteChannels(Row, Updated);
		MarkRenderInstancesDirty(Index);
		MarkPackageDirty();
		return true;
	}

	auto DInstancedStaticMeshComponent::RemoveRenderInstance(uint32 Id) -> bool
	{
		const auto Index = InstanceDataManager.FindIndex({Id});
		if (!Index) return false;
		InstanceDataManager.RemoveAt(*Index, PerInstanceData);
		MarkRenderInstancesDirty();
		MarkPackageDirty();
		return true;
	}

	auto DInstancedStaticMeshComponent::SetRenderInstances(std::span<const FStaticMeshRenderInstance> Instances) -> bool
	{
		if (std::ranges::equal(PerInstanceData, Instances, {}, ToRenderInstance)) return true;
		FPrimitiveInstanceDataManager Manager;
		if (!Manager.Rebuild(Instances)) return false;

		std::vector<FInstancedStaticMeshInstance> Rows;
		Rows.reserve(Instances.size());
		for (const auto& Instance : Instances)
		{
			auto& Row = Rows.emplace_back();
			Row.Id = Instance.Id;
			const auto& Matrix = Instance.LocalToPrimitive;
			Row.BasisX = Matrix[0];
			Row.BasisY = Matrix[1];
			Row.BasisZ = Matrix[2];
			Row.Origin = Matrix[3];
			WriteChannels(Row, Instance.CustomData);
		}
		PerInstanceData = std::move(Rows);
		InstanceDataManager = std::move(Manager);
		MarkRenderInstancesDirty();
		MarkPackageDirty();
		return true;
	}

	auto DInstancedStaticMeshComponent::ClearRenderInstances() -> void
	{
		SetRenderInstances({});
	}

	auto DInstancedStaticMeshComponent::Serialize(FArchive& Ar) -> void
	{
		if (!Ar.IsLoading()) return Super::Serialize(Ar);

		// Reflected loading writes in place. Keep the prior rows paired with their index on failure.
		auto Previous = PerInstanceData;
		Super::Serialize(Ar);
		if (!Ar.IsError() && (PerInstanceData.size() > MaximumStaticMeshRenderInstances
			|| std::ranges::any_of(PerInstanceData, [](const auto& Row) { return Row.CustomData.size() > PrimitiveCustomDataFloatCount; })))
			Ar.SetError("Instanced static mesh exceeds the supported instance or custom float count.");
		if (Ar.IsError())
		{
			PerInstanceData = std::move(Previous);
			return;
		}

		auto Instances = ExportRenderInstances();
		if (std::ranges::equal(Previous, Instances, {}, ToRenderInstance)) return;
		if (!InstanceDataManager.Rebuild(Instances))
		{
			PerInstanceData = std::move(Previous);
			Ar.SetError("Invalid instanced static mesh IDs, transforms or custom data.");
			return;
		}
		MarkRenderInstancesDirty();
	}
}
