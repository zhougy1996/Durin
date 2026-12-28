#pragma once

#include "CoreMinimal.h"
#include "RHITransition.h"
#include "RHIContext.h"
#include "RHICommandList.h"

namespace Durin::Testing
{
	class FVisibilityReadbackContext final : public IRHICommandContext, public IRHICommandSubmission
	{
	public:
		auto RHIBeginFrame(const FRHIBeginFrameArgs& Args) -> void override {  }
		auto RHIFinalizePendingCommands() -> std::unique_ptr<IRHIPlatformCommandBatch> override { return {}; }
		auto RHIGetCommandSubmission() -> IRHICommandSubmission& override { return *this; }
		auto Submit(FBatches) -> void override {  }
		auto RHIEndFrame() -> void override {  }
		auto RHIBeginDiagnosticRegion(std::string_view Name) -> void override {  }
		auto RHIEndDiagnosticRegion() -> void override {  }
		uint32 RenderPassBegins = 0;
		auto RHIBeginRenderPass(const FRHIRenderPassInfo&, FName) -> void override { ++RenderPassBegins; }
		auto RHIEndRenderPass() -> void override {  }
		auto RHIBeginDrawingViewport(FRHIViewport* InViewport, FRHITexture* InRenderTargetRHI) -> void override {  }
		auto RHIEndDrawingViewport(FRHIViewport* InViewport, bool bInPresent, bool bInLockToVsync) -> void override {  }
		auto RHISetViewport(float InMinX, float InMinY, float InMinZ, float InMaxX, float InMaxY, float InMaxZ) -> void override {  }
		auto RHISetScissor(float InMinX, float InMinY, float InWidth, float InHeight) -> void override {  }
		auto RHISetDepthBias(float InConstantFactor, float InClamp, float InSlopeFactor) -> void override {  }
		auto RHISetGraphicsPipelineState(FRHIGraphicsPipelineState& InGraphicsPipelineState) -> void override {  }
		auto RHIBindVertexBuffer(uint32 StreamIndex, FRHIBuffer* VertexBuffer, uint32 Offset) -> void override {  }
		auto RHIBindIndexBuffer(FRHIBuffer* IndexBuffer, uint32 Offset) -> void override {  }
		void RHITransition(std::span<const FRHITransitionInfo>) override {}
		auto RHICopyBuffer(FRHIBuffer* Source, FRHIBuffer* Destination, std::span<const FRHIBufferCopyRegion> Regions) -> void override {  }
		auto RHICopyBufferToTexture(FRHIBuffer* Source, FRHITexture* Destination, std::span<const FRHIBufferTextureCopyRegion> Regions) -> void override {  }
		auto RHICopyTextureToBuffer(FRHITexture* Source, FRHIBuffer* Destination, std::span<const FRHIBufferTextureCopyRegion> Regions) -> void override {  }
		auto RHICopyTexture(FRHITexture* Source, FRHITexture* Destination, std::span<const FRHITextureCopyRegion> Regions) -> void override {  }
		auto RHIWriteBuffer(FRHIBuffer* Buffer, uint32 Offset, const FRHIBufferUploadData& Data) -> void override {  }
		auto RHIInitializeTexture(FRHITexture* Texture) -> void override {  }
		auto RHIUpdateTexture(FRHITexture&, const Durin::FRHITextureUploadData&) -> void override {}
		auto RHIReadTexture2D(FRHITexture* Texture, uint32 MipIndex, uint32 ArraySlice, FByteBuffer& OutData) -> bool override { return false; }

		auto RHIBlockUntilGPUIdle() -> void override { ++GPUIdleWaits; }
		uint32 GPUIdleWaits = 0;
		auto RHISetShaderParameters(FRHIShader*, const std::span<const FRHIShaderParameterResource>&) -> void override {}
		auto RHIDraw(const FRHIDrawArguments& Arguments) -> void override {  }
		auto RHIDrawIndexed(const FRHIDrawIndexedArguments& Arguments) -> void override {  }
	};
}
