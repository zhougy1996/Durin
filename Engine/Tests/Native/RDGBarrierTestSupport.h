#pragma once

#include "CoreMinimal.h"
#include "Backend/RHIValidation.h"
#include "RHICommandList.h"
#include "RHIContext.h"
#include "RHIResources.h"
#include "RHITransition.h"

#include <gtest/gtest.h>

namespace Durin
{
	// Captures backend payloads after RDG scratch storage and graph storage expire.
	// The importer supplies the actual initial state of an external allocation.
	void SeedExternalAccess(auto* Resource, ERHIAccess Access)
	{
		RHIValidation::SetAccess(FRHITransitionInfo::Whole(Resource, ERHIAccess::Discard, Access), Access);
	}

	class FBarrierRecordingContext : public IRHICommandContext, public IRHICommandSubmission
	{
	public:
		std::vector<std::string> BarrierOperations;
		auto RHIBeginRenderPass(const FRHIRenderPassInfo&, FName) -> void override
		{ ADD_FAILURE() << "Unexpected render pass"; }
		auto RHIBindVertexBuffer(uint32, FRHIBuffer*, uint32) -> void override
		{ ADD_FAILURE() << "Unexpected vertex buffer binding"; }
		std::vector<std::vector<FRHITransitionInfo>> BufferBatches;
		std::vector<std::vector<FRHITransitionInfo>> TextureBatches;
		auto RHIBeginFrame(const FRHIBeginFrameArgs& Args) -> void override
		{ ADD_FAILURE() << "Unexpected backend operation: RHIBeginFrame"; }
		auto RHIFinalizePendingCommands() -> std::unique_ptr<IRHIPlatformCommandBatch> override { return {}; }
		auto RHIGetCommandSubmission() -> IRHICommandSubmission& override { return *this; }
		auto Submit(FBatches) -> void override
		{ ADD_FAILURE() << "Unexpected backend operation: RHISubmitCommands"; }
		auto RHIEndFrame() -> void override
		{ ADD_FAILURE() << "Unexpected backend operation: RHIEndFrame"; }
		auto RHIBeginDiagnosticRegion(std::string_view Name) -> void override
		{ ADD_FAILURE() << "Unexpected backend operation: RHIBeginDiagnosticRegion"; }
		auto RHIEndDiagnosticRegion() -> void override
		{ ADD_FAILURE() << "Unexpected backend operation: RHIEndDiagnosticRegion"; }
		auto RHIEndRenderPass() -> void override
		{ ADD_FAILURE() << "Unexpected backend operation: RHIEndRenderPass"; }
		auto RHIBeginDrawingViewport(FRHIViewport* InViewport, FRHITexture* InRenderTargetRHI) -> void override
		{ ADD_FAILURE() << "Unexpected backend operation: RHIBeginDrawingViewport"; }
		auto RHIEndDrawingViewport(FRHIViewport* InViewport, bool bInPresent, bool bInLockToVsync) -> void override
		{ ADD_FAILURE() << "Unexpected backend operation: RHIEndDrawingViewport"; }
		auto RHISetViewport(float InMinX, float InMinY, float InMinZ, float InMaxX, float InMaxY, float InMaxZ) -> void override
		{ ADD_FAILURE() << "Unexpected backend operation: RHISetViewport"; }
		auto RHISetScissor(float InMinX, float InMinY, float InWidth, float InHeight) -> void override
		{ ADD_FAILURE() << "Unexpected backend operation: RHISetScissor"; }
		auto RHISetDepthBias(float InConstantFactor, float InClamp, float InSlopeFactor) -> void override
		{ ADD_FAILURE() << "Unexpected backend operation: RHISetDepthBias"; }
		auto RHISetGraphicsPipelineState(FRHIGraphicsPipelineState& InGraphicsPipelineState) -> void override
		{ ADD_FAILURE() << "Unexpected backend operation: RHISetGraphicsPipelineState"; }
		auto RHIBindIndexBuffer(FRHIBuffer* IndexBuffer, uint32 Offset) -> void override
		{ ADD_FAILURE() << "Unexpected backend operation: RHIBindIndexBuffer"; }
		// This fixture records barriers without executing a validating backend.
		void RHISetTrackedAccess(std::span<const FRHITrackedAccessInfo> Infos) override
		{
			for (const auto& Info : Infos) PublishTrackedAccess(Info);
		}
		void RHITransition(std::span<const FRHITransitionInfo> Infos) override
		{
			std::vector<FRHITransitionInfo> Buffers, Textures;
			for (const auto& Info : Infos) (Info.Buffer ? Buffers : Textures).push_back(Info);
			if (!Buffers.empty())
			{
				BarrierOperations.emplace_back("FullBuffer");
				BufferBatches.emplace_back(std::move(Buffers));
			}
			if (!Textures.empty())
			{
				BarrierOperations.emplace_back("FullTexture");
				TextureBatches.emplace_back(std::move(Textures));
			}
		}
		auto RHIBeginTransition(const std::shared_ptr<FRHITransition>&) -> void override
		{ BarrierOperations.emplace_back("BeginSplit"); }
		auto RHIEndTransition(const std::shared_ptr<FRHITransition>& Transition) -> void override
		{
			BarrierOperations.emplace_back("EndSplit");
			IRHICommandContext::RHIEndTransition(Transition);
		}
		auto RHICopyBuffer(FRHIBuffer* Source, FRHIBuffer* Destination, std::span<const FRHIBufferCopyRegion> Regions) -> void override
		{ ADD_FAILURE() << "Unexpected backend operation: RHICopyBuffer"; }
		auto RHICopyBufferToTexture(FRHIBuffer* Source, FRHITexture* Destination, std::span<const FRHIBufferTextureCopyRegion> Regions) -> void override
		{ ADD_FAILURE() << "Unexpected backend operation: RHICopyBufferToTexture"; }
		auto RHICopyTextureToBuffer(FRHITexture* Source, FRHIBuffer* Destination, std::span<const FRHIBufferTextureCopyRegion> Regions) -> void override
		{ ADD_FAILURE() << "Unexpected backend operation: RHICopyTextureToBuffer"; }
		auto RHICopyTexture(FRHITexture* Source, FRHITexture* Destination, std::span<const FRHITextureCopyRegion> Regions) -> void override
		{ ADD_FAILURE() << "Unexpected backend operation: RHICopyTexture"; }
		auto RHIWriteBuffer(FRHIBuffer* Buffer, uint32 Offset, const FRHIBufferUploadData& Data) -> void override
		{ ADD_FAILURE() << "Unexpected backend operation: RHIWriteBuffer"; }
		auto RHIInitializeTexture(FRHITexture* Texture) -> void override
		{ ADD_FAILURE() << "Unexpected backend operation: RHIInitializeTexture"; }
		auto RHIUpdateTexture2D(FRHITexture* Texture, uint32 MipIndex, uint32 ArraySlice, const FUpdateTextureRegion2D& UpdateRegion, uint32 SourcePitch, FByteView SourceData) -> void override
		{ ADD_FAILURE() << "Unexpected backend operation: RHIUpdateTexture2D"; }
		auto RHIUpdateTexture3D(FRHITexture* Texture, uint32 MipIndex, const FUpdateTextureRegion3D& UpdateRegion, uint32 SourceRowPitch, uint32 SourceDepthPitch, FByteView SourceData) -> void override
		{ ADD_FAILURE() << "Unexpected backend operation: RHIUpdateTexture3D"; }
		auto RHIReadTexture2D(FRHITexture* Texture, uint32 MipIndex, uint32 ArraySlice, FByteBuffer& OutData) -> bool override
		{ ADD_FAILURE() << "Unexpected backend operation: RHIReadTexture2D"; return {}; }

