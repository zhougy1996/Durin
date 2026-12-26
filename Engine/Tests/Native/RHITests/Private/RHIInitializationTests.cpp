#include "NativeRHIEnvironment.h"
#include "NativeTaskEnvironment.h"
#include "Tasks/TaskScheduler.h"
#include <gtest/gtest.h>
#include "RHITransition.h"

#include "DynamicRHI.h"
#include "Backend/RHITextureLimits.h"
#include "RHIGlobals.h"
#include "CoreGlobals.h"
#include "HAL/PlatformLTS.h"
#include "RHIThread.h"
#include "RHIContext.h"
#include "RHICommandList.h"
#include "NativeRHIExecutionTestSupport.h"
#include "Threading/Runnable.h"
#include "Threading/ThreadEvent.h"
#include "Threading/RunnableThread.h"

namespace Durin
{

	namespace
	{
		auto ExecutionOverride() -> std::optional<std::string>
		{
			if (const char* Value = std::getenv("DURIN_RHI_EXECUTION")) return Value;
			return std::nullopt;
		}

		class FBlockedRenderer final : public FRunnable
		{
		public:
			FThreadEvent Ready, Release;
			auto Run() -> uint32 override
			{
				Ready.Trigger();
				Release.Wait();
				return 0;
			}
		};

		class FInitializationCommandContext final : public IRHICommandContext, public IRHICommandSubmission
		{
		public:
			auto RHIBeginFrame(const FRHIBeginFrameArgs& Args) -> void override {}
			auto RHIFinalizePendingCommands() -> std::unique_ptr<IRHIPlatformCommandBatch> override { return {}; }
			auto RHIGetCommandSubmission() -> IRHICommandSubmission& override { return *this; }
			auto Submit(FBatches) -> void override {}
			auto RHIEndFrame() -> void override {}
			auto RHIBeginDiagnosticRegion(std::string_view Name) -> void override {}
			auto RHIEndDiagnosticRegion() -> void override {}
			auto RHIBeginRenderPass(const FRHIRenderPassInfo& InInfo, FName InName) -> void override {}
			auto RHIEndRenderPass() -> void override {}
			auto RHIBeginDrawingViewport(FRHIViewport* InViewport, FRHITexture* InRenderTargetRHI) -> void override {}
			auto RHIEndDrawingViewport(FRHIViewport* InViewport, bool bInPresent, bool bInLockToVsync) -> void override {}
			auto RHISetViewport(float InMinX, float InMinY, float InMinZ, float InMaxX, float InMaxY, float InMaxZ) -> void override {}
			auto RHISetScissor(float InMinX, float InMinY, float InWidth, float InHeight) -> void override {}
			auto RHISetDepthBias(float InConstantFactor, float InClamp, float InSlopeFactor) -> void override {}
			auto RHISetGraphicsPipelineState(FRHIGraphicsPipelineState& InGraphicsPipelineState) -> void override {}
			auto RHIBindVertexBuffer(uint32 StreamIndex, FRHIBuffer* VertexBuffer, uint32 Offset) -> void override {}
			auto RHIBindIndexBuffer(FRHIBuffer* IndexBuffer, uint32 Offset) -> void override {}
			void RHITransition(std::span<const FRHITransitionInfo>) override {}
			auto RHICopyBuffer(FRHIBuffer* Source, FRHIBuffer* Destination, std::span<const FRHIBufferCopyRegion> Regions) -> void override {}
			auto RHICopyBufferToTexture(FRHIBuffer* Source, FRHITexture* Destination, std::span<const FRHIBufferTextureCopyRegion> Regions) -> void override {}
			auto RHICopyTextureToBuffer(FRHITexture* Source, FRHIBuffer* Destination, std::span<const FRHIBufferTextureCopyRegion> Regions) -> void override {}
			auto RHICopyTexture(FRHITexture* Source, FRHITexture* Destination, std::span<const FRHITextureCopyRegion> Regions) -> void override {}
			auto RHIWriteBuffer(FRHIBuffer* Buffer, uint32 Offset, const FRHIBufferUploadData& Data) -> void override {}
			auto RHIInitializeTexture(FRHITexture* Texture) -> void override {}
			auto RHIUpdateTexture2D(FRHITexture* Texture, uint32 MipIndex, uint32 ArraySlice, const FUpdateTextureRegion2D& UpdateRegion, uint32 SourcePitch, FByteView SourceData) -> void override {}
			auto RHIUpdateTexture3D(FRHITexture* Texture, uint32 MipIndex, const FUpdateTextureRegion3D& UpdateRegion, uint32 SourceRowPitch, uint32 SourceDepthPitch, FByteView SourceData) -> void override {}
			auto RHIReadTexture2D(FRHITexture* Texture, uint32 MipIndex, uint32 ArraySlice, FByteBuffer& OutData) -> bool override { return false; }

