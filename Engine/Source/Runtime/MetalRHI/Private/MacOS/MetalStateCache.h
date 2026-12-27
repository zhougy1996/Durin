#pragma once

#include "CoreMinimal.h"
#include "MetalBuffer.h"
#include "MetalCommandEncoder.h"
#include "MetalPipeline.h"

namespace Durin
{
	class FMetalStateCache final
	{
	public:
		explicit FMetalStateCache(FMetalCommandEncoder& InEncoder) : Encoder(InEncoder) {}

		void SetGraphicsPipeline(FRHIGraphicsPipelineState& State, const FRHIRenderTargetLayout& Layout, bool bHasStencil);
		void SetComputePipeline(FRHIComputePipelineState& State);
		void SetVertexBuffer(uint32 Stream, FRHIBuffer* Resource, uint32 Offset);
		void SetIndexBuffer(FRHIBuffer* Resource, uint32 Offset);
		auto AllowsDepthBias() const -> bool;
		auto TrySetShaderParameters(FRHIShader& Shader, std::span<const FRHIShaderParameterResource> Parameters,
			std::vector<std::shared_ptr<FMetalUniformAllocation>>& Uniforms) -> bool;

		auto CommitGraphics() const -> MTL::PrimitiveType;
		auto CommitCompute() const -> MTL::Size;
		struct FIndexBinding
		{
			MTL::Buffer* Buffer;
			MTL::IndexType Type;
			uint64 Offset;
		};
		auto GetIndexBinding(uint32 FirstIndex = 0, uint32 Count = 0) const -> FIndexBinding;
		void ResetGraphics();
		void ResetCompute();

	private:
		struct FSlot
		{
			TRefCountPtr<FRHIResource> Owner;
			FMetalShaderResource Value;
		};
		struct FBindings
		{
			void Reset(const FMetalBindingPlan* InPlan = nullptr);
			void Commit(FMetalCommandEncoder& Encoder) const;

			const FMetalBindingPlan* Plan = nullptr;
			std::vector<FSlot> Slots;
			size_t Missing = 0;
		};

		FMetalCommandEncoder& Encoder;
		TRefCountPtr<FMetalGraphicsPipelineState> GraphicsPipeline;
		TRefCountPtr<FMetalComputePipelineState> ComputePipeline;
		FBindings Graphics;
		FBindings Compute;
		uint16 BoundVertexStreams = 0;
		TRefCountPtr<FMetalBuffer> IndexBuffer;
		uint32 IndexBufferOffset = 0;
	};
}
