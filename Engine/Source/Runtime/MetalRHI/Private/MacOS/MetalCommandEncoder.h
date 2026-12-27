#pragma once

#include "CoreMinimal.h"
#include <Metal/Metal.hpp>

namespace Durin
{
	class FMetalEncoderLabels;
	class FMetalGPUTimingQuery;
	class FMetalGraphicsPipelineState;
	class FMetalComputePipelineState;
	struct FMetalBindingOperation;

	struct FMetalBufferBinding
	{
		MTL::Buffer* Handle;
		uint64 Offset;
	};
	using FMetalShaderResource = std::variant<FMetalBufferBinding, MTL::Texture*, MTL::SamplerState*>;

	// Context chooses the boundaries. Typed pointers borrow the single retained encoder.
	class FMetalCommandEncoder final
	{
	public:
		explicit FMetalCommandEncoder(FMetalEncoderLabels& InLabels) : Labels(InLabels) {}
		FMetalCommandEncoder(const FMetalCommandEncoder&) = delete;
		auto operator=(const FMetalCommandEncoder&) -> FMetalCommandEncoder& = delete;

		auto IsActive() const -> bool { return Current.get() != nullptr; }
		auto GetRender() const -> MTL::RenderCommandEncoder* { return Render; }
		auto GetCompute() const -> MTL::ComputeCommandEncoder* { return Compute; }
		auto GetBlit() const -> MTL::BlitCommandEncoder* { return Blit; }

		void BeginRender(MTL::CommandBuffer& Command, MTL::RenderPassDescriptor& Pass, FName Name);
		auto BeginCompute(MTL::CommandBuffer& Command) -> MTL::ComputeCommandEncoder*;
		auto BeginBlit(MTL::CommandBuffer& Command, const char* Name) -> MTL::BlitCommandEncoder*;
		auto TryBeginBlit(MTL::CommandBuffer& Command, const char* Name) -> MTL::BlitCommandEncoder*;
		void EncodeTimestamp(MTL::CommandBuffer& Command, FMetalGPUTimingQuery& Query, bool bEnd);
		void EndEncoding();

		void SetGraphicsPipeline(const FMetalGraphicsPipelineState& Pipeline);
		void SetComputePipeline(const FMetalComputePipelineState& Pipeline);
		void SetVertexStream(uint32 Stream, FMetalBufferBinding Binding);
		void SetShaderResource(const FMetalBindingOperation& Op, const FMetalShaderResource& Value);

	private:
		void Attach(MTL::CommandBuffer& Command, MTL::CommandEncoder* Encoder, const char* Kind, FName Pass = {});
		FMetalEncoderLabels& Labels;
		NS::SharedPtr<MTL::CommandEncoder> Current;
		MTL::RenderCommandEncoder* Render = nullptr;
		MTL::ComputeCommandEncoder* Compute = nullptr;
		MTL::BlitCommandEncoder* Blit = nullptr;
	};
}
