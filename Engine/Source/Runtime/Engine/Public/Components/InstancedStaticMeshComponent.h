#pragma once

#include "CoreMinimal.h"
#include "Serialization/StructuredArchive.h"
#include "Components/StaticMeshComponent.h"
#include "Rendering/InstancedStaticMeshRenderData.h"
#include "InstancedStaticMeshComponent.gen.h"

namespace Durin
{
	struct FPrimitiveInstanceId;
	class FStaticMeshRenderInstances;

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
		ENGINE_API auto CollectPSOPrecacheData(const FPSOPrecacheParams& Params, FComponentPSOPrecacheParamsList& OutParams) -> void override;
		ENGINE_API auto GetStreamingBounds() const -> FBox override;
		ENGINE_API auto Serialize(FStructuredArchive::FRecord& Record) -> void override;
		ENGINE_API auto SetRenderInstances(std::span<const FStaticMeshRenderInstance> Instances) -> bool;
		ENGINE_API auto SetInstanceTransform(uint32 InstanceId, const FMatrix& LocalToPrimitive) -> bool;
		ENGINE_API auto SetInstanceCustomData(uint32 InstanceId, uint32 First, std::span<const float> Values) -> bool;
		ENGINE_API auto RemoveRenderInstance(uint32 InstanceId) -> bool;
		ENGINE_API auto ClearRenderInstances() -> void;
		ENGINE_API auto ExportRenderInstances() const -> std::vector<FStaticMeshRenderInstance>;
		ENGINE_API auto OnUnregister() -> void override;

	protected:
		ENGINE_API auto CreateStaticMeshSceneProxy(const FStaticMeshRenderData* RenderData,
			std::vector<FMaterialRenderProxy*> MaterialProxies) -> std::unique_ptr<FPrimitiveSceneProxy> override;

	private:
		class FPrimitiveInstanceDataManager
		{
		public:
			auto Rebuild(std::span<const FStaticMeshRenderInstance> Instances) -> bool;
			auto FindIndex(FPrimitiveInstanceId Id) const -> std::optional<size_t>;
			auto RemoveAt(size_t Index, std::vector<FInstancedStaticMeshInstance>& Rows) -> void;

			// Structural edits supersede patches, so indices stay valid until publication.
			auto ResetChanges() -> void;
			std::vector<size_t> DirtyRows;
			std::vector<uint8> RowDirty;
			bool bFullUpdate = false;

		private:
			std::unordered_map<uint32, size_t> IdToIndex;
		};

		auto BuildRenderInstances() const -> FStaticMeshRenderInstances;
		friend class DWorld;
		enum EInstanceChange : uint8 { Structure = 0, TransformChanged = 1, ChannelsChanged = 2 };
		auto MarkRenderInstancesDirty(EInstanceChange Change = Structure, size_t Row = 0) -> void;
		auto CancelInstanceUpdates() -> void;
		auto SendRenderInstanceData() -> void;

		FPrimitiveInstanceDataManager InstanceDataManager;
		DPROPERTY()
		std::vector<FInstancedStaticMeshInstance> PerInstanceData;
	};
}
