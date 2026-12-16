#pragma once

#include "CoreMinimal.h"
#include "DynamicRHI.h"
#include "NativeTaskScheduler.h"
#include "RHICapabilities.h"
#include "RHICommandList.h"
#include "RHICompletion.h"
#include "RHIContext.h"
#include "RHIDefinitions.h"
#include "RHIGPUReadback.h"
#include "RHIResources.h"
#include "RHIShaderParameters.h"
#include "RHIThread.h"
#include "RHITransition.h"
#include "ShaderCore.h"
#include "Threading/RunnableThread.h"
#include <gtest/gtest.h>

namespace Durin::RHICommandListTest
{
	using FScheduledCommandListTests = Testing::TTaskSchedulerTest<2>;

	inline auto MakeByteVector(std::initializer_list<uint8> Values) -> FByteBuffer
	{
		FByteBuffer Result;
		Result.reserve(Values.size());
		for (uint8 Value : Values) Result.push_back(static_cast<std::byte>(Value));
		return Result;
	}

	class FTestBuffer final : public FRHIBuffer
	{
	public:
		explicit FTestBuffer(uint32 Size)
			: FRHIBuffer(FRHIBufferCreateDesc::Create(
				"TestBuffer", Size, 1, EBufferUsageFlags::VertexBuffer))
		{
		}
		FTestBuffer(uint32 Size, EBufferUsageFlags Usage)
			: FRHIBuffer(FRHIBufferCreateDesc::Create(
				"TestBuffer", Size, 0, Usage))
		{
		}
		FTestBuffer(const FRHIBufferDesc& Desc)
			: FRHIBuffer(FRHIBufferCreateDesc::Create("TestBuffer", Desc)), Contents(Desc.Size) {}
		FByteBuffer Contents;

	};

	class FTestShader final : public FRHIShader
	{
	public:
		explicit FTestShader(const FRHIShaderCreateDesc& Desc) : FRHIShader(Desc) {}
		FTestShader(EShaderFrequency Frequency, uint64 Hash,
			FShaderTargetIdentity Target = VulkanShaderTarget)
			: FRHIShader([&] {
				FRHIShaderDesc Desc(Frequency, FXxHash128{Hash, 0});
				Desc.Target = Target;
				Desc.CodeFormat = Target.OutputFormat;
				if (Frequency == EShaderFrequency::Compute) Desc.ComputeThreadGroupSize = {1, 1, 1};
				return Desc;
			}())
		{
		}
	};

	class FIndirectTestRHI : public FDynamicRHI
	{
	public:
		explicit FIndirectTestRHI(bool bSupported = true)
		{
			FRHICapabilities Capabilities;
			Capabilities.SupportedTextureDimensions =
				ERHITextureDimensionFlags::Texture2D
				| ERHITextureDimensionFlags::TextureCube;
			Capabilities.MaxTextureDimension2D = 4096;
			Capabilities.MaxTextureDimensionCube = 4096;
			Capabilities.MaxTextureArrayLayers = 256;
			Capabilities.MaxColorAttachments = 8;
			Capabilities.ColorSampleCounts = ERHISampleCountFlags::Samples1;
			Capabilities.DepthSampleCounts = ERHISampleCountFlags::Samples1;
			Capabilities.bSupportsIndirectDraw = bSupported;
			Capabilities.bSupportsIndirectDispatch = bSupported;
			Capabilities.MaxComputeWorkGroupCount = {65535, 65535, 65535};
			PublishCapabilities(Capabilities);
		}
		~FIndirectTestRHI() override { ClearCapabilities(); }
		auto Init(const FRHIInitializationContext&) -> void override {}
		auto Shutdown() -> void override { ClearCapabilities(); }
		auto RHIBeginFrame(const FRHIBeginFrameArgs&) -> void override {}
		auto RHIEndFrame() -> void override {}
		auto RHICreateViewport(const FRHIViewportCreateInfo&) -> FViewportRHIRef override { return {}; }
		auto RHIResizeViewport(FRHIViewport*, uint32, uint32, bool) -> void override {}
		auto RHICreateGraphicsPipelineState(FName, const FGraphicsPipelineStateInitializer&) noexcept -> FGraphicsPipelineStateRHIRef override { return {}; }
		auto RHICreateComputePipelineState(FName, const FComputePipelineStateInitializer&) noexcept -> FComputePipelineStateRHIRef override { return {}; }
		auto RHIGetDefaultContext() -> IRHICommandContext* override { return nullptr; }
		auto RHIGetViewportBackBuffer(FRHIViewport*) -> FTextureRHIRef override { return {}; }
		auto RHICreateVertexDeclaration(const FVertexDeclarationElementList&) noexcept -> FVertexDeclarationRHIRef override { return {}; }
		auto RHIIsTextureSupported(const FRHITextureCreateDesc&) const -> bool override { return false; }
		auto RHICreateTexture(FRHICommandListBase&, const FRHITextureCreateDesc&) noexcept -> FTextureRHIRef override
		{ return {}; }
		auto RHICreateSampler(const FRHISamplerDesc&) noexcept -> FSamplerRHIRef override { return {}; }
		auto RHICreateShader(const FRHIShaderCreateDesc&) noexcept -> FShaderRHIRef override { return {}; }
		auto RHICreateBuffer(FRHICommandListImmediate&, const FRHIBufferCreateDesc&) noexcept -> FBufferRHIRef override
		{ return {}; }
	};