			auto RHIBlockUntilGPUIdle() -> void override {}
			auto RHISetShaderParameters(FRHIShader* InShader, const std::span<const FRHIShaderParameterResource>& InResourceParameters) -> void override {}
			auto RHIDraw(const FRHIDrawArguments& Arguments) -> void override {}
			auto RHIDrawIndexed(const FRHIDrawIndexedArguments& Arguments) -> void override {}
		};

		struct FInitializationObservation
		{
			uint32 InitCount = 0;
			uint32 ShutdownCount = 0;
			uint32 DestructionCount = 0;
			bool bInitOnRHIThread = false;
			bool bShutdownOnRHIThread = false;
			bool bInitExecutionAllowed = false;
			bool bShutdownExecutionAllowed = false;
			bool bDestructionExecutionAllowed = false;
			bool bCapabilitiesClearedAtShutdown = false;
			ERHIInitializationMode InitializationMode =
				ERHIInitializationMode::Headless;
		};

		class FTestDynamicRHI final : public FDynamicRHI
		{
		public:
			explicit FTestDynamicRHI(
				FInitializationObservation& InObservation)
				: Observation(InObservation)
			{
			}

			~FTestDynamicRHI() override
			{
				Observation.bDestructionExecutionAllowed = IsInRHIExecutionThread();
				++Observation.DestructionCount;
			}

			auto Init(ERHIInitializationMode Mode) -> void override
			{
				Observation.bInitExecutionAllowed = IsInRHIExecutionThread();
				++Observation.InitCount;
				Observation.InitializationMode = Mode;
				Observation.bInitOnRHIThread = IsInRHIThread();
				FRHICapabilities Capabilities;
				Capabilities.SupportedTextureDimensions =
					ERHITextureDimensionFlags::Texture2D | ERHITextureDimensionFlags::TextureCube;
				Capabilities.MaxTextureDimension2D = 4096;
				Capabilities.MaxTextureDimensionCube = 2048;
				Capabilities.MaxTextureArrayLayers = 256;
				Capabilities.ColorSampleCounts = ERHISampleCountFlags::Samples1 | ERHISampleCountFlags::Samples4;
				Capabilities.DepthSampleCounts = ERHISampleCountFlags::Samples1;
				Capabilities.MinStorageBufferOffsetAlignment = 16;
				Capabilities.MaxStorageBufferRange = 128 * 1024 * 1024;
				Capabilities.MaxComputeWorkGroupCount = {65535, 1024, 64};
				PublishCapabilities(Capabilities);
			}

			auto Shutdown() -> void override
			{
				Observation.bShutdownExecutionAllowed = IsInRHIExecutionThread();
				++Observation.ShutdownCount;
				Observation.bShutdownOnRHIThread = IsInRHIThread();
				ClearCapabilities();
				Observation.bCapabilitiesClearedAtShutdown = RHIGetCapabilities() == nullptr;
			}

