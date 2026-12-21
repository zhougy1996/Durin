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

	// One publication owns either a replacement or the final banks of changed instances.
	using FInstanceUpdateChangeSet = std::variant<FStaticMeshRenderInstances, std::vector<FInstanceCustomDataUpdate>>;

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
		auto GetInstances() const -> std::span<const FInstanceSceneData> { return Rows; }
		auto GetByRelativeId(size_t RelativeId) const -> const FInstanceSceneData& { return Rows[Order[RelativeId]]; }
		auto GetWorldByRelativeId(size_t RelativeId) const -> const FWorldInstance& { return World[Order[RelativeId]]; }

	private:
		friend class FInstancedStaticMeshSceneProxy;
		auto BuildOrder() -> void;
		std::vector<FWorldInstance> World;
		std::vector<FInstanceSceneData> Rows;
		std::vector<uint32> Order;
	};
}