	class FScopedDynamicRHI final
	{
	public:
		explicit FScopedDynamicRHI(FDynamicRHI& RHI) : Previous(GDynamicRHI)
		{ GDynamicRHI = &RHI; }
		~FScopedDynamicRHI() { GDynamicRHI = Previous; }
	private:
		FDynamicRHI* Previous = nullptr;
	};

	class FRecordingCommandContext : public IRHICommandContext, public IRHICommandSubmission
	{
	public:
		bool bCaptureTextureReadbacks = false;
		std::vector<std::shared_ptr<RHIPrivate::FReadbackState>> TextureReadbacks;
		auto RHIEnqueueTextureReadback(FRHITexture*, uint32, uint32, std::shared_ptr<RHIPrivate::FReadbackState> Request) -> void override
		{ if (bCaptureTextureReadbacks) TextureReadbacks.push_back(std::move(Request)); else Request->Fail(); }
		bool bCaptureBufferReadbacks = false;
		std::vector<std::shared_ptr<RHIPrivate::FReadbackState>> BufferReadbacks;
		std::function<void(RHIPrivate::FReadbackState&)> OnWaitForBufferReadback;
		auto RHIEnqueueBufferReadback(FRHIBuffer*, uint32, uint32, std::shared_ptr<RHIPrivate::FReadbackState> Request) -> void override
		{ if (bCaptureBufferReadbacks) BufferReadbacks.push_back(std::move(Request)); else Request->Fail(); }
		auto RHIWaitForBufferReadback(RHIPrivate::FReadbackState& Request) -> void override
		{
			if (OnWaitForBufferReadback) OnWaitForBufferReadback(Request);
		}

