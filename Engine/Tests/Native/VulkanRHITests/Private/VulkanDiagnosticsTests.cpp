#include "Logging/Logger.h"
#include "NativeRHIExecutionTestSupport.h"
#include "LogTestSupport.h"
#include "NativeTestSupport.h"
#include "RHITransition.h"
#include "VulkanIntegrationTestFixture.h"
#include "NativeGPUCompletion.h"
#include "NativeTestEnvironmentVariable.h"
#include "VulkanRHITestEnvironment.h"
#include "GPUProfiler.h"
#include "VulkanDynamicRHI.h"
#include "VulkanRHIPrivate.h"
#include "RHICommandList.h"
#include "RenderingThread.h"
#include <gtest/gtest.h>

namespace Durin::VulkanRHI
{
	using FVulkanDiagnosticsIntegrationTests = FVulkanIntegrationTest;

	TEST_F(FVulkanValidationTests, DebugMessengerRoutesBoundedMessagesToEngineLog)
	{
		auto& Logger = FLogger::Get();
		FLogSettings Settings;
		Settings.ConsoleLevel = ELogLevel::Fatal;
		Settings.PendingLogCapacity = 512;
		Settings.LogDirectory = (Testing::GetTestWorkDirectory() / "VulkanMessengerLogs").generic_string();
		ASSERT_TRUE(Logger.Initialize(Settings));
		struct FScopedLoggerShutdown
		{
			~FScopedLoggerShutdown() { FLogger::Get().Shutdown(); }
		} LoggerShutdown;

		Testing::RunOnRHIRenderingThreadForTests([] {
			GCommandListExecutor.ExecuteSynchronousOperation(false, [] {
				const auto Instance = static_cast<VkInstance>(GetDynamicRHI<IVulkanDynamicRHI>()->RHIGetVkInstance());
				const auto Submit = reinterpret_cast<PFN_vkSubmitDebugUtilsMessageEXT>(
					vkGetInstanceProcAddr(Instance, "vkSubmitDebugUtilsMessageEXT"));
				ASSERT_NE(Submit, nullptr);
				VkDebugUtilsMessengerCallbackDataEXT Data{};
				Data.sType = VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CALLBACK_DATA_EXT;
				Data.pMessage = "messenger info";
				Submit(Instance, VK_DEBUG_UTILS_MESSAGE_SEVERITY_INFO_BIT_EXT,
					VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT, &Data);
				Data.pMessage = "messenger warning";
				Submit(Instance, VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT,
					VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT, &Data);
				const std::string Oversized(4097, 'x');
				Data.pMessage = Oversized.c_str();
				Submit(Instance, VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT,
					VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT, &Data);
			});
		});
		ASSERT_TRUE(Testing::WaitForLogDispatch());
		const auto Records = Logger.DrainPendingLogs().Records;
		auto ExpectMessage = [&](ELogLevel Level, const std::string& Text) {
			const auto It = std::ranges::find(Records, "Vulkan diagnostic: " + Text, &FLogRecord::Message);
			ASSERT_NE(It, Records.end());
			EXPECT_EQ(It->Level, Level);
		};
		ExpectMessage(ELogLevel::Trace, "messenger info");
		ExpectMessage(ELogLevel::Warn, "messenger warning");
		ExpectMessage(ELogLevel::Error, std::string(4096, 'x'));
	}

