#pragma once

#include "CoreMinimal.h"
#include "Renderers/GraphicsMinimalPipelineState.h"
#include "Renderers/MeshDrawCommandMetadata.h"
#include "RDG/RDGParameters.h"

#include "Materials/MaterialRenderProxy.h"
#include "RHIResources.h"
#include "RHIShaderParameters.h"
#include "Renderers/MeshPipelineDescription.h"
#include "RendererAPI.h"

namespace Durin
{
	// Retained during parallel build or frame recording. Persistent commands borrow the bindings.
	struct FMeshMaterialUniforms
	{
		FRHIUniformBufferRange Uniform;
		std::vector<FRHIUniformBufferRange> CollectionUniforms;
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
	// Borrow only for an uninterrupted recording span. Reset before releasing
	// any contributing pass or scene draw, or after foreign RHI state changes.
	struct FMeshDrawCommandStateCache
	{
		RENDERER_API auto SelectInstanceIdUniform(FRHICommandList& Commands, TRDGUniformBufferRef<FInstanceIdShaderParameters> Ids) -> bool;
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
