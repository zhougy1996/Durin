#include "Shader/Shader.h"
#include "NativeRenderingThreadEnvironment.h"
#include "NativeRHIExecutionTestSupport.h"
#include "RHITransition.h"
#include "ShaderCore.h"
#include "VulkanIntegrationTestFixture.h"
#include "VulkanTestSupport.h"
#include "VulkanRHITestEnvironment.h"
#include "Backend/RHIValidation.h"
#include "Logging/Logger.h"
#include "RHICommandList.h"
#include "RenderingThread.h"
#include "SlangShaderCompiler.h"
#include "VulkanDynamicRHI.h"
#include "VulkanDevice.h"
#include "VulkanQueue.h"
#include "VulkanSubmission.h"
#include "VulkanSubmissionTestSupport.h"
#include "VulkanBuffer.h"
#include "VulkanViewport.h"
#include "VulkanContext.h"
#include "VulkanRHIPrivate.h"
#include "Application/GenericApplication.h"
#include "ApplicationCoreGlobals.h"
#include "Window/GenericWindow.h"
#include "Window/GenericWindowDefinition.h"
#include <gtest/gtest.h>
#include <semaphore>

namespace Durin::VulkanRHI
{
	namespace
	{
		class FVulkanTestApplication final : public FGenericApplication
		{
		public:
			static auto MakeTestWindow() -> std::shared_ptr<FGenericWindow>
			{
				auto Window = MakePlatformWindow();
				if (!Window) return {};
				auto Definition = std::make_shared<FGenericWindowDefinition>();
				Definition->WidthDesiredOnScreen = 64.0f;
				Definition->HeightDesiredOnScreen = 64.0f;
				Definition->Title = "Vulkan viewport test";
				Window->Initialize(Definition);
				if (!Window->GetOSNativeWindowHandle()) return {};
				return Window;
			}

			auto Register(const std::shared_ptr<FGenericWindow>& Window) -> void
			{
				Windows.push_back(Window);
			}

			auto FindWindowByNativeWindowHandle(void* Handle) -> std::shared_ptr<FGenericWindow> override
			{
				for (const auto& Window : Windows)
					if (Window->GetOSNativeWindowHandle() == Handle) return Window;
				return nullptr;
			}

		private:
			std::vector<std::shared_ptr<FGenericWindow>> Windows;
		};

		template<ERHIExecutionMode Mode>
		class TVulkanViewportTest : public FVulkanIntegrationTest
		{
		protected:
			void SetUp() override
			{
				ASSERT_NO_FATAL_FAILURE(FVulkanIntegrationTest::SetUp());
				bInitialized = InitializeApplicationCore();
				ASSERT_TRUE(bInitialized);
				Application = std::make_shared<FVulkanTestApplication>();
				GApp = Application;
				RHI.emplace(ERHIBackend::Vulkan, Mode, ERHIInitializationMode::Windowed);
			}

			void TearDown() override
			{
				FVulkanIntegrationTest::TearDown();
				GApp = PreviousApp;
				Application.reset();
				if (bInitialized) ShutdownApplicationCore();
			}

			std::shared_ptr<FVulkanTestApplication> Application;
			std::shared_ptr<FGenericApplication> PreviousApp = GApp;
			bool bInitialized = false;
		};
	}

	using FVulkanResourceIntegrationTests = FVulkanIntegrationTest;
	using FVulkanInlineResourceTests = TFreshVulkanRHITest<ERHIExecutionMode::Inline>;

	using FVulkanInlineViewportTests = TVulkanViewportTest<ERHIExecutionMode::Inline>;

	TEST_F(FVulkanInlineViewportTests, ReplacementCompletesGraphicsAndLeavesIndependentComputeAlone)
	{
		const auto Window = FVulkanTestApplication::MakeTestWindow();
		ASSERT_TRUE(Window);
		Application->Register(Window);
		const FRHIPresentationTarget Target{.PlatformTarget = Window->GetPresentationTarget()};
		Testing::RunOnRHIRenderingThreadForTests([&] {
			auto Viewport = GDynamicRHI->RHICreateViewport({.PresentationTarget = Target, .SizeX = 64, .SizeY = 64});
			ASSERT_TRUE(Viewport);
			auto& Device = *GetVulkanDeviceForTest(FVulkanDynamicRHI::Get());
			auto& Commands = FRHICommandListImmediate::Get();
			Commands.SwitchPipeline(ERHIPipeline::Graphics);
			// Inline execution has no interrupt thread. Only queues polled or waited
			// by the replacement publish completion for these fresh markers.
			auto SubmitMarker = [&](FVulkanQueue& Queue) {
				return SubmitTestPayload(Device.GetSubmissionCoordinator(),
					std::make_unique<FVulkanPayload>(Queue, Queue.CreateSyncPoint()));
			};
			for (uint64 Frame = 0; Frame < 4; ++Frame)
			{
				Commands.BeginDrawingViewport(Viewport, nullptr);
				auto Buffer = Viewport->GetBackBuffer(Commands);
				ASSERT_TRUE(Buffer);
				Commands.Transition({Buffer.GetReference(), ERHIAccess::Discard, ERHIAccess::Present});
				Commands.EndDrawingViewport(Viewport, true, false);
				Commands.ImmediateFlush(EImmediateFlushType::FlushRHIThread);
				ASSERT_EQ(Viewport->GetPresentationSerial(), Frame + 1);
				auto* Compute = Device.GetComputeQueue();
				const auto Independent = Compute ? SubmitMarker(*Compute) : FRHIGPUSyncPointRef{};
				const auto Graphics = SubmitMarker(*Device.GetGraphicsQueue());
				ASSERT_FALSE(Graphics.IsComplete());
				static_cast<FVulkanViewport*>(Viewport.GetReference())->RecreateSwapchain();
				if (Device.SupportsSwapchainMaintenance1()) EXPECT_TRUE(Graphics.IsComplete());
				if (Compute) EXPECT_FALSE(Independent.IsComplete());
				EXPECT_NE(Viewport->GetPresentMode(), EViewportPresentMode::Unavailable);
				EXPECT_TRUE(FVulkanBackBuffer::GetBoundRenderingBackBuffer(*static_cast<FVulkanTexture*>(Buffer.GetReference())));
			}
		});
	}

	TEST_F(FVulkanInlineViewportTests, UnpresentedAcquireRetiresOnlyAtResourceDeletionBoundary)
	{
		const auto Window = FVulkanTestApplication::MakeTestWindow();
		ASSERT_TRUE(Window);
		Application->Register(Window);
		const FRHIPresentationTarget Target{.PlatformTarget = Window->GetPresentationTarget()};
		Testing::RunOnRHIRenderingThreadForTests([&] {
			auto Viewport = GDynamicRHI->RHICreateViewport({.PresentationTarget = Target, .SizeX = 64, .SizeY = 64});
			ASSERT_TRUE(Viewport);
			auto& Commands = FRHICommandListImmediate::Get();
			Commands.SwitchPipeline(ERHIPipeline::Graphics);
			Commands.BeginDrawingViewport(Viewport, nullptr);
			auto Buffer = Viewport->GetBackBuffer(Commands);
			ASSERT_TRUE(Buffer);
			Commands.Transition({Buffer.GetReference(), ERHIAccess::Discard, ERHIAccess::Present});
			Commands.EndDrawingViewport(Viewport, false, false);
			Commands.QueueViewportRelease(Viewport);
			Commands.ImmediateFlush(EImmediateFlushType::FlushRHIThread);
			EXPECT_NE(Viewport->GetPresentMode(), EViewportPresentMode::Unavailable);
			Commands.ImmediateFlush(EImmediateFlushType::FlushRHIThreadFlushResources);
			EXPECT_EQ(Viewport->GetPresentationSerial(), 0u);
			EXPECT_EQ(Viewport->GetPresentMode(), EViewportPresentMode::Unavailable);
			EXPECT_FALSE(Viewport->GetBackBuffer(Commands));
			EXPECT_TRUE(FVulkanBackBuffer::GetBoundRenderingBackBuffer(*static_cast<FVulkanTexture*>(Buffer.GetReference())));
		});
	}