			auto RHIBeginFrame(const FRHIBeginFrameArgs&) -> void override {}
			auto RHIEndFrame() -> void override {}
			auto RHICreateViewport(
				const FRHIViewportCreateInfo&)
				-> TRefCountPtr<FRHIViewport> override { return {}; }
			auto RHIResizeViewport(
				FRHIViewport*, uint32, uint32, bool) -> void override {}
			auto RHICreateGraphicsPipelineState(
				FName, const FGraphicsPipelineStateInitializer&
			) noexcept -> TRefCountPtr<FRHIGraphicsPipelineState> override { return {}; }
			auto RHIGetDefaultContext() -> IRHICommandContext* override
			{
				return &CommandContext;
			}
			auto RHIGetViewportBackBuffer(FRHIViewport*)
				-> TRefCountPtr<FRHITexture> override { return {}; }
			auto RHICreateVertexDeclaration(const FVertexDeclarationElementList&) noexcept -> TRefCountPtr<FRHIVertexDeclaration> override { return {}; }
			auto RHIIsTextureSupported(
				const FRHITextureCreateDesc&) const -> bool override { return false; }
			auto RHICreateTexture(
				FRHICommandListBase&, const FRHITextureCreateDesc&
			) noexcept -> FTextureRHIRef override
			{
				return {};
			}
			auto RHICreateSampler(const FRHISamplerDesc&) noexcept -> TRefCountPtr<FRHISampler> override { return {}; }
			auto RHICreateShader(const FRHIShaderCreateDesc&) noexcept -> TRefCountPtr<FRHIShader> override { return {}; }
			auto RHICreateBuffer(
				FRHICommandListImmediate&, const FRHIBufferCreateDesc&
			) noexcept -> FBufferRHIRef override
			{
				return {};
			}

		private:
			FInitializationCommandContext CommandContext;
			FInitializationObservation& Observation;
		};
	}

	TEST(FRHIInitializationTests, LifecycleUsesStoppedRenderingThreadAndJoinedRuntimeExecution)
	{
		for (const bool bThreaded : {false, true})
		{
			FInitializationObservation Observation;
			EXPECT_TRUE(IsInRHIExecutionThread());
			uint32 Deleted = 0;
			const bool HadTasks = IsTaskSchedulerRunning();
			const auto Previous = ExecutionOverride();
			{
				const auto Mode = bThreaded ? ERHIExecutionMode::Threaded : ERHIExecutionMode::Inline;
				Testing::FScopedRHIEnvironment Environment(Mode, [&] {
					RHIInitWithBackendForTests(new FTestDynamicRHI(Observation), bThreaded,
						ERHIInitializationMode::Headless);
				});
				EXPECT_TRUE(IsTaskSchedulerRunning());
				EXPECT_EQ(ResolveRHIExecutionMode(std::getenv("DURIN_RHI_EXECUTION")), Mode);
				EXPECT_TRUE(IsRHIInitialized());
				EXPECT_TRUE(Observation.bInitExecutionAllowed);
				EXPECT_EQ(Observation.bInitOnRHIThread, bThreaded);
				EXPECT_EQ(Observation.InitCount, 1u);
				EXPECT_EQ(IsInRHIExecutionThread(), !bThreaded);
				bool bExecuted = false;
				Testing::RunOnRHIRenderingThreadForTests([&] {
					GCommandListExecutor.ExecuteSynchronousOperation(false, [&] {
						CheckRHIExecutionThread();
						bExecuted = true;
					});
				});
				EXPECT_TRUE(bExecuted);
				EXPECT_EQ(GRenderingThread, nullptr);
				EXPECT_EQ(IsInRHIExecutionThread(), !bThreaded);
				struct FFinalResource final : FRHIResource
				{
					explicit FFinalResource(FInitializationObservation& InObservation, uint32& InDeleted)
						: FRHIResource(ERHIResourceType::Buffer), Observation(InObservation), Deleted(InDeleted) {}
					~FFinalResource() override
					{
						EXPECT_TRUE(IsInGameThread());
						EXPECT_TRUE(IsInRHIExecutionThread());
						EXPECT_EQ(GRHIThread, nullptr);
						EXPECT_EQ(Observation.ShutdownCount, 0u);
						++Deleted;
					}
					FInitializationObservation& Observation;
					uint32& Deleted;
					TRefCountPtr<FFinalResource> Child;
				};
				auto Resource = MakeRefCount<FFinalResource>(Observation, Deleted);
				Resource->Child = MakeRefCount<FFinalResource>(Observation, Deleted);
				FRHICommandListImmediate::Get().EnqueueLambda([Held = std::move(Resource), bThreaded] {
					EXPECT_EQ(IsInRHIThread(), bThreaded);
					EXPECT_TRUE(Held);
				}, 0);
			}
			EXPECT_EQ(IsTaskSchedulerRunning(), HadTasks);
			EXPECT_EQ(Previous, ExecutionOverride());
			EXPECT_FALSE(IsRHIInitialized());
			EXPECT_EQ(Deleted, 2u);
			EXPECT_EQ(Observation.ShutdownCount, 1u);
			EXPECT_FALSE(Observation.bShutdownOnRHIThread);
			EXPECT_TRUE(Observation.bShutdownExecutionAllowed);
			EXPECT_TRUE(Observation.bDestructionExecutionAllowed);
			EXPECT_TRUE(IsInRHIExecutionThread());
		}
	}

