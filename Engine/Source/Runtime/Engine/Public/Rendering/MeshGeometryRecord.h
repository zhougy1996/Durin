#pragma once

#include "CoreMinimal.h"

#include "EngineAPI.h"
#include "GeometrySubmission.h"
#include "VertexFactory.h"

namespace Durin
{
	struct FMaterialStaticProperties;

	struct FMeshBatchElement
	{
		uint64 ElementId = 0;
		FGeometryDrawRange Draw;
		FGeometryBufferView Indices;
		FBox LocalBounds;
		uint32 MaterialSlotIndex = 0;

		ENGINE_API auto SupportsSceneInstanceRangeFor(const FVertexFactoryInput& Input, const FMaterialStaticProperties& Material) const -> bool;
		auto SupportsSceneInstanceRange(const FVertexFactoryInput& Input) const -> bool
		{
			return Draw.bIndexed && Draw.InstanceCount == 1 && Draw.FirstInstance == 0 && !Input.HasInstanceData();
		}
	};

	// Explicit persistent-provider capability. Publication takes exclusive input
	// ownership; producers must not retain mutable aliases to the consumed data.
	class FMeshGeometryRecord final
	{
	public:
		using FRef = std::shared_ptr<const FMeshGeometryRecord>;
		ENGINE_API static auto Publish(std::unique_ptr<FVertexFactoryInputBinding> Binding,
			std::vector<FMeshBatchElement> Elements, EGeometryTopology Topology = EGeometryTopology::TriangleList) -> FRef;
		ENGINE_API auto WithSplineUniform(TRefCountPtr<FRHIUniformBuffer> Uniform) const -> FRef;
		auto GetRecordId() const -> uint64 { return RecordId; }
		auto GetGeometryId() const -> uint64 { return GeometryId; }
		auto GetBinding() const -> const std::shared_ptr<const FVertexFactoryInputBinding>& { return Binding; }
		auto GetTopology() const -> EGeometryTopology { return Topology; }
		auto GetElements() const -> const std::vector<FMeshBatchElement>& { return *Elements; }

	private:
		FMeshGeometryRecord() = default;
		uint64 RecordId = 0;
		uint64 GeometryId = 0;
		EGeometryTopology Topology = EGeometryTopology::TriangleList;
		std::shared_ptr<const FVertexFactoryInputBinding> Binding;
		std::shared_ptr<const std::vector<FMeshBatchElement>> Elements;
	};
}