		IRHICommandContext* GraphicsQueue = nullptr;
		IRHICommandContext* SecondaryQueue = nullptr;
		bool bStorageAttached = false;
		std::vector<FRHIGPUSyncPointRef> SubmissionWaits;
		auto RHIGetQueueContext(FRHIQueueId Queue) -> IRHICommandContext* override
		{
			if (!GraphicsQueue) return Queue.Index == 1 ? SecondaryQueue : this;
			EXPECT_EQ(Queue.Index, 0u);
			Operations.emplace_back("ReturnToGraphics");
			return GraphicsQueue;
		}
		auto RHIBeginGPUSubmission(const FRHIGPUSubmissionDesc& Desc) -> void override
		{
			EXPECT_TRUE(bStorageAttached);
			SubmissionWaits = Desc.Waits;
			Operations.emplace_back("BeginSubmission");
		}
		auto RHIEndGPUSubmission(const FRHIGPUSyncPointRef&) -> void override
		{ Operations.emplace_back("EndSubmission"); }
		auto RHIReleaseQueueOwnership(const std::shared_ptr<FRHIQueueTransfer>& Transfer) -> void override
		{ Operations.emplace_back("ReleaseQueueOwnership"); }
		auto RHIAcquireQueueOwnership(const std::shared_ptr<FRHIQueueTransfer>& Transfer) -> void override
		{ Operations.emplace_back("AcquireQueueOwnership"); }
		bool bRetainGPUStorage = false;
		std::vector<std::shared_ptr<void>> GPUStorage;
		auto RHISetReplayStorageOwner(std::shared_ptr<void> Owner) -> void override
		{
			bStorageAttached = bool(Owner);
			if (bRetainGPUStorage && Owner) GPUStorage.push_back(std::move(Owner));
		}
		auto RHIBeginFrame(const FRHIBeginFrameArgs& Args) -> void override
		{
			Operations.emplace_back("BeginFrame");
			ObservedBeginFrameNumber = Args.FrameNumber;
		}
		auto RHIFinalizePendingCommands() -> std::unique_ptr<IRHIPlatformCommandBatch> override
		{
			return std::make_unique<IRHIPlatformCommandBatch>();
		}
		auto RHIGetCommandSubmission() -> IRHICommandSubmission& override { return *this; }
		auto Submit(std::unique_ptr<IRHIPlatformCommandBatch>) -> void override
		{
			Operations.emplace_back("SubmitToGPU");
			if (ResourceDestroyed)
			{
				ObservedResourceAliveAtSubmit = !*ResourceDestroyed;
			}
		}
		auto RHIEndFrame() -> void override
		{
			Operations.emplace_back("EndFrame");
			if (bFailEndFrame)
			{
				throw std::runtime_error("intentional EndFrame failure");
			}
			if (ResourceDestroyed)
			{
				ObservedResourceAliveAtEndFrame = !*ResourceDestroyed;
			}
		}
		auto RHIBeginDiagnosticRegion(std::string_view Name) -> void override
		{
			Operations.emplace_back("BeginRegion:" + std::string(Name));
		}
		auto RHIEndDiagnosticRegion() -> void override
		{
			Operations.emplace_back("EndRegion");
		}
		auto RHIBeginGPUTimingQuery(FRHIGPUTimingQuery* Query) -> void override
		{
			Operations.emplace_back("BeginTiming");
			TimingQueries.push_back(Query);
		}
		auto RHIEndGPUTimingQuery(FRHIGPUTimingQuery* Query) -> void override
		{
			Operations.emplace_back("EndTiming");
			TimingQueries.push_back(Query);
		}
		auto RHIBeginRenderPass(const FRHIRenderPassInfo& Info, FName) -> void override
		{
			Operations.emplace_back("BeginRenderPass");
			ObservedColorTarget = Info.ColorRenderTargets[0];
			bHadExplicitColorView = Info.ColorRenderTargetViews[0] != nullptr;
			std::copy_n(
				Info.ColorClearValues[0].ClearValue.Color,
				4,
				ObservedClearValue.begin());
		}
		auto RHIEndRenderPass() -> void override { Operations.emplace_back("EndRenderPass"); }
		auto RHIBeginDrawingViewport(FRHIViewport*, FRHITexture*) -> void override
		{
			Operations.emplace_back("BeginDrawingViewport");
		}
		auto RHIEndDrawingViewport(
			FRHIViewport*, bool bPresent, bool bLockToVsync) -> void override
		{
			Operations.emplace_back("EndDrawingViewport");
			ObservedPresent = bPresent;
			ObservedLockToVsync = bLockToVsync;
		}
		auto RHISetViewport(float MinX, float, float, float, float, float) -> void override
		{
			Operations.emplace_back("Viewport" + std::to_string(static_cast<int>(MinX)));
		}
		auto RHISetScissor(float MinX, float, float, float) -> void override
		{
			Operations.emplace_back("Scissor" + std::to_string(static_cast<int>(MinX)));
		}
		auto RHISetDepthBias(float ConstantFactor, float, float) -> void override
		{
			Operations.emplace_back("DepthBias"
				+ std::to_string(static_cast<int>(ConstantFactor)));
		}
		auto RHISetGraphicsPipelineState(FRHIGraphicsPipelineState&) -> void override
		{
			Operations.emplace_back("PipelineState");
		}
		auto RHISetComputePipelineState(FRHIComputePipelineState&) -> void override
		{
			Operations.emplace_back("ComputePipelineState");
		}
		auto RHIBindVertexBuffer(uint32, FRHIBuffer*, uint32) -> void override
		{
			Operations.emplace_back("VertexBuffer");
		}
		auto RHIBindIndexBuffer(FRHIBuffer*, uint32) -> void override
		{
			Operations.emplace_back("IndexBuffer");
		}
		void RHITransition(std::span<const FRHITransitionInfo> Infos) override
		{
			Operations.emplace_back("Transition");
			OperationThreadRoles.emplace_back(IsInRHIThread());
			ObservedBufferTransitions.clear();
			ObservedTextureTransitions.clear();
			for (const auto& Info : Infos)
				(Info.Buffer ? ObservedBufferTransitions : ObservedTextureTransitions).push_back(Info);
		}
		void RHISetTrackedAccess(std::span<const FRHITrackedAccessInfo> Infos) override
		{
			PublishedAccesses.assign(Infos.begin(), Infos.end());
		}
		std::vector<FRHITrackedAccessInfo> PublishedAccesses;
		auto RHIBeginTransition(const std::shared_ptr<FRHITransition>&) -> void override
		{ Operations.emplace_back("BeginTransition"); }
		auto RHIEndTransition(const std::shared_ptr<FRHITransition>& Transition) -> void override
		{
			Operations.emplace_back("EndTransition");
			IRHICommandContext::RHIEndTransition(Transition);
		}
		auto RHICopyBuffer(FRHIBuffer*, FRHIBuffer*,
			std::span<const FRHIBufferCopyRegion> Regions) -> void override
		{
			Operations.emplace_back("CopyBuffer");
			OperationThreadRoles.emplace_back(IsInRHIThread());
			ObservedBufferCopyRegions.assign(Regions.begin(), Regions.end());
		}
		auto RHICopyBufferToTexture(FRHIBuffer*, FRHITexture*,
			std::span<const FRHIBufferTextureCopyRegion> Regions) -> void override
		{
			Operations.emplace_back("CopyBufferToTexture");
			OperationThreadRoles.emplace_back(IsInRHIThread());
			ObservedBufferTextureCopyRegions.assign(Regions.begin(), Regions.end());
		}
		auto RHICopyTextureToBuffer(FRHITexture*, FRHIBuffer*,
			std::span<const FRHIBufferTextureCopyRegion> Regions) -> void override
		{
			Operations.emplace_back("CopyTextureToBuffer");
			OperationThreadRoles.emplace_back(IsInRHIThread());
			ObservedBufferTextureCopyRegions.assign(Regions.begin(), Regions.end());
		}
		auto RHICopyTexture(FRHITexture*, FRHITexture*,
			std::span<const FRHITextureCopyRegion> Regions) -> void override
		{
			Operations.emplace_back("CopyTexture");
			OperationThreadRoles.emplace_back(IsInRHIThread());
			ObservedTextureCopyRegions.assign(Regions.begin(), Regions.end());
		}
		auto RHIWriteBuffer(
			FRHIBuffer* Buffer,
			uint32 Offset,
			FByteView Data) -> void override
		{
			Operations.emplace_back("WriteBuffer");
			ObservedBufferDataAddress = reinterpret_cast<uintptr_t>(Data.data());
			ObservedBuffer = Buffer;
			ObservedBufferOffset = Offset;
			ObservedBufferData.assign(Data.begin(), Data.end());
			if (auto* Test = dynamic_cast<FTestBuffer*>(Buffer); Test && !Test->Contents.empty())
				std::memcpy(Test->Contents.data() + Offset, Data.data(), Data.size());
		}
		auto RHIInitializeTexture(FRHITexture*) -> void override
		{
			Operations.emplace_back("InitializeTexture");
		}
		auto RHIUpdateTexture2D(
			FRHITexture*, uint32, uint32,
			const FUpdateTextureRegion2D&, uint32,
			FByteView SourceData) -> void override
		{
			Operations.emplace_back("UpdateTexture2D");
			ObservedTextureDataAddress = reinterpret_cast<uintptr_t>(SourceData.data());
			ObservedTextureData.assign(SourceData.begin(), SourceData.end());
		}
		auto RHIUpdateTexture3D(
			FRHITexture*, uint32,
			const FUpdateTextureRegion3D&, uint32, uint32,
			FByteView SourceData) -> void override
		{
			Operations.emplace_back("UpdateTexture3D");
			ObservedTextureDataAddress = reinterpret_cast<uintptr_t>(SourceData.data());
			ObservedTextureData.assign(SourceData.begin(), SourceData.end());
		}
		auto RHIReadTexture2D(
			FRHITexture*, uint32, uint32,
			FByteBuffer& OutData) -> bool override
		{
			Operations.emplace_back("ReadTexture2D");
			OperationThreadRoles.emplace_back(IsInRHIThread());
			OutData = MakeByteVector({7, 8, 9});
			return true;
		}