	TEST_F(FVulkanValidationTests,
		PublicBufferNamingAndNestedBreadcrumbsRemainBalanced)
	{
		::Durin::Testing::RunOnRHIRenderingThreadForTests([&] {
			FRHICommandListImmediate& Immediate = FRHICommandListImmediate::Get();
			FBufferRHIRef Buffer = GDynamicRHI->RHICreateBuffer(
				Immediate, FRHIBufferCreateDesc::Create(
					"Stage2NamedBuffer", 256, 16,
					EBufferUsageFlags::VertexBuffer | EBufferUsageFlags::Static));
			ASSERT_TRUE(Buffer);
			std::string Outer = "Stage2Outer";
			Immediate.BeginBreadcrumb(Outer);
			Outer = "MutatedAfterRecording";
			Immediate.BeginBreadcrumb("Stage2Inner");
			Immediate.EndBreadcrumb();
			Immediate.EndBreadcrumb();
			Immediate.ImmediateFlush(EImmediateFlushType::FlushRHIThread,
				ERHISubmitFlags::SubmitToGPU);
			Immediate.BeginBreadcrumb(RHIBreadcrumb<"Native", "{}.Outer{}">(std::string("Native"), 1));
		Immediate.BeginBreadcrumb("NativeInner");
		Immediate.ImmediateFlush(EImmediateFlushType::FlushRHIThread, ERHISubmitFlags::SubmitToGPU);
		Immediate.EndBreadcrumb();
		Immediate.EndBreadcrumb();
		Immediate.ImmediateFlush(EImmediateFlushType::FlushRHIThread, ERHISubmitFlags::SubmitToGPU);

			FRHITextureCreateDesc RenderTargetDesc = FRHITextureCreateDesc::Create2D(
				"Stage2RegionRenderTarget", 4, 4, EPixelFormat::RGBA8_UNORM);
			RenderTargetDesc.Flags = ETextureCreateFlags::RenderTargetable;
			FTextureRHIRef RenderTarget =
				GDynamicRHI->RHICreateTexture(Immediate, RenderTargetDesc);
			ASSERT_TRUE(RenderTarget);
			FRHIRenderPassInfo PassInfo;
			PassInfo.RenderTargetLayout.NumColorRenderTargets = 1;
			auto& Attachment =
				PassInfo.RenderTargetLayout.ColorAttachments[0].RenderTarget;
			Attachment.Format = EPixelFormat::RGBA8_UNORM;
			Attachment.LoadAction = ERHIRenderTargetLoadAction::Clear;
			Attachment.StoreAction = ERHIRenderTargetStoreAction::Store;
			PassInfo.ColorRenderTargets[0] = RenderTarget;
			Immediate.SwitchPipeline(ERHIPipeline::Graphics);
			Immediate.BeginBreadcrumb("Stage2OutsidePass");
			Immediate.Transition({PassInfo.ColorRenderTargets[0],
				ERHIAccess::Discard, ERHIAccess::ColorAttachmentReadWrite});
			Immediate.BeginRenderPass(PassInfo, "Stage2RenderPass_42");
			Immediate.EndBreadcrumb();
			Immediate.BeginBreadcrumb("Stage2InsidePass");
			Immediate.EndRenderPass();
			Immediate.ImmediateFlush(EImmediateFlushType::FlushRHIThread, ERHISubmitFlags::SubmitToGPU);
			Immediate.EndBreadcrumb();
			Immediate.ImmediateFlush(EImmediateFlushType::FlushRHIThread, ERHISubmitFlags::SubmitToGPU);

			Buffer = nullptr;
			RenderTarget = nullptr;
			Immediate.ImmediateFlush(
				EImmediateFlushType::FlushRHIThreadFlushResources);
		});
	}