	TEST_F(FVulkanInlineViewportTests, InlineViewportGameThreadEntryDispatchesNativeWorkToRenderingThread)
	{
		const auto Window = FVulkanTestApplication::MakeTestWindow();
		ASSERT_TRUE(Window);
		Application->Register(Window);
		const FRHIPresentationTarget Target{.PlatformTarget = Window->GetPresentationTarget()};
		ASSERT_TRUE(Target.IsValid());
		std::atomic<bool> PrefixReplayed = false;
		Durin::Testing::FScopedRenderingThread RenderingScope;
		EXPECT_FALSE(IsInRHIExecutionThread());
		ENQUEUE_RENDER_COMMAND(RecordViewportPrefix)([&](FRHICommandListImmediate& Commands) {
			Commands.EnqueueLambda([&] { PrefixReplayed = true; });
		});
		auto Viewport = GDynamicRHI->RHICreateViewport({
			.PresentationTarget = Target,
			.SizeX = 64, .SizeY = 64});
		ASSERT_TRUE(Viewport);
		EXPECT_FALSE(PrefixReplayed.load());
		GDynamicRHI->RHIResizeViewport(Viewport, 32, 48, false);
		EXPECT_TRUE(PrefixReplayed.load());
		FIntPoint Extent;
		ENQUEUE_RENDER_COMMAND(ObserveInlineViewportResize)(
			[&](FRHICommandListImmediate& Commands) {
				EXPECT_TRUE(PrefixReplayed.load());
				CheckRHIExecutionThread();
				// Force the recorded acquire to outlive the swapchain it was recorded for.
				Commands.EnqueueLambda([Viewport] {
					static_cast<FVulkanViewport*>(Viewport.GetReference())->RecreateSwapchain();
				}, 0);
				const auto Recorded = Commands.WaitAndGetNumRecordedCommands();
				auto BackBuffer = Viewport->GetBackBuffer(Commands);
				ASSERT_TRUE(BackBuffer);
				EXPECT_EQ(Commands.WaitAndGetNumRecordedCommands(), Recorded + 1);
				EXPECT_EQ(Viewport->GetBackBuffer(Commands), BackBuffer);
				const auto Desc = MakeDefaultTextureViewDesc(*BackBuffer, ERHITextureViewUsage::ColorAttachment);
				EXPECT_TRUE(IsTextureViewDescValid(BackBuffer, Desc));
				EXPECT_EQ(Commands.WaitAndGetNumRecordedCommands(), Recorded + 2);
				FRHIRenderPassInfo Pass;
				Pass.RenderTargetLayout.NumColorRenderTargets = 1;
				auto& Attachment = Pass.RenderTargetLayout.ColorAttachments[0].RenderTarget;
				Attachment.Format = BackBuffer->GetFormat();
				Pass.ColorRenderTargets[0] = BackBuffer;
				Pass.ColorRenderTargetRanges[0] = Desc.Range;
				Pass.ColorClearValues[0] = FClearValueBinding(0.f, 0.f, 0.f, 1.f);
				Commands.Transition({BackBuffer.GetReference(),
					ERHIAccess::Discard, ERHIAccess::ColorAttachmentReadWrite});
				Commands.BeginRenderPass(Pass, "UnavailableBackBuffer");
				Commands.EndRenderPass();
				Commands.Transition({BackBuffer.GetReference(),
					ERHIAccess::ColorAttachmentReadWrite, ERHIAccess::Present});
				Commands.ImmediateFlush(EImmediateFlushType::FlushRHIThread);
				auto* Dummy = FVulkanBackBuffer::GetBoundRenderingBackBuffer(*static_cast<FVulkanTexture*>(BackBuffer.GetReference()));
				ASSERT_NE(Dummy, nullptr);
				EXPECT_EQ(Dummy->GetSizeX(), 1u);
				EXPECT_EQ(Dummy->GetSizeY(), 1u);
				auto Current = Viewport->GetBackBuffer(Commands);
				ASSERT_TRUE(Current);
				Commands.ImmediateFlush(EImmediateFlushType::FlushRHIThread);
				EXPECT_FALSE(FVulkanBackBuffer::GetBoundRenderingBackBuffer(*static_cast<FVulkanTexture*>(Current.GetReference())));
				EXPECT_TRUE(static_cast<FVulkanTexture*>(Current.GetReference())->Image);
#if ENABLE_RHI_VALIDATION
				if (RHIValidation::IsEnabled())
				{
					EXPECT_NE(Current->GetValidationGeneration(), BackBuffer->GetValidationGeneration());
					EXPECT_EQ(BackBuffer->GetValidationState().Get(ERHITextureAspect::Color, 0, 0), ERHIAccess::Present);
					EXPECT_EQ(Current->GetValidationState().Get(ERHITextureAspect::Color, 0, 0), ERHIAccess::None);
				}
#endif
				Extent = {static_cast<int32>(BackBuffer->GetSizeX()),
					static_cast<int32>(BackBuffer->GetSizeY())};
			});
		FlushRenderingCommands();
		// The window system may impose its current surface extent on the request.
		EXPECT_GT(Extent.x, 0);
		EXPECT_GT(Extent.y, 0);
		Viewport = nullptr;
		FlushRenderingCommands();
	}

	using FVulkanThreadedViewportTests = TVulkanViewportTest<ERHIExecutionMode::Threaded>;

	class FVulkanViewportSubmissionTests : public FVulkanThreadedViewportTests
	{
		Testing::FScopedEnvironmentVariable Worker{"DURIN_VULKAN_SUBMISSION_THREAD", "on"};
	};

	TEST_F(FVulkanViewportSubmissionTests, CreationAndPresentWithoutAcquireLeaveGraphicsSubmissionPending)
	{
		const auto Window = FVulkanTestApplication::MakeTestWindow();
		ASSERT_TRUE(Window);
		Application->Register(Window);
		const FRHIPresentationTarget Target{.PlatformTarget = Window->GetPresentationTarget()};
		auto& Device = *GetVulkanDeviceForTest(FVulkanDynamicRHI::Get());
		auto& Coordinator = Device.GetSubmissionCoordinator();
		ASSERT_TRUE(Coordinator.UsesSubmissionThread());

		// Hold an unrelated graphics marker before native submission. The timeout
		// only breaks a deadlock if either viewport operation joins the worker.
		struct FGate final : IVulkanSubmissionObserver
		{
			std::binary_semaphore Resume{0};
			std::optional<bool> Resumed;
			void OnRequestStart(size_t, FClock::time_point, FClock::time_point) noexcept override
			{
				if (!Resumed.has_value()) Resumed = Resume.try_acquire_for(std::chrono::seconds(5));
			}
			void OnSchedule(size_t, FClock::time_point, FClock::time_point) noexcept override {}
			void OnSubmit(FRHIQueueId, uint64, std::span<const vk::SubmitInfo>,
				FClock::time_point, FClock::time_point) noexcept override {}
			void OnWait(EWait, FClock::time_point, FClock::time_point) noexcept override {}
		} Gate;
		GCommandListExecutor.ExecuteSynchronousOperation(false, [&] {
			Device.SetSubmissionObserver(&Gate);
			Coordinator.EnqueueEndOfPipeTask([](bool Completed) { EXPECT_TRUE(Completed); });
		});
		auto Viewport = GDynamicRHI->RHICreateViewport({.PresentationTarget = Target, .SizeX = 64, .SizeY = 64});
		if (Viewport)
		{
			auto& Commands = FRHICommandListImmediate::Get();
			Commands.SwitchPipeline(ERHIPipeline::Graphics);
			Commands.BeginDrawingViewport(Viewport, nullptr);
			Commands.EndDrawingViewport(Viewport, true, false);
			Commands.ImmediateFlush(EImmediateFlushType::FlushRHIThread);
		}
		Gate.Resume.release();
		GCommandListExecutor.ExecuteSynchronousOperation(false, [&] {
			Device.SetSubmissionObserver(nullptr);
			Device.WaitUntilIdle();
		});
		ASSERT_TRUE(Viewport);
		EXPECT_NE(Viewport->GetPresentMode(), EViewportPresentMode::Unavailable);
		EXPECT_EQ(Gate.Resumed, true);
	}

