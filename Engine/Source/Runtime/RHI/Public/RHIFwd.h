#pragma once

#include "CoreMinimal.h"

namespace Durin
{
	struct FShaderCode;
	struct FRHIShaderCreateDesc;
	class FRHIResource;
	class FRHIShader;
	class FRHIUniformBuffer;
	class FRHITextureReference;

	struct FRHITextureDesc;
	struct FRHITextureCreateDesc;
	struct FRHIBufferCreateDesc;

	class FRHIGraphicsPipelineState;
	class FRHIComputePipelineState;
	class FGraphicsPipelineStateInitializer;
	class FComputePipelineStateInitializer;
	class IRHIComputeContext;
	class IRHICommandContext;
	class FRHIViewport;
	class FRHICommandListBase;
	class FRHIComputeCommandList;
	class FRHICommandList;
	class FRHICommandListImmediate;
	class FRHICommandListFence;
	class FRHITexture;
	class FRHIBuffer;
	class FRHITextureView;
	class FRHIBufferView;

	using FShaderRHIRef = TRefCountPtr<FRHIShader>;
	using FRHITextureReferenceRef = TRefCountPtr<FRHITextureReference>;
	using FBufferRHIRef = TRefCountPtr<FRHIBuffer>;
	using FTextureRHIRef = TRefCountPtr<FRHITexture>;
}