	TEST_F(FVulkanDiagnosticsIntegrationTests,
		PublicTimingQueriesResolveAfterSubmission)
	{
		struct FRestoreSampling
		{
			bool Previous = IsRHIGPUTimingSamplingEnabled();
			~FRestoreSampling() { SetRHIGPUTimingSamplingEnabled(Previous); }
		} RestoreSampling;
		SetRHIGPUTimingSamplingEnabled(false);
		for (const char* Mode : {"inline", "threaded"})
		{
			SCOPED_TRACE(Mode);
			Testing::FScopedRHIEnvironment Environment(ResolveRHIExecutionMode(Mode));
			EXPECT_TRUE(GDynamicRHI->RHIGetCapabilities()->bSupportsGPUTimestamps);
			EXPECT_FALSE(ShouldSampleRHIGPUTiming());
			SetRHIGPUTimingSamplingEnabled(true);
			EXPECT_TRUE(ShouldSampleRHIGPUTiming());
			SetRHIGPUTimingSamplingEnabled(false);
			::Durin::Testing::RunOnRHIRenderingThreadForTests([&] {
				FRHICommandListImmediate& Immediate = FRHICommandListImmediate::Get();
				FGPUTimingQueryRHIRef Query =
					GDynamicRHI->RHICreateGPUTimingQuery();
				ASSERT_TRUE(Query);
				EXPECT_EQ(GDynamicRHI->RHIGetGPUTimingResult(Query).State,
					ERHIGPUTimingResultState::Invalid);

				const auto Desc = FRHIBufferCreateDesc::Create(
					"Stage3TimingBuffer", 4096, 4,
					EBufferUsageFlags::SourceCopy | EBufferUsageFlags::DestinationCopy);
				FBufferRHIRef Source = GDynamicRHI->RHICreateBuffer(Immediate, Desc);
				FBufferRHIRef Destination = GDynamicRHI->RHICreateBuffer(Immediate, Desc);
				ASSERT_TRUE(Source && Destination);
				const auto Transfer = Immediate.BeginGPUSubmission({.Queue = GDynamicRHI->RHIGetQueueCapabilities().Graphics});
				Immediate.BeginBreadcrumb("Query", Query);
				EXPECT_EQ(Query->GetResult().State, ERHIGPUTimingResultState::Pending);
				Immediate.Transition(std::array{
					FRHITransitionInfo{Source, ERHIAccess::Discard, ERHIAccess::TransferRead},
					FRHITransitionInfo{Destination, ERHIAccess::Discard, ERHIAccess::TransferWrite}});
				Immediate.CopyBuffer(Source, Destination,
					std::array{FRHIBufferCopyRegion{0, 0, 4096}});
				Immediate.EndBreadcrumb();
				Immediate.EndGPUSubmission();
				Immediate.ImmediateFlush(EImmediateFlushType::FlushRHIThread,
					ERHISubmitFlags::SubmitToGPU);
				EXPECT_NE(GDynamicRHI->RHIGetGPUTimingResult(Query).State,
					ERHIGPUTimingResultState::Invalid);

				ASSERT_EQ(Testing::WaitForGPUCompletion(Transfer), ERHIGPUWaitResult::Complete);
				auto Result = GDynamicRHI->RHIGetGPUTimingResult(Query);
				EXPECT_EQ(Result.State, ERHIGPUTimingResultState::Ready);
				EXPECT_GT(Result.DurationNanoseconds, 0u);
				FRHITextureCreateDesc RenderTargetDesc =
					FRHITextureCreateDesc::Create2D(
						"Stage3TimingRenderTarget", 16, 16, EPixelFormat::RGBA8_UNORM);
				RenderTargetDesc.Flags = ETextureCreateFlags::RenderTargetable;
				FTextureRHIRef RenderTarget =
					GDynamicRHI->RHICreateTexture(Immediate, RenderTargetDesc);
				ASSERT_TRUE(RenderTarget);
				FRHIRenderPassInfo PassInfo;
				PassInfo.RenderTargetLayout.NumColorRenderTargets = 1;
				auto& Attachment =
					PassInfo.RenderTargetLayout.ColorAttachments[0].RenderTarget;
				Attachment.Format = EPixelFormat::RGBA8_UNORM;
				Attachment.LoadAction = ERHIRenderTargetLoadAction::Clear;
				Attachment.StoreAction = ERHIRenderTargetStoreAction::Store;
				PassInfo.ColorRenderTargets[0] = RenderTarget;
				Immediate.SwitchPipeline(ERHIPipeline::Graphics);
				const auto Graphics = Immediate.BeginGPUSubmission({.Queue = GDynamicRHI->RHIGetQueueCapabilities().Graphics});
				Immediate.BeginBreadcrumb("Query", Query);
				Immediate.Transition({PassInfo.ColorRenderTargets[0],
					ERHIAccess::Discard, ERHIAccess::ColorAttachmentReadWrite});
				Immediate.BeginRenderPass(PassInfo, "Stage3TimedGraphicsPass");
				Immediate.EndRenderPass();
				Immediate.EndBreadcrumb();
				Immediate.EndGPUSubmission();
				Immediate.ImmediateFlush(EImmediateFlushType::FlushRHIThread,
					ERHISubmitFlags::SubmitToGPU);
				EXPECT_NE(GDynamicRHI->RHIGetGPUTimingResult(Query).State,
					ERHIGPUTimingResultState::Invalid);
				ASSERT_EQ(Testing::WaitForGPUCompletion(Graphics), ERHIGPUWaitResult::Complete);
				Result = GDynamicRHI->RHIGetGPUTimingResult(Query);
				EXPECT_EQ(Result.State, ERHIGPUTimingResultState::Ready);
				EXPECT_GT(Result.DurationNanoseconds, 0u);

				Query = nullptr;
				Source = nullptr;
				Destination = nullptr;
				RenderTarget = nullptr;
				Immediate.ImmediateFlush(
					EImmediateFlushType::FlushRHIThreadFlushResources);

				FGPUTimingQueryRHIRef Orphaned =
					GDynamicRHI->RHICreateGPUTimingQuery();
				ASSERT_TRUE(Orphaned);
				Immediate.BeginBreadcrumb("Orphaned", Orphaned);
				Immediate.EndBreadcrumb();
				// Replay without submitting, then drop the caller's last reference.
				// The Vulkan context must own the recorded interval until submission.
				Immediate.ImmediateFlush(EImmediateFlushType::FlushRHIThread);
				Orphaned = nullptr;
				Immediate.ImmediateFlush(EImmediateFlushType::FlushRHIThreadFlushResources);
				const auto Done = Immediate.BeginGPUSubmission({.Queue = GDynamicRHI->RHIGetQueueCapabilities().Graphics});
				Immediate.EndGPUSubmission();
				Immediate.GetExecutor().SubmitFence(ERHISubmitFlags::SubmitToGPU).Wait();
				EXPECT_EQ(Testing::WaitForGPUCompletion(Done), ERHIGPUWaitResult::Complete);
				Immediate.ImmediateFlush(
					EImmediateFlushType::FlushRHIThreadFlushResources);
			});
		}
	}

