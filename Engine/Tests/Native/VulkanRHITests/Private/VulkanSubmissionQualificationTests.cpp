#include "../../RHISubmissionTestAccess.h"
#include "NativeRHIEnvironment.h"
#include "NativeRHIExecutionTestSupport.h"
#include "NativeTestEnvironmentVariable.h"
#include "Backend/RHIValidation.h"
#include "DynamicRHI.h"
#include "VulkanContext.h"
#include "VulkanDeviceTestSupport.h"
#include "VulkanDynamicRHI.h"
#include "VulkanSubmissionProbe.h"
#include "VulkanValidationTestConfig.h"

#include <cstdio>
#include <gtest/gtest.h>

namespace Durin::VulkanRHI
{
	namespace
	{
		struct FBurst
		{
			FSubmissionSample Sample;
			uint64 DrainNs = 0;
		};

		// Both variants submit C[0..N), producer, G[0..N) in that native order.
		// Move only the arrival of the graphics FIFO relative to the producer.
		auto MeasureBurst(FVulkanDevice& Device, FVulkanSubmissionProbe& Probe, uint32 Count, bool Forward) -> FBurst
		{
			using FBatch = std::vector<std::unique_ptr<FVulkanPayload>>;
			std::vector<FBatch> Batches(Count + 1);
			auto Append = [&](uint32 Index, FVulkanQueue& Queue) -> FVulkanPayload& {
				return *Batches[Index].emplace_back(std::make_unique<FVulkanPayload>(Queue, Queue.CreateSyncPoint()));
			};
			auto& Compute = *Device.GetComputeQueue();
			auto& Graphics = *Device.GetGraphicsQueue();
			for (uint32 I = 0; I < Count; ++I) Append(I, Compute);
			const auto Producer = Append(Count, Compute).GetSyncPoint();
			for (uint32 I = 0; I < Count; ++I)
			{
				auto& Consumer = Append(Forward ? I : Count, Graphics);
				if (I == 0) Consumer.AddCompletionWait(Producer);
			}
			const auto Tail = Batches[Forward ? Count - 1 : Count].back()->GetSyncPoint();
			std::vector<std::unique_ptr<FVulkanPlatformCommandBatch>> Requests;
			for (auto& Batch : Batches)
				Requests.push_back(std::make_unique<FVulkanPlatformCommandBatch>(std::move(Batch)));

			Probe.Reset();
			auto& Context = static_cast<IRHICommandContext&>(*Device.GetImmediateContext());
			using FClock = IVulkanSubmissionObserver::FClock;
			const auto Begin = FClock::now();
			for (auto& Request : Requests) FRHISubmissionTestAccess::Submit(Context, std::move(Request));
			Device.GetSubmissionCoordinator().DrainSubmissions();
			const auto Ns = std::chrono::duration_cast<std::chrono::nanoseconds>(FClock::now() - Begin).count();
			Device.WaitUtilIdle();
			EXPECT_TRUE(Tail.IsComplete());
			EXPECT_TRUE(Producer.IsComplete());
			const auto S = Probe.Snapshot();
			EXPECT_EQ(S.Requests, Count + 1);
			EXPECT_EQ(S.WorkerPlans, Count + 1);
			EXPECT_EQ(S.Calls, Count + 2);
			EXPECT_EQ(S.Payloads, 2 * Count + 1);
			EXPECT_EQ(S.Waits, 1u);
			EXPECT_EQ(S.Graphics.Parks, Forward ? 1u : 0u);
			EXPECT_EQ(S.Graphics.Wakes, S.Graphics.Parks);
			EXPECT_EQ(S.Graphics.PeakDepth, Forward ? Count : 0u);
			EXPECT_EQ(S.Graphics.OtherQueueCalls, Forward ? Count : 0u);
			EXPECT_EQ(S.Compute.Parks, 0u);
			EXPECT_LE(S.CallsBeforeLastAdmission, Count);
			EXPECT_LE(S.PeakDepth, 8u);
			EXPECT_EQ(S.Detached, S.Requests);
			EXPECT_GE(S.Takes * S.PeakDepth, S.Requests);
			EXPECT_LE(S.Takes, S.Requests);
			EXPECT_LE(S.LocalNs, S.InboxNs);
			return {S, static_cast<uint64>(Ns)};
		}

		void ReportMetric(const std::string& Key, const auto& Samples, const char* Name, auto Read)
		{
			std::vector<uint64> Values;
			for (const auto& Sample : Samples) Values.push_back(Read(Sample));
			std::ranges::sort(Values);
			const auto Median = Values[(Values.size() - 1) / 2];
			const auto P95 = Values[(Values.size() * 95 - 1) / 100];
			std::printf("[Submission] %s %s median=%llu p95=%llu\n", Key.c_str(), Name,
				static_cast<unsigned long long>(Median), static_cast<unsigned long long>(P95));
			testing::Test::RecordProperty(Key + "_" + Name + "_median", std::to_string(Median));
			testing::Test::RecordProperty(Key + "_" + Name + "_p95", std::to_string(P95));
		}