	TEST(FRHIInitializationTests, EarlyReturnReleasesOnlyTheOwnedDevice)
	{
		Testing::FScopedTaskEnvironment Tasks({.Workers = 1});
		const auto Previous = ExecutionOverride();
		FInitializationObservation Observation;
		const auto TryNestedDevice = [&] {
			Testing::FScopedRHIEnvironment Owner(ERHIExecutionMode::Threaded, [&] {
				RHIInitWithBackendForTests(new FTestDynamicRHI(Observation), true,
					ERHIInitializationMode::Headless);
			});
			auto* const OriginalDevice = GDynamicRHI;
			try
			{
				Testing::FScopedRHIEnvironment Nested(ERHIExecutionMode::Inline, [] {
					ADD_FAILURE() << "Nested initialization reached the backend.";
				});
			}
			catch (const std::runtime_error&)
			{
				EXPECT_EQ(GDynamicRHI, OriginalDevice);
				EXPECT_TRUE(IsRHIInitialized());
				EXPECT_STREQ(std::getenv("DURIN_RHI_EXECUTION"), "threaded");
				return;
			}
			FAIL() << "Accepted a second device.";
		};
		TryNestedDevice();
		EXPECT_EQ(Observation.DestructionCount, 1u);
		EXPECT_EQ(GDynamicRHI, nullptr);
		EXPECT_EQ(GRHIThread, nullptr);
		EXPECT_EQ(GetTaskSchedulerWorkerCount(), 1u);
		EXPECT_EQ(Previous, ExecutionOverride());
	}

	class FRHILifecycleDeathTest : public testing::Test
	{
	protected:
		void SetUp() override
		{
			// A fork-only child inherits the parent's registered game thread ID.
			GTEST_FLAG_SET(death_test_style, "threadsafe");
		}
	};

	TEST_F(FRHILifecycleDeathTest, LifecycleRequiresRenderingThreadStopAndJoin)
	{
		for (const bool bShutdown : {false, true})
		{
			EXPECT_DEATH(([](bool bShutdown) {
				FInitializationObservation Observation;
				if (bShutdown) RHIInitWithBackendForTests(
					new FTestDynamicRHI(Observation), false,
					ERHIInitializationMode::Headless);
				FBlockedRenderer Runnable;
				std::unique_ptr<FRunnableThread> Thread(FRunnableThread::Create(
					&Runnable, "LifecycleExclusionTest", 0,
					EThreadPriority::Normal, EThreadRole::RenderingThread));
				if (!Thread) return;
				GRenderingThread = Thread.get();
				Runnable.Ready.Wait();
				if (bShutdown) RHIExit();
				else RHIInitWithBackendForTests(nullptr, false,
					ERHIInitializationMode::Headless);
				Runnable.Release.Trigger();
				Thread->WaitForCompletion();
				GRenderingThread = nullptr;
			}(bShutdown)), "Stop and join the rendering thread");
		}
	}