		auto RHIBlockUntilGPUIdle() -> void override
		{
			Operations.emplace_back("BlockUntilGPUIdle");
			OperationThreadRoles.emplace_back(IsInRHIThread());
		}
		auto RHIPushConstants(EShaderStageFlags, uint32, uint32 Size, const void* Data) -> void override
		{
			Operations.emplace_back("PushConstants");
			const auto* Bytes = static_cast<const std::byte*>(Data);
			ObservedPushConstants.assign(Bytes, Bytes + Size);
		}
		auto RHISetShaderParameters(
			FRHIShader* InShader,
			const std::span<const FRHIShaderParameterResource>& InParameters) -> void override
		{
			Operations.emplace_back("ShaderParameters");
			ObservedShader = InShader;
			ObservedShaderParameters.assign(InParameters.begin(), InParameters.end());
		}
		auto RHIDraw(const FRHIDrawArguments& Arguments) -> void override
		{
			Operations.emplace_back("Draw" + std::to_string(Arguments.VertexCount));
			ObservedDrawArguments = Arguments;
		}
		auto RHIDrawIndexed(const FRHIDrawIndexedArguments& Arguments) -> void override
		{
			Operations.emplace_back("Draw" + std::to_string(Arguments.IndexCount));
			ObservedDrawIndexedArguments = Arguments;
		}
		auto RHIDispatch(uint32 X, uint32 Y, uint32 Z) -> void override
		{
			if (GraphicsQueue)
			{
				EXPECT_EQ(GetPipeline(), ERHIPipeline::AsyncCompute);
				EXPECT_TRUE(bStorageAttached);
			}
			Operations.emplace_back("Dispatch");
			ObservedDispatch = {X, Y, Z};
		}
		auto RHIDrawIndirect(FRHIBuffer* Buffer, uint64 Offset) -> void override
		{
			Operations.emplace_back("DrawIndirect");
			ObservedIndirectBuffer = Buffer;
			ObservedIndirectOffset = Offset;
		}
		auto RHIDrawIndexedIndirect(FRHIBuffer* Buffer, uint64 Offset) -> void override
		{
			Operations.emplace_back("DrawIndexedIndirect");
			ObservedIndirectBuffer = Buffer;
			ObservedIndirectOffset = Offset;
		}
		auto RHIDispatchIndirect(FRHIBuffer* Buffer, uint64 Offset) -> void override
		{
			Operations.emplace_back("DispatchIndirect");
			ObservedIndirectBuffer = Buffer;
			ObservedIndirectOffset = Offset;
		}