	TEST_F(FVulkanViewportSubmissionTests, RetainedViewportCannotPresentAfterNativeTargetReuse)
	{
		const auto Window = FVulkanTestApplication::MakeTestWindow();
		ASSERT_TRUE(Window);
		Application->Register(Window);
		Testing::FScopedRenderingThread RenderingScope;
		const FRHIViewportCreateInfo Info{
			.PresentationTarget = {.PlatformTarget = Window->GetPresentationTarget()},
			.SizeX = 64, .SizeY = 64};
		auto Old = GDynamicRHI->RHICreateViewport(Info);
		ASSERT_TRUE(Old);
		FTextureRHIRef RetainedBuffer;
		ENQUEUE_RENDER_COMMAND(PresentAndRetire)([Old, &RetainedBuffer](FRHICommandListImmediate& Commands) {
			Commands.SwitchPipeline(ERHIPipeline::Graphics);
			Commands.BeginDrawingViewport(Old, nullptr);
			RetainedBuffer = Old->GetBackBuffer(Commands);
			ASSERT_TRUE(RetainedBuffer);
			Commands.Transition({RetainedBuffer.GetReference(), ERHIAccess::Discard, ERHIAccess::Present});
			Commands.EndDrawingViewport(Old, true, false);
			Commands.QueueViewportRelease(Old);
		});
		FlushRenderingCommands();
		EXPECT_EQ(Old->GetPresentationSerial(), 1u);
		EXPECT_EQ(Old->GetPresentMode(), EViewportPresentMode::Unavailable);
		ASSERT_TRUE(RetainedBuffer);
		EXPECT_TRUE(FVulkanBackBuffer::GetBoundRenderingBackBuffer(*static_cast<FVulkanTexture*>(RetainedBuffer.GetReference())));

		// Reuse the exact native target without depending on OS handle recycling.
		auto Replacement = GDynamicRHI->RHICreateViewport(Info);
		ASSERT_TRUE(Replacement);
		GDynamicRHI->RHIResizeViewport(Old, 32, 48, false);
		ENQUEUE_RENDER_COMMAND(PresentAfterReuse)([Old, Replacement](FRHICommandListImmediate& Commands) {
			Commands.SwitchPipeline(ERHIPipeline::Graphics);
			EXPECT_FALSE(Old->GetBackBuffer(Commands));
			Commands.BeginDrawingViewport(Replacement, nullptr);
			auto Buffer = Replacement->GetBackBuffer(Commands);
			ASSERT_TRUE(Buffer);
			Commands.Transition({Buffer.GetReference(), ERHIAccess::Discard, ERHIAccess::Present});
			Commands.EndDrawingViewport(Replacement, true, false);
		});
		FlushRenderingCommands();
		EXPECT_EQ(Old->GetPresentMode(), EViewportPresentMode::Unavailable);
		EXPECT_EQ(Replacement->GetPresentationSerial(), 1u);
		Old = nullptr;
		Replacement = nullptr;
		FlushRenderingCommands();
		RetainedBuffer = nullptr;
		FlushRenderingCommands();
	}

	TEST_F(FVulkanThreadedViewportTests, ResizeCompletesEarlierPresentBeforeReturningToGameThread)
	{
		const auto Window = FVulkanTestApplication::MakeTestWindow();
		ASSERT_TRUE(Window);
		Application->Register(Window);
		Testing::FScopedRenderingThread RenderingScope;
		auto Viewport = GDynamicRHI->RHICreateViewport({
			.PresentationTarget = {.PlatformTarget = Window->GetPresentationTarget()},
			.SizeX = 64, .SizeY = 64});
		ASSERT_TRUE(Viewport);
		ENQUEUE_RENDER_COMMAND(DrawBeforeSynchronousResize)([Viewport](FRHICommandListImmediate& Commands) {
			Commands.SwitchPipeline(ERHIPipeline::Graphics);
			Commands.BeginDrawingViewport(Viewport, nullptr);
			auto Buffer = Viewport->GetBackBuffer(Commands);
			ASSERT_TRUE(Buffer);
			Commands.Transition({Buffer.GetReference(), ERHIAccess::Discard, ERHIAccess::Present});
			Commands.EndDrawingViewport(Viewport, true, false);
		});
		GDynamicRHI->RHIResizeViewport(Viewport, 32, 48, false);
		EXPECT_EQ(Viewport->GetPresentationSerial(), 1u);
		EXPECT_NE(Viewport->GetPresentMode(), EViewportPresentMode::Unavailable);
		Viewport = nullptr;
		FlushRenderingCommands();
	}

	TEST_F(FVulkanThreadedViewportTests, DetachedWindowUsesTheExistingDeviceAndLeavesPrimaryUsable)
	{
		const auto PrimaryWindow = FVulkanTestApplication::MakeTestWindow();
		ASSERT_TRUE(PrimaryWindow);
		Application->Register(PrimaryWindow);
		const FRHIPresentationTarget Primary{.PlatformTarget = PrimaryWindow->GetPresentationTarget()};
		ASSERT_TRUE(Primary.IsValid());
		auto First = GDynamicRHI->RHICreateViewport({.PresentationTarget = Primary, .SizeX = 64, .SizeY = 64});
		ASSERT_TRUE(First);
		const auto DetachedWindow = FVulkanTestApplication::MakeTestWindow();
		ASSERT_TRUE(DetachedWindow);
		const FRHIPresentationTarget Detached{.PlatformTarget = DetachedWindow->GetPresentationTarget()};
		ASSERT_TRUE(Detached.IsValid());
		const FRHIViewportCreateInfo Info{.PresentationTarget = Detached, .SizeX = 64, .SizeY = 64};
		EXPECT_FALSE(GDynamicRHI->RHICreateViewport(Info));
		EXPECT_NE(First->GetPresentMode(), EViewportPresentMode::Unavailable);
		Application->Register(DetachedWindow);
		auto Second = GDynamicRHI->RHICreateViewport(Info);
		ASSERT_TRUE(Second);
		EXPECT_NE(First.GetReference(), Second.GetReference());
		auto& Device = *GetVulkanDeviceForTest(FVulkanDynamicRHI::Get());
		EXPECT_EQ(Device.GetPhysicalQueues().size(), Device.GetComputeQueue() ? 2u : 1u);
		EXPECT_EQ(Device.GetGraphicsQueue()->GetId(), GDynamicRHI->RHIGetQueueCapabilities().Graphics);
		Second = nullptr;
		auto& Commands = FRHICommandListImmediate::Get();
		Commands.ImmediateFlush(EImmediateFlushType::FlushRHIThreadFlushResources);
		EXPECT_NE(First->GetPresentMode(), EViewportPresentMode::Unavailable);
	}