		void ReportBursts(std::span<const FBurst> Bursts, uint32 Count, uint32 Round, bool Forward)
		{
			const auto Key = std::format("{}_n{}_r{}", Forward ? "forward" : "ready", Count, Round);
			std::string Raw;
			for (const auto& [S, Drain] : Bursts)
				Raw += std::format(" {},{},{},{},{},{},{},{},{},{},{},{},{},{}", Drain, S.Graphics.ParkedNs,
					S.ScheduleNs, S.SubmitNs, S.AcceptanceNs, S.BackpressureNs, S.FullInbox, S.PeakDepth,
					S.Graphics.PeakDepth, S.Graphics.OtherQueueCalls, S.CallsBeforeLastAdmission, S.InboxNs,
					S.Takes, S.LocalNs);
			std::printf("[Submission.Raw] %s%s\n", Key.c_str(), Raw.c_str());
			auto Metric = [&](const char* Name, auto Read) { ReportMetric(Key, Bursts, Name, Read); };
			Metric("drain_ns", [](const auto& B) { return B.DrainNs; });
			Metric("parked_ns", [](const auto& B) { return B.Sample.Graphics.ParkedNs; });
			Metric("schedule_ns", [](const auto& B) { return B.Sample.ScheduleNs; });
			Metric("submit_ns", [](const auto& B) { return B.Sample.SubmitNs; });
			Metric("acceptance_ns", [](const auto& B) { return B.Sample.AcceptanceNs; });
			Metric("backpressure_ns", [](const auto& B) { return B.Sample.BackpressureNs; });
			Metric("early_calls", [](const auto& B) { return B.Sample.CallsBeforeLastAdmission; });
			Metric("takes", [](const auto& B) { return B.Sample.Takes; });
			Metric("local_ns", [](const auto& B) { return B.Sample.LocalNs; });
			std::fflush(stdout);
		}
	}

	TEST(FVulkanSubmissionQualification, CrossBatchProgress)
	{
		Testing::FScopedEnvironmentVariable Queue("DURIN_VULKAN_COMPUTE_QUEUE", "same-family");
		Testing::FScopedEnvironmentVariable Worker("DURIN_VULKAN_SUBMISSION_THREAD", "on");
		Testing::FScopedEnvironmentVariable Validation("DURIN_RHI_VALIDATION", "off");
		FScopedVulkanValidationTestConfig Config;
		ASSERT_TRUE(Config.Set("off"));
		Testing::FScopedRHIEnvironment Environment(ERHIBackend::Vulkan, ERHIExecutionMode::Threaded);
		ASSERT_FALSE(RHIValidation::IsEnabled());
		if (!GDynamicRHI->RHIGetQueueCapabilities().SupportsSharedResourceReads())
			GTEST_SKIP() << "Requires independent same-family queues";
		Testing::RunOnRHIRenderingThreadForTests([&] {
			auto* Device = GetVulkanDeviceForTest(FVulkanDynamicRHI::Get());
			ASSERT_TRUE(Device && Device->GetSubmissionCoordinator().UsesSubmissionThread());
			RecordProperty("submission_thread", "on");
			RecordProperty("queue_policy", "same-family");
			RecordProperty("minimal_submits", Device->UseMinimalSubmits() ? "on" : "off");
			FVulkanSubmissionProbe Probe(*Device);
			auto& Commands = FRHICommandListImmediate::Get();
			for (uint32 Count : {1u, 4u, 15u})
			for (uint32 Round = 0; Round < 3; ++Round)
			{
				std::array<std::vector<FBurst>, 2> Results;
				Commands.EnqueueLambda([&] {
					for (uint32 I = 0; I < 150; ++I)
					for (uint32 J = 0; J < 2; ++J)
					{
						const auto Variant = (I + J + Round) % 2;
						auto Burst = MeasureBurst(*Device, Probe, Count, Variant != 0);
						if (I >= 30) Results[Variant].push_back(Burst);
					}
				});
				Commands.GetExecutor().SubmitFence(ERHISubmitFlags::None).Wait();
				for (uint32 Variant : {0u, 1u})
				{
					ASSERT_EQ(Results[Variant].size(), 120u);
					ReportBursts(Results[Variant], Count, Round, Variant != 0);
				}
			}
		});
	}

	namespace
	{
		struct FReplaySample
		{
			uint64 Fence, Replay, DriverOverlap, Acceptance, Driver;
		};

		void ReportReplay(const std::vector<FReplaySample>& Samples, uint32 Uploads, uint32 Round, bool Join, bool Split)
		{
			const auto Key = std::format("{}{}_u{}_r{}", Split ? "cross_" : "", Join ? "join" : "defer", Uploads, Round);
			std::string Raw;
			for (const auto& S : Samples)
				Raw += std::format(" {},{},{},{},{}", S.Fence, S.Replay, S.DriverOverlap, S.Acceptance, S.Driver);
			std::printf("[Replay.Raw] %s%s\n", Key.c_str(), Raw.c_str());
			ReportMetric(Key, Samples, "fence_ns", [](auto S) { return S.Fence; });
			ReportMetric(Key, Samples, "replay_ns", [](auto S) { return S.Replay; });
			ReportMetric(Key, Samples, "overlap_ns", [](auto S) { return S.DriverOverlap; });
			ReportMetric(Key, Samples, "acceptance_ns", [](auto S) { return S.Acceptance; });
			ReportMetric(Key, Samples, "driver_ns", [](auto S) { return S.Driver; });
			std::fflush(stdout);
		}
	}

