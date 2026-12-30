#pragma once

#include "CoreMinimal.h"
#include "EngineAPI.h"
#include "InstanceUniformShaderParameters.h"
#include "Rendering/InstancedStaticMeshRenderData.h"

namespace Durin
{
	struct FInstanceSceneData
	{
		FPrimitiveInstanceId Id;
		FMatrix LocalToPrimitive{1.0};
		FBox LocalBounds;
		FPrimitiveCustomData CustomData;
	};

	// External rows are copied. Only the component can fill a packet from already admitted data.
	class FStaticMeshRenderInstances
	{
	public:
		FStaticMeshRenderInstances() = default;
		FStaticMeshRenderInstances(FStaticMeshRenderInstances&&) = default;
		ENGINE_API static auto TryCreate(std::span<const FStaticMeshRenderInstance> Instances)
			-> std::optional<FStaticMeshRenderInstances>;

	private:
		friend class DInstancedStaticMeshComponent;
		friend class FInstancedStaticMeshSceneProxy;
		std::vector<FInstanceSceneData> Rows;
	};

	struct FInstanceCustomDataUpdate
	{
		FPrimitiveInstanceId Id;
		FPrimitiveCustomData Data;
	};

	struct FInstanceTransformUpdate
	{
		FPrimitiveInstanceId Id;
		FMatrix LocalToPrimitive{1.0};
	};

	struct FInstanceDataDelta
	{
		std::vector<FInstanceTransformUpdate> Transforms;
		std::vector<FInstanceCustomDataUpdate> CustomData;
	};

	using FInstanceUpdateChangeSet = std::variant<FStaticMeshRenderInstances, FInstanceDataDelta>;

	// Authored order for individual draws, stable-ID order for runs and GPUScene.
	class FInstanceSceneDataBuffers
	{
	public:
		struct FWorldInstance
		{
			FMatrix LocalToWorld{1.0};
			int8 Winding = 1;
			FBox Bounds;
		};
		ENGINE_API auto UpdateTransforms(const FMatrix& LocalToWorld) -> void;
		ENGINE_API static auto TryCreate(std::span<const FInstanceSceneData> Instances)
			-> std::optional<FInstanceSceneDataBuffers>;
		auto GetInstances() const -> const std::vector<FInstanceSceneData>& { return Rows; }
		auto GetByRelativeId(size_t RelativeId) const -> const FInstanceSceneData& { return Rows[Order[RelativeId]]; }
		auto GetWorldByIndex(size_t Index) const -> const FWorldInstance& { return World[Index]; }
		auto GetWorldByRelativeId(size_t RelativeId) const -> const FWorldInstance& { return World[Order[RelativeId]]; }

		ENGINE_API auto FindRelativeId(FPrimitiveInstanceId Id) const -> std::optional<uint32>;
	private:
		friend class FInstancedStaticMeshSceneProxy;
		auto BuildOrder() -> void;
		auto UpdateTransform(size_t Index, const FMatrix& LocalToWorld) -> void;
		std::vector<FWorldInstance> World;
		std::vector<FInstanceSceneData> Rows;
		std::vector<uint32> Order;
	};
}
