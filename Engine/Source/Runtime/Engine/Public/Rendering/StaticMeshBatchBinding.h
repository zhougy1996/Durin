#pragma once

#include "CoreMinimal.h"

#include "EngineAPI.h"
#include "VertexFactory.h"
#include "RHIResources.h"

namespace Durin
{
	// Retains vertex input resources independently of the source asset containers.
	class FStaticMeshBatchBinding : public FVertexFactoryInputBinding
	{
	public:
		using FVertexFactoryInputBinding::FVertexFactoryInputBinding;
		explicit FStaticMeshBatchBinding(const FVertexFactoryInputBinding& Source) : FVertexFactoryInputBinding(Source) {}
		ENGINE_API static auto StaticType() -> const FVertexFactoryType*;
		auto GetType() const -> const FVertexFactoryType& override { return *StaticType(); }
		auto SupportsCachingMeshDrawCommands() const -> bool override { return true; }
	};

	class FSplineMeshBatchBinding final : public FStaticMeshBatchBinding
	{
	public:
		FSplineMeshBatchBinding(const FVertexFactoryInputBinding& Source, TRefCountPtr<FRHIUniformBuffer> Uniform)
			: FStaticMeshBatchBinding(Source), UniformBuffer(std::move(Uniform)) {}
		ENGINE_API static auto StaticType() -> const FVertexFactoryType*;
		auto GetType() const -> const FVertexFactoryType& override { return *StaticType(); }
		auto SupportsCachingMeshDrawCommands() const -> bool override
		{
			return UniformBuffer && UniformBuffer->GetLifetimeUsage() == ERHIBufferLifetimeUsage::MultiFrame;
		}
		// Recording tasks retain the exact generation captured at publication.
		TRefCountPtr<FRHIUniformBuffer> UniformBuffer;
	};
}