	TEST(FVulkanSubmissionQualification, ReadbackReplayOverlap)
	{
		Testing::FScopedEnvironmentVariable Worker("DURIN_VULKAN_SUBMISSION_THREAD", "on");
		Testing::FScopedEnvironmentVariable Validation("DURIN_RHI_VALIDATION", "off");
		FScopedVulkanValidationTestConfig Config;
		ASSERT_TRUE(Config.Set("off"));
		Testing::FScopedRHIEnvironment Environment(ERHIBackend::Vulkan, ERHIExecutionMode::Threaded);
		Testing::RunOnRHIRenderingThreadForTests([&] {
			auto* Device = GetVulkanDeviceForTest(FVulkanDynamicRHI::Get());
			ASSERT_TRUE(Device && Device->GetSubmissionCoordinator().UsesSubmissionThread());
			auto& Commands = FRHICommandListImmediate::Get();
			const FByteBuffer Bytes(256, std::byte{0x63});
			auto Texture = GDynamicRHI->RHICreateTexture(Commands,
				FRHITextureCreateDesc::Create2D("ReadbackReplay", 8, 8, EPixelFormat::RGBA8_UNORM)
					.SetFlags(ETextureCreateFlags::ShaderResource | ETextureCreateFlags::CPUReadback));
			ASSERT_TRUE(Texture);
			auto Upload = [&](FRHICommandList& List) {
				List.UpdateTexture2D(Texture, 0, 0, {0, 0, 0, 0, 8, 8}, 32, Bytes);
				List.Transition({Texture, {ERHITextureAspect::Color, 0, 1, 0, 1},
					ERHIAccess::TransferWrite, ERHIAccess::GraphicsShaderRead});
			};
			Upload(Commands);
			Commands.BlockUntilGPUIdle();
			FVulkanSubmissionProbe Probe(*Device);
			using FClock = IVulkanSubmissionObserver::FClock;
			auto Ns = [](auto Delta) -> uint64 {
				return std::chrono::duration_cast<std::chrono::nanoseconds>(Delta).count();
			};
			for (bool Split : {false, true})
			for (uint32 Uploads : {1u, 8u, 32u})
			for (uint32 Round = 0; Round < 3; ++Round)
			{
				std::array<std::vector<FReplaySample>, 2> Results;
				for (uint32 I = 0; I < 150; ++I)
				for (uint32 J = 0; J < 2; ++J)
				{
					const bool Join = (I + J + Round) % 2 != 0;
					Probe.Reset();
					FClock::time_point Start, End;
					const auto Readback = Commands.EnqueueTextureReadback(Texture);
					auto RecordSuffix = [&](FRHICommandList& List) {
						List.EnqueueLambda([&] { Start = FClock::now(); });
						for (uint32 U = 0; U < Uploads; ++U) Upload(List);
						List.EnqueueLambda([&] { End = FClock::now(); });
					};
					Commands.EnqueueLambda([&, Join] {
						if (Join) Device->GetSubmissionCoordinator().DrainSubmissions();
					});
					std::optional<FRHICommandList> Suffix;
					if (Split)
					{
						auto& List = Suffix.emplace();
						List.SwitchPipeline(ERHIPipeline::Graphics);
						RecordSuffix(List);
						List.SwitchPipeline(ERHIPipeline::None);
						List.FinishRecording();
					}
					else RecordSuffix(Commands);
					std::optional<FRHICommandListFence> First;
					const auto Begin = FClock::now();
					if (Split)
					{
						First.emplace(Commands.GetExecutor().SubmitFence(ERHISubmitFlags::None));
						Commands.QueueCommandList(std::move(*Suffix));
					}
					Commands.GetExecutor().SubmitFence(ERHISubmitFlags::SubmitToGPU).Wait();
					const auto Fence = Ns(FClock::now() - Begin);
					if (First) EXPECT_TRUE(First->IsComplete());
					const auto S = Probe.Snapshot();
					ASSERT_EQ(S.Requests, 2u);
					ASSERT_EQ(S.WorkerCalls, 2u);
					const auto Overlap = Probe.FirstDriverOverlap(Start, End);
					if (Join) EXPECT_EQ(Overlap, 0u);
					if (I >= 30) Results[Join].push_back({Fence, Ns(End - Start), Overlap, S.AcceptanceNs, S.SubmitNs});
					Commands.BlockUntilGPUIdle();
					Commands.PollReadbacks();
					Commands.GetExecutor().SubmitFence(ERHISubmitFlags::None).Wait();
					FByteBuffer Result;
					ASSERT_TRUE(Readback->TakePixels(Result));
					ASSERT_EQ(Result, Bytes);
				}
				for (bool Join : {false, true}) ReportReplay(Results[Join], Uploads, Round, Join, Split);
			}
		});
	}
}
