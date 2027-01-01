#pragma once

#include "CoreMinimal.h"
#include "CoreGlobals.h"
#include "HAL/PlatformLTS.h"
#include "NativeRenderingThreadEnvironment.h"
#include "Tasks/TaskScheduler.h"
#include "RHI.h"
#include "RHIContext.h"
#include "RHICommandList.h"
#include "RHITransition.h"
#include "RenderingThread.h"
#include <gtest/gtest.h>

namespace Durin
{
	namespace
	{
		class FViewportTestTexture final : public FRHITexture
		{
		public:
			explicit FViewportTestTexture(const FRHITextureDesc& Desc) : FRHITexture(Desc) {}
		};

		class FPresentationTestViewport final : public FRHIViewport
		{
		public:
			auto GetBackBuffer(FRHICommandListImmediate&) -> FTextureRHIRef override { return {}; }
			auto GetFormat() const -> EPixelFormat override { return EPixelFormat::SRGBA8_UNORM; }
			auto RequestPresentationPolicy(EViewportPresentationPolicy) -> void override { ++PolicyRequests; }
			uint32 PolicyRequests = 0;
			uint32* ReleaseCount = nullptr;
			auto ReleasePresentationTarget() -> void override { if (ReleaseCount) ++*ReleaseCount; }
		};

		class FViewportTestRHI final : public FDynamicRHI, public IRHICommandContext, public IRHICommandSubmission
		{
		public:
			auto Init(ERHIInitializationMode) -> void override {}
			auto Shutdown() -> void override {}
			auto RHIBeginFrame(const FRHIBeginFrameArgs&) -> void override {}
			auto RHIEndFrame() -> void override {}
			auto RHIFinalizePendingCommands() -> std::unique_ptr<IRHIPlatformCommandBatch> override { return {}; }
			auto RHIGetCommandSubmission() -> IRHICommandSubmission& override { return *this; }
			auto Submit(FBatches) -> void override {}
			auto RHIGetDefaultContext() -> IRHICommandContext* override { return this; }
			bool bAllowWindow = false;
			uint32 ViewportsCreated = 0;
			uint32 ViewportsReleased = 0;
			auto RHICreateViewport(const FRHIViewportCreateInfo&) -> FViewportRHIRef override
			{
				if (!bAllowWindow) return {};
				auto Target = MakeRefCount<FPresentationTestViewport>();
				++ViewportsCreated;
				Target->ReleaseCount = &ViewportsReleased;
				return Target;
			}
			auto RHIResizeViewport(FRHIViewport*, uint32 Width, uint32 Height, bool) -> void override
			{
				++ResizeCount;
				LastResize = {static_cast<int32>(Width), static_cast<int32>(Height)};
				if (OnResize) OnResize();
			}
			auto RHIGetViewportBackBuffer(FRHIViewport*) -> FTextureRHIRef override { return {}; }
			auto RHICreateGraphicsPipelineState(FName, const FGraphicsPipelineStateInitializer&) noexcept -> FGraphicsPipelineStateRHIRef override { return {}; }
			auto RHICreateVertexDeclaration(const FVertexDeclarationElementList&) noexcept -> FVertexDeclarationRHIRef override { return {}; }
			auto RHIIsTextureSupported(const FRHITextureCreateDesc&) const -> bool override { return true; }
			auto RHICreateTexture(FRHICommandListBase&, const FRHITextureCreateDesc& Desc) noexcept -> FTextureRHIRef override
			{
				// Count viewport targets independently of rendering-thread startup textures.
				if (EnumHasAnyFlags(Desc.Flags, ETextureCreateFlags::RenderTargetable))
				{
					++CreationCount;
					bCreatedOnRenderThread &= IsInRenderingThread();
				}
				// Exercise the same immediate-list lock guard as Vulkan creation.
				GCommandListExecutor.ExecuteSynchronousOperation(false, [] {});
				return FTextureRHIRef(new FViewportTestTexture(Desc));
			}
			auto RHICreateSampler(const FRHISamplerDesc&) noexcept -> FSamplerRHIRef override { return {}; }
			auto RHICreateShader(const FShaderCode&) noexcept -> FShaderRHIRef override { return {}; }
			auto RHICreateBuffer(FRHICommandListImmediate&, const FRHIBufferCreateDesc&) noexcept -> FBufferRHIRef override
			{
				return {};
			}
			auto RHIBeginBreadcrumbGPU(const FRHIBreadcrumbNode&) -> void override {}
			auto RHIEndBreadcrumbGPU(const FRHIBreadcrumbNode&) -> void override {}
			auto RHIBeginRenderPass(const FRHIRenderPassInfo&, FName) -> void override {}
			auto RHIEndRenderPass() -> void override {}
			auto RHIBeginDrawingViewport(FRHIViewport*, FRHITexture*) -> void override {}
			auto RHIEndDrawingViewport(FRHIViewport* Viewport, bool bPresent, bool) -> void override
			{
				if (bPresent && bPresentSucceeds) Viewport->RecordSuccessfulPresentation();
			}
			bool bPresentSucceeds = true;
			auto RHISetViewport(float, float, float, float, float, float) -> void override {}
			auto RHISetScissor(float, float, float, float) -> void override {}
			auto RHISetDepthBias(float, float, float) -> void override {}
			auto RHISetGraphicsPipelineState(FRHIGraphicsPipelineState&) -> void override {}
			auto RHIBindVertexBuffer(uint32, FRHIBuffer*, uint32) -> void override {}
			auto RHIBindIndexBuffer(FRHIBuffer*, uint32) -> void override {}
			auto RHITransition(const FRHIResolvedTransitionBatch& Transitions) -> void override
			{
				for (const auto& [Info, Sources] : Transitions.Entries())
				{
					if (Info.Texture && EnumHasAnyFlags(Info.Texture->GetFlags(), ETextureCreateFlags::RenderTargetable)) ++TransitionCount;
				}
			}
			auto RHICopyBuffer(FRHIBuffer*, FRHIBuffer*, std::span<const FRHIBufferCopyRegion>) -> void override {}
			auto RHICopyBufferToTexture(FRHIBuffer*, FRHITexture*, std::span<const FRHIBufferTextureCopyRegion>) -> void override {}
			auto RHICopyTextureToBuffer(FRHITexture*, FRHIBuffer*, std::span<const FRHIBufferTextureCopyRegion>) -> void override {}
			auto RHICopyTexture(FRHITexture*, FRHITexture*, std::span<const FRHITextureCopyRegion>) -> void override {}
			auto RHIWriteBuffer(FRHIBuffer*, uint32, const Durin::FRHIBufferUploadData&) -> void override { ++UploadCount; }
			auto RHIInitializeTexture(FRHITexture*) -> void override {}
			auto RHIUpdateTexture(FRHITexture&, const Durin::FRHITextureUploadData&) -> void override {}
			auto RHIReadTexture2D(FRHITexture*, uint32, uint32, FByteBuffer&) -> bool override { return false; }

