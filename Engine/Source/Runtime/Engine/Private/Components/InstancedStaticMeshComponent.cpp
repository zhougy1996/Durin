#include "Components/InstancedStaticMeshComponent.h"
#include "Rendering/InstancedStaticMeshSceneProxy.h"
#include "Rendering/SceneInterface.h"
#include "Serialization/Archive.h"

namespace Durin
{
	DInstancedStaticMeshComponent::DInstancedStaticMeshComponent(const FObjectInitializer& ObjectInitializer)
		: Super(ObjectInitializer)
		, RenderInstances(std::make_shared<const std::vector<FStaticMeshRenderInstance>>())
	{
	}

	auto DInstancedStaticMeshComponent::CreateStaticMeshSceneProxy(const FStaticMeshRenderData* RenderData,
		std::vector<FMaterialRenderProxyRef> MaterialProxies) -> std::unique_ptr<FPrimitiveSceneProxy>
	{
		return std::make_unique<FInstancedStaticMeshSceneProxy>(RenderData, std::move(MaterialProxies), RenderInstances);
	}

	auto DInstancedStaticMeshComponent::PublishRenderInstances(std::span<const FStaticMeshRenderInstance> Instances) -> bool
	{
		if (!ValidateStaticMeshRenderInstances(Instances)) return false;
		if (RenderInstances && std::ranges::equal(*RenderInstances, Instances)) return true;
		RenderInstances = std::make_shared<const std::vector<FStaticMeshRenderInstance>>(Instances.begin(), Instances.end());
		if (IsRegistered() && GetRenderScene())
			GetRenderScene()->UpdateInstancedStaticMeshInstances(GetPrimitiveComponentId(), RenderInstances);
		return true;
	}

	auto DInstancedStaticMeshComponent::SetInstanceCustomData(uint32 Id, uint32 First, std::span<const float> Values) -> bool
	{
		if (!RenderInstances) return false;
		auto Candidate = *RenderInstances;
		const auto Found = std::ranges::find(Candidate, Id, &FStaticMeshRenderInstance::Id);
		if (Found == Candidate.end() || !Found->CustomData.Set(First, Values)) return false;
		return SetRenderInstances(Candidate);
	}

	auto DInstancedStaticMeshComponent::RemoveRenderInstance(uint32 Id) -> bool
	{
		if (!RenderInstances) return false;
		auto Candidate = *RenderInstances;
		if (std::erase_if(Candidate, [Id](const auto& Instance) { return Instance.Id == Id; }) == 0) return false;
		return SetRenderInstances(Candidate);
	}


	auto DInstancedStaticMeshComponent::SetRenderInstances(std::span<const FStaticMeshRenderInstance> Instances) -> bool
	{
		const auto Previous = GetRenderInstances();
		if (!PublishRenderInstances(Instances)) return false;
		if (GetRenderInstances() == Previous) return true;
		PerInstanceData.clear();
		PerInstanceData.reserve(Instances.size());
		for (const auto& Instance : Instances)
		{
			auto& Data = PerInstanceData.emplace_back();
			Data.Id = Instance.Id;
			const auto& Matrix = Instance.LocalToPrimitive;
			Data.BasisX = Matrix[0];
			Data.BasisY = Matrix[1];
			Data.BasisZ = Matrix[2];
			Data.Origin = Matrix[3];
			const auto& Values = Instance.CustomData.Values;
			auto End = Values.end();
			while (End != Values.begin() && End[-1] == 0.f) --End;
			Data.CustomData.assign(Values.begin(), End);
		}
		MarkPackageDirty();
		return true;
	}

	auto DInstancedStaticMeshComponent::ClearRenderInstances() -> void
	{
		SetRenderInstances({});
	}

	auto DInstancedStaticMeshComponent::Serialize(FArchive& Ar) -> void
	{
		Super::Serialize(Ar);
		if (!Ar.IsLoading() || Ar.IsError()) return;
		if (PerInstanceData.size() > MaximumStaticMeshRenderInstances)
		{
			Ar.SetError("Instanced static mesh exceeds the supported instance count.");
			return;
		}
		std::vector<FStaticMeshRenderInstance> Instances;
		Instances.reserve(PerInstanceData.size());
		for (const auto& Data : PerInstanceData)
		{
			auto& Instance = Instances.emplace_back();
			Instance.Id = Data.Id;
			Instance.LocalToPrimitive = FMatrix(Data.BasisX, Data.BasisY, Data.BasisZ, Data.Origin);
			if (Data.CustomData.size() > Instance.CustomData.Values.size())
			{
				Ar.SetError("Instanced static mesh custom data exceeds the supported float count.");
				return;
			}
			std::ranges::copy(Data.CustomData, Instance.CustomData.Values.begin());
		}
		if (!PublishRenderInstances(Instances))
			Ar.SetError("Invalid instanced static mesh IDs, transforms or custom data.");
	}
}