	TEST_F(FVulkanInlineResourceTests, DynamicDiscardBuffersSharePageAndPreserveExtendedPatches)
	{
		::Durin::Testing::RunOnRHIRenderingThreadForTests([&] {
			auto& Commands = FRHICommandListImmediate::Get();
			Commands.SwitchPipeline(ERHIPipeline::Graphics);
			auto Desc = FRHIBufferCreateDesc::CreateVertex("SharedDynamicPageTest", 256);
			Desc.Usage |= EBufferUsageFlags::Dynamic | EBufferUsageFlags::CPUWriteDiscard;
			auto First = GDynamicRHI->RHICreateBuffer(Commands, Desc);
			auto Second = GDynamicRHI->RHICreateBuffer(Commands, Desc);
			ASSERT_TRUE(First && Second);
			for (const auto& Buffer : {Second, First})
			{
				auto* Bytes = static_cast<std::byte*>(Commands.LockBuffer(Buffer, 0, 16, EResourceLockMode::WriteOnlyDiscard));
				std::memset(Bytes, 7, 16);
				Commands.UnlockBuffer(Buffer);
				// Full logical transitions must not cover neighboring page slices.
				Commands.Transition({Buffer, ERHIAccess::Discard, ERHIAccess::VertexBufferRead});
			}
			Commands.BindVertexBuffer(0, First, 0);
			Commands.ImmediateFlush(EImmediateFlushType::FlushRHIThread);
			GCommandListExecutor.ExecuteSynchronousOperation(false, [&] {
				const auto* A = FVulkanBuffer::Cast(First.GetReference());
				const auto* B = FVulkanBuffer::Cast(Second.GetReference());
				EXPECT_EQ(A->GetHandle(), B->GetHandle());
				EXPECT_NE(A->GetBackingOffset(), B->GetBackingOffset());
				EXPECT_NE(&A->GetStateTracker(), &B->GetStateTracker());
				EXPECT_EQ(A->GetMappedSize(), 256u);
				EXPECT_EQ(A->GetSize(), 256u);
			});
			const std::array Patch{std::byte{9}};
			Commands.WriteBuffer(First, 32, Patch);
			Commands.TransitionInternal({First, ERHIAccess::TransferWrite, ERHIAccess::VertexBufferRead});
			Commands.BlockUntilGPUIdle();
			GCommandListExecutor.ExecuteSynchronousOperation(false, [&] {
				auto* A = FVulkanBuffer::Cast(First.GetReference());
				const auto* B = FVulkanBuffer::Cast(Second.GetReference());
				EXPECT_EQ(A->GetHandle(), B->GetHandle());
				A->InvalidateMappedMemory();
				EXPECT_EQ(A->GetMappedSize(), 256u);
				const auto* Bytes = static_cast<const std::byte*>(A->GetMappedPointer());
				EXPECT_EQ(Bytes[0], std::byte{7});
				EXPECT_EQ(Bytes[15], std::byte{7});
				EXPECT_EQ(Bytes[32], std::byte{9});
				ERHIAccess Tracked = ERHIAccess::None;
#if ENABLE_RHI_VALIDATION
				if (RHIValidation::IsEnabled()) EXPECT_TRUE(A->GetValidationState().Validate(ERHIAccess::VertexBufferRead, Tracked));
#endif
				EXPECT_EQ(static_cast<const std::byte*>(B->GetMappedPointer())[0], std::byte{7});
			});
			// Two renames while bound must not recycle a slice retained by earlier commands.
			const void* PreviousSlice = nullptr;
			TRefCountPtr<const FVulkanBuffer> PreviousBacking;
			for (int Value : {11, 13})
			{
				std::memset(Commands.LockBuffer(First, 0, 16, EResourceLockMode::WriteOnlyDiscard), Value, 16);
				Commands.UnlockBuffer(First);
				Commands.Transition({First, ERHIAccess::Discard, ERHIAccess::VertexBufferRead});
				Commands.ImmediateFlush(EImmediateFlushType::FlushRHIThread);
				GCommandListExecutor.ExecuteSynchronousOperation(false, [&] {
					const auto* A = FVulkanBuffer::Cast(First.GetReference());
					const auto* Bytes = static_cast<const std::byte*>(A->GetMappedPointer());
					ASSERT_NE(Bytes, nullptr);
					EXPECT_NE(Bytes, PreviousSlice);
					EXPECT_EQ(Bytes[0], static_cast<std::byte>(Value));
					PreviousSlice = Bytes;
					if (PreviousBacking)
						EXPECT_NE(&A->GetStateTracker(), &PreviousBacking->GetStateTracker());
					PreviousBacking = A->GetBackingBuffer();
				});
			}
			Commands.BindVertexBuffer(0, nullptr, 0);
			Commands.ImmediateFlush(EImmediateFlushType::FlushRHIThread);
		});
	}

	TEST_F(FVulkanResourceIntegrationTests, NativeResourceFactoriesRunOutsideReplayAndReleaseResources)
	{
		FShaderCompileOptions Options(VulkanShaderTarget);
		Options.EntryPoints = {"ComputeMain"};
		Options.Frequencies = {EShaderFrequency::Compute};
		FSlangShaderCompiler Compiler;
		const auto Compiled = Compiler.Compile((std::filesystem::path(DURIN_TEST_DATA_DIR) / "CreationQualification.slang").string(), Options);
		ASSERT_TRUE(Compiled) << FormatShaderCompilerErrors(Compiled.Errors);
		for (const char* Mode : {"threaded", "inline"})
		{
			SCOPED_TRACE(Mode);
			Testing::FScopedRHIEnvironment Environment(ERHIBackend::Vulkan, ResolveRHIExecutionMode(Mode));
			::Durin::Testing::RunOnRHIRenderingThreadForTests([&] {
				auto& Commands = FRHICommandListImmediate::Get();
				const auto BufferDesc = FRHIBufferCreateDesc::Create("IndependentBuffer", 256, 0, EBufferUsageFlags::FormattedBuffer);
				const auto TextureDesc = FRHITextureCreateDesc::Create2D("IndependentTexture", 4, 4, EPixelFormat::RGBA8_UNORM)
					.SetFlags(ETextureCreateFlags::ShaderResource);
				auto Buffer = GDynamicRHI->RHICreateBuffer(Commands, BufferDesc);
				auto Texture = GDynamicRHI->RHICreateTexture(Commands, TextureDesc);
				ASSERT_TRUE(Buffer); ASSERT_TRUE(Texture);
				const auto BufferViewDesc = FRHIViewDesc::CreateBufferSRV().SetType(FRHIViewDesc::EBufferType::Typed).SetFormat(EPixelFormat::R32_UINT);
				const auto TextureViewDesc = FRHIViewDesc::CreateTextureSRV();
				const auto& Shader = Compiled.CompiledShaders[0];
				auto ShaderDesc = Shader;
				const std::array<std::function<TRefCountPtr<FRHIResource>()>, 6> Factories{
					[&] { return GDynamicRHI->RHICreateShader(ShaderDesc); },
					[&] { return GDynamicRHI->RHICreateSampler({}); },
					[&] { return GDynamicRHI->RHICreateBuffer(Commands, BufferDesc); },
					[&] { return GDynamicRHI->RHICreateTexture(Commands, TextureDesc); },
					[&] { return Commands.CreateShaderResourceView(Buffer, BufferViewDesc); },
					[&] { return Commands.CreateShaderResourceView(Texture, TextureViewDesc); }};
				Commands.ImmediateFlush(EImmediateFlushType::FlushRHIThreadFlushResources);
				const auto BeforeMemory = GDynamicRHI->RHIGetMemoryStatistics();
				std::promise<void> Entered, Release;
				auto EnteredFuture = Entered.get_future();
				auto Released = Release.get_future().share();
				if (GRHIThread)
				{
					Commands.EnqueueLambda([&] { Entered.set_value(); Released.wait(); }, 0);
					GCommandListExecutor.Submit(ERHISubmitFlags::None);
					EXPECT_EQ(EnteredFuture.wait_for(std::chrono::seconds(5)), std::future_status::ready);
				}
				const auto Before = GCommandListExecutor.GetStats();
				std::vector<std::future<bool>> Workers;
				for (uint32 Index = 0; Index < 16; ++Index)
					Workers.push_back(std::async(std::launch::async, [&] {
						bool Complete = true;
						for (const auto& Factory : Factories) { auto Resource = Factory(); Complete = !!Resource && Complete; }
						return Complete;
					}));
				for (auto& Worker : Workers) EXPECT_EQ(Worker.wait_for(std::chrono::seconds(5)), std::future_status::ready);
				Release.set_value();
				for (auto& Worker : Workers) EXPECT_TRUE(Worker.get());
				const auto After = GCommandListExecutor.GetStats();
				EXPECT_EQ(After.SynchronousOperationCount, Before.SynchronousOperationCount);
				EXPECT_EQ(After.LastSubmittedSerial, Before.LastSubmittedSerial);
				Commands.ImmediateFlush(EImmediateFlushType::FlushRHIThreadFlushResources);
				GDynamicRHI->RHIBlockUntilGPUIdle();
				GCommandListExecutor.ExecuteSynchronousOperation(false, [] {
					ReleaseCompletedVulkanResourcesForTesting();
				});
				const auto AfterMemory = GDynamicRHI->RHIGetMemoryStatistics();
				for (size_t Index = 0; Index < BeforeMemory.Classes.size(); ++Index)
				{
					EXPECT_EQ(AfterMemory.Classes[Index].LiveAllocationCount, BeforeMemory.Classes[Index].LiveAllocationCount);
					EXPECT_EQ(AfterMemory.Classes[Index].LiveBytes, BeforeMemory.Classes[Index].LiveBytes);
				}
				Buffer = nullptr; Texture = nullptr;
			});
		}
	}