	TEST_F(FVulkanDiagnosticsIntegrationTests, TimingQueriesResolveAcrossPagesAndAfterRelease)
	{
		Testing::FScopedRHIEnvironment Environment(ERHIExecutionMode::Threaded);
		::Durin::Testing::RunOnRHIRenderingThreadForTests([&] {
			auto& Commands = FRHICommandListImmediate::Get();
			for (int Round = 0; Round < 2; ++Round)
			{
				SCOPED_TRACE(Round);
				std::array<FGPUTimingQueryRHIRef, 129> Queries;
				for (auto& Query : Queries)
				{
					Query = GDynamicRHI->RHICreateGPUTimingQuery();
					ASSERT_TRUE(Query);
				}

				const auto Done = Commands.BeginGPUSubmission({.Queue = GDynamicRHI->RHIGetQueueCapabilities().Graphics});
				for (const auto& Query : Queries)
				{
					Commands.BeginBreadcrumb("Query", Query);
					Commands.EndBreadcrumb();
				}
				Commands.EndGPUSubmission();
				Commands.GetExecutor().SubmitFence(ERHISubmitFlags::SubmitToGPU).Wait();
				ASSERT_EQ(Testing::WaitForGPUCompletion(Done), ERHIGPUWaitResult::Complete);
				std::array<FRHIGPUInterval, 129> Intervals;
				const auto State = FRHIGPUProfiler::ResolveTimeline(Queries, Intervals);
				if (State != ERHIGPUTimingResultState::Unsupported)
				{
					ASSERT_EQ(State, ERHIGPUTimingResultState::Ready);
					EXPECT_EQ(Intervals.front().BeginNanoseconds, 0u);
					for (const auto& Interval : Intervals)
					{
						EXPECT_EQ(Interval.Queue, GDynamicRHI->RHIGetQueueCapabilities().Graphics);
						EXPECT_LE(Interval.BeginNanoseconds, Interval.EndNanoseconds);
					}
				}
				for (auto& Query : Queries)
				{
					EXPECT_EQ(Query->GetResult().State, ERHIGPUTimingResultState::Ready);
					Query = nullptr;
				}
				Commands.ImmediateFlush(EImmediateFlushType::FlushRHIThreadFlushResources);
			}
		});
	}

	TEST_F(FVulkanDiagnosticsIntegrationTests,
		DisabledValidationPreservesCapabilitiesAndOptionalRegionsAcrossModes)
	{
		const std::array Modes{"inline", "threaded"};
		ASSERT_TRUE(ValidationConfig.Set("off"));
		for (size_t Index = 0; Index < Modes.size(); ++Index)
		{
			SCOPED_TRACE(Modes[Index]);
			Testing::FScopedRHIEnvironment Environment(ResolveRHIExecutionMode(Modes[Index]));
			::Durin::Testing::RunOnRHIRenderingThreadForTests([&] {
				FGPUTimingQueryRHIRef Query = GDynamicRHI->RHICreateGPUTimingQuery();
				ASSERT_TRUE(Query);
				Query = nullptr;
				FRHICommandListImmediate::Get().ImmediateFlush(
					EImmediateFlushType::FlushRHIThreadFlushResources);

				auto& Immediate = FRHICommandListImmediate::Get();
				Immediate.EndBreadcrumb(); // Malformed metadata cannot poison dispatch.
				Immediate.BeginBreadcrumb({});
				Immediate.BeginBreadcrumb(std::string(254, 'x') + "\xc3\xa9");
				for (uint32 Index = 0; Index < 80; ++Index) Immediate.BeginBreadcrumb("Deep");
				Immediate.ImmediateFlush(EImmediateFlushType::FlushRHIThread, ERHISubmitFlags::SubmitToGPU);
				for (uint32 Index = 0; Index < 82; ++Index) Immediate.EndBreadcrumb();
				Immediate.ImmediateFlush(EImmediateFlushType::FlushRHIThread, ERHISubmitFlags::SubmitToGPU);
			});
		}
	}
}

TEST(VulkanPipelineFailureTests, OnlyRecognizedShaderRejectionIsCompilationFailure)
{
	using namespace Durin::VulkanRHI;
	EXPECT_TRUE(IsVulkanPipelineCompilationFailure(vk::Result::eErrorInvalidShaderNV));
	EXPECT_FALSE(IsVulkanPipelineCompilationFailure(vk::Result::eErrorOutOfDeviceMemory));
	EXPECT_FALSE(IsVulkanPipelineCompilationFailure(vk::Result::eErrorOutOfHostMemory));
	EXPECT_FALSE(IsVulkanPipelineCompilationFailure(vk::Result::eErrorDeviceLost));
	EXPECT_FALSE(IsVulkanPipelineCompilationFailure(vk::Result::eErrorUnknown));
}
