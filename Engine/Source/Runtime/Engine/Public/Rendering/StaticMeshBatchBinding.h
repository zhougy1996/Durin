#pragma once

#include "CoreMinimal.h"

#include "VertexFactory.h"
#include "RHIResources.h"

namespace Durin
{
	// Retains vertex input resources independently of the source asset containers.
	class FStaticMeshBatchBinding : public FVertexFactoryInputBinding
	{
	public:
		auto GetFactoryKey() const -> FXxHash64 override
		{
			return FXxHash64::HashBuffer("LocalVertexFactory");
		}
		auto GetLayoutKey() const -> FXxHash64 override
		{
			return FXxHash64::HashBuffer("LocalMeshBinding.v1");
		}

	};

	class FSplineMeshBatchBinding final : public FStaticMeshBatchBinding
	{
	public:
		auto GetFactoryKey() const -> FXxHash64 override
		{
			return FXxHash64::HashBuffer("SplineVertexFactory");
		}
		auto GetLayoutKey() const -> FXxHash64 override
		{
			return FXxHash64::HashBuffer("SplineMeshBinding.v1");
		}
		// Recording tasks retain the exact generation captured at publication.
		TRefCountPtr<FRHIUniformBuffer> UniformBuffer;
	};
}
