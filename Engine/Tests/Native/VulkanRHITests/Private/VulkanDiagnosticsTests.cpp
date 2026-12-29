#include "Logging/Logger.h"
#include "NativeRHIExecutionTestSupport.h"
#include "LogTestSupport.h"
#include "NativeTestSupport.h"
#include "RHITransition.h"
#include "VulkanIntegrationTestFixture.h"
#include "VulkanTestSupport.h"
#include "NativeTestEnvironmentVariable.h"
#include "VulkanRHITestEnvironment.h"
#include "VulkanDynamicRHI.h"
#include "VulkanDiagnostics.h"
#include "VulkanGPUTiming.h"
#include "VulkanContext.h"
#include "VulkanBuffer.h"
#include "VulkanDevice.h"
#include "VulkanRHIPrivate.h"
#include "RHICommandList.h"
#include "RenderingThread.h"
#include <gtest/gtest.h>

namespace Durin::VulkanRHI
{
	using FVulkanDiagnosticsIntegrationTests = FVulkanIntegrationTest;

	namespace
	{
		auto ReadDiagnosticSnapshot() -> FRHIDiagnosticSnapshot
		{
			FRHIDiagnosticSnapshot Snapshot;
			GCommandListExecutor.ExecuteSynchronousOperation(false, [&] {
				Snapshot = GDynamicRHI->RHIGetDiagnosticSnapshot();
			});
			return Snapshot;
		}
	}

	TEST(FVulkanDebugUtilsTests, UnavailableNamingDoesNotEvaluateNameFactories)
	{
		FVulkanDebugUtils DebugUtils;
		bool bEvaluated = false;
		auto MakeName = [&]() -> std::string {
			bEvaluated = true;
			return "UnavailableBuffer";
		};
		DebugUtils.NameObjectLazy(vk::Buffer{}, MakeName);
		DebugUtils.NameObjectLazy(vk::Buffer(reinterpret_cast<VkBuffer>(uintptr_t{1})), MakeName);
		EXPECT_FALSE(bEvaluated);
	}

	TEST(FVulkanDebugUtilsTests, UnavailableLabelsAreSkipped)
	{
		FVulkanDebugUtils DebugUtils;
		const auto CommandBuffer = vk::CommandBuffer(
			reinterpret_cast<VkCommandBuffer>(uintptr_t{1}));
		DebugUtils.InsertNameLabel(CommandBuffer, FName{});
		DebugUtils.InsertNameLabel(CommandBuffer, FName("Pass_42"));
		EXPECT_FALSE(DebugUtils.BeginLabel(CommandBuffer, "Region"));
	}

	TEST(FVulkanGPUTimingTests, ConvertsMaskedWrappedAndFractionalDurations)
	{
		bool bOverflow = false;
		EXPECT_EQ(ConvertVulkanTimestampDuration(
			100, 125, 32, 1.0, bOverflow), 25u);
		EXPECT_FALSE(bOverflow);
		EXPECT_EQ(ConvertVulkanTimestampDuration(
			0xfffffff0u, 0x10u, 32, 1.0, bOverflow), 32u);
		EXPECT_FALSE(bOverflow);
		EXPECT_EQ(ConvertVulkanTimestampDuration(
			3, 8, 36, 52.083333, bOverflow), 260u);
		EXPECT_FALSE(bOverflow);
		EXPECT_EQ(ConvertVulkanTimestampDuration(
			0, std::numeric_limits<uint64>::max(), 64, 2.0, bOverflow),
			std::numeric_limits<uint64>::max());
		EXPECT_TRUE(bOverflow);
		EXPECT_EQ(ConvertVulkanTimestampDuration(0, 1, 0, 1.0, bOverflow), 0u);
		EXPECT_EQ(ConvertVulkanTimestampDuration(0, 1, 64, 0.0, bOverflow), 0u);
	}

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

	TEST_F(FVulkanDiagnosticsIntegrationTests, OptionalDiagnosticsFollowValidationPolicy)
	{
		for (const std::string_view Policy : {"", "off", "on", "auto"})
		{
			SCOPED_TRACE(Policy);
			ASSERT_TRUE(ValidationConfig.Set(Policy));
			Testing::FScopedRHIEnvironment Environment(ERHIExecutionMode::Threaded);
			::Durin::Testing::RunOnRHIRenderingThreadForTests([&] {
				const auto& Availability = Durin::GetDynamicRHI<FVulkanDynamicRHI>()->GetDiagnosticAvailability();
				const bool Requested = Policy == "on" && !DURIN_BUILD_SHIPPING;
				EXPECT_EQ(Availability.bRequested, Requested);
				EXPECT_EQ(Availability.bDebugUtilsActive, Requested && Availability.bDebugUtilsSupported);
				EXPECT_EQ(Availability.bMessengerActive, Availability.bDebugUtilsActive);
			});
		}
	}