	TEST_F(FRHILifecycleDeathTest, WorkerCannotEnterLifecycle)
	{
		EXPECT_DEATH(([] {
			std::thread Worker([] {
				RHIInitWithBackendForTests(nullptr, false,
					ERHIInitializationMode::Headless);
			});
			Worker.join();
		}()), "requires the registered game thread");
	}

	TEST(FRHIInitializationTests, WindowedDeviceInitializationNeedsNoWindowHandle)
	{
		FInitializationObservation Observation;
		RHIInitWithBackendForTests(new FTestDynamicRHI(Observation), false,
			ERHIInitializationMode::Windowed);
		RHIExit();
		EXPECT_EQ(Observation.InitializationMode, ERHIInitializationMode::Windowed);
		EXPECT_EQ(Observation.DestructionCount, 1u);
	}

	TEST(FRHIInitializationTests, ExecutionModeDefaultsThreadedAndRetainsInlineOverride)
	{
		EXPECT_EQ(ResolveRHIExecutionMode(nullptr), ERHIExecutionMode::Threaded);
		EXPECT_EQ(ResolveRHIExecutionMode("inline"), ERHIExecutionMode::Inline);
		EXPECT_EQ(ResolveRHIExecutionMode("threaded"),
			ERHIExecutionMode::Threaded);
	}

	TEST(FRHIInitializationTests, BackendSelectionUsesPlatformDefaultAndRequiresExactOverride)
	{
#if defined(__APPLE__)
		EXPECT_EQ(ResolveRHIBackend(nullptr), ERHIBackend::Metal);
#else
		EXPECT_EQ(ResolveRHIBackend(nullptr), ERHIBackend::Vulkan);
#endif
		EXPECT_FALSE(GetActiveRHIBackend());
		EXPECT_EQ(ResolveRHIBackend("vulkan"), ERHIBackend::Vulkan);
		EXPECT_EQ(ResolveRHIBackend("metal"), ERHIBackend::Metal);
		EXPECT_FALSE(ResolveRHIBackend(""));
		EXPECT_FALSE(ResolveRHIBackend("Metal"));
		EXPECT_FALSE(ResolveRHIBackend("unknown"));
	}

	TEST(FRHIInitializationTests, TextureLimitsSelectShapeAndCountCubeFaces)
	{
		using Shape = ERHITextureDimensionFlags;
		FRHICapabilities Caps;
		Caps.SupportedTextureDimensions = Shape::Texture2D | Shape::Texture3D | Shape::TextureCube;
		Caps.MaxTextureDimension2D = 128;
		Caps.MaxTextureDimensionCube = 64;
		Caps.MaxTextureDimension3D = 16;
		Caps.MaxTextureArrayLayers = 12;

		auto Flat = FRHITextureCreateDesc::Create2D("Flat", 128, 128, EPixelFormat::RGBA8_UNORM);
		EXPECT_TRUE(ResolveTextureDimension(Flat, Caps));
		EXPECT_FALSE(ResolveTextureDimension(Flat.SetExtent(128, 129), Caps));
		auto Volume = FRHITextureCreateDesc::Create3D("Volume").SetExtent(16).SetDepth(16);
		EXPECT_TRUE(ResolveTextureDimension(Volume, Caps));
		EXPECT_FALSE(ResolveTextureDimension(Volume.SetDepth(17), Caps));
		auto Cube = FRHITextureCreateDesc::CreateCube("Cube").SetExtent(64);
		EXPECT_TRUE(ResolveTextureDimension(Cube, Caps));
		EXPECT_FALSE(ResolveTextureDimension(Cube.SetExtent(65), Caps));
		auto Array = FRHITextureCreateDesc::CreateCubeArray("Array").SetExtent(64).SetArraySize(12);
		EXPECT_FALSE(ResolveTextureDimension(Array, Caps));
		Caps.SupportedTextureDimensions |= Shape::TextureCubeArray;
		EXPECT_TRUE(ResolveTextureDimension(Array, Caps));
		EXPECT_FALSE(ResolveTextureDimension(Array.SetArraySize(18), Caps));
	}