		auto RHIBlockUntilGPUIdle() -> void override
		{ ADD_FAILURE() << "Unexpected backend operation: RHIBlockUntilGPUIdle"; }
		auto RHIPushConstants(EShaderStageFlags StageFlags, uint32 Offset, uint32 Size, const void* Data) -> void override
		{ ADD_FAILURE() << "Unexpected backend operation: RHIPushConstants"; }
		auto RHISetShaderParameters(FRHIShader* InShader, const std::span<const FRHIShaderParameterResource>& InResourceParameters) -> void override
		{ ADD_FAILURE() << "Unexpected backend operation: RHISetShaderParameters"; }
		auto RHIDraw(const FRHIDrawArguments& Arguments) -> void override
		{ ADD_FAILURE() << "Unexpected backend operation: RHIDraw"; }
		auto RHIDrawIndexed(const FRHIDrawIndexedArguments& Arguments) -> void override
		{ ADD_FAILURE() << "Unexpected backend operation: RHIDrawIndexed"; }
	};

	inline auto SplitBarrierQueues() -> FRHIQueueCapabilities
	{
		return {.bSplitBarriers = true};
	}

	inline auto SubmissionQueues(bool bIndependentCompute) -> FRHIQueueCapabilities
	{
		auto Queues = SplitBarrierQueues();
		Queues.bExecutionTransitions = true;
		Queues.bResourceHandoffs = bIndependentCompute;
		Queues.Queues.push_back({.Id = Queues.Graphics, .bGraphics = true});
		if (bIndependentCompute)
		{
			Queues.bIndependentCompute = true;
			Queues.Compute = {1};
			Queues.Queues.push_back({.Id = Queues.Compute, .bCompute = true});
		}
		return Queues;
	}

	template<class Base>
	class TRDGTests : public Base
	{
	protected:
		auto GetCommandList() -> FRHICommandListImmediate&
		{
			return Executor.GetImmediateCommandList();
		}

	private:
		FRHICommandListExecutor Executor;
	};

	using FRDGTests = TRDGTests<testing::Test>;
}
