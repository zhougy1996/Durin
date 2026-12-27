#pragma once

#include "CoreMinimal.h"
#include "Renderers/GraphicsMinimalPipelineState.h"
#include "Renderers/MeshPassTypes.h"
#include "RDG/RDGParameters.h"

#include "Materials/MaterialRenderProxy.h"
#include "RHIResources.h"
#include "RHIShaderParameters.h"
#include "RendererAPI.h"

namespace Durin
{
	enum class ERenderPreparationMode : uint8
	{
		Full,
		SkyCapture,
		ShadowDepth,
		HitProxy,
	};

	namespace RendererPrivate
	{
		struct FMeshDrawCommandPassStats;
		struct FMeshDrawShaderBindings;
		struct FMeshDrawCommand;
	}

	class FRHICommandList;
	class FRHIParallelRenderPassInfo;
	struct FShaderBindingState
	{
		FRHIShader* Shader = nullptr;
		std::vector<FRHIShaderParameterResource> UniformBuffers;
	};
	struct FMeshDrawVertexStream
	{
		uint8 StreamIndex = 0;
		FRHIBuffer* VertexBuffer = nullptr;
		uint32 Offset = 0;
		uint16 Stride = 0;
		auto operator==(const FMeshDrawVertexStream&) const -> bool = default;
	};
	// Borrow only for an uninterrupted recording span. Reset before releasing
	// any contributing pass or scene draw, or after foreign RHI state changes.
	struct FMeshDrawCommandStateCache
	{
		uint32 DrawCalls = 0;
		RendererPrivate::FGraphicsMinimalPipelineStateId PipelineId;
		const FRHICommandList* CommandList = nullptr;
		std::shared_ptr<const FRHIParallelRenderPassInfo> RenderPass;
		const RendererPrivate::FGraphicsMinimalPipelineStateSet* LocalPipelineSet = nullptr;
		FShaderBindingState Vertex, Fragment;
		std::vector<FMeshDrawVertexStream> VertexStreams;
		FRHIBuffer* IndexBuffer = nullptr;
		uint32 IndexBufferOffset = 0;
		std::optional<std::array<float, 3>> DepthBias;
		bool bDepthBiasEnabled = false;
	};

} // namespace Durin