	TEST_F(FVulkanValidationTests,
		PublicBufferNamingAndNestedDiagnosticRegionsRemainBalanced)
	{
		::Durin::Testing::RunOnRHIRenderingThreadForTests([&] {
			FRHICommandListImmediate& Immediate = FRHICommandListImmediate::Get();
			FBufferRHIRef Buffer = GDynamicRHI->RHICreateBuffer(
				Immediate, FRHIBufferCreateDesc::Create(
					"Stage2NamedBuffer", 256, 16,
					EBufferUsageFlags::VertexBuffer | EBufferUsageFlags::Static));
			ASSERT_TRUE(Buffer);
			std::string Utf8BoundaryName(254, 'a');
			Utf8BoundaryName += "\xc3\xa9";
			auto* VulkanRHI = Durin::GetDynamicRHI<FVulkanDynamicRHI>();
			VulkanRHI->GetDebugUtils().NameObject(
				static_cast<FVulkanBuffer*>(Buffer.GetReference())->GetHandle(),
				Utf8BoundaryName);
			std::string Outer = "Stage2Outer";
			Immediate.BeginDiagnosticRegion(Outer);
			Outer = "MutatedAfterRecording";
			Immediate.BeginDiagnosticRegion("Stage2Inner");
			Immediate.EndDiagnosticRegion();
			Immediate.EndDiagnosticRegion();
			Immediate.ImmediateFlush(EImmediateFlushType::FlushRHIThread,
				ERHISubmitFlags::SubmitToGPU);
			GCommandListExecutor.ExecuteSynchronousOperation(false, [] {
				auto* Context = GDynamicRHI->RHIGetDefaultContext();
				Context->RHIBeginDiagnosticRegion("NativeOuter");
				Context->RHIBeginDiagnosticRegion("NativeInner");
				GDynamicRHI->RHIResetDiagnosticStatistics();
				Context->RHISubmitCommands();
				Context->RHIEndDiagnosticRegion();
				Context->RHIEndDiagnosticRegion();
				Context->RHISubmitCommands();
			});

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
			Immediate.BeginDiagnosticRegion("Stage2OutsidePass");
			Immediate.Transition({PassInfo.ColorRenderTargets[0],
				ERHIAccess::Discard, ERHIAccess::ColorAttachmentReadWrite});
			Immediate.BeginRenderPass(PassInfo, "Stage2RenderPass_42");
			Immediate.EndDiagnosticRegion();
			Immediate.BeginDiagnosticRegion("Stage2InsidePass");
			Immediate.EndRenderPass();
			Immediate.ImmediateFlush(EImmediateFlushType::FlushRHIThread, ERHISubmitFlags::SubmitToGPU);
			Immediate.EndDiagnosticRegion();
			Immediate.ImmediateFlush(EImmediateFlushType::FlushRHIThread, ERHISubmitFlags::SubmitToGPU);

			Buffer = nullptr;
			RenderTarget = nullptr;
			Immediate.ImmediateFlush(
				EImmediateFlushType::FlushRHIThreadFlushResources);
		});
	}

	TEST_F(FVulkanDiagnosticsIntegrationTests, OpenRegionsStillRejectPhysicalQueueChanges)
	{
		Testing::FScopedEnvironmentVariable QueueOverride{"DURIN_VULKAN_COMPUTE_QUEUE", "same-family"};
		Testing::FScopedRHIEnvironment Environment(ERHIExecutionMode::Threaded);
		const auto& Queues = GDynamicRHI->RHIGetQueueCapabilities();
		if (Queues.Compute == Queues.Graphics) GTEST_SKIP() << "Independent physical compute queue unavailable.";
		EXPECT_DEATH(GCommandListExecutor.ExecuteSynchronousOperation(false, [&] {
			auto* Context = GDynamicRHI->RHIGetDefaultContext();
			Context->RHIBeginDiagnosticRegion("MustStayOnGraphics");
			Context->RHIGetQueueContext(Queues.Compute);
		}), "Diagnostic and timing intervals must close");
	}