	TEST_F(FVulkanResourceIntegrationTests, VertexDeclarationsDoNotDependOnReplay)
	{
		for (const char* Mode : {"inline", "threaded"})
		{
			Testing::FScopedRHIEnvironment Environment(ERHIBackend::Vulkan, ResolveRHIExecutionMode(Mode));
			::Durin::Testing::RunOnRHIRenderingThreadForTests([&] {
				std::promise<void> ReleaseReplay;
				auto Released = ReleaseReplay.get_future().share();
				FRHICommandListFence HeldFence;
				if (GRHIThread)
				{
					auto Started = std::make_shared<std::promise<void>>();
					auto StartedFuture = Started->get_future();
					GCommandListExecutor.GetImmediateCommandList().EnqueueLambda([Started, Released] {
						Started->set_value();
						Released.wait();
					}, 0);
					GCommandListExecutor.Submit(ERHISubmitFlags::None);
					HeldFence = GCommandListExecutor.CreateFence();
					EXPECT_EQ(StartedFuture.wait_for(std::chrono::seconds(5)), std::future_status::ready);
				}
				const auto Before = GCommandListExecutor.GetStats();
				const auto BeforeSerial = GCommandListExecutor.GetLastSubmittedSerial();
				FVertexDeclarationElementList Elements{};
				Elements[0] = FVertexElement(0, 0, EVertexElementType::Float3, 0, 12);
				auto Pending = std::async(std::launch::async, [&] {
					return GDynamicRHI->RHICreateVertexDeclaration(Elements);
				});
				// A regression may enqueue; release replay before get() so failure cannot deadlock teardown.
				EXPECT_EQ(Pending.wait_for(std::chrono::seconds(5)), std::future_status::ready);
				ReleaseReplay.set_value();
				auto Declaration = Pending.get();
				if (GRHIThread) HeldFence.Wait();
				ASSERT_TRUE(Declaration);
				Elements[0].Offset = 4;
				EXPECT_EQ(Declaration->GetElements()[0].Offset, 0);
				EXPECT_EQ(Declaration->GetElements()[0].Stride, 12);
				auto Updated = GDynamicRHI->RHICreateVertexDeclaration(Elements);
				ASSERT_TRUE(Updated);
				EXPECT_EQ(Updated->GetElements()[0].Offset, 4);
				const auto After = GCommandListExecutor.GetStats();
				EXPECT_EQ(After.SynchronousOperationCount, Before.SynchronousOperationCount);
				EXPECT_EQ(GCommandListExecutor.GetLastSubmittedSerial(), BeforeSerial);
				Updated = nullptr;
				Declaration = nullptr;
			});
		}
	}

	TEST_F(FVulkanInlineResourceTests,
		CapabilitiesAndExactTextureSupportRejectBeforeNativeCreation)
	{
		::Durin::Testing::RunOnRHIRenderingThreadForTests([&] {
			const FRHICapabilities* Capabilities = GDynamicRHI->RHIGetCapabilities();
			ASSERT_NE(Capabilities, nullptr);
			EXPECT_EQ(Capabilities->FeatureLevel, ERHIFeatureLevel::ES3_1);
			EXPECT_TRUE(EnumHasAllFlags(Capabilities->SupportedTextureDimensions,
				ERHITextureDimensionFlags::Texture2D
					| ERHITextureDimensionFlags::Texture2DArray
					| ERHITextureDimensionFlags::Texture3D
					| ERHITextureDimensionFlags::TextureCube));
			EXPECT_GE(Capabilities->MaxTextureDimension2D, 1u);
			EXPECT_GE(Capabilities->MaxTextureDimension3D, 1u);
			EXPECT_GE(Capabilities->MaxTextureDimensionCube, 1u);
			EXPECT_GE(Capabilities->MaxTextureArrayLayers,
				static_cast<uint32>(TextureCubeFaceCount));
			EXPECT_TRUE(std::ranges::all_of(
				Capabilities->MaxComputeWorkGroupCount,
				[](uint32 Limit) { return Limit > 0; }));
			EXPECT_TRUE(EnumHasAnyFlags(Capabilities->ColorSampleCounts,
				ERHISampleCountFlags::Samples1));
			EXPECT_TRUE(EnumHasAnyFlags(Capabilities->DepthSampleCounts,
				ERHISampleCountFlags::Samples1));
			EXPECT_TRUE(Capabilities->bSupportsGPUTimestamps);
			EXPECT_GT(Capabilities->GPUTimestampNanosecondsPerTick, 0.0);

			FRHITextureCreateDesc Texture2D = FRHITextureCreateDesc::Create2D(
				"Supported2D", 4, 4, EPixelFormat::RGBA8_UNORM);
			Texture2D.Flags = ETextureCreateFlags::ShaderResource;
			FRHITextureCreateDesc TextureCube = FRHITextureCreateDesc::CreateCube(
				"SupportedCube").SetExtent(4).SetFormat(EPixelFormat::RGBA8_UNORM)
				.SetFlags(ETextureCreateFlags::ShaderResource);
			FRHITextureCreateDesc Texture2DArray =
				FRHITextureCreateDesc::Create2DArray("Supported2DArray")
					.SetExtent(4, 4).SetArraySize(3)
					.SetFormat(EPixelFormat::RGBA8_UNORM)
					.SetFlags(ETextureCreateFlags::ShaderResource);
			FRHITextureCreateDesc Texture3D = FRHITextureCreateDesc::Create3D(
				"Supported3D").SetExtent(4, 4).SetDepth(4)
				.SetFormat(EPixelFormat::RGBA8_UNORM)
				.SetFlags(ETextureCreateFlags::ShaderResource);
			EXPECT_TRUE(GDynamicRHI->RHIIsTextureSupported(Texture2D));
			EXPECT_TRUE(GDynamicRHI->RHIIsTextureSupported(Texture2DArray));
			EXPECT_TRUE(GDynamicRHI->RHIIsTextureSupported(Texture3D));
			EXPECT_TRUE(GDynamicRHI->RHIIsTextureSupported(TextureCube));
			for (EPixelFormat Format : {EPixelFormat::R8_UNORM, EPixelFormat::RG8_UNORM,
				EPixelFormat::RGBA8_UNORM, EPixelFormat::R16_FLOAT,
				EPixelFormat::RGBA16_FLOAT})
			{
				Texture3D.SetFormat(Format).SetFlags(ETextureCreateFlags::ShaderResource);
				EXPECT_TRUE(GDynamicRHI->RHIIsTextureSupported(Texture3D))
					<< static_cast<uint32>(Format);
			}
			for (EPixelFormat Format : {EPixelFormat::R8_UNORM, EPixelFormat::RGBA16_FLOAT})
			{
				Texture3D.SetFormat(Format).SetFlags(ETextureCreateFlags::Storage);
				EXPECT_TRUE(GDynamicRHI->RHIIsTextureSupported(Texture3D))
					<< static_cast<uint32>(Format);
			}

			const auto Cubes = FRHITextureCreateDesc::CreateCubeArray("SampledCubes")
				.SetExtent(4).SetArraySize(12).SetFormat(EPixelFormat::RGBA8_UNORM)
				.SetFlags(ETextureCreateFlags::ShaderResource);
			EXPECT_EQ(GDynamicRHI->RHIIsTextureSupported(Cubes), EnumHasAnyFlags(
				Capabilities->SupportedTextureDimensions, ERHITextureDimensionFlags::TextureCubeArray));

			FRHICommandListImmediate& RHICmdList = FRHICommandListImmediate::Get();
			FRHITextureCreateDesc Oversized = Texture2D;
			Oversized.SetExtent(static_cast<int32>(Capabilities->MaxTextureDimension2D + 1), 1);
			const auto TextureCreateDescResult = ValidateTextureCreateDesc(Oversized);
			ASSERT_TRUE(TextureCreateDescResult) << ToString(TextureCreateDescResult.error());
			EXPECT_FALSE(GDynamicRHI->RHIIsTextureSupported(Oversized));
			EXPECT_DEATH((void)GDynamicRHI->RHICreateTexture(RHICmdList, Oversized), "RHI terminal failure");

			FTextureRHIRef Created2D = GDynamicRHI->RHICreateTexture(RHICmdList, Texture2D);
			FTextureRHIRef Created2DArray =
				GDynamicRHI->RHICreateTexture(RHICmdList, Texture2DArray);
			Texture3D.SetFormat(EPixelFormat::RGBA8_UNORM)
				.SetFlags(ETextureCreateFlags::ShaderResource);
			FTextureRHIRef Created3D = GDynamicRHI->RHICreateTexture(RHICmdList, Texture3D);
			FTextureRHIRef CreatedCube = GDynamicRHI->RHICreateTexture(RHICmdList, TextureCube);
			EXPECT_TRUE(Created2D);
			EXPECT_TRUE(Created2DArray);
			EXPECT_TRUE(Created3D);
			EXPECT_TRUE(CreatedCube);
			Created2D = nullptr;
			Created2DArray = nullptr;
			Created3D = nullptr;
			CreatedCube = nullptr;
			RHICmdList.ImmediateFlush(EImmediateFlushType::FlushRHIThreadFlushResources);
		});
	}

