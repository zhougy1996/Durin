#include "Components/InstancedStaticMeshComponent.h"
#include "DObject/Archive.h"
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

		auto ReadTransform(const FInstancedStaticMeshInstance& Row) -> FMatrix
		{
			return FMatrix(Row.BasisX, Row.BasisY, Row.BasisZ, Row.Origin);
		}

		auto WriteTransform(FInstancedStaticMeshInstance& Row, const FMatrix& Matrix) -> void
		{
			Row.BasisX = Matrix[0];
			Row.BasisY = Matrix[1];
			Row.BasisZ = Matrix[2];
			Row.Origin = Matrix[3];
		}

		auto ToRenderInstance(const FInstancedStaticMeshInstance& Row) -> FStaticMeshRenderInstance
		{
			return {Row.Id, ReadTransform(Row), ReadChannels(Row)};
		}
	}

	auto DInstancedStaticMeshComponent::FPrimitiveInstanceDataManager::Rebuild(
		std::span<const FStaticMeshRenderInstance> Instances) -> bool
	{
		auto Index = BuildStaticMeshInstanceIndex(Instances);
		if (!Index) return false;
		IdToIndex = std::move(*Index);
		ResetChanges();
		RowDirty.assign(Instances.size(), 0);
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
			Bounds.AddBox(Local.TransformBy(World * ReadTransform(Row)));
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
			Result.Rows.push_back({{Row.Id}, ReadTransform(Row), {}, ReadChannels(Row)});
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
		for (size_t Index : DirtyRows) RowDirty[Index] = 0;
		DirtyRows.clear();
		bFullUpdate = false;
	}

	auto DInstancedStaticMeshComponent::MarkRenderInstancesDirty(EInstanceChange Change, size_t Row) -> void
	{
		auto* Scene = GetRenderScene();
		auto& Manager = InstanceDataManager;
		if (!Scene || !IsRegistered() || Manager.bFullUpdate) return;
		if (Manager.DirtyRows.empty()) Scene->GetWorld()->PendingInstanceUpdates.insert(this);
		// A removal may shift indices. Pending indices then only clear bits in the original bitmap.
		if (Change == Structure) Manager.bFullUpdate = true;
		else
		{
			if (!Manager.RowDirty[Row]) Manager.DirtyRows.push_back(Row);
			Manager.RowDirty[Row] |= Change;
		}
	}

	auto DInstancedStaticMeshComponent::CancelInstanceUpdates() -> void
	{
		if (auto* Scene = GetRenderScene()) Scene->GetWorld()->PendingInstanceUpdates.erase(this);
		InstanceDataManager.ResetChanges();
	}

	auto DInstancedStaticMeshComponent::CollectPSOPrecacheData(const FPSOPrecacheParams& Params, FComponentPSOPrecacheParamsList& OutParams) -> void
	{
		// Signed instance ranges can change without a new material request.
		Super::CollectPSOPrecacheData(Params, OutParams);
		auto Opposite = Params;
		Opposite.bReverseCulling = !Params.bReverseCulling;
		Super::CollectPSOPrecacheData(Opposite, OutParams);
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

		FInstanceDataDelta Updates;
		size_t TransformCount = 0, ChannelCount = 0;
		for (size_t Index : Manager.DirtyRows)
		{
			TransformCount += (Manager.RowDirty[Index] & TransformChanged) != 0;
			ChannelCount += (Manager.RowDirty[Index] & ChannelsChanged) != 0;
		}
		Updates.Transforms.reserve(TransformCount);
		Updates.CustomData.reserve(ChannelCount);
		for (size_t Index : Manager.DirtyRows)
		{
			const auto& Row = PerInstanceData[Index];
			if (Manager.RowDirty[Index] & TransformChanged) Updates.Transforms.push_back({{Row.Id}, ReadTransform(Row)});
			if (Manager.RowDirty[Index] & ChannelsChanged) Updates.CustomData.push_back({{Row.Id}, ReadChannels(Row)});
		}
		Manager.ResetChanges();
		GetRenderScene()->UpdatePrimitiveInstances(GetPrimitiveComponentId(), std::move(Updates));
	}

	auto DInstancedStaticMeshComponent::SetInstanceTransform(uint32 Id, const FMatrix& LocalToPrimitive) -> bool
	{
		const auto Index = InstanceDataManager.FindIndex({Id});
		if (!Index) return false;
		auto& Row = PerInstanceData[*Index];
		if (ReadTransform(Row) == LocalToPrimitive) return true;
		if (!IsValidInstanceTransform(LocalToPrimitive)) return false;
		WriteTransform(Row, LocalToPrimitive);
		MarkRenderInstancesDirty(TransformChanged, *Index);
		MarkPackageDirty();
		return true;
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
		MarkRenderInstancesDirty(ChannelsChanged, *Index);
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
		if (std::ranges::equal(PerInstanceData, Instances, {}, &FInstancedStaticMeshInstance::Id, &FStaticMeshRenderInstance::Id))
		{
			// Validate the complete edit before mutating any row. Stable order keeps the existing index valid.
			for (size_t Index = 0; Index < Instances.size(); ++Index)
			{
				const auto& Value = Instances[Index];
				if (!Value.CustomData.IsValid() || (ReadTransform(PerInstanceData[Index]) != Value.LocalToPrimitive
					&& !IsValidInstanceTransform(Value.LocalToPrimitive))) return false;
			}
			bool bChanged = false;
			for (size_t Index = 0; Index < Instances.size(); ++Index)
			{
				auto& Row = PerInstanceData[Index];
				const auto& Value = Instances[Index];
				if (ReadTransform(Row) != Value.LocalToPrimitive)
				{
					WriteTransform(Row, Value.LocalToPrimitive);
					MarkRenderInstancesDirty(TransformChanged, Index);
					bChanged = true;
				}
				if (ReadChannels(Row) != Value.CustomData)
				{
					WriteChannels(Row, Value.CustomData);
					MarkRenderInstancesDirty(ChannelsChanged, Index);
					bChanged = true;
				}
			}
			if (bChanged) MarkPackageDirty();
			return true;
		}
		FPrimitiveInstanceDataManager Manager;
		if (!Manager.Rebuild(Instances)) return false;

		std::vector<FInstancedStaticMeshInstance> Rows;
		Rows.reserve(Instances.size());
		for (const auto& Instance : Instances)
		{
			auto& Row = Rows.emplace_back();
			Row.Id = Instance.Id;
			WriteTransform(Row, Instance.LocalToPrimitive);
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

	auto DInstancedStaticMeshComponent::Serialize(FStructuredArchive::FRecord& Record) -> void
	{
		auto& Ar = Record.GetArchive();
		if (!Ar.IsLoading()) return Super::Serialize(Record);

		// Reflected loading writes in place. Keep the prior rows paired with their index on failure.
		auto Previous = PerInstanceData;
		Super::Serialize(Record);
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