	TEST_F(FVulkanDiagnosticsIntegrationTests,
		PublicTransferTimingBecomesReadyWithoutImplicitWait)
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
				Immediate.BeginGPUTimingQuery(Query);
				EXPECT_EQ(Query->GetResult().State, ERHIGPUTimingResultState::Pending);
				const auto* Native = static_cast<const FVulkanGPUTimingQuery*>(Query.GetReference());
				EXPECT_FALSE(Native->GetDeviceInterval());
				Immediate.Transition(std::array{
					FRHITransitionInfo{Source, ERHIAccess::Discard, ERHIAccess::TransferRead},
					FRHITransitionInfo{Destination, ERHIAccess::Discard, ERHIAccess::TransferWrite}});
				Immediate.CopyBuffer(Source, Destination,
					std::array{FRHIBufferCopyRegion{0, 0, 4096}});
				Immediate.EndGPUTimingQuery(Query);
				EXPECT_FALSE(Query->TryReserveRecording());
				Immediate.ImmediateFlush(EImmediateFlushType::FlushRHIThread,
					ERHISubmitFlags::SubmitToGPU);
				EXPECT_FALSE(Query->CommitRecording());
				EXPECT_NE(GDynamicRHI->RHIGetGPUTimingResult(Query).State,
					ERHIGPUTimingResultState::Invalid);