		std::vector<std::string> Operations;
		std::vector<FRHIGPUTimingQuery*> TimingQueries;
		std::optional<uint64> ObservedBeginFrameNumber;
		std::vector<bool> OperationThreadRoles;
		FRHITexture* ObservedColorTarget = nullptr;
		bool bHadExplicitColorView = false;
		std::array<float, 4> ObservedClearValue{};
		FByteBuffer ObservedPushConstants;
		FRHIShader* ObservedShader = nullptr;
		std::vector<FRHIShaderParameterResource> ObservedShaderParameters;
		std::optional<FRHIDrawArguments> ObservedDrawArguments;
		std::optional<FRHIDrawIndexedArguments> ObservedDrawIndexedArguments;
		std::optional<std::array<uint32, 3>> ObservedDispatch;
		FRHIBuffer* ObservedIndirectBuffer = nullptr;
		uint64 ObservedIndirectOffset = 0;
		FRHIBuffer* ObservedBuffer = nullptr;
		uint32 ObservedBufferOffset = 0;
		FByteBuffer ObservedBufferData;
		uintptr_t ObservedBufferDataAddress = 0;
		FByteBuffer ObservedTextureData;
		uintptr_t ObservedTextureDataAddress = 0;
		std::vector<FRHITransitionInfo> ObservedBufferTransitions;
		std::vector<FRHITransitionInfo> ObservedTextureTransitions;
		std::vector<FRHIBufferCopyRegion> ObservedBufferCopyRegions;
		std::vector<FRHIBufferTextureCopyRegion> ObservedBufferTextureCopyRegions;
		std::vector<FRHITextureCopyRegion> ObservedTextureCopyRegions;
		bool* ResourceDestroyed = nullptr;
		bool ObservedResourceAliveAtSubmit = false;
		bool ObservedResourceAliveAtEndFrame = false;
		bool ObservedPresent = false;
		bool ObservedLockToVsync = false;
		bool bFailEndFrame = false;
	};

	template<typename ContextType = FRecordingCommandContext, typename F>
	void ForEachReplayMode(F&& Run)
	{
		for (const bool bThreaded : {false, true})
		{
			SCOPED_TRACE(bThreaded ? "Threaded" : "Inline");
			ContextType Context;
			FRHIThread Thread;
			FRHICommandListExecutor Executor(Context);
			if (bThreaded)
			{
				ASSERT_TRUE(Thread.Start());
				Executor.SetThreadedMode(Thread);
			}
			Run(Executor, Context, bThreaded);
		}
	}
} // namespace Durin::RHICommandListTest
