#include "NativeRHIExecutionTestSupport.h"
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

		struct FDebugMessageCapture
		{
			EVulkanDebugMessageSeverity Severity =
				EVulkanDebugMessageSeverity::Information;
			bool bGeneral = false;
			bool bValidation = false;
			bool bPerformance = false;
			bool bTruncated = false;
			std::string Message;
		};

		auto CaptureDebugMessage(
			const FVulkanClassifiedDebugMessage& Message, void* UserData) -> void
		{
			auto& Capture = *static_cast<FDebugMessageCapture*>(UserData);
			Capture = {
				.Severity = Message.Severity,
				.bGeneral = Message.bGeneral,
				.bValidation = Message.bValidation,
				.bPerformance = Message.bPerformance,
				.bTruncated = Message.bTruncated,
				.Message = std::string(Message.Message),
			};
		}

		struct FRecursiveDebugMessageContext
		{
			FVulkanDebugCallbackState* State = nullptr;
			uint32 SinkCallCount = 0;
		};

		auto ReenterDebugMessage(
			const FVulkanClassifiedDebugMessage&, void* UserData) -> void
		{
			auto& Context = *static_cast<FRecursiveDebugMessageContext*>(UserData);
			++Context.SinkCallCount;
			Context.State->HandleMessage(
				vk::DebugUtilsMessageSeverityFlagBitsEXT::eInfo,
				vk::DebugUtilsMessageTypeFlagBitsEXT::eGeneral,
				"recursive", &ReenterDebugMessage, &Context);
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
		EXPECT_EQ(DebugUtils.Snapshot().NamingAttemptCount, 0u);
		DebugUtils.NameObjectLazy(vk::Buffer(reinterpret_cast<VkBuffer>(uintptr_t{1})), MakeName);
		EXPECT_FALSE(bEvaluated);
		const auto Statistics = DebugUtils.Snapshot();
		EXPECT_EQ(Statistics.NamingAttemptCount, 1u);
		EXPECT_EQ(Statistics.NamingUnavailableSkipCount, 1u);
		EXPECT_EQ(Statistics.NamingFailureCount, 0u);
	}

	TEST(FVulkanDebugUtilsTests, UnavailableNameMarkersAreCountedAndNonFatal)
	{
		FVulkanDebugUtils DebugUtils;
		const auto CommandBuffer = vk::CommandBuffer(
			reinterpret_cast<VkCommandBuffer>(uintptr_t{1}));
		DebugUtils.InsertNameLabel(CommandBuffer, FName{});
		EXPECT_EQ(DebugUtils.Snapshot().LabelUnavailableSkipCount, 0u);
		DebugUtils.InsertNameLabel(CommandBuffer, FName("Pass_42"));
		EXPECT_EQ(DebugUtils.Snapshot().LabelUnavailableSkipCount, 1u);
		EXPECT_EQ(DebugUtils.Snapshot().LabelBeginCount, 0u);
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

	TEST(FVulkanDebugCallbackTests,
		ClassifiesBoundsCountsAndRejectsRecursiveDelivery)
	{
		FVulkanDebugCallbackState State;
		FDebugMessageCapture Capture;
		State.HandleMessage(
			vk::DebugUtilsMessageSeverityFlagBitsEXT::eWarning,
			vk::DebugUtilsMessageTypeFlagBitsEXT::eValidation
				| vk::DebugUtilsMessageTypeFlagBitsEXT::ePerformance,
			"validation warning", &CaptureDebugMessage, &Capture);
		EXPECT_EQ(Capture.Severity, EVulkanDebugMessageSeverity::Warning);
		EXPECT_FALSE(Capture.bGeneral);
		EXPECT_TRUE(Capture.bValidation);
		EXPECT_TRUE(Capture.bPerformance);
		EXPECT_EQ(Capture.Message, "validation warning");

		std::string Oversized(
			FVulkanClassifiedDebugMessage::MaximumMessageBytes + 1, 'x');
		State.HandleMessage(
			vk::DebugUtilsMessageSeverityFlagBitsEXT::eError,
			{}, Oversized.c_str(), &CaptureDebugMessage, &Capture);
		EXPECT_EQ(Capture.Severity, EVulkanDebugMessageSeverity::Error);
		EXPECT_TRUE(Capture.bGeneral);
		EXPECT_TRUE(Capture.bTruncated);
		EXPECT_EQ(Capture.Message.size(),
			FVulkanClassifiedDebugMessage::MaximumMessageBytes);

		State.HandleMessage(
			vk::DebugUtilsMessageSeverityFlagBitsEXT::eVerbose,
			vk::DebugUtilsMessageTypeFlagBitsEXT::eGeneral, "verbose");
		State.HandleMessage(
			vk::DebugUtilsMessageSeverityFlagBitsEXT::eInfo,
			vk::DebugUtilsMessageTypeFlagBitsEXT::eGeneral, "info");
		FRecursiveDebugMessageContext Recursive{.State = &State};
		State.HandleMessage(
			vk::DebugUtilsMessageSeverityFlagBitsEXT::eInfo,
			vk::DebugUtilsMessageTypeFlagBitsEXT::eGeneral,
			"outer", &ReenterDebugMessage, &Recursive);

		const FVulkanDebugMessageStatistics Statistics = State.Snapshot();
		EXPECT_EQ(Statistics.TotalCount, 5u);
		EXPECT_EQ(Statistics.VerboseCount, 1u);
		EXPECT_EQ(Statistics.InformationCount, 2u);
		EXPECT_EQ(Statistics.WarningCount, 1u);
		EXPECT_EQ(Statistics.ErrorCount, 1u);
		EXPECT_EQ(Statistics.GeneralCount, 4u);
		EXPECT_EQ(Statistics.ValidationCount, 1u);
		EXPECT_EQ(Statistics.PerformanceCount, 1u);
		EXPECT_EQ(Statistics.TruncatedCount, 1u);
		EXPECT_EQ(Statistics.RecursionDropCount, 1u);
		EXPECT_EQ(Recursive.SinkCallCount, 1u);

		State.Reset();
		EXPECT_EQ(State.Snapshot().TotalCount, 0u);
	}

	TEST_F(FVulkanDiagnosticsIntegrationTests, OptionalDiagnosticsFollowValidationPolicy)
	{
		for (const std::string_view Policy : {"", "off", "on", "auto"})
		{
			SCOPED_TRACE(Policy);
			ASSERT_TRUE(ValidationConfig.Set(Policy));
			Testing::FScopedRHIEnvironment Environment(ERHIBackend::Vulkan, ERHIExecutionMode::Threaded);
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
			Durin::GetDynamicRHI<FVulkanDynamicRHI>()->GetDebugUtils().ResetStatistics();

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
				Context->RHISubmitCommands();
				Context->RHIEndDiagnosticRegion();
				Context->RHIEndDiagnosticRegion();
				Context->RHISubmitCommands();
			});

			const auto BeforePass = VulkanRHI->GetDebugUtils().Snapshot();
			EXPECT_GE(BeforePass.NamingAttemptCount, 2u);
			EXPECT_EQ(BeforePass.NamingFailureCount, 0u);
			EXPECT_EQ(BeforePass.LabelBeginCount, 6u);
			EXPECT_EQ(BeforePass.LabelEndCount, 6u);
			EXPECT_EQ(BeforePass.ActiveLabelDepth, 0u);
			EXPECT_GE(BeforePass.LabelHighWater, 2u);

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
			const auto AfterPass = VulkanRHI->GetDebugUtils().Snapshot();
			EXPECT_EQ(AfterPass.LabelBeginCount - BeforePass.LabelBeginCount, 3u);
			EXPECT_EQ(AfterPass.LabelEndCount - BeforePass.LabelEndCount, 3u);
			EXPECT_EQ(AfterPass.LabelInsertCount - BeforePass.LabelInsertCount, 1u);
			EXPECT_EQ(AfterPass.ActiveLabelDepth, 0u);

			Buffer = nullptr;
			RenderTarget = nullptr;
			Immediate.ImmediateFlush(
				EImmediateFlushType::FlushRHIThreadFlushResources);
		});
	}

	TEST_F(FVulkanDiagnosticsIntegrationTests, OpenRegionsStillRejectPhysicalQueueChanges)
	{
		Testing::FScopedEnvironmentVariable QueueOverride{"DURIN_VULKAN_COMPUTE_QUEUE", "same-family"};
		Testing::FScopedRHIEnvironment Environment(ERHIBackend::Vulkan, ERHIExecutionMode::Threaded);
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
			Testing::FScopedRHIEnvironment Environment(ERHIBackend::Vulkan, ResolveRHIExecutionMode(Mode));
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

				const auto ReadyBefore = ReadDiagnosticSnapshot().Timing.ReadyResultCount;
				FGPUTimingQueryRHIRef Orphaned =
					GDynamicRHI->RHICreateGPUTimingQuery();
				ASSERT_TRUE(Orphaned);
				Immediate.BeginGPUTimingQuery(Orphaned);
				Immediate.EndGPUTimingQuery(Orphaned);
				// Replay without submitting, then drop the caller's last reference.
				// The Vulkan context must own the recorded interval until submission.
				Immediate.ImmediateFlush(EImmediateFlushType::FlushRHIThread);
				Orphaned = nullptr;
				Immediate.ImmediateFlush(EImmediateFlushType::FlushRHIThreadFlushResources);
				Immediate.ImmediateFlush(EImmediateFlushType::FlushRHIThread,
					ERHISubmitFlags::SubmitToGPU);
				for (uint32 Attempt = 0; Attempt < 500; ++Attempt)
				{
					GCommandListExecutor.ExecuteSynchronousOperation(false, []() {
						PollVulkanGPUTimingForTest(
							*Durin::GetDynamicRHI<FVulkanDynamicRHI>());
					});
					// Pending is also zero before the worker accepts this query.
					if (ReadDiagnosticSnapshot().Timing.ReadyResultCount > ReadyBefore) break;
					std::this_thread::sleep_for(std::chrono::milliseconds(1));
				}
				Immediate.ImmediateFlush(
					EImmediateFlushType::FlushRHIThreadFlushResources);
				const auto Retired = ReadDiagnosticSnapshot().Timing;
				EXPECT_EQ(Retired.ReadyResultCount, ReadyBefore + 1);
				EXPECT_EQ(Retired.PendingIntervals, 0u);
				EXPECT_EQ(Retired.LiveIntervals, 0u);
			});
		}
	}

	TEST_F(FVulkanDiagnosticsIntegrationTests, TimingQueryPoolGrowsOnDemandAndReusesReleasedSlots)
	{
		Testing::FScopedRHIEnvironment Environment(ERHIBackend::Vulkan, ERHIExecutionMode::Threaded);
		::Durin::Testing::RunOnRHIRenderingThreadForTests([&] {
			std::vector<FGPUTimingQueryRHIRef> Queries;
			Queries.push_back(GDynamicRHI->RHICreateGPUTimingQuery());
			ASSERT_TRUE(Queries.back());
			const auto Initial = ReadDiagnosticSnapshot().Timing;
			ASSERT_EQ(Initial.LiveIntervals, 1u);
			ASSERT_GT(Initial.IntervalCapacity, 0u);
			while (Queries.size() <= Initial.IntervalCapacity)
			{
				Queries.push_back(GDynamicRHI->RHICreateGPUTimingQuery());
				ASSERT_TRUE(Queries.back());
			}
			const auto Grown = ReadDiagnosticSnapshot().Timing;
			EXPECT_GT(Grown.IntervalCapacity, Initial.IntervalCapacity);
			EXPECT_GE(Grown.IntervalCapacity, Queries.size());
			EXPECT_EQ(Grown.LiveIntervals, Queries.size());
			EXPECT_EQ(Grown.IntervalHighWater, Grown.LiveIntervals);
			EXPECT_EQ(Grown.ExhaustionCount, Initial.ExhaustionCount);

			Queries.clear();
			FRHICommandListImmediate::Get().ImmediateFlush(
				EImmediateFlushType::FlushRHIThreadFlushResources);
			EXPECT_EQ(ReadDiagnosticSnapshot().Timing.LiveIntervals, 0u);
			FGPUTimingQueryRHIRef Reused =
				GDynamicRHI->RHICreateGPUTimingQuery();
			ASSERT_TRUE(Reused);
			const auto ReusedStats = ReadDiagnosticSnapshot().Timing;
			EXPECT_GT(ReusedStats.ReuseCount, Grown.ReuseCount);
			EXPECT_EQ(ReusedStats.IntervalCapacity, Grown.IntervalCapacity);
			Reused = nullptr;
			FRHICommandListImmediate::Get().ImmediateFlush(
				EImmediateFlushType::FlushRHIThreadFlushResources);
		});
	}

	TEST_F(FVulkanValidationTests,
		DiagnosticSnapshotComposesAuthoritiesAndResetPreservesLiveState)
	{
		::Durin::Testing::RunOnRHIRenderingThreadForTests([&] {
			FGPUTimingQueryRHIRef Query = GDynamicRHI->RHICreateGPUTimingQuery();
			ASSERT_TRUE(Query);
			FRHIDiagnosticSnapshot Before;
			FRHIDiagnosticSnapshot Repeated;
			FRHIDiagnosticSnapshot After;
			GCommandListExecutor.ExecuteSynchronousOperation(false, [&]() {
				Before = GDynamicRHI->RHIGetDiagnosticSnapshot();
				Repeated = GDynamicRHI->RHIGetDiagnosticSnapshot();
				GDynamicRHI->RHIResetDiagnosticStatistics();
				After = GDynamicRHI->RHIGetDiagnosticSnapshot();
			});

			EXPECT_TRUE(Before.Availability.bRequested);
			EXPECT_TRUE(Before.Availability.bDebugUtilsActive);
			EXPECT_TRUE(Before.Availability.bValidationLayerActive);
			EXPECT_TRUE(Before.Availability.bMessengerActive);
			EXPECT_GE(Before.Timing.IntervalCapacity, Before.Timing.LiveIntervals);
			EXPECT_EQ(Before.Timing.LiveIntervals, 1u);
			EXPECT_EQ(Before.Executor.Mode, ERHICommandListExecutorMode::Threaded);
			EXPECT_GT(Before.Naming.NamingAttempts, 0u);
			EXPECT_EQ(Repeated.Executor.RecordedCommandCount,
				Before.Executor.RecordedCommandCount);
			EXPECT_EQ(Repeated.Executor.SynchronousOperationCount,
				Before.Executor.SynchronousOperationCount);
			EXPECT_EQ(Repeated.Completion.LastSubmittedToken,
				Before.Completion.LastSubmittedToken);
			EXPECT_EQ(Repeated.Messages.Total, Before.Messages.Total);
			EXPECT_EQ(Repeated.Naming.NamingAttempts, Before.Naming.NamingAttempts);
			EXPECT_EQ(Repeated.Timing.ResultPollCount,
				Before.Timing.ResultPollCount);

			EXPECT_EQ(After.Availability.bDebugUtilsActive,
				Before.Availability.bDebugUtilsActive);
			EXPECT_EQ(After.Executor.RecordedCommandCount,
				Before.Executor.RecordedCommandCount);
			EXPECT_EQ(After.PipelineCache.GraphicsPipelines.Capacity,
				Before.PipelineCache.GraphicsPipelines.Capacity);
			EXPECT_EQ(After.PipelineCache.GraphicsPipelines.Occupancy,
				Before.PipelineCache.GraphicsPipelines.Occupancy);
			EXPECT_EQ(After.Completion.LastSubmittedToken,
				Before.Completion.LastSubmittedToken);
			EXPECT_EQ(After.Completion.PendingSubmissions,
				Before.Completion.PendingSubmissions);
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
			EXPECT_EQ(After.Timing.AllocatedPages, Before.Timing.AllocatedPages);
			EXPECT_EQ(After.Timing.IntervalCapacity, Before.Timing.IntervalCapacity);
			EXPECT_EQ(After.Timing.LiveIntervals, Before.Timing.LiveIntervals);
			EXPECT_EQ(After.Timing.IntervalHighWater, Before.Timing.LiveIntervals);
			EXPECT_EQ(After.Timing.ExhaustionCount, 0u);
			EXPECT_EQ(After.Messages.Total, 0u);
			EXPECT_EQ(After.Naming.NamingAttempts, 0u);
			EXPECT_EQ(After.Naming.ActiveRegionDepth, 0u);

			Query = nullptr;
			FRHICommandListImmediate::Get().ImmediateFlush(
				EImmediateFlushType::FlushRHIThreadFlushResources);
			GCommandListExecutor.ExecuteSynchronousOperation(false, [&]() {
				After = GDynamicRHI->RHIGetDiagnosticSnapshot();
			});
			EXPECT_EQ(After.Timing.LiveIntervals, 0u);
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
			Testing::FScopedRHIEnvironment Environment(ERHIBackend::Vulkan, ResolveRHIExecutionMode(Modes[Index]));
			::Durin::Testing::RunOnRHIRenderingThreadForTests([&] {
				FGPUTimingQueryRHIRef Query = GDynamicRHI->RHICreateGPUTimingQuery();
				ASSERT_TRUE(Query);
				const auto Snapshot = ReadDiagnosticSnapshot();
				EXPECT_FALSE(Snapshot.Availability.bRequested);
				EXPECT_FALSE(Snapshot.Availability.bDebugUtilsActive);
				EXPECT_EQ(Snapshot.Timing.LiveIntervals, 1u);
				EXPECT_EQ(Snapshot.Executor.Mode, Index == 0
					? ERHICommandListExecutorMode::Inline
					: ERHICommandListExecutorMode::Threaded);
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
				const auto Stats = Durin::GetDynamicRHI<FVulkanDynamicRHI>()->GetDebugUtils().Snapshot();
				EXPECT_EQ(Stats.LabelBeginCount, 0u);
				EXPECT_EQ(Stats.LabelEndCount, 0u);
				EXPECT_EQ(Stats.ActiveLabelDepth, 0u);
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
