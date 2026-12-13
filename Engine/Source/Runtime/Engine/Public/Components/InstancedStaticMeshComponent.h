#pragma once

#include "CoreMinimal.h"
#include "Components/StaticMeshComponent.h"
#include "Rendering/InstancedStaticMeshRenderData.h"
#include "InstancedStaticMeshComponent.gen.h"

namespace Durin
{
	DSTRUCT()
	struct FInstancedStaticMeshInstance
	{
		GENERATED_BODY()
		DPROPERTY()
		uint32 Id = 0;
		DPROPERTY()
		FVector4 BasisX{1, 0, 0, 0};
		DPROPERTY()
		FVector4 BasisY{0, 1, 0, 0};
		DPROPERTY()
		FVector4 BasisZ{0, 0, 1, 0};
		DPROPERTY()
		FVector4 Origin{0, 0, 0, 1};
		DPROPERTY()
		std::vector<float> CustomData;
	};

	// A single mesh with an authored, ordered set of stable local instances.
	DCLASS()
	class DInstancedStaticMeshComponent : public DStaticMeshComponent
	{
		GENERATED_BODY()
	public:
		ENGINE_API explicit DInstancedStaticMeshComponent(const FObjectInitializer& ObjectInitializer);
		ENGINE_API auto Serialize(FArchive& Ar) -> void override;
		ENGINE_API auto SetRenderInstances(std::span<const FStaticMeshRenderInstance> Instances) -> bool;
		ENGINE_API auto SetInstanceCustomData(uint32 InstanceId, uint32 First, std::span<const float> Values) -> bool;
		ENGINE_API auto RemoveRenderInstance(uint32 InstanceId) -> bool;
		ENGINE_API auto ClearRenderInstances() -> void;
		auto GetRenderInstances() const -> FStaticMeshRenderInstances { return RenderInstances; }

	protected:
		ENGINE_API auto CreateStaticMeshSceneProxy(const FStaticMeshRenderData* RenderData,
			std::vector<TRefCountPtr<FMaterialRenderProxy>> MaterialProxies) -> std::unique_ptr<FPrimitiveSceneProxy> override;

	private:
		auto PublishRenderInstances(std::span<const FStaticMeshRenderInstance> Instances) -> bool;

		FStaticMeshRenderInstances RenderInstances;
		DPROPERTY()
		std::vector<FInstancedStaticMeshInstance> PerInstanceData;
	};
}