	TEST_F(FVulkanResourceIntegrationTests,
		RuntimeFactoriesCreateAndReuseResourcesOnTheSameRHIThread)
	{
		Testing::FScopedRHIEnvironment Environment(ERHIBackend::Vulkan, ERHIExecutionMode::Threaded);
		ResetVulkanMemoryBaselineStatistics();
		ASSERT_NE(GRHIThread, nullptr);

		// This test records directly. A render queue would also record default
		// texture initialization on the same immediate command list.
		FRHICommandListImmediate& RHICmdList =
			FRHICommandListImmediate::Get();

		const FRHIBufferCreateDesc BufferDesc = FRHIBufferCreateDesc::Create(
			"RecoverableBuffer", 256, 16,
			EBufferUsageFlags::VertexBuffer | EBufferUsageFlags::Static);
		FBufferRHIRef Buffer =
			GDynamicRHI->RHICreateBuffer(RHICmdList, BufferDesc);
		ASSERT_TRUE(Buffer);

		FRHITextureCreateDesc TextureDesc = FRHITextureCreateDesc::Create2D(
			"RecoverableTexture", 4, 4, EPixelFormat::RGBA8_UNORM);
		TextureDesc.Flags = ETextureCreateFlags::ShaderResource;
		FTextureRHIRef Texture =
			GDynamicRHI->RHICreateTexture(RHICmdList, TextureDesc);
		ASSERT_TRUE(Texture);
		const auto TextureViewDesc = FRHIViewDesc::CreateTextureSRV();
		FShaderResourceViewRHIRef TextureView = RHICmdList.CreateShaderResourceView(Texture, TextureViewDesc);
		ASSERT_TRUE(TextureView);
		const std::array<uint8, 64> Pixels{};
		RHICmdList.UpdateTexture2D(Texture, 0, 0, FUpdateTextureRegion2D(0, 0, 0, 0, 4, 4), 16,
			std::as_bytes(std::span(Pixels)));
		RHICmdList.Transition({Texture, {ERHITextureAspect::Color, 0, 1, 0, 1},
			ERHIAccess::TransferWrite, ERHIAccess::GraphicsShaderRead});
		RHICmdList.ImmediateFlush(EImmediateFlushType::FlushRHIThread,
			ERHISubmitFlags::SubmitToGPU);

		FRHISamplerDesc SamplerDesc;
		TRefCountPtr<FRHISampler> Sampler =
			GDynamicRHI->RHICreateSampler(SamplerDesc);
		ASSERT_TRUE(Sampler);

		FVertexDeclarationElementList Elements;
		FVertexDeclarationRHIRef VertexDeclaration =
			GDynamicRHI->RHICreateVertexDeclaration(Elements);
		ASSERT_TRUE(VertexDeclaration);
		FVertexDeclarationRHIRef RHIThreadLocalVertexDeclaration;
		GCommandListExecutor.ExecuteSynchronousOperation(false, [&]() {
			RHIThreadLocalVertexDeclaration =
				GDynamicRHI->RHICreateVertexDeclaration(Elements);
		});
		ASSERT_TRUE(RHIThreadLocalVertexDeclaration);

		const std::filesystem::path ShaderPath =
			std::filesystem::path(DURIN_TEST_DATA_DIR)
			/ "RecoverableResourceFactories.slang";
		FShaderCompileOptions CompileOptions(VulkanShaderTarget);
		CompileOptions.EntryPoints = {
			"VertexMain", "FragmentMain", "FragmentMrtMain"};
		CompileOptions.Frequencies = {
			EShaderFrequency::Vertex, EShaderFrequency::Fragment,
			EShaderFrequency::Fragment};
		FSlangShaderCompiler Compiler;
		const FShaderCompilerOutput CompileOutput =
			Compiler.Compile(ShaderPath.string(), CompileOptions);
		ASSERT_TRUE(CompileOutput) << FormatShaderCompilerErrors(CompileOutput.Errors);
		ASSERT_EQ(CompileOutput.CompiledShaders.size(), 3u);

		auto VertexShader = GDynamicRHI->RHICreateShader(CompileOutput.CompiledShaders[0]);
		auto FragmentShader = GDynamicRHI->RHICreateShader(CompileOutput.CompiledShaders[1]);
		auto MrtFragmentShader = GDynamicRHI->RHICreateShader(CompileOutput.CompiledShaders[2]);
		ASSERT_TRUE(VertexShader);
		ASSERT_TRUE(FragmentShader);
		ASSERT_TRUE(MrtFragmentShader);

		FRHIRenderTargetLayout RenderTargetLayout;
		RenderTargetLayout.NumColorRenderTargets = 1;
		auto& ColorAttachment =
			RenderTargetLayout.ColorAttachments[0].RenderTarget;
		ColorAttachment.Format = EPixelFormat::RGBA8_UNORM;
		ColorAttachment.LoadAction = ERHIRenderTargetLoadAction::Clear;
		ColorAttachment.StoreAction = ERHIRenderTargetStoreAction::Store;
		FGraphicsPipelineStateInitializer Initializer;
		Initializer.RenderTargetLayout = RenderTargetLayout;
		Initializer.BoundShaders.VertexShader = VertexShader;
		Initializer.BoundShaders.FragmentShader = FragmentShader;
		Initializer.VertexDeclaration = VertexDeclaration;
		const FName PipelineName("RecoverableGraphicsPipeline");
		const FRHIPipelineCacheStatistics CacheStatsBefore =
			GDynamicRHI->RHIGetPipelineCacheStatistics();
		FGraphicsPipelineStateRHIRef Pipeline =
			GDynamicRHI->RHICreateGraphicsPipelineState(
				PipelineName, Initializer);
		ASSERT_TRUE(Pipeline);
		FGraphicsPipelineStateRHIRef SameNamePipeline =
			GDynamicRHI->RHICreateGraphicsPipelineState(
				PipelineName, Initializer);
		ASSERT_TRUE(SameNamePipeline);
		EXPECT_EQ(Pipeline.GetReference(), SameNamePipeline.GetReference());

		FGraphicsPipelineStateInitializer ChangedInitializer = Initializer;
		ChangedInitializer.RasterizerState = Durin::RHICreateRasterizerState({.CullMode = ERHICullMode::None});
		FGraphicsPipelineStateRHIRef ChangedSameNamePipeline =
			GDynamicRHI->RHICreateGraphicsPipelineState(
				PipelineName, ChangedInitializer);
		ASSERT_TRUE(ChangedSameNamePipeline);
		EXPECT_NE(Pipeline.GetReference(), ChangedSameNamePipeline.GetReference());

		FGraphicsPipelineStateInitializer PositiveZeroInitializer = Initializer;
		{
			auto StateDesc = PositiveZeroInitializer.RasterizerState->GetInitializer();
			StateDesc.bEnableDepthBias = true;
			StateDesc.DepthBiasConstantFactor = 0.0f;
			StateDesc.DepthBiasClamp = 0.0f;
			StateDesc.DepthBiasSlopeFactor = 0.0f;
			PositiveZeroInitializer.RasterizerState = Durin::RHICreateRasterizerState(StateDesc);
		}
		FGraphicsPipelineStateInitializer NegativeZeroInitializer =
			PositiveZeroInitializer;
		{
			auto StateDesc = NegativeZeroInitializer.RasterizerState->GetInitializer();
			StateDesc.DepthBiasConstantFactor = -0.0f;
			StateDesc.DepthBiasClamp = -0.0f;
			StateDesc.DepthBiasSlopeFactor = -0.0f;
			NegativeZeroInitializer.RasterizerState = Durin::RHICreateRasterizerState(StateDesc);
		}
		FGraphicsPipelineStateRHIRef PositiveZeroPipeline =
			GDynamicRHI->RHICreateGraphicsPipelineState(
				"RecoverableGraphicsPipeline_PositiveZero", PositiveZeroInitializer);
		FGraphicsPipelineStateRHIRef NegativeZeroPipeline =
			GDynamicRHI->RHICreateGraphicsPipelineState(
				"RecoverableGraphicsPipeline_NegativeZero", NegativeZeroInitializer);
		ASSERT_TRUE(PositiveZeroPipeline && NegativeZeroPipeline);
		EXPECT_EQ(PositiveZeroPipeline.GetReference(),
			NegativeZeroPipeline.GetReference());
		FGraphicsPipelineStateInitializer NonzeroBiasInitializer =
			PositiveZeroInitializer;
		{
			auto StateDesc = NonzeroBiasInitializer.RasterizerState->GetInitializer();
			StateDesc.DepthBiasConstantFactor = 1.25f;
			StateDesc.DepthBiasClamp = 4.0f;
			StateDesc.DepthBiasSlopeFactor = 1.75f;
			NonzeroBiasInitializer.RasterizerState = Durin::RHICreateRasterizerState(StateDesc);
		}
		FGraphicsPipelineStateRHIRef NonzeroBiasPipeline =
			GDynamicRHI->RHICreateGraphicsPipelineState(
				"RecoverableGraphicsPipeline_NonzeroBias", NonzeroBiasInitializer);
		ASSERT_TRUE(NonzeroBiasPipeline);
		EXPECT_EQ(PositiveZeroPipeline.GetReference(),
			NonzeroBiasPipeline.GetReference());

		std::vector<FGraphicsPipelineStateRHIRef> StatePipelines;
		auto CreateStatePipeline = [&](FGraphicsPipelineStateInitializer State,
			std::string_view Suffix) {
			FGraphicsPipelineStateRHIRef StatePipeline =
				GDynamicRHI->RHICreateGraphicsPipelineState(
					FName(std::format("RecoverableGraphicsPipeline_{}", Suffix)),
					State);
			EXPECT_TRUE(StatePipeline);
			if (StatePipeline)
				StatePipelines.push_back(std::move(StatePipeline));
		};
		FGraphicsPipelineStateInitializer WireframeInitializer = Initializer;
		{
			auto StateDesc = WireframeInitializer.RasterizerState->GetInitializer();
			StateDesc.PolygonMode = ERHIPolygonMode::Line;
			WireframeInitializer.RasterizerState = Durin::RHICreateRasterizerState(StateDesc);
		}
		CreateStatePipeline(WireframeInitializer, "Wireframe");
		FGraphicsPipelineStateInitializer CounterClockwiseInitializer = Initializer;
		{
			auto StateDesc = CounterClockwiseInitializer.RasterizerState->GetInitializer();
			StateDesc.FrontFace = ERHIFrontFace::CounterClockwise;
			CounterClockwiseInitializer.RasterizerState = Durin::RHICreateRasterizerState(StateDesc);
		}
		CreateStatePipeline(CounterClockwiseInitializer, "CounterClockwise");
		FGraphicsPipelineStateInitializer DepthInitializer = Initializer;
		DepthInitializer.RenderTargetLayout.bHasDepthStencil = true;
		auto& DepthAttachment =
			DepthInitializer.RenderTargetLayout.DepthStencilAttachment;
		DepthAttachment.Format = EPixelFormat::D32;
		{
			auto StateDesc = DepthInitializer.DepthStencilState->GetInitializer();
			StateDesc.bEnableTest = true;
			StateDesc.bEnableWrite = true;
			DepthInitializer.DepthStencilState = Durin::RHICreateDepthStencilState(StateDesc);
		}
		CreateStatePipeline(DepthInitializer, "Depth");
		FGraphicsPipelineStateInitializer BlendInitializer = Initializer;
		BlendInitializer.BlendState = Durin::RHICreateBlendState({FRHIColorBlendState::StraightAlpha()});
		CreateStatePipeline(BlendInitializer, "StraightAlpha");
		FRHITextureCreateDesc MrtDepthDesc = FRHITextureCreateDesc::Create2D(
			"MrtStencilValidationDepth", 8, 8, EPixelFormat::D24S8)
			.SetFlags(ETextureCreateFlags::DepthStencilTargetable);
		if (!GDynamicRHI->RHIIsTextureSupported(MrtDepthDesc))
		{
			MrtDepthDesc.Format = EPixelFormat::D32S8;
		}
		ASSERT_TRUE(GDynamicRHI->RHIIsTextureSupported(MrtDepthDesc));
		FGraphicsPipelineStateInitializer MrtStencilInitializer = Initializer;
		MrtStencilInitializer.RenderTargetLayout.NumColorRenderTargets = 2;
		MrtStencilInitializer.RenderTargetLayout.ColorAttachments[1] =
			MrtStencilInitializer.RenderTargetLayout.ColorAttachments[0];
		MrtStencilInitializer.RenderTargetLayout.bHasDepthStencil = true;
		auto& MrtDepthAttachment =
			MrtStencilInitializer.RenderTargetLayout.DepthStencilAttachment;
		MrtDepthAttachment.Format = MrtDepthDesc.Format;
		MrtDepthAttachment.LoadAction = ERHIRenderTargetLoadAction::Clear;
		MrtDepthAttachment.StoreAction = ERHIRenderTargetStoreAction::Store;
		MrtDepthAttachment.StencilLoadAction = ERHIRenderTargetLoadAction::Clear;
		MrtDepthAttachment.StencilStoreAction = ERHIRenderTargetStoreAction::Store;
		{
			auto StateDesc = MrtStencilInitializer.DepthStencilState->GetInitializer();
			StateDesc.bEnableTest = true;
			StateDesc.bEnableWrite = true;
			StateDesc.bEnableStencil = true;
			MrtStencilInitializer.DepthStencilState = Durin::RHICreateDepthStencilState(StateDesc);
		}
		{
			auto StateDesc = MrtStencilInitializer.BlendState->GetInitializer();
			StateDesc[1] = FRHIColorBlendState::StraightAlpha();
			MrtStencilInitializer.BlendState = Durin::RHICreateBlendState(StateDesc);
		}
		MrtStencilInitializer.BoundShaders.FragmentShader = MrtFragmentShader;
		FGraphicsPipelineStateRHIRef MrtStencilPipeline =
			GDynamicRHI->RHICreateGraphicsPipelineState(
				"RecoverableGraphicsPipeline_MrtStencil", MrtStencilInitializer);
		ASSERT_TRUE(MrtStencilPipeline);
		StatePipelines.push_back(MrtStencilPipeline);

		FGraphicsPipelineStateInitializer InvalidInitializer = Initializer;
		{
			auto StateDesc = InvalidInitializer.RasterizerState->GetInitializer();
			StateDesc.FrontFace = ERHIFrontFace::Count;
			InvalidInitializer.RasterizerState = Durin::RHICreateRasterizerState(StateDesc);
		}
		EXPECT_DEATH((void)(GDynamicRHI->RHICreateGraphicsPipelineState("InvalidGraphicsPipeline", InvalidInitializer)), "RHI terminal failure");
		const FRHIPipelineCacheStatistics CacheStatsAfterCreation =
			GDynamicRHI->RHIGetPipelineCacheStatistics();
		EXPECT_GE(CacheStatsAfterCreation.GraphicsPipelines.Hits,
			CacheStatsBefore.GraphicsPipelines.Hits + 1);
		EXPECT_EQ(CacheStatsAfterCreation.GraphicsPipelines.NativeCreations,
			CacheStatsBefore.GraphicsPipelines.NativeCreations + 8);
		EXPECT_EQ(CacheStatsAfterCreation.GraphicsPipelines.Occupancy,
			CacheStatsBefore.GraphicsPipelines.Occupancy + 8);

		FRHITextureCreateDesc RenderTargetDesc = FRHITextureCreateDesc::Create2D(
			"RecoverableFramebufferTexture", 8, 8, EPixelFormat::RGBA8_UNORM);
		RenderTargetDesc.Flags = ETextureCreateFlags::RenderTargetable
			| ETextureCreateFlags::ShaderResource;
		FTextureRHIRef RenderTarget =
			GDynamicRHI->RHICreateTexture(RHICmdList, RenderTargetDesc);
		ASSERT_TRUE(RenderTarget);
		FRHIRenderPassInfo PassInfo;
		PassInfo.RenderTargetLayout = RenderTargetLayout;
		PassInfo.ColorRenderTargets[0] = RenderTarget;
		PassInfo.ColorClearValues[0] = FClearValueBinding(0.0f, 0.0f, 0.0f, 1.0f);
		GCommandListExecutor.ExecuteSynchronousOperation(false, [&]() {
			auto* Context = GDynamicRHI->RHIGetDefaultContext();
			{
				const auto Infos = std::array{FRHITransitionInfo::Whole(RenderTarget.GetReference(),
				ERHIAccess::Discard, ERHIAccess::ColorAttachmentReadWrite)};
				Context->RHITransition(Infos);
				for (const auto& Info : Infos)
					Context->RHISetTrackedAccess(std::array{FRHITrackedAccessInfo{Info.GetResource(), Info.RequiredAfter, ERHIPipeline::Graphics}});
			}
			Context->RHIBeginRenderPass(PassInfo, "RecoveredFramebuffer");
			Context->RHIEndRenderPass();
		});
		auto DrawDescriptorArray = [&](bool& bFailed) {
			GCommandListExecutor.ExecuteSynchronousOperation(false, [&]() {
				auto* Context = GDynamicRHI->RHIGetDefaultContext();
				{
					const auto Infos = std::array{FRHITransitionInfo::Whole(RenderTarget.GetReference(),
					ERHIAccess::ColorAttachmentReadWrite, ERHIAccess::ColorAttachmentReadWrite)};
					Context->RHITransition(Infos);
					for (const auto& Info : Infos)
					Context->RHISetTrackedAccess(std::array{FRHITrackedAccessInfo{Info.GetResource(), Info.RequiredAfter, ERHIPipeline::Graphics}});
				}
				Context->RHIBeginRenderPass(PassInfo, "DescriptorArrayDraw");
				Context->RHISetGraphicsPipelineState(*Pipeline);
				Context->RHISetViewport(0.0f, 0.0f, 0.0f, 8.0f, 8.0f, 1.0f);
				FShaderResourceViewRHIRef TransientTextureView =
					RHICmdList.CreateShaderResourceView(Texture, FRHIViewDesc::CreateTextureSRV());
				check(TransientTextureView);
				std::array<FRHIShaderParameterResource, 1> TextureParameters{
					FRHIShaderParameterResource{.Resource = TransientTextureView.GetReference(),
						.SetIndex = 0, .BindingIndex = 0, .ArrayElement = 0,
						.Type = ERHIBindingType::Texture}};
				Context->RHISetShaderParameters(FragmentShader, TextureParameters);
				TransientTextureView = nullptr;
				std::array<FRHIShaderParameterResource, 2> SamplerParameters{
					FRHIShaderParameterResource{.Resource = Sampler.GetReference(),
						.SetIndex = 0, .BindingIndex = 1, .ArrayElement = 0,
						.Type = ERHIBindingType::Sampler},
					FRHIShaderParameterResource{.Resource = Sampler.GetReference(),
						.SetIndex = 0, .BindingIndex = 1, .ArrayElement = 1,
						.Type = ERHIBindingType::Sampler}};
				Context->RHISetShaderParameters(FragmentShader, SamplerParameters);
				try
				{
					Context->RHIDraw({.VertexCount = 3});
				}
				catch (...)
				{
					Context->RHIEndRenderPass();
					bFailed = true;
					return;
				}
				Context->RHIEndRenderPass();
			});
		};
		bool bDescriptorDrawFailed = false;
		DrawDescriptorArray(bDescriptorDrawFailed);
		EXPECT_FALSE(bDescriptorDrawFailed);
		GCommandListExecutor.ExecuteSynchronousOperation(false, [&]() {
			SubmitImmediateContextForTesting();
		});
		const FVulkanMemoryBaselineStatistics DescriptorBaseline =
			GetVulkanMemoryBaselineStatistics();
		EXPECT_GT(DescriptorBaseline.DescriptorPoolCount, 0u);
		EXPECT_GT(DescriptorBaseline.DescriptorPoolSetCapacity, 0u);
		EXPECT_GT(DescriptorBaseline.DescriptorPeakAllocatedSetCount, 0u);
		FRHITextureCreateDesc MrtColorDesc = FRHITextureCreateDesc::Create2D(
			"MrtStencilValidationColor", 8, 8, EPixelFormat::RGBA8_UNORM)
			.SetFlags(ETextureCreateFlags::RenderTargetable
				| ETextureCreateFlags::ShaderResource
				| ETextureCreateFlags::CPUReadback);
		FTextureRHIRef MrtColor0 =
			GDynamicRHI->RHICreateTexture(RHICmdList, MrtColorDesc);
		MrtColorDesc.DebugName = "MrtStencilValidationColor1";
		FTextureRHIRef MrtColor1 =
			GDynamicRHI->RHICreateTexture(RHICmdList, MrtColorDesc);
		FTextureRHIRef MrtDepth =
			GDynamicRHI->RHICreateTexture(RHICmdList, MrtDepthDesc);
		ASSERT_TRUE(MrtColor0 && MrtColor1 && MrtDepth);
		FRHIRenderPassInfo MrtPassInfo;
		MrtPassInfo.RenderTargetLayout = MrtStencilInitializer.RenderTargetLayout;
		MrtPassInfo.ColorRenderTargets[0] = MrtColor0;
		MrtPassInfo.ColorRenderTargets[1] = MrtColor1;
		MrtPassInfo.DepthStencilRenderTarget = MrtDepth;
		MrtPassInfo.ColorClearValues[0] = FClearValueBinding(0.0f, 0.0f, 0.0f, 1.0f);
		MrtPassInfo.ColorClearValues[1] = FClearValueBinding(0.0f, 0.0f, 0.0f, 1.0f);
		Durin::FByteBuffer MrtPixels;
		GCommandListExecutor.ExecuteSynchronousOperation(false, [&]() {
			auto* Context = GDynamicRHI->RHIGetDefaultContext();
			{
				const auto Infos = std::array{
				FRHITransitionInfo::Whole(MrtColor0.GetReference(), ERHIAccess::Discard, ERHIAccess::ColorAttachmentReadWrite),
				FRHITransitionInfo::Whole(MrtColor1.GetReference(), ERHIAccess::Discard, ERHIAccess::ColorAttachmentReadWrite),
				FRHITransitionInfo::Whole(MrtDepth.GetReference(), ERHIAccess::Discard, ERHIAccess::DepthStencilReadWrite)};
				Context->RHITransition(Infos);
				for (const auto& Info : Infos)
					Context->RHISetTrackedAccess(std::array{FRHITrackedAccessInfo{Info.GetResource(), Info.RequiredAfter, ERHIPipeline::Graphics}});
			}
			Context->RHIBeginRenderPass(MrtPassInfo, "MrtStencilDraw");
			Context->RHISetViewport(0.0f, 0.0f, 0.0f, 8.0f, 8.0f, 1.0f);
			Context->RHISetGraphicsPipelineState(*MrtStencilPipeline);
			Context->RHIDraw({.VertexCount = 3});
			Context->RHIEndRenderPass();
		});
		ASSERT_TRUE(GDynamicRHI->RHIReadTexture2D(
			RHICmdList, MrtColor0, 0, 0, MrtPixels));
		EXPECT_EQ(MrtPixels.size(), 8u * 8u * 4u);

		StatePipelines.clear();
		PositiveZeroPipeline = nullptr;
		NegativeZeroPipeline = nullptr;
		ChangedSameNamePipeline = nullptr;
		SameNamePipeline = nullptr;
		Pipeline = nullptr;
		FragmentShader = nullptr;
		MrtFragmentShader = nullptr;
		VertexShader = nullptr;
		RHIThreadLocalVertexDeclaration = nullptr;
		VertexDeclaration = nullptr;
		Sampler = nullptr;
		TextureView = nullptr;
		Texture = nullptr;
		RenderTarget = nullptr;
		MrtDepth = nullptr;
		MrtColor1 = nullptr;
		MrtColor0 = nullptr;
		Buffer = nullptr;
		RHICmdList.ImmediateFlush(EImmediateFlushType::FlushRHIThreadFlushResources);
		GDynamicRHI->RHIResetPipelineCacheStatistics();
		const FRHIPipelineCacheStatistics ResetCacheStats =
			GDynamicRHI->RHIGetPipelineCacheStatistics();
		EXPECT_EQ(ResetCacheStats.GraphicsPipelines.Hits, 0u);
		EXPECT_EQ(ResetCacheStats.GraphicsPipelines.NativeCreations, 0u);
		EXPECT_EQ(ResetCacheStats.GraphicsPipelines.Occupancy,
			CacheStatsAfterCreation.GraphicsPipelines.Occupancy);
	}
}
