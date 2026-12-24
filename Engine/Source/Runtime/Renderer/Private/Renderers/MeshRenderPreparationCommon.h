#pragma once

#include "CoreMinimal.h"
#include "Renderers/MeshPassShaderBindings.h"
#include "RDG/RDGParameters.h"

#include "Materials/MaterialRenderProxy.h"
#include "RHIResources.h"
#include "RHIShaderParameters.h"
#include "Renderers/MeshPipelineDescription.h"
#include "RendererAPI.h"

namespace Durin
{
	enum class EMeshBasePass : uint8
	{
		Opaque,
		Masked,
		Translucent,
	};

	enum class ERenderPreparationMode : uint8
	{
		Full,
		SkyCapture,
		ShadowDepth,
		HitProxy,
	};

	class FRHIShaderParameterBatch;
	namespace RendererPrivate
	{
		struct FMeshDrawCommandPassStats;
		struct FMeshDrawShaderBindings;
		struct FMeshDrawCommand;

		// Draw location inside one scene and pass. Indices may recur after mutation.
		// Never use a location to establish that a primitive still owns the draw.
		struct FCachedMeshDrawCommandInfo
		{
			int32 CommandIndex = INDEX_NONE;
			int32 StateBucketId = INDEX_NONE;
			EMeshPipelinePass MeshPass = EMeshPipelinePass::Forward;
			explicit operator bool() const { return CommandIndex != INDEX_NONE; }
			auto operator==(const FCachedMeshDrawCommandInfo&) const -> bool = default;
		};
	}


	class FRHICommandList;
	class FRHIParallelRenderPassInfo;
	template<typename T> class TRDGUniformBufferRef;
	struct FInstanceIdShaderParameters;
	struct FShaderBindingState
	{
		FRHIShader* Shader = nullptr;
		std::vector<FRHIShaderParameterResource> Parameters;
		std::vector<FRHIShaderParameterResource> Changed;
	};
	struct FMeshDrawVertexStream
	{
		uint8 StreamIndex = 0;
		FRHIBuffer* VertexBuffer = nullptr;
		uint32 Offset = 0;
		uint16 Stride = 0;
		auto operator==(const FMeshDrawVertexStream&) const -> bool = default;
	};
	// One uninterrupted recording span; reset after foreign RHI state changes.
	struct FMeshDrawCommandStateCache
	{
		RENDERER_API auto SelectInstanceIdUniform(FRHICommandList& Commands, TRDGUniformBufferRef<FInstanceIdShaderParameters> Ids) -> bool;
		uint32 DrawCalls = 0;
		const FRHICommandList* CommandList = nullptr;
		std::shared_ptr<const FRHIParallelRenderPassInfo> RenderPass;
		RendererPrivate::FGraphicsMinimalPipelineStateId PipelineId;
		FShaderBindingState Vertex, Fragment;
		std::vector<FMeshDrawVertexStream> VertexStreams;
		FRHIBuffer* IndexBuffer = nullptr;
		uint32 IndexBufferOffset = 0;
		std::optional<std::array<float, 3>> DepthBias;
	};

} // namespace Durin