				FRHIGPUTimingResult Result;
				for (uint32 Attempt = 0; Attempt < 500; ++Attempt)
				{
					GCommandListExecutor.ExecuteSynchronousOperation(false, []() {
						auto* VulkanRHI = Durin::GetDynamicRHI<FVulkanDynamicRHI>();
						PollVulkanGPUTimingForTest(*VulkanRHI);
					});
					Result = GDynamicRHI->RHIGetGPUTimingResult(Query);
					if (Result.State == ERHIGPUTimingResultState::Ready) break;
					std::this_thread::sleep_for(std::chrono::milliseconds(1));
				}
				EXPECT_EQ(Result.State, ERHIGPUTimingResultState::Ready);
				EXPECT_GT(Result.DurationNanoseconds, 0u);
				if (const auto Interval = Native->GetDeviceInterval())
				{
					bool Overflow = false;
					EXPECT_EQ(Interval->Queue, GDynamicRHI->RHIGetQueueCapabilities().Graphics);
					EXPECT_EQ(ConvertVulkanTimestampDuration(Interval->Begin, Interval->End,
						Interval->ValidBits, Interval->NanosecondsPerTick, Overflow), Result.DurationNanoseconds);
					EXPECT_FALSE(Overflow);
				}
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
				Immediate.BeginGPUTimingQuery(Query);
				EXPECT_FALSE(Native->GetDeviceInterval());
				Immediate.Transition({PassInfo.ColorRenderTargets[0],
					ERHIAccess::Discard, ERHIAccess::ColorAttachmentReadWrite});
				Immediate.BeginRenderPass(PassInfo, "Stage3TimedGraphicsPass");
				Immediate.EndRenderPass();
				Immediate.EndGPUTimingQuery(Query);
				Immediate.ImmediateFlush(EImmediateFlushType::FlushRHIThread,
					ERHISubmitFlags::SubmitToGPU);
				EXPECT_NE(GDynamicRHI->RHIGetGPUTimingResult(Query).State,
					ERHIGPUTimingResultState::Invalid);
				for (uint32 Attempt = 0; Attempt < 500; ++Attempt)
				{
					GCommandListExecutor.ExecuteSynchronousOperation(false, []() {
						PollVulkanGPUTimingForTest(
							*Durin::GetDynamicRHI<FVulkanDynamicRHI>());
					});
					Result = GDynamicRHI->RHIGetGPUTimingResult(Query);
					if (Result.State == ERHIGPUTimingResultState::Ready) break;
					std::this_thread::sleep_for(std::chrono::milliseconds(1));
				}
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
				Immediate.BeginGPUTimingQuery(Orphaned);
				Immediate.EndGPUTimingQuery(Orphaned);
				// Replay without submitting, then drop the caller's last reference.
				// The Vulkan context must own the recorded interval until submission.
				Immediate.ImmediateFlush(EImmediateFlushType::FlushRHIThread);
				EXPECT_GT(Orphaned->GetRefCount(), 1u);
				Orphaned = nullptr;
				Immediate.ImmediateFlush(EImmediateFlushType::FlushRHIThreadFlushResources);
				const auto Done = Immediate.BeginGPUSubmission({.Queue = GDynamicRHI->RHIGetQueueCapabilities().Graphics});
				Immediate.EndGPUSubmission();
				SubmitAndWaitForDriver(Immediate.GetExecutor());
				EXPECT_EQ(GDynamicRHI->RHIWaitForCompletion(Done, 1'000'000'000), ERHIGPUWaitResult::Complete);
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
					Commands.BeginGPUTimingQuery(Query);
					Commands.EndGPUTimingQuery(Query);
				}
				Commands.EndGPUSubmission();
				SubmitAndWaitForDriver(Commands.GetExecutor());
				ASSERT_EQ(GDynamicRHI->RHIWaitForCompletion(Done, 1'000'000'000), ERHIGPUWaitResult::Complete);
				for (auto& Query : Queries)
				{
					EXPECT_EQ(Query->GetResult().State, ERHIGPUTimingResultState::Ready);
					Query = nullptr;
				}
				Commands.ImmediateFlush(EImmediateFlushType::FlushRHIThreadFlushResources);
			}
		});
	}

	TEST_F(FVulkanValidationTests,
		DiagnosticSnapshotComposesAuthoritiesAndResetPreservesLiveState)
	{
		::Durin::Testing::RunOnRHIRenderingThreadForTests([&] {
			FRHIDiagnosticSnapshot Before;
			FRHIDiagnosticSnapshot After;
			GCommandListExecutor.ExecuteSynchronousOperation(false, [&]() {
				Before = GDynamicRHI->RHIGetDiagnosticSnapshot();
				GDynamicRHI->RHIResetDiagnosticStatistics();
				After = GDynamicRHI->RHIGetDiagnosticSnapshot();
			});

			EXPECT_TRUE(Before.Availability.bRequested);
			EXPECT_TRUE(Before.Availability.bDebugUtilsActive);
			EXPECT_TRUE(Before.Availability.bValidationLayerActive);
			EXPECT_TRUE(Before.Availability.bMessengerActive);

			EXPECT_EQ(After.Availability.bDebugUtilsActive,
				Before.Availability.bDebugUtilsActive);
			EXPECT_EQ(After.PipelineCache.GraphicsPipelines.Capacity,
				Before.PipelineCache.GraphicsPipelines.Capacity);
			EXPECT_EQ(After.PipelineCache.GraphicsPipelines.Occupancy,
				Before.PipelineCache.GraphicsPipelines.Occupancy);
			EXPECT_EQ(After.Memory.RetirementPendingCount,
				Before.Memory.RetirementPendingCount);
			for (uint32 ClassIndex = 0;
				ClassIndex < FRHIMemoryStatistics::AllocationClassCount; ++ClassIndex)
			{
				EXPECT_EQ(After.Memory.Classes[ClassIndex].LiveAllocationCount,
					Before.Memory.Classes[ClassIndex].LiveAllocationCount);
				EXPECT_EQ(After.Memory.Classes[ClassIndex].LiveBytes,
					Before.Memory.Classes[ClassIndex].LiveBytes);
				EXPECT_EQ(After.Memory.Classes[ClassIndex].ArenaLiveBytes,
					Before.Memory.Classes[ClassIndex].ArenaLiveBytes);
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
				const auto Snapshot = ReadDiagnosticSnapshot();
				EXPECT_FALSE(Snapshot.Availability.bRequested);
				EXPECT_FALSE(Snapshot.Availability.bDebugUtilsActive);
				Query = nullptr;
				FRHICommandListImmediate::Get().ImmediateFlush(
					EImmediateFlushType::FlushRHIThreadFlushResources);

				auto& Immediate = FRHICommandListImmediate::Get();
				Immediate.EndDiagnosticRegion(); // Malformed metadata cannot poison dispatch.
				Immediate.BeginDiagnosticRegion({});
				Immediate.BeginDiagnosticRegion(std::string(254, 'x') + "\xc3\xa9");
				for (uint32 Index = 0; Index < 80; ++Index) Immediate.BeginDiagnosticRegion("Deep");
				Immediate.ImmediateFlush(EImmediateFlushType::FlushRHIThread, ERHISubmitFlags::SubmitToGPU);
				for (uint32 Index = 0; Index < 82; ++Index) Immediate.EndDiagnosticRegion();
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