			auto RHIBlockUntilGPUIdle() -> void override { ++GPUIdleCount; }
			auto RHISetShaderParameters(FRHIShader*, const std::span<const FRHIShaderParameterResource>&) -> void override {}
			auto RHIDraw(const FRHIDrawArguments&) -> void override {}
			auto RHIDrawIndexed(const FRHIDrawIndexedArguments&) -> void override {}

			uint32 CreationCount = 0;
			uint32 TransitionCount = 0;
			uint32 UploadCount = 0;
			uint32 GPUIdleCount = 0;
			uint32 ResizeCount = 0;
			FIntPoint LastResize{};
			std::function<void()> OnResize;
			bool bCreatedOnRenderThread = true;
		};

		class FSceneViewportResourceTests : public testing::Test
		{
		protected:
			auto SetUp() -> void override
			{
				ASSERT_EQ(GDynamicRHI, nullptr);
				if (!IsFNameInitialized()) FNameInit();
				if (!GIsGameThreadIdInitialized)
				{
					GGameThreadId = FPlatformLTS::GetCurrentThreadId();
					GIsGameThreadIdInitialized = true;
				}
				GDynamicRHI = &RHI;
				ASSERT_TRUE(IsTaskSchedulerRunning());
				FRHICommandListImmediate::Get().SwitchPipeline(ERHIPipeline::Graphics);
				RenderQueue.emplace();
			}
			auto TearDown() -> void override
			{
				if (!RenderQueue) return;
				FlushRenderingCommands();
				RenderQueue.reset();
				auto& Commands = FRHICommandListImmediate::Get();
				Commands.SwitchPipeline(ERHIPipeline::None);
				Commands.GetExecutor().SubmitFence(ERHISubmitFlags::None).Wait();
				GDynamicRHI = nullptr;
			}
			FViewportTestRHI RHI;
			std::optional<Durin::Testing::FScopedRenderingThread> RenderQueue;
		};
	}
}