	TEST(FRHIInitializationTests, CapabilitySnapshotPublishesOnlyAfterSuccessfulInit)
	{
		FInitializationObservation Observation;
		auto* Backend = new FTestDynamicRHI(Observation);
		EXPECT_EQ(Backend->RHIGetCapabilities(), nullptr);
		Backend->Init(ERHIInitializationMode::Headless);
		const FRHICapabilities* Capabilities = Backend->RHIGetCapabilities();
		ASSERT_NE(Capabilities, nullptr);
		EXPECT_EQ(Capabilities->FeatureLevel, ERHIFeatureLevel::ES3_1);
		EXPECT_EQ(Capabilities->SupportedTextureDimensions,
			ERHITextureDimensionFlags::Texture2D | ERHITextureDimensionFlags::TextureCube);
		EXPECT_EQ(Capabilities->MaxTextureDimension2D, 4096u);
		EXPECT_EQ(Capabilities->MaxComputeWorkGroupCount,
			(std::array<uint32, 3>{65535, 1024, 64}));
		EXPECT_FALSE(Capabilities->bSupportsSynchronization2);
		EXPECT_FALSE(Capabilities->bSupportsGPUTimestamps);
		EXPECT_EQ(Capabilities->GPUTimestampNanosecondsPerTick, 0.0);
		EXPECT_FALSE(Backend->RHICreateGPUTimingQuery());
		EXPECT_EQ(Backend->RHIGetGPUTimingResult(nullptr).State,
			ERHIGPUTimingResultState::Unsupported);
		const FRHIDiagnosticSnapshot Snapshot = Backend->RHIGetDiagnosticSnapshot();
		EXPECT_FALSE(Snapshot.Availability.bRequested);
		EXPECT_EQ(Snapshot.Timing.IntervalCapacity, 0u);
		Backend->RHIResetDiagnosticStatistics();

		Backend->Shutdown();
		EXPECT_TRUE(Observation.bCapabilitiesClearedAtShutdown);
		delete Backend;
		EXPECT_EQ(Observation.DestructionCount, 1u);
	}

	TEST(FRHIInitializationTests, DiagnosticGPUTimingDefaultsAndExplicitOverride)
	{
		const bool Previous = IsRHIGPUTimingSamplingEnabled();
		EXPECT_EQ(Previous, !DURIN_BUILD_SHIPPING);
		SetRHIGPUTimingSamplingEnabled(false);
		EXPECT_FALSE(IsRHIGPUTimingSamplingEnabled());
		EXPECT_FALSE(ShouldSampleRHIGPUTiming());
		SetRHIGPUTimingSamplingEnabled(true);
		EXPECT_TRUE(IsRHIGPUTimingSamplingEnabled());
		// Enabling diagnostics does not invent a timestamp-capable device.
		EXPECT_FALSE(ShouldSampleRHIGPUTiming());
		SetRHIGPUTimingSamplingEnabled(Previous);
	}

	TEST(FRHIInitializationTests, InvalidExecutionModeFallsBackThreaded)
	{
		EXPECT_EQ(ResolveRHIExecutionMode(""), ERHIExecutionMode::Threaded);
		EXPECT_EQ(ResolveRHIExecutionMode("THREADed"),
			ERHIExecutionMode::Threaded);
		EXPECT_EQ(ResolveRHIExecutionMode("unexpected"),
			ERHIExecutionMode::Threaded);
	}
} // namespace Durin
