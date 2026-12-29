#include "Shader/Shader.h"
#include "NativeRenderingThreadEnvironment.h"
#include "NativeRHIExecutionTestSupport.h"
#include "RHITransition.h"
#include "ShaderCore.h"
#include "VulkanIntegrationTestFixture.h"
#include "VulkanRHITestEnvironment.h"
#include "RHIGPUReadback.h"
#include "Logging/Logger.h"
#include "RHICommandList.h"
#include "RenderingThread.h"
#include "SlangShaderCompiler.h"
#include "DynamicRHI.h"
#include "RHIThread.h"
#include "Application/GenericApplication.h"
#include "ApplicationCoreGlobals.h"
#include "Window/GenericWindow.h"
#include "Window/GenericWindowDefinition.h"
#include <gtest/gtest.h>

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
				RHI.emplace(Mode, ERHIInitializationMode::Windowed);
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

	TEST_F(FVulkanInlineViewportTests, SuccessivePresentsAdvanceTheViewportSerialAcrossResize)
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
			for (uint64 Frame = 0; Frame < 4; ++Frame)
			{
				if (Frame == 3) GDynamicRHI->RHIResizeViewport(Viewport, 96, 80, false);
				Commands.GetExecutor().SubmitBeginFrame();
				Commands.BeginDrawingViewport(Viewport, nullptr);
				auto Buffer = Viewport->GetBackBuffer(Commands);
				ASSERT_TRUE(Buffer);
				Commands.Transition({Buffer.GetReference(), ERHIAccess::Discard, ERHIAccess::Present});
				Commands.EndDrawingViewport(Viewport, true, false);
				Commands.GetExecutor().SubmitEndFrame();
				Commands.ImmediateFlush(EImmediateFlushType::FlushRHIThread);
				ASSERT_EQ(Viewport->GetPresentationSerial(), Frame + 1);
				EXPECT_NE(Viewport->GetPresentMode(), EViewportPresentMode::Unavailable);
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
				auto BackBuffer = Viewport->GetBackBuffer(Commands);
				ASSERT_TRUE(BackBuffer);
				EXPECT_EQ(Viewport->GetBackBuffer(Commands), BackBuffer);
				const auto Desc = MakeDefaultTextureViewDesc(*BackBuffer, ERHITextureViewUsage::ColorAttachment);
				EXPECT_TRUE(IsTextureViewDescValid(BackBuffer, Desc));
				FRHIRenderPassInfo Pass;
				Pass.RenderTargetLayout.NumColorRenderTargets = 1;
				auto& Attachment = Pass.RenderTargetLayout.ColorAttachments[0].RenderTarget;
				Attachment.Format = BackBuffer->GetFormat();
				Pass.ColorRenderTargets[0] = BackBuffer;
				Pass.ColorRenderTargetRanges[0] = Desc.Range;
				Pass.ColorClearValues[0] = FClearValueBinding(0.f, 0.f, 0.f, 1.f);
				Commands.Transition({BackBuffer.GetReference(),
					ERHIAccess::Discard, ERHIAccess::ColorAttachmentReadWrite});
				Commands.BeginRenderPass(Pass, "ResizedBackBuffer");
				Commands.EndRenderPass();
				Commands.Transition({BackBuffer.GetReference(),
					ERHIAccess::ColorAttachmentReadWrite, ERHIAccess::Present});
				Commands.ImmediateFlush(EImmediateFlushType::FlushRHIThread);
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

	TEST_F(FVulkanViewportSubmissionTests, PresentWithoutAcquireKeepsViewportAvailable)
	{
		const auto Window = FVulkanTestApplication::MakeTestWindow();
		ASSERT_TRUE(Window);
		Application->Register(Window);
		const FRHIPresentationTarget Target{.PlatformTarget = Window->GetPresentationTarget()};
		auto Viewport = GDynamicRHI->RHICreateViewport({.PresentationTarget = Target, .SizeX = 64, .SizeY = 64});
		ASSERT_TRUE(Viewport);
		auto& Commands = FRHICommandListImmediate::Get();
		Commands.SwitchPipeline(ERHIPipeline::Graphics);
		Commands.BeginDrawingViewport(Viewport, nullptr);
		Commands.EndDrawingViewport(Viewport, true, false);
		Commands.ImmediateFlush(EImmediateFlushType::FlushRHIThread);
		EXPECT_NE(Viewport->GetPresentMode(), EViewportPresentMode::Unavailable);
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
		Second = nullptr;
		auto& Commands = FRHICommandListImmediate::Get();
		Commands.ImmediateFlush(EImmediateFlushType::FlushRHIThreadFlushResources);
		EXPECT_NE(First->GetPresentMode(), EViewportPresentMode::Unavailable);
	}

	TEST_F(FVulkanInlineResourceTests, DiscardWritesPreserveEarlierCopiesAndNeighboringBuffers)
	{
		::Durin::Testing::RunOnRHIRenderingThreadForTests([&] {
			auto& Commands = FRHICommandListImmediate::Get();
			Commands.SwitchPipeline(ERHIPipeline::Graphics);
			auto Desc = FRHIBufferCreateDesc::CreateVertex("DiscardWrites", 256);
			Desc.Usage |= EBufferUsageFlags::Dynamic | EBufferUsageFlags::CPUWriteDiscard | EBufferUsageFlags::SourceCopy;
			auto First = GDynamicRHI->RHICreateBuffer(Commands, Desc);
			auto Second = GDynamicRHI->RHICreateBuffer(Commands, Desc);
			ASSERT_TRUE(First && Second);
			for (const auto& Buffer : {Second, First})
			{
				auto* Bytes = static_cast<std::byte*>(Commands.LockBuffer(Buffer, 0, 16, EResourceLockMode::WriteOnlyDiscard));
				std::memset(Bytes, 7, 16);
				Commands.UnlockBuffer(Buffer);
				Commands.Transition({Buffer, ERHIAccess::Discard, ERHIAccess::VertexBufferRead});
			}
			Commands.BindVertexBuffer(0, First, 0);
			const std::array Patch{std::byte{9}};
			Commands.WriteBuffer(First, 32, Patch);
			Commands.Transition({First, ERHIAccess::TransferWrite, ERHIAccess::TransferRead});
			FRHIGPUBufferReadback Patched, Neighbor;
			Patched.EnqueueCopy(Commands, First, 36);
			std::array<FRHIGPUBufferReadback, 2> Renamed;
			uint32 Index = 0;
			for (int Value : {11, 13})
			{
				std::memset(Commands.LockBuffer(First, 0, 16, EResourceLockMode::WriteOnlyDiscard), Value, 16);
				Commands.UnlockBuffer(First);
				Commands.Transition({First, ERHIAccess::TransferWrite, ERHIAccess::TransferRead});
				Renamed[Index++].EnqueueCopy(Commands, First, 16);
			}
			Commands.BindVertexBuffer(0, nullptr, 0);
			Commands.Transition({Second, ERHIAccess::VertexBufferRead, ERHIAccess::TransferRead});
			Neighbor.EnqueueCopy(Commands, Second, 16);
			ASSERT_TRUE(Patched.Wait(Commands));
			const auto* Data = static_cast<const std::byte*>(Patched.Lock(36));
			ASSERT_TRUE(Data);
			EXPECT_EQ(Data[0], std::byte{7});
			EXPECT_EQ(Data[15], std::byte{7});
			EXPECT_EQ(Data[32], std::byte{9});
			Patched.Unlock();
			auto Check = [&](FRHIGPUBufferReadback& Copy, std::byte Expected) {
				ASSERT_TRUE(Copy.Wait(Commands));
				const auto* Bytes = static_cast<const std::byte*>(Copy.Lock(16));
				ASSERT_TRUE(Bytes);
				EXPECT_TRUE(std::all_of(Bytes, Bytes + 16, [Expected](std::byte Value) { return Value == Expected; }));
				Copy.Unlock();
			};
			Check(Renamed[0], std::byte{11});
			Check(Renamed[1], std::byte{13});
			Check(Neighbor, std::byte{7});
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
			Testing::FScopedRHIEnvironment Environment(ResolveRHIExecutionMode(Mode));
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
				const auto& Shader = Compiled.CompiledShaders[0].GetShaderCode();
				auto ShaderDesc = Shader;
				const std::array<std::function<TRefCountPtr<FRHIResource>()>, 6> Factories{
					[&] { return GDynamicRHI->RHICreateShader(ShaderDesc); },
					[&] { return GDynamicRHI->RHICreateSampler({}); },
					[&] { return GDynamicRHI->RHICreateBuffer(Commands, BufferDesc); },
					[&] { return GDynamicRHI->RHICreateTexture(Commands, TextureDesc); },
					[&] { return Commands.CreateShaderResourceView(Buffer, BufferViewDesc); },
					[&] { return Commands.CreateShaderResourceView(Texture, TextureViewDesc); }};
				Commands.ImmediateFlush(EImmediateFlushType::FlushRHIThreadFlushResources);
				std::promise<void> Entered, Release;
				auto EnteredFuture = Entered.get_future();
				auto Released = Release.get_future().share();
				if (GRHIThread)
				{
					Commands.EnqueueLambda([&] { Entered.set_value(); Released.wait(); });
					GCommandListExecutor.Submit(ERHISubmitFlags::None);
					EXPECT_EQ(EnteredFuture.wait_for(std::chrono::seconds(5)), std::future_status::ready);
				}
				const auto Before = GCommandListExecutor.GetLastSubmittedSerial();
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
				EXPECT_EQ(GCommandListExecutor.GetLastSubmittedSerial(), Before);
				Commands.ImmediateFlush(EImmediateFlushType::FlushRHIThreadFlushResources);
				Buffer = nullptr; Texture = nullptr;
			});
		}
	}

	TEST_F(FVulkanResourceIntegrationTests, VertexDeclarationsDoNotDependOnReplay)
	{
		for (const char* Mode : {"inline", "threaded"})
		{
			Testing::FScopedRHIEnvironment Environment(ResolveRHIExecutionMode(Mode));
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
					});
					GCommandListExecutor.Submit(ERHISubmitFlags::None);
					HeldFence = GCommandListExecutor.CreateFence();
					EXPECT_EQ(StartedFuture.wait_for(std::chrono::seconds(5)), std::future_status::ready);
				}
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
		Testing::FScopedRHIEnvironment Environment(ERHIExecutionMode::Threaded);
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
		const FShaderCompilerResult CompileOutput =
			Compiler.Compile(ShaderPath.string(), CompileOptions);
		ASSERT_TRUE(CompileOutput) << FormatShaderCompilerErrors(CompileOutput.Errors);
		ASSERT_EQ(CompileOutput.CompiledShaders.size(), 3u);

		auto VertexShader = GDynamicRHI->RHICreateShader(CompileOutput.CompiledShaders[0].GetShaderCode());
		auto FragmentShader = GDynamicRHI->RHICreateShader(CompileOutput.CompiledShaders[1].GetShaderCode());
		auto MrtFragmentShader = GDynamicRHI->RHICreateShader(CompileOutput.CompiledShaders[2].GetShaderCode());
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
		RHICmdList.SwitchPipeline(ERHIPipeline::Graphics);
		RHICmdList.Transition({RenderTarget, ERHIAccess::Discard, ERHIAccess::ColorAttachmentReadWrite});
		RHICmdList.BeginRenderPass(PassInfo, "RecoveredFramebuffer");
		RHICmdList.EndRenderPass();
		RHICmdList.Transition({RenderTarget, ERHIAccess::ColorAttachmentReadWrite, ERHIAccess::ColorAttachmentReadWrite});
		RHICmdList.BeginRenderPass(PassInfo, "DescriptorArrayDraw");
		RHICmdList.SetGraphicsPipelineState(*Pipeline);
		RHICmdList.SetViewport(0.0f, 0.0f, 0.0f, 8.0f, 8.0f, 1.0f);
		FShaderResourceViewRHIRef TransientTextureView =
			RHICmdList.CreateShaderResourceView(Texture, FRHIViewDesc::CreateTextureSRV());
		ASSERT_TRUE(TransientTextureView);
		std::array<FRHIShaderParameterResource, 1> TextureParameters{
			FRHIShaderParameterResource{.Resource = TransientTextureView.GetReference(),
				.SetIndex = 0, .BindingIndex = 0, .ArrayElement = 0,
				.Type = ERHIBindingType::Texture}};
		RHICmdList.SetShaderParameters(FragmentShader, TextureParameters);
		TransientTextureView = nullptr;
		std::array<FRHIShaderParameterResource, 2> SamplerParameters{
			FRHIShaderParameterResource{.Resource = Sampler.GetReference(),
				.SetIndex = 0, .BindingIndex = 1, .ArrayElement = 0,
				.Type = ERHIBindingType::Sampler},
			FRHIShaderParameterResource{.Resource = Sampler.GetReference(),
				.SetIndex = 0, .BindingIndex = 1, .ArrayElement = 1,
				.Type = ERHIBindingType::Sampler}};
		RHICmdList.SetShaderParameters(FragmentShader, SamplerParameters);
		RHICmdList.Draw({.VertexCount = 3});
		RHICmdList.EndRenderPass();
		RHICmdList.GetExecutor().SubmitFence(ERHISubmitFlags::SubmitToGPU).Wait();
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
		RHICmdList.Transition(std::array{
			FRHITransitionInfo::Whole(MrtColor0.GetReference(), ERHIAccess::Discard, ERHIAccess::ColorAttachmentReadWrite),
			FRHITransitionInfo::Whole(MrtColor1.GetReference(), ERHIAccess::Discard, ERHIAccess::ColorAttachmentReadWrite),
			FRHITransitionInfo::Whole(MrtDepth.GetReference(), ERHIAccess::Discard, ERHIAccess::DepthStencilReadWrite)});
		RHICmdList.BeginRenderPass(MrtPassInfo, "MrtStencilDraw");
		RHICmdList.SetViewport(0.0f, 0.0f, 0.0f, 8.0f, 8.0f, 1.0f);
		RHICmdList.SetGraphicsPipelineState(*MrtStencilPipeline);
		RHICmdList.Draw({.VertexCount = 3});
		RHICmdList.EndRenderPass();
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
	}
}
