#include "../../RHISubmissionTestAccess.h"
#include "NativeRHIExecutionTestSupport.h"
#include "RHITransition.h"
#include "RenderTracing.h"
#include "Tasks/Task.h"
#include <gtest/gtest.h>
#include <semaphore>
#include "VulkanTestSupport.h"

#include "Backend/RHICompletionBackend.h"
#include "../../RDGTestAccess.h"
#include "../../RDGTestParameters.h"
#include "RDG/RDG.h"
#include "RDG/RDGParameterStruct.h"

#include "PCH.VulkanRHI.h"
#include "DynamicRHI.h"
#include "RHICommandList.h"
#include "RHIGlobals.h"
#include "VulkanBuffer.h"
#include "VulkanDiagnostics.h"
#include "VulkanDescriptorSets.h"
#include "VulkanDevice.h"
#include "VulkanDynamicRHI.h"
#include "VulkanMemory.h"
#include "VulkanSubmission.h"
#include "VulkanSubmissionTestSupport.h"
#include "VulkanSubmissionProbe.h"
#include "VulkanSubmitPlan.h"
#include "VulkanQueue.h"
#include "VulkanContext.h"
#include "VulkanRHIPrivate.h"
#include "VulkanTexture.h"
#include "VulkanTransition.h"
#include "VulkanTransferArena.h"
#include "NativeTestEnvironmentVariable.h"
#include "VulkanRHITestEnvironment.h"

namespace Durin::VulkanRHI
{
	namespace
	{
		BEGIN_RDG_PARAMETERS(FOwnershipReadParameters)
			RDG_PARAMETER_FIELD(Texture, (FRDGTextureAccess), MakeRDGTextureAccessMetadata)
		END_RDG_PARAMETERS();
		DEFINE_RDG_PARAMETERS(FOwnershipReadParameters)

		void SubmitAndWaitForDriver(FRHICommandListExecutor& Executor)
		{
			Executor.SubmitFence(ERHISubmitFlags::SubmitToGPU).Wait();
			Executor.ExecuteSynchronousOperation(false, [] {
				GetVulkanDeviceForTest(FVulkanDynamicRHI::Get())->GetSubmissionCoordinator().DrainSubmissions();
			});
		}

		auto CheckNativeComputeWait(const char* Policy, bool bSameFamily, std::optional<bool> TransferSync2 = {}, bool bRHITransfer = false, bool bThreaded = false, bool bFinite = false) -> void
		{
			Testing::FScopedEnvironmentVariable QueueOverride("DURIN_VULKAN_COMPUTE_QUEUE", Policy);
			Testing::FScopedRHIEnvironment Environment(ERHIBackend::Vulkan, bThreaded ? ERHIExecutionMode::Threaded : ERHIExecutionMode::Inline);
			::Durin::Testing::RunOnRHIRenderingThreadForTests([&] {
				const auto& Queues = GDynamicRHI->RHIGetQueueCapabilities();
				if (Queues.Compute == Queues.Graphics) GTEST_SKIP() << "Requested independent compute topology unavailable: " << Policy;
				ASSERT_EQ(Queues.Queues.size(), 2u);
				EXPECT_EQ(Queues.Queues[0].OwnershipDomain == Queues.Queues[1].OwnershipDomain, bSameFamily);
				if (bRHITransfer)
				{
					auto& Commands = FRHICommandListImmediate::Get();
					auto Texture = GDynamicRHI->RHICreateTexture(Commands,
						FRHITextureCreateDesc::Create2D("RHIQueueRoundTrip", 4, 4, EPixelFormat::RGBA8_UNORM)
							.SetFlags(ETextureCreateFlags::ShaderResource | ETextureCreateFlags::CPUReadback));
					ASSERT_TRUE(Texture);
					std::array<uint8, 64> Expected;
					for (uint32 Index = 0; Index < Expected.size(); ++Index) Expected[Index] = static_cast<uint8>(Index + 31);
					Commands.UpdateTexture2D(Texture, 0, 0,
						FUpdateTextureRegion2D(0, 0, 0, 0, 4, 4), 16, std::as_bytes(std::span{Expected}));
					Commands.Transition({Texture, {Durin::ERHITextureAspect::Color, 0, 1, 0, 1},
						Durin::ERHIAccess::TransferWrite, Durin::ERHIAccess::GraphicsShaderRead});
					constexpr auto G = ERHIPipeline::Graphics;
					constexpr auto C = ERHIPipeline::AsyncCompute;
					const FRHITransitionDesc Forward{G, C, {FRHITransitionInfo::Whole(Texture.GetReference(),
						ERHIAccess::GraphicsShaderRead, ERHIAccess::ComputeShaderRead)}};
					const FRHITransitionDesc Backward{C, G, {FRHITransitionInfo::Whole(Texture.GetReference(),
						ERHIAccess::ComputeShaderRead, ERHIAccess::GraphicsShaderRead)}};
					auto Tracked = Forward.Infos.front();
					Tracked.ExpectedBefore = ERHIAccess::Tracked;
					auto ToCompute = GDynamicRHI->RHICreateTransition({G, C, {Tracked}});
					auto ToGraphics = GDynamicRHI->RHICreateTransition(Backward);
					ASSERT_TRUE(ToCompute && ToGraphics);
					auto& Device = *GetVulkanDeviceForTest(FVulkanDynamicRHI::Get());
					const auto Reject = [&](const FRHITransitionDesc& Invalid) {
						EXPECT_FALSE(GDynamicRHI->RHICreateTransition(Invalid));
						EXPECT_FALSE(FVulkanTransition::Create(Device, Invalid, true));
						EXPECT_FALSE(FVulkanTransition::Create(Device, Invalid, false));
					};
					Reject({});
					auto Invalid = Forward;
					Reject({G, G, {}});
					Invalid.SrcPipelines = ERHIPipeline::None; Reject(Invalid);
					Invalid = Forward; Invalid.DstPipelines = ERHIPipeline::None; Reject(Invalid);
					Invalid = Forward; Invalid.Infos[0].Texture = nullptr; Reject(Invalid);
					Invalid = Forward; Invalid.Infos[0].Range.NumMips = 0; Reject(Invalid);
					Invalid = Forward; Invalid.Infos[0].Range.FirstMip = UINT32_MAX; Reject(Invalid);
					Invalid = Forward; Invalid.Infos[0].Range.Aspects = ERHITextureAspect::Depth; Reject(Invalid);
					Invalid = Forward; Invalid.Infos.push_back(Invalid.Infos.front()); Reject(Invalid);
					auto Buffer = GDynamicRHI->RHICreateBuffer(Commands,
						FRHIBufferCreateDesc::Create("HandoffValidation", 64, 4,
							EBufferUsageFlags::Static | EBufferUsageFlags::SourceCopy | EBufferUsageFlags::DestinationCopy));
					ASSERT_TRUE(Buffer);
					FRHITransitionDesc BufferDesc{G, C,
						{FRHITransitionInfo::Whole(Buffer, ERHIAccess::None, ERHIAccess::TransferWrite)}};
					Invalid = BufferDesc; Invalid.Infos[0].Buffer = nullptr; Reject(Invalid);
					Invalid = BufferDesc; Invalid.Infos[0].RequiredAfter = ERHIAccess::DepthStencilReadWrite; Reject(Invalid);
					Invalid = BufferDesc; Invalid.Infos.push_back(Invalid.Infos.front()); Reject(Invalid);
					FRHICommandList Finite;
					FRHICommandList& Handoff = bFinite ? Finite : static_cast<FRHICommandList&>(Commands);
					Handoff.SwitchPipeline(G);
					const auto Release = Handoff.BeginGPUSubmission({.Queue = Queues.Graphics});
					Handoff.BeginTransition(ToCompute);
					Handoff.EndGPUSubmission();
					const auto Compute = Handoff.BeginGPUSubmission({.Queue = Queues.Compute});
					Handoff.BeginDiagnosticRegion("ComputeHandoff");
					Handoff.EndTransition(ToCompute);
					Handoff.BeginTransition(ToGraphics);
					Handoff.EndDiagnosticRegion();
					Handoff.EndGPUSubmission();
					const auto Join = Handoff.BeginGPUSubmission({.Queue = Queues.Graphics});
					Handoff.EndTransition(ToGraphics);
					Handoff.SetTrackedAccess(std::array{FRHITrackedAccessInfo{Texture.GetReference(), ERHIAccess::GraphicsShaderRead, G}});
					Handoff.EndGPUSubmission();
					if (bFinite)
					{
						Finite.FinishRecording();
						Commands.QueueCommandList(std::move(Finite));
					}
					Commands.GetExecutor().SubmitFence(ERHISubmitFlags::None).Wait();
					EXPECT_EQ(Release.GetState(), ERHIGPUSubmissionState::Pending);
					EXPECT_EQ(Compute.GetState(), ERHIGPUSubmissionState::Pending);
					EXPECT_EQ(Join.GetState(), ERHIGPUSubmissionState::Pending);
					EXPECT_EQ(FRHIGPUSyncPointBackend::GetPoint(Compute).Queue, Queues.Compute);
					EXPECT_EQ(FRHIGPUSyncPointBackend::GetPoint(Join).Value, 0u);
					EXPECT_EQ(FRHIGPUSyncPointBackend::GetPoint(Release).Value, 0u);
					EXPECT_NE(Join, Release);
					ToCompute.reset(); ToGraphics.reset();
					FByteBuffer Actual;
					ASSERT_TRUE(GDynamicRHI->RHIReadTexture2D(Commands, Texture, 0, 0, Actual));
					const auto Bytes = std::as_bytes(std::span{Expected});
					EXPECT_EQ(Actual, (FByteBuffer(Bytes.begin(), Bytes.end())));
					EXPECT_EQ(Join.GetState(), ERHIGPUSubmissionState::Complete);
					EXPECT_GT(FRHIGPUSyncPointBackend::GetPoint(Join).Value, FRHIGPUSyncPointBackend::GetPoint(Release).Value);
					FRDGBuilder Graph;
					Graph.Configure({.bEnableAsyncCompute = true});
					const auto Imported = Graph.RegisterExternalTexture(Texture, "Imported",
						ERHIAccess::GraphicsShaderRead, ERHIAccess::GraphicsShaderRead);
					for (uint32 Index = 0; Index < 3; ++Index)
					{
						const bool bCompute = Index != 1;
						auto Params = Graph.AllocParameters<FOwnershipReadParameters>();
						Params->Texture = {Imported, {ERHITextureAspect::Color, 0, 1, 0, 1}, ERDGUse::Read,
							bCompute ? ERHIAccess::ComputeShaderRead : ERHIAccess::GraphicsShaderRead};
						const auto Pass = Graph.AddPass(std::to_string(Index),
							bCompute ? ERDGPassType::Compute : ERDGPassType::Graphics, Params,
							[](FRHICommandList& List, const FOwnershipReadParameters& Values) {
								EXPECT_NE(Values.Texture.Texture->GetRHI(), nullptr);
								List.BeginDiagnosticRegion("RDGOwnershipRead");
								List.EndDiagnosticRegion();
							});
						if (bCompute) Graph.SetPassAsyncComputeEligible(Pass);
					}
					Graph.Execute(Commands);

					Commands.GetExecutor().SubmitFence(ERHISubmitFlags::None).Wait();
					ASSERT_EQ(FRDGBuilderTestAccessor::GetSubmissionSyncPoints(Graph).size(), 4u);
					for (uint32 Index = 0; Index < 4; ++Index)
					{
						EXPECT_EQ(FRDGBuilderTestAccessor::GetSubmissionSyncPoints(Graph)[Index].GetState(), ERHIGPUSubmissionState::Pending);
						EXPECT_EQ(FRHIGPUSyncPointBackend::GetPoint(FRDGBuilderTestAccessor::GetSubmissionSyncPoints(Graph)[Index]).Queue,
							Index % 2 == 0 ? Queues.Compute : Queues.Graphics);
					}
					Actual.clear();
					ASSERT_TRUE(GDynamicRHI->RHIReadTexture2D(Commands, Texture, 0, 0, Actual));
					EXPECT_EQ(Actual, (FByteBuffer(Bytes.begin(), Bytes.end())));
					// Readback waits for its graphics copy. The compute interrupt
					// may publish later even though the join has executed on the GPU.
					for (const auto& LogicalSignal : FRDGBuilderTestAccessor::GetSubmissionSyncPoints(Graph))
					{
						const auto State = LogicalSignal.GetState();
						if (FRHIGPUSyncPointBackend::GetPoint(LogicalSignal).Queue == Queues.Graphics)
							EXPECT_EQ(State, ERHIGPUSubmissionState::Complete);
						else
						{
							EXPECT_TRUE(State == ERHIGPUSubmissionState::Submitted || State == ERHIGPUSubmissionState::Complete);
							EXPECT_EQ(GDynamicRHI->RHIWaitForCompletion(LogicalSignal, 1'000'000'000), ERHIGPUWaitResult::Complete);
						}
					}
					return;
				}
				if (TransferSync2)
				{
					if (*TransferSync2 && !GDynamicRHI->RHIGetCapabilities()->bSupportsSynchronization2)
						GTEST_SKIP() << "Synchronization2 ownership barriers unavailable";
					const auto Result = RunVulkanQueueHandoffForTesting(*TransferSync2);
					EXPECT_TRUE(Result.bBufferMatched);
					EXPECT_TRUE(Result.bTextureMatched);
					EXPECT_TRUE(Result.bRetainedUntilCompletion);
					EXPECT_TRUE(Result.bReleasedAfterCompletion);
					EXPECT_TRUE(Result.bOwnershipMatched);
					return;
				}
				RunVulkanComputeGateForTesting([&](const std::function<void()>&) {
					auto& Commands = FRHICommandListImmediate::Get();
					auto Texture = GDynamicRHI->RHICreateTexture(Commands,
						FRHITextureCreateDesc::Create2D("IndependentReadback", 1, 1, EPixelFormat::RGBA8_UNORM)
							.SetFlags(ETextureCreateFlags::ShaderResource | ETextureCreateFlags::CPUReadback));
					ASSERT_TRUE(Texture);
					const auto& ArenaConfig = GetVulkanDeviceForTest(FVulkanDynamicRHI::Get())->GetUploadArena().GetConfig();
					const auto PageSize = static_cast<uint32>(ArenaConfig.PageSize);
					auto Destination = GDynamicRHI->RHICreateBuffer(Commands,
						FRHIBufferCreateDesc::Create("IndependentUpload", PageSize, 4,
							EBufferUsageFlags::Static | EBufferUsageFlags::DestinationCopy));
					ASSERT_TRUE(Destination);
					const auto Blocked = Commands.BeginGPUSubmission({.Queue = Queues.Compute});
					Commands.EndGPUSubmission();
					const auto UploadClass = static_cast<uint32>(ERHIMemoryAllocationClass::TransferUpload);
					const auto Before = GDynamicRHI->RHIGetMemoryStatistics().Classes[UploadClass];
					FRHICommandList Uploads;
					const FByteBuffer Page(PageSize, std::byte{0x5a});
					for (uint32 Index = 0; Index < ArenaConfig.MaxPageCount; ++Index)
						Uploads.WriteBuffer(Destination, 0, Page);
					const FByteBuffer Expected(4, std::byte{0x37});
					Uploads.UpdateTexture2D(Texture, 0, 0, FUpdateTextureRegion2D(0, 0, 0, 0, 1, 1), 4, Expected);
					Uploads.FinishRecording();
					Commands.QueueCommandList(std::move(Uploads));
					FByteBuffer Actual;
					ASSERT_TRUE(Commands.ReadTexture2D(Texture, 0, 0, Actual));
					EXPECT_EQ(Actual, Expected);
					// Queue-scoped uploads can execute without a list pipeline.
					EXPECT_EQ(Texture->GetTrackedAccess().Pipelines, ERHIPipeline::Graphics);
					Commands.GetExecutor().ExecuteSynchronousOperation(false, [] {
						GetVulkanDeviceForTest(FVulkanDynamicRHI::Get())->GetUploadArena().ReclaimCompleted();
					});
					const auto After = GDynamicRHI->RHIGetMemoryStatistics().Classes[UploadClass];
					EXPECT_EQ(After.ArenaWaitCount, Before.ArenaWaitCount);
					EXPECT_GT(After.ArenaOverflowCount, Before.ArenaOverflowCount);
					EXPECT_EQ(After.ArenaCapacityBytes, ArenaConfig.PageSize * ArenaConfig.MaxPageCount);
					EXPECT_EQ(GDynamicRHI->RHIWaitForCompletion(Blocked, 0), ERHIGPUWaitResult::Timeout);
				});
				const auto Result = RunVulkanCrossQueueWaitForTesting();
				EXPECT_TRUE(Result.bConsumerBlocked);
				EXPECT_TRUE(Result.bFramePacingIndependent);
				EXPECT_TRUE(Result.bRetirementBlocked);
				EXPECT_TRUE(Result.bTransferReuseBlocked);
				EXPECT_TRUE(Result.bTransferReusedAfterCompletion);
				EXPECT_TRUE(Result.bBatchOrdered);
				EXPECT_TRUE(Result.bBatchCycleRejected);
				EXPECT_TRUE(Result.bBatchMissingProducerRejected);
				EXPECT_TRUE(Result.bBatchIgnoresUnassignedRecording);
				EXPECT_TRUE(Result.bUniformReuseBlocked);
				EXPECT_TRUE(Result.bUniformReusedAfterCompletion);
				if (Result.bTimingSupported)
				{
					EXPECT_TRUE(Result.bTimingBlocked);
					EXPECT_TRUE(Result.bTimingCompleted);
				}
				EXPECT_TRUE(Result.bCompleted);
				EXPECT_NE(Result.Producer.Queue, Result.Consumer.Queue);
			});
		}
	}

	using FVulkanInlineCompletionTests = TVulkanRHITest<ERHIExecutionMode::Inline>;
	using FVulkanThreadedCompletionTests = TVulkanRHITest<ERHIExecutionMode::Threaded>;

	TEST_F(FVulkanInlineCompletionTests, SameQueueTransitionWithoutEventsPreservesUpload)
	{
		RunVulkanTestFrame([&] {
			ASSERT_FALSE(GDynamicRHI->RHIGetQueueCapabilities().bSplitBarriers);
			auto& Commands = FRHICommandListImmediate::Get();
			Commands.SwitchPipeline(ERHIPipeline::Graphics);
			auto Texture = GDynamicRHI->RHICreateTexture(Commands,
				FRHITextureCreateDesc::Create2D("NoEvent", 4, 4, EPixelFormat::RGBA8_UNORM)
					.SetFlags(ETextureCreateFlags::ShaderResource | ETextureCreateFlags::CPUReadback));
			ASSERT_TRUE(Texture);
			std::array<uint8, 64> Expected;
			Expected.fill(71);
			const auto Bytes = std::as_bytes(std::span{Expected});
			Commands.UpdateTexture2D(Texture, 0, 0, FUpdateTextureRegion2D(0, 0, 0, 0, 4, 4), 16, Bytes);
			auto Split = GDynamicRHI->RHICreateTransition({ERHIPipeline::Graphics, ERHIPipeline::Graphics,
				{FRHITransitionInfo::Whole(Texture.GetReference(), ERHIAccess::TransferWrite, ERHIAccess::TransferRead)}});
			ASSERT_TRUE(Split);
			Commands.BeginTransition(Split);
			Commands.EndTransition(Split);
			Commands.SetTrackedAccess(std::array{
				FRHITrackedAccessInfo{Texture.GetReference(), ERHIAccess::TransferRead, ERHIPipeline::Graphics}});
			FByteBuffer Actual;
			ASSERT_TRUE(GDynamicRHI->RHIReadTexture2D(Commands, Texture, 0, 0, Actual));
			EXPECT_EQ(Actual, (FByteBuffer(Bytes.begin(), Bytes.end())));
			EXPECT_FALSE(std::static_pointer_cast<FVulkanTransition>(Split)->GetEvent());
		});
	}

	TEST(FVulkanSubmitPlanTests, WaitCoverageRespectsProducerScopeAndFirstUse)
	{
		FVulkanSubmitPlan Plan(true);
		const FVulkanSubmitPlan::FBoundary Commands{.HasCommands = true};
		Plan.BeginPayload();
		Plan.AddWait({{1}, 2});
		Plan.AddWait({{1}, 5});
		Plan.AddWait({{1}, 3});
		EXPECT_TRUE(Plan.FinishPayload(Commands));
		ASSERT_EQ(Plan.PendingWaits().size(), 1u);
		EXPECT_EQ(Plan.PendingWaits().front().Value, 5u);

		Plan.BeginPayload();
		Plan.AddWait({{1}, 4});
		EXPECT_FALSE(Plan.FinishPayload(Commands));
		EXPECT_TRUE(Plan.PendingWaits().empty());
		Plan.BeginPayload();
		Plan.AddWait({{1}, 5});
		Plan.AddWait({{2}, 1});
		EXPECT_TRUE(Plan.FinishPayload(Commands));
		ASSERT_EQ(Plan.PendingWaits().size(), 1u);
		EXPECT_EQ(Plan.PendingWaits().front().Queue.Index, 2u);
		Plan.BeginPayload();
		Plan.AddWait({{1}, 6});
		EXPECT_TRUE(Plan.FinishPayload(Commands));
		ASSERT_EQ(Plan.PendingWaits().size(), 1u);
		EXPECT_EQ(Plan.PendingWaits().front().Value, 6u);
	}

	TEST(FVulkanSubmitPlanTests, SignalsTimingBinaryAndEmptyPayloadsPreserveBoundaries)
	{
		using FBoundary = FVulkanSubmitPlan::FBoundary;
		const FBoundary Commands{.HasCommands = true};
		for (auto Boundary : {FBoundary{}, FBoundary{.HasCommands = true, .BinarySemaphore = true},
			FBoundary{.HasCommands = true, .Signal = true}, FBoundary{.HasCommands = true, .TimingEnd = true}})
		{
			FVulkanSubmitPlan Plan(true);
			EXPECT_TRUE(Plan.FinishPayload(Commands));
			EXPECT_EQ(Plan.FinishPayload(Boundary), Boundary.BinarySemaphore || !Boundary.HasCommands);
			EXPECT_TRUE(Plan.FinishPayload(Commands));
		}
		FVulkanSubmitPlan Reference(false);
		for (uint64 Value : {5u, 3u})
		{
			Reference.BeginPayload();
			Reference.AddWait({{1}, Value});
			EXPECT_TRUE(Reference.FinishPayload(Commands));
			ASSERT_EQ(Reference.PendingWaits().size(), 1u);
			EXPECT_EQ(Reference.PendingWaits().front().Value, Value);
		}
	}

	TEST(FVulkanCompletionIntegrationTests, SubmissionThreadOverlapsReplayAndPublishesOnDrain)
	{
		Testing::FScopedEnvironmentVariable Queues("DURIN_VULKAN_COMPUTE_QUEUE", "auto");
		for (const char* Policy : {"on", "off"})
		{
			Testing::FScopedEnvironmentVariable Override("DURIN_VULKAN_SUBMISSION_THREAD", Policy);
			Testing::FScopedRHIEnvironment Environment(ERHIBackend::Vulkan, ERHIExecutionMode::Threaded);
			Testing::RunOnRHIRenderingThreadForTests([&] {
				auto& Device = *GetVulkanDeviceForTest(FVulkanDynamicRHI::Get());
				const bool Enabled = Device.SupportsTimelineSemaphores() && std::string_view(Policy) == "on";
				ASSERT_EQ(Device.GetSubmissionCoordinator().UsesSubmissionThread(), Enabled);
				struct FGate final : IVulkanSubmissionObserver
				{
					explicit FGate(FVulkanDevice& InDevice) : Device(InDevice) {}
					FVulkanDevice& Device;
					std::binary_semaphore ProducerEntered{0}, ReplayContinued{0};
					bool Worker = false, Overlapped = false;
					uint32 Plans = 0, Calls = 0, WorkerPlans = 0;
					size_t Peak = 0;
					uint64 ProducerValue = 0, MatchingWaits = 0;
					void OnRequestStart(size_t Depth, FClock::time_point, FClock::time_point) noexcept override
					{
						Peak = std::max(Peak, Depth);
					}
					void OnSchedule(size_t, FClock::time_point, FClock::time_point) noexcept override
					{
						++Plans;
						if (FVulkanSubmissionCoordinator::IsSubmissionThread(Device)) ++WorkerPlans;
					}
					void OnWait(EWait, FClock::time_point, FClock::time_point) noexcept override {}
					void OnSubmit(FRHIQueueId Queue, uint64 Value, std::span<const vk::SubmitInfo> Infos,
						FClock::time_point, FClock::time_point) noexcept override
					{
						Worker = FVulkanSubmissionCoordinator::IsSubmissionThread(Device);
						if (++Calls == 1)
						{
							ProducerValue = Value;
							if (Worker)
							{
								ProducerEntered.release();
								Overlapped = ReplayContinued.try_acquire_for(std::chrono::seconds(3));
							}
							return;
						}
						if (Queue == Device.GetGraphicsQueue()->GetId() || Infos.size() != 1) return;
						const auto& Info = Infos.front();
						const auto* Timeline = static_cast<const vk::TimelineSemaphoreSubmitInfo*>(Info.pNext);
						if (Info.waitSemaphoreCount == 1 && Timeline && Timeline->waitSemaphoreValueCount == 1
							&& Info.pWaitSemaphores[0] == Device.GetGraphicsQueue()->GetTimelineSemaphore()
							&& Timeline->pWaitSemaphoreValues[0] == ProducerValue)
							++MatchingWaits;
					}
				} Gate(Device);
				auto& Commands = FRHICommandListImmediate::Get();
				FRHIGPUSyncPointRef Point;
				std::array<FRHIGPUSyncPointRef, 32> Consumers;
				bool PendingDuringReplay = false;
				Commands.EnqueueLambda([&] {
					Device.SetSubmissionObserver(&Gate);
					auto& Context = *Device.GetImmediateContext();
					Context.GetCommandBuffer();
					Point = Context.GetRecordingSyncPoint();
					static_cast<IRHICommandContext&>(Context).RHISubmitCommands();
					if (Enabled) EXPECT_TRUE(Gate.ProducerEntered.try_acquire_for(std::chrono::seconds(3)));
					// Queue dependent batches while the producer cannot yet
					// publish its value. No RHI-side preflight may join it.
					auto& Queue = Device.GetComputeQueue() ? *Device.GetComputeQueue() : *Device.GetGraphicsQueue();
					for (auto& Consumer : Consumers)
					{
						Consumer = Queue.CreateSyncPoint();
						std::vector<std::unique_ptr<FVulkanPayload>> Next;
						Next.push_back(std::make_unique<FVulkanPayload>(Queue, Consumer));
						Next.back()->AddCompletionWait(Point);
						FRHISubmissionTestAccess::Submit(static_cast<IRHICommandContext&>(Context),
							std::make_unique<FVulkanPlatformCommandBatch>(std::move(Next)));
					}
					PendingDuringReplay = Point.GetState() == ERHIGPUSubmissionState::Pending
						&& std::ranges::all_of(Consumers, [](const auto& P) {
							return P.GetState() == ERHIGPUSubmissionState::Pending;
						});
					Gate.ReplayContinued.release();
				});
				Commands.GetExecutor().SubmitFence(ERHISubmitFlags::None).Wait();
				GCommandListExecutor.ExecuteSynchronousOperation(false, [&] {
					Device.SetSubmissionObserver(nullptr);
					Device.GetGraphicsQueue()->WaitForAll();
					if (Device.GetComputeQueue()) Device.GetComputeQueue()->WaitForAll();
				});
				EXPECT_GT(FRHIGPUSyncPointBackend::GetPoint(Point).Value, 0u);
				EXPECT_EQ(Gate.Plans, Consumers.size() + 1);
				EXPECT_EQ(Gate.Calls, Gate.Plans);
				EXPECT_EQ(Gate.WorkerPlans, Enabled ? Gate.Plans : 0u);
				EXPECT_EQ(Gate.Peak, Enabled ? Consumers.size() : 0u);
				for (const auto& Consumer : Consumers) EXPECT_TRUE(Consumer.IsComplete());
				EXPECT_EQ(Gate.ProducerValue, FRHIGPUSyncPointBackend::GetPoint(Point).Value);
				EXPECT_EQ(Gate.MatchingWaits, Device.GetComputeQueue() ? Consumers.size() : 0u);
				EXPECT_EQ(Gate.Worker, Enabled);
				EXPECT_EQ(Gate.Overlapped, Enabled);
				EXPECT_EQ(PendingDuringReplay, Enabled);
				EXPECT_TRUE(Point.IsComplete());
			});
		}
	}

	TEST(FVulkanCompletionIntegrationTests, DriverDrainRetiresAcceptedPrefixAndCancelsMissingWait)
	{
		Testing::FScopedEnvironmentVariable Worker("DURIN_VULKAN_SUBMISSION_THREAD", "on");
		Testing::FScopedRHIEnvironment Environment(ERHIBackend::Vulkan, ERHIExecutionMode::Threaded);
		Testing::RunOnRHIRenderingThreadForTests([&] {
			auto& Device = *GetVulkanDeviceForTest(FVulkanDynamicRHI::Get());
			// A direct handoff also reports unresolved work at the backend drain.
			GCommandListExecutor.ExecuteSynchronousOperation(false, [&] {
				auto& Queue = *Device.GetGraphicsQueue();
				auto Make = [&] { return std::make_unique<FVulkanPayload>(Queue, Queue.CreateSyncPoint()); };
				auto Missing = Make();
				std::vector<std::unique_ptr<FVulkanPayload>> Batch;
				const auto Prefix = Batch.emplace_back(Make())->GetSyncPoint();
				auto& Tail = Batch.emplace_back(Make());
				Tail->AddCompletionWait(Missing->GetSyncPoint());
				const auto Blocked = Tail->GetSyncPoint();
				auto& Context = static_cast<IRHICommandContext&>(*Device.GetImmediateContext());
				auto Submit = [&] {
					FRHISubmissionTestAccess::Submit(Context, std::make_unique<FVulkanPlatformCommandBatch>(std::move(Batch)));
					Device.GetSubmissionCoordinator().DrainSubmissions();
				};
				EXPECT_THROW(Submit(), std::runtime_error);
				EXPECT_EQ(Queue.WaitForSyncPoint(Prefix, UINT64_MAX), ERHIGPUWaitResult::Complete);
				EXPECT_EQ(Blocked.GetState(), ERHIGPUSubmissionState::Canceled);
				EXPECT_EQ(Missing->GetSyncPoint().GetState(), ERHIGPUSubmissionState::Pending);
			});
		});
	}

	TEST(FVulkanCompletionIntegrationTests, IdleBoundarySubmitsTheProducerBeforeJoiningReplay)
	{
		Testing::FScopedEnvironmentVariable Worker("DURIN_VULKAN_SUBMISSION_THREAD", "on");
		Testing::FScopedEnvironmentVariable Queues("DURIN_VULKAN_COMPUTE_QUEUE", "auto");
		Testing::FScopedRHIEnvironment Environment(ERHIBackend::Vulkan, ERHIExecutionMode::Threaded);
		if (!GDynamicRHI->RHIGetQueueCapabilities().HasIndependentComputeQueue())
			GTEST_SKIP() << "Independent compute queue unavailable";
		Testing::RunOnRHIRenderingThreadForTests([] {
			auto& Device = *GetVulkanDeviceForTest(FVulkanDynamicRHI::Get());
			ASSERT_TRUE(Device.GetSubmissionCoordinator().UsesSubmissionThread());
			auto& Commands = FRHICommandListImmediate::Get();
			Commands.EnqueueLambda([&] {
				auto& Coordinator = Device.GetSubmissionCoordinator();
				auto& Queue = *Device.GetGraphicsQueue();
				const auto Prior = SubmitTestPayload(Coordinator, std::make_unique<FVulkanPayload>(Queue, Queue.CreateSyncPoint()));
				auto& Graphics = *Device.GetImmediateContext();
				Graphics.GetCommandBuffer();
				const auto Producer = Graphics.GetRecordingSyncPoint();
				auto& Compute = *Device.GetComputeQueue();
				const auto Consumer = Compute.CreateSyncPoint();
				std::vector<std::unique_ptr<FVulkanPayload>> Batch;
				Batch.emplace_back(std::make_unique<FVulkanPayload>(Compute, Consumer))->AddCompletionWait(Producer);
				FRHISubmissionTestAccess::Submit(Graphics, std::make_unique<FVulkanPlatformCommandBatch>(std::move(Batch)));
				// Waiting for an earlier submission must not close the parked consumer.
				EXPECT_EQ(Queue.WaitForSyncPoint(Prior, UINT64_MAX), ERHIGPUWaitResult::Complete);
				EXPECT_TRUE(Prior.IsComplete());
				EXPECT_EQ(Consumer.GetState(), ERHIGPUSubmissionState::Pending);
				// The consumer can park until the idle boundary seals the graphics tail.
				Graphics.GetHighestLevelContext().RHIBlockUntilGPUIdle();
				EXPECT_TRUE(Producer.IsComplete());
				EXPECT_TRUE(Consumer.IsComplete());
			});
			Commands.GetExecutor().SubmitFence(ERHISubmitFlags::None).Wait();
		});
	}

	TEST(FVulkanCompletionIntegrationTests, EndOfPipeEnqueueDoesNotJoinSubmissionThread)
	{
		Testing::FScopedEnvironmentVariable Worker("DURIN_VULKAN_SUBMISSION_THREAD", "on");
		Testing::FScopedRHIEnvironment Environment(ERHIBackend::Vulkan, ERHIExecutionMode::Threaded);
		Testing::RunOnRHIRenderingThreadForTests([] {
			auto& Device = *GetVulkanDeviceForTest(FVulkanDynamicRHI::Get());
			auto& Coordinator = Device.GetSubmissionCoordinator();
			if (!Coordinator.UsesSubmissionThread()) GTEST_SKIP() << "No submission thread";
			struct FGate final : IVulkanSubmissionObserver
			{
				std::binary_semaphore Returned{0};
				bool Joined = false;
				size_t Scheduled = 0;
				void OnSchedule(size_t Count, FClock::time_point, FClock::time_point) noexcept override { Scheduled += Count; }
				void OnWait(EWait, FClock::time_point, FClock::time_point) noexcept override {}
				void OnRequestStart(size_t, FClock::time_point, FClock::time_point) noexcept override
				{
					Joined = !Returned.try_acquire_for(std::chrono::seconds(3));
				}
				void OnSubmit(FRHIQueueId, uint64, std::span<const vk::SubmitInfo>,
					FClock::time_point, FClock::time_point) noexcept override {}
			} Gate;
			GCommandListExecutor.ExecuteSynchronousOperation(false, [&] {
				Device.WaitUntilIdle();
				Device.SetSubmissionObserver(&Gate);
				std::atomic<bool> Done = false;
				Coordinator.EnqueueEndOfPipeTask([&](bool Completed) { Done = Completed; });
				EXPECT_FALSE(Done.load());
				Gate.Returned.release();
				Device.SetSubmissionObserver(nullptr);
				Device.WaitUntilIdle();
				EXPECT_FALSE(Gate.Joined);
				EXPECT_EQ(Gate.Scheduled, Device.GetPhysicalQueues().size());
				EXPECT_TRUE(Done.load());
			});
		});
	}

	TEST(FVulkanCompletionIntegrationTests, ReadbackCopiesOutliveTheExecutorFence)
	{
		Testing::FScopedEnvironmentVariable Worker("DURIN_VULKAN_SUBMISSION_THREAD", "on");
		Testing::FScopedRHIEnvironment Environment(ERHIBackend::Vulkan, ERHIExecutionMode::Threaded);
		Testing::RunOnRHIRenderingThreadForTests([&] {
			auto& Device = *GetVulkanDeviceForTest(FVulkanDynamicRHI::Get());
			if (!Device.GetSubmissionCoordinator().UsesSubmissionThread()) GTEST_SKIP() << "No submission thread";
			auto& Commands = FRHICommandListImmediate::Get();
			const FByteBuffer Bytes(64, std::byte{0x52});
			auto Desc = FRHIBufferCreateDesc::Create("OverlapBuffer", 64, 4, EBufferUsageFlags::SourceCopy);
			Desc.InitialData = {Bytes.data(), Desc.Size};
			auto Buffer = GDynamicRHI->RHICreateBuffer(Commands, Desc);
			auto Texture = GDynamicRHI->RHICreateTexture(Commands,
				FRHITextureCreateDesc::Create2D("OverlapTexture", 4, 4, EPixelFormat::RGBA8_UNORM)
					.SetFlags(ETextureCreateFlags::ShaderResource | ETextureCreateFlags::CPUReadback));
			ASSERT_TRUE(Texture && Buffer);
			Commands.UpdateTexture2D(Texture, 0, 0, {0, 0, 0, 0, 4, 4}, 16, Bytes);
			Commands.Transition({Texture, {ERHITextureAspect::Color, 0, 1, 0, 1},
				ERHIAccess::TransferWrite, ERHIAccess::GraphicsShaderRead});
			Commands.ImmediateFlush(EImmediateFlushType::FlushRHIThread);

			struct FGate final : IVulkanSubmissionObserver
			{
				std::binary_semaphore DriverReturned{0}, ReplayFinished{0}, Publish{0};
				uint32 Calls = 0;
				bool TimedOut = false;
				void OnSchedule(size_t, FClock::time_point, FClock::time_point) noexcept override {}
				void OnWait(EWait, FClock::time_point, FClock::time_point) noexcept override {}
				void OnSubmit(FRHIQueueId, uint64, std::span<const vk::SubmitInfo>,
					FClock::time_point, FClock::time_point) noexcept override
				{
					if (++Calls != 1) return;
					DriverReturned.release();
					TimedOut = !Publish.try_acquire_for(std::chrono::seconds(6));
				}
			} Gate;
			GCommandListExecutor.ExecuteSynchronousOperation(false, [&] { Device.SetSubmissionObserver(&Gate); });
			const auto Pixels = Commands.EnqueueTextureReadback(Texture);
			auto First = Commands.GetExecutor().SubmitFence(ERHISubmitFlags::None);
			FRHIGPUBufferReadback Copy;
			Copy.EnqueueCopy(Commands, Buffer, 64);
			Commands.EnqueueLambda([&] { Gate.ReplayFinished.release(); });
			auto Fence = Commands.GetExecutor().SubmitFence(ERHISubmitFlags::None);
			EXPECT_TRUE(Gate.DriverReturned.try_acquire_for(std::chrono::seconds(2)));
			EXPECT_TRUE(Gate.ReplayFinished.try_acquire_for(std::chrono::seconds(2)));
			// CPU close must finish while the submission worker is still
			// prevented from publishing the first driver's return.
			Fence.Wait();
			EXPECT_TRUE(First.IsComplete());
			EXPECT_FALSE(Pixels->IsReady());
			EXPECT_FALSE(Copy.IsReady());
			Gate.Publish.release();
			GCommandListExecutor.ExecuteSynchronousOperation(false, [&] {
				Device.SetSubmissionObserver(nullptr);
				Device.WaitUntilIdle();
			});
			EXPECT_FALSE(Gate.TimedOut);
			EXPECT_EQ(Gate.Calls, 2u);
			Commands.PollReadbacks();
			Commands.GetExecutor().SubmitFence(ERHISubmitFlags::None).Wait();
			FByteBuffer Result;
			ASSERT_TRUE(Pixels->TakePixels(Result));
			EXPECT_EQ(Result, Bytes);
			ASSERT_TRUE(Copy.Wait(Commands));
			const auto* Data = Copy.Lock(64);
			ASSERT_TRUE(Data);
			EXPECT_EQ(std::memcmp(Data, Bytes.data(), 64), 0);
			Copy.Unlock();
		});
	}

	TEST(FVulkanCompletionIntegrationTests, SubmissionFailureCancelsUnacceptedPayloadsAndRecovers)
	{
		Testing::FScopedEnvironmentVariable Worker("DURIN_VULKAN_SUBMISSION_THREAD", "on");
		Testing::FScopedRHIEnvironment Environment(ERHIBackend::Vulkan, ERHIExecutionMode::Threaded);
		Testing::RunOnRHIRenderingThreadForTests([&] {
			auto& Device = *GetVulkanDeviceForTest(FVulkanDynamicRHI::Get());
			if (!Device.GetSubmissionCoordinator().UsesSubmissionThread()) GTEST_SKIP() << "No submission thread";
			struct FGate final : IVulkanSubmissionObserver
			{
				std::binary_semaphore Started{0}, Resume{0};
				size_t Requests = 0;
				bool TimedOut = false;
				void OnRequestStart(size_t, FClock::time_point, FClock::time_point) noexcept override
				{
					if (++Requests != 1) return;
					Started.release();
					TimedOut = !Resume.try_acquire_for(std::chrono::seconds(3));
				}
				void OnWait(EWait, FClock::time_point, FClock::time_point) noexcept override {}
				void OnSchedule(size_t, FClock::time_point, FClock::time_point) noexcept override {}
				void OnSubmit(FRHIQueueId, uint64, std::span<const vk::SubmitInfo>,
					FClock::time_point, FClock::time_point) noexcept override {}
			} Gate;
			auto& Commands = FRHICommandListImmediate::Get();
			Commands.EnqueueLambda([&] {
				Device.SetSubmissionObserver(&Gate);
				auto& Queue = *Device.GetGraphicsQueue();
				std::array<FRHIGPUSyncPointRef, 32> Points;
				auto Submit = [&](size_t I) {
					Points[I] = Queue.CreateSyncPoint();
					std::vector<std::unique_ptr<FVulkanPayload>> Batch;
					Batch.push_back(std::make_unique<FVulkanPayload>(Queue, Points[I]));
					// The queue cannot satisfy a wait on the head itself.
					if (I == 4) Batch.back()->AddCompletionWait(Points[I]);
					FRHISubmissionTestAccess::Submit(static_cast<IRHICommandContext&>(*Device.GetImmediateContext()),
						std::make_unique<FVulkanPlatformCommandBatch>(std::move(Batch)));
				};
				auto& Coordinator = Device.GetSubmissionCoordinator();
				Submit(0);
				EXPECT_TRUE(Gate.Started.try_acquire_for(std::chrono::seconds(3)));
				for (size_t I = 1; I < Points.size(); ++I) Submit(I);
				Gate.Resume.release();
				EXPECT_THROW(Coordinator.DrainSubmissions(), std::runtime_error);
				Device.SetSubmissionObserver(nullptr);
				EXPECT_FALSE(Gate.TimedOut);
				EXPECT_EQ(Gate.Requests, 5u);
				Queue.WaitForAll();
				for (size_t I = 0; I < Points.size(); ++I)
					EXPECT_EQ(Points[I].GetState(), I < 4 ? ERHIGPUSubmissionState::Complete : ERHIGPUSubmissionState::Canceled);
				Submit(0);
				Queue.WaitForAll();
				EXPECT_TRUE(Points[0].IsComplete());
			});
			Commands.GetExecutor().SubmitFence(ERHISubmitFlags::None).Wait();
		});
	}

	TEST(FVulkanCompletionIntegrationTests, GraphicsWaitFinishesWhileComputeIsStillSubmitting)
	{
		Testing::FScopedEnvironmentVariable Worker("DURIN_VULKAN_SUBMISSION_THREAD", "on");
		Testing::FScopedEnvironmentVariable Queues("DURIN_VULKAN_COMPUTE_QUEUE", "auto");
		Testing::FScopedRHIEnvironment Environment(ERHIBackend::Vulkan, ERHIExecutionMode::Threaded);
		if (!GDynamicRHI->RHIGetQueueCapabilities().HasIndependentComputeQueue())
			GTEST_SKIP() << "Independent compute queue unavailable";
		Testing::RunOnRHIRenderingThreadForTests([&] {
			auto& Device = *GetVulkanDeviceForTest(FVulkanDynamicRHI::Get());
			if (!Device.GetSubmissionCoordinator().UsesSubmissionThread()) GTEST_SKIP() << "No submission thread";
			struct FGate final : IVulkanSubmissionObserver
			{
				std::binary_semaphore Resume{0};
				int Calls = 0;
				bool TimedOut = false;
				void OnWait(EWait, FClock::time_point, FClock::time_point) noexcept override {}
				void OnSchedule(size_t, FClock::time_point, FClock::time_point) noexcept override {}
				void OnSubmit(FRHIQueueId, uint64, std::span<const vk::SubmitInfo>,
					FClock::time_point, FClock::time_point) noexcept override
				{
					if (++Calls == 2) TimedOut = !Resume.try_acquire_for(std::chrono::seconds(5));
				}
			} Gate;
			GCommandListExecutor.ExecuteSynchronousOperation(false, [&] {
				Device.SetSubmissionObserver(&Gate);
				auto& Graphics = *Device.GetGraphicsQueue();
				auto& Compute = *Device.GetComputeQueue();
				std::vector<std::unique_ptr<FVulkanPayload>> Batch;
				const auto Draw = Graphics.CreateSyncPoint();
				const auto Dispatch = Compute.CreateSyncPoint();
				Batch.push_back(std::make_unique<FVulkanPayload>(Graphics, Draw));
				Batch.push_back(std::make_unique<FVulkanPayload>(Compute, Dispatch));
				FRHISubmissionTestAccess::Submit(static_cast<IRHICommandContext&>(*Device.GetImmediateContext()),
					std::make_unique<FVulkanPlatformCommandBatch>(std::move(Batch)));
				Graphics.WaitForAll();
				EXPECT_TRUE(Draw.IsComplete());
				EXPECT_EQ(Dispatch.GetState(), ERHIGPUSubmissionState::Pending);
				Gate.Resume.release();
				Device.WaitUntilIdle();
				Device.SetSubmissionObserver(nullptr);
				EXPECT_TRUE(Dispatch.IsComplete());
				EXPECT_EQ(Gate.Calls, 2);
				EXPECT_FALSE(Gate.TimedOut);
			});
		});
	}

	TEST(FVulkanCompletionIntegrationTests, BlockedHeadOnlyParksItsPhysicalQueue)
	{
		Testing::FScopedEnvironmentVariable Worker("DURIN_VULKAN_SUBMISSION_THREAD", "on");
		Testing::FScopedEnvironmentVariable Queues("DURIN_VULKAN_COMPUTE_QUEUE", "auto");
		Testing::FScopedRHIEnvironment Environment(ERHIBackend::Vulkan, ERHIExecutionMode::Threaded);
		if (!GDynamicRHI->RHIGetQueueCapabilities().HasIndependentComputeQueue())
			GTEST_SKIP() << "Independent compute queue unavailable";
		Testing::RunOnRHIRenderingThreadForTests([&] {
			auto& Device = *GetVulkanDeviceForTest(FVulkanDynamicRHI::Get());
			ASSERT_TRUE(Device.GetSubmissionCoordinator().UsesSubmissionThread());
			auto& Commands = FRHICommandListImmediate::Get();
			Commands.EnqueueLambda([&] {
				auto& Graphics = *Device.GetGraphicsQueue();
				auto& Compute = *Device.GetComputeQueue();
				auto& Coordinator = Device.GetSubmissionCoordinator();
				std::vector<std::unique_ptr<FVulkanPayload>> Batch;
				auto Append = [&](FVulkanQueue& Queue) -> FVulkanPayload& {
					return *Batch.emplace_back(std::make_unique<FVulkanPayload>(Queue, Queue.CreateSyncPoint()));
				};
				auto Flush = [&] {
					FRHISubmissionTestAccess::Submit(static_cast<IRHICommandContext&>(*Device.GetImmediateContext()),
						std::make_unique<FVulkanPlatformCommandBatch>(std::move(Batch)));
					Batch.clear();
				};
				for (bool Resolve : {false, true})
				{
					auto Producer = std::make_unique<FVulkanPayload>(Compute, Compute.CreateSyncPoint());
					const auto Alias = FRHIGPUSyncPoint::Create();
					ASSERT_TRUE(Producer->AddSyncPoint(Alias));
					const auto Prefix = Append(Graphics).GetSyncPoint();
					auto& Head = Append(Graphics);
					const auto Blocked = Head.GetSyncPoint();
					// Cancellation of a parked payload must run on the replay owner.
					auto ReleasedOn = std::make_shared<std::thread::id>();
					if (!Resolve)
					{
						struct FReleaseProbe
						{
							std::shared_ptr<std::thread::id> Thread;
							~FReleaseProbe() { *Thread = std::this_thread::get_id(); }
						};
						Head.RetainAllocation(std::make_shared<FReleaseProbe>(ReleasedOn));
					}
					auto FirstProducer = std::make_unique<FVulkanPayload>(Compute, Compute.CreateSyncPoint());
					const auto Later = FirstProducer->GetSyncPoint();
					Head.AddCompletionWait(Later);
					Head.AddCompletionWait(Alias);
					const auto Independent = Append(Compute).GetSyncPoint();
					Flush();
					// Neither exact completion nor a compute queue wait closes the
					// unrelated gap on graphics, even with an empty worker inbox.
					EXPECT_EQ(Graphics.WaitForSyncPoint(Prefix, UINT64_MAX), ERHIGPUWaitResult::Complete);
					Compute.WaitForAll();
					EXPECT_TRUE(Independent.IsComplete());
					// The graphics head stays parked while compute makes progress.
					FRHIGPUSyncPointRef LastCompute;
					for (int I = 0; I < 16; ++I)
					{
						LastCompute = Append(Compute).GetSyncPoint();
						Flush();
					}
					Compute.WaitForAll();
					EXPECT_TRUE(LastCompute.IsComplete());
					EXPECT_EQ(Blocked.GetState(), ERHIGPUSubmissionState::Pending);
					const auto Tail = Append(Graphics).GetSyncPoint();
					// The first wake must resume at the next wait and park again.
					Batch.push_back(std::move(FirstProducer));
					Flush();
					Compute.WaitForAll();
					EXPECT_TRUE(Later.IsComplete());
					EXPECT_EQ(Blocked.GetState(), ERHIGPUSubmissionState::Pending);
					EXPECT_EQ(Tail.GetState(), ERHIGPUSubmissionState::Pending);

					// The graphics marker must stay behind the blocked tail. Its
					// completion event must also close when the tail is rejected.
					std::atomic<int> Retirement = 0;
					Coordinator.EnqueueEndOfPipeTask([&](bool Completed) { Retirement = Completed ? 1 : -1; });
					EXPECT_EQ(Retirement.load(), 0);
					if (Resolve)
					{
						Batch.push_back(std::move(Producer));
						Flush();
						Coordinator.DrainSubmissions();
						EXPECT_LT(FRHIGPUSyncPointBackend::GetPoint(Blocked).Value, FRHIGPUSyncPointBackend::GetPoint(Tail).Value);
					}
					else
					{
						EXPECT_THROW(Graphics.WaitForAll(), std::runtime_error);
						EXPECT_EQ(Blocked.GetState(), ERHIGPUSubmissionState::Canceled);
						EXPECT_EQ(Tail.GetState(), ERHIGPUSubmissionState::Canceled);
						EXPECT_EQ(*ReleasedOn, std::this_thread::get_id());
					}
					Device.WaitUntilIdle();
					EXPECT_EQ(Retirement.load(), Resolve ? 1 : -1);
					EXPECT_TRUE(Prefix.IsComplete());
					EXPECT_TRUE(Independent.IsComplete());
					EXPECT_TRUE(Later.IsComplete());
					EXPECT_EQ(Tail.IsComplete(), Resolve);
				}
			});
			Commands.GetExecutor().SubmitFence(ERHISubmitFlags::None).Wait();
		});
	}

	TEST(FVulkanCompletionIntegrationTests, CrossBatchProducerResolutionAndRecovery)
	{
		Testing::FScopedEnvironmentVariable Worker("DURIN_VULKAN_SUBMISSION_THREAD", "on");
		Testing::FScopedEnvironmentVariable Queues("DURIN_VULKAN_COMPUTE_QUEUE", "auto");
		Testing::FScopedRHIEnvironment Environment(ERHIBackend::Vulkan, ERHIExecutionMode::Threaded);
		if (!GDynamicRHI->RHIGetQueueCapabilities().HasIndependentComputeQueue())
			GTEST_SKIP() << "Independent compute queue unavailable";
		Testing::RunOnRHIRenderingThreadForTests([&] {
			auto& Device = *GetVulkanDeviceForTest(FVulkanDynamicRHI::Get());
			ASSERT_TRUE(Device.GetSubmissionCoordinator().UsesSubmissionThread());
			FVulkanSubmissionProbe Probe(Device);
#if !DURIN_BUILD_SHIPPING
			const auto* TraceDir = std::getenv("DURIN_RENDER_TRACE_DIR");
			RenderTracing::FCapture Capture;
			if (TraceDir) ASSERT_TRUE(Capture.Start(1));
#endif
			auto& Commands = FRHICommandListImmediate::Get();
			Commands.EnqueueLambda([&] {
				auto& Coordinator = Device.GetSubmissionCoordinator();
				auto& Graphics = *Device.GetGraphicsQueue();
				auto& Compute = *Device.GetComputeQueue();
				auto Submit = [&](std::unique_ptr<FVulkanPayload> Payload) {
					std::vector<std::unique_ptr<FVulkanPayload>> Batch;
					Batch.push_back(std::move(Payload));
					FRHISubmissionTestAccess::Submit(static_cast<IRHICommandContext&>(*Device.GetImmediateContext()),
						std::make_unique<FVulkanPlatformCommandBatch>(std::move(Batch)));
				};
				auto Make = [](FVulkanQueue& Queue) {
					return std::make_unique<FVulkanPayload>(Queue, Queue.CreateSyncPoint());
				};

				for (bool Cycle : {false, true})
				{
					auto Producer = Make(Compute);
					auto Consumer = Make(Graphics);
					const auto First = Consumer->GetSyncPoint();
					const auto Second = Producer->GetSyncPoint();
					Consumer->AddCompletionWait(Second);
					if (Cycle) Producer->AddCompletionWait(First);
					Submit(std::move(Consumer));
					if (Cycle) Submit(std::move(Producer));
					EXPECT_THROW(Coordinator.DrainSubmissions(), std::runtime_error);
					EXPECT_EQ(First.GetState(), ERHIGPUSubmissionState::Canceled);
					EXPECT_EQ(Second.GetState(), Cycle ? ERHIGPUSubmissionState::Canceled : ERHIGPUSubmissionState::Pending);
					EXPECT_EQ(FRHIGPUSyncPointBackend::GetPoint(First).Value, 0u);
				}

				// The producer arrives after a burst of consumers waiting on its alias.
				auto Producer = Make(Compute);
				const auto Alias = FRHIGPUSyncPoint::Create();
				ASSERT_TRUE(Producer->AddSyncPoint(Alias));
				std::array<FRHIGPUSyncPointRef, 24> Consumers;
				for (auto& Point : Consumers)
				{
					auto Consumer = Make(Graphics);
					Point = Consumer->GetSyncPoint();
					Consumer->AddCompletionWait(Alias);
					Submit(std::move(Consumer));
				}
				EXPECT_EQ(Consumers.front().GetState(), ERHIGPUSubmissionState::Pending);
				Submit(std::move(Producer));
				Coordinator.DrainSubmissions();
				Graphics.WaitForAll();
				Compute.WaitForAll();
				EXPECT_TRUE(Alias.IsComplete());
				uint64 Last = 0;
				for (const auto& Point : Consumers)
				{
					EXPECT_TRUE(Point.IsComplete());
					const auto Value = FRHIGPUSyncPointBackend::GetPoint(Point).Value;
					EXPECT_GT(Value, Last);
					Last = Value;
				}
			});
			Commands.GetExecutor().SubmitFence(ERHISubmitFlags::None).Wait();
#if !DURIN_BUILD_SHIPPING
			if (TraceDir)
			{
				Capture.Stop();
				std::ofstream Output(std::filesystem::path(TraceDir) / "submission.drt", std::ios::binary);
				ASSERT_EQ(Capture.Dropped(), 0u);
				ASSERT_TRUE(Capture.Write(Output));
			}
#endif
			const auto Sample = Probe.Snapshot();
			EXPECT_EQ(Sample.Requests, 28u);
			EXPECT_EQ(Sample.Graphics.Parks, 3u);
			EXPECT_EQ(Sample.Graphics.Abandoned, 2u);
			EXPECT_EQ(Sample.Graphics.Wakes, 1u);
			EXPECT_EQ(Sample.Graphics.PeakDepth, 24u);
			EXPECT_EQ(Sample.WorkerPlans, 2u);
			EXPECT_EQ(Sample.ScheduledPayloads, 25u);
			EXPECT_EQ(Sample.Calls, 2u);
		});
	}

	TEST(FVulkanCompletionIntegrationTests, CoordinatorDrainsReadyQueuePrefixesBeforeSwitching)
	{
		Testing::FScopedEnvironmentVariable QueueOverride("DURIN_VULKAN_COMPUTE_QUEUE", "auto");
		for (auto Mode : {ERHIExecutionMode::Inline, ERHIExecutionMode::Threaded})
		{
			Testing::FScopedRHIEnvironment Environment(ERHIBackend::Vulkan, Mode);
			if (!GDynamicRHI->RHIGetQueueCapabilities().HasIndependentComputeQueue())
				GTEST_SKIP() << "Independent compute queue unavailable";
			Testing::RunOnRHIRenderingThreadForTests([&] {
				auto& Device = *GetVulkanDeviceForTest(FVulkanDynamicRHI::Get());
				FVulkanSubmissionProbe Probe(Device);
				GCommandListExecutor.ExecuteSynchronousOperation(false, [&] {
					auto& Graphics = *Device.GetGraphicsQueue();
					auto& Compute = *Device.GetComputeQueue();
					auto& Coordinator = Device.GetSubmissionCoordinator();
					std::vector<std::unique_ptr<FVulkanPayload>> Batch;
					auto Append = [&](FVulkanQueue& Queue) -> FVulkanPayload& {
						return *Batch.emplace_back(std::make_unique<FVulkanPayload>(Queue, Queue.CreateSyncPoint()));
					};
					// G0 C0 G1 C1 G2 becomes [G0 G1] [C0 C1] [G2]. Waiting on
					// G1 at C0 would erase the distinction between the two waits.
					const auto G0 = Append(Graphics).GetSyncPoint();
					Append(Compute).AddCompletionWait(G0);
					const auto Alias = FRHIGPUSyncPoint::Create();
					ASSERT_TRUE(Append(Graphics).AddSyncPoint(Alias));
					auto& C1 = Append(Compute);
					C1.AddCompletionWait(Alias);
					auto& Join = Append(Graphics);
					Join.AddCompletionWait(C1.GetSyncPoint());
					const auto Done = Join.GetSyncPoint();
					SubmitTestPayloads(Coordinator, std::move(Batch));
					EXPECT_EQ(Graphics.WaitForSyncPoint(Done, UINT64_MAX), ERHIGPUWaitResult::Complete);
					Compute.WaitForAll();

					const auto Sample = Probe.Snapshot();
					EXPECT_EQ(Sample.Schedules, 3u);
					EXPECT_EQ(Sample.ScheduledPayloads, 5u);
					EXPECT_EQ(Sample.Calls, 3u);
					EXPECT_EQ(Sample.Payloads, 5u);
					EXPECT_EQ(Sample.Waits, 3u);
					Probe.Reset();

					// The driver owns the accepted prefix even if the remaining heads form a cycle.
					Batch.clear();
					const auto Prefix = Append(Graphics).GetSyncPoint();
					auto& Left = Append(Compute);
					auto& Right = Append(Graphics);
					const auto L = Left.GetSyncPoint(), R = Right.GetSyncPoint();
					Left.AddCompletionWait(R);
					Right.AddCompletionWait(L);
					EXPECT_THROW(SubmitTestPayloads(Coordinator, std::move(Batch)), std::runtime_error);
					EXPECT_EQ(Graphics.WaitForSyncPoint(Prefix, UINT64_MAX), ERHIGPUWaitResult::Complete);
					EXPECT_EQ(L.GetState(), ERHIGPUSubmissionState::Canceled);
					EXPECT_EQ(R.GetState(), ERHIGPUSubmissionState::Canceled);
				});
				const auto Sample = Probe.Snapshot();
				EXPECT_EQ(Sample.Calls, 1u);
				EXPECT_EQ(Sample.Payloads, 1u);
				EXPECT_EQ(Sample.Waits, 0u);
			});
		}
	}

	TEST(FVulkanCompletionIntegrationTests, GroupRetiresAllOwnersBeforePublishingAnyAlias)
	{
		for (const char* Policy : {"on", "off"})
		for (auto Mode : {ERHIExecutionMode::Inline, ERHIExecutionMode::Threaded})
		{
			SCOPED_TRACE(Policy);
			Testing::FScopedEnvironmentVariable Override("DURIN_VULKAN_MINIMAL_SUBMITS", Policy);
			Testing::FScopedRHIEnvironment Environment(ERHIBackend::Vulkan, Mode);
			Testing::RunOnRHIRenderingThreadForTests([&] {
				GCommandListExecutor.ExecuteSynchronousOperation(false, [&] {
					auto& Device = *GetVulkanDeviceForTest(FVulkanDynamicRHI::Get());
					auto& Context = *Device.GetImmediateContext();
					auto& Queue = *Context.GetQueue();
					const bool Grouped = Device.SupportsTimelineSemaphores() && std::string_view(Policy) == "on";
					std::vector<std::unique_ptr<FVulkanPayload>> Batch;
					std::array<FRHIGPUSyncPointRef, 4> Points;
					std::array<std::weak_ptr<int>, 4> Owners;
					const auto Alias = FRHIGPUSyncPoint::Create();
					for (size_t I = 0; I < Points.size(); ++I)
					{
						Context.GetCommandBuffer();
						auto Payload = Context.Finalize();
						Points[I] = Payload->GetSyncPoint();
						auto Owner = std::make_shared<int>(42);
						Owners[I] = Owner;
						Payload->RetainAllocation(Owner);
						if (I == 2) ASSERT_TRUE(Payload->AddSyncPoint(Alias));
						Batch.push_back(std::move(Payload));
					}
					SubmitTestPayloads(Device.GetSubmissionCoordinator(), std::move(Batch));
					const auto Point = [](const auto& Signal) { return FRHIGPUSyncPointBackend::GetPoint(Signal); };
					EXPECT_EQ(Point(Alias), Point(Points[2]));
					EXPECT_EQ(Point(Points[1]).Value, Point(Points[0]).Value + (Grouped ? 0 : 1));
					EXPECT_EQ(Point(Points[2]).Value, Point(Points[0]).Value + (Grouped ? 0 : 2));
					EXPECT_EQ(Point(Points[3]).Value, Point(Alias).Value + 1);
					ASSERT_EQ(Queue.WaitForSyncPoint(Points[0], UINT64_MAX), ERHIGPUWaitResult::Complete);
					if (Grouped)
					{
						EXPECT_TRUE(Alias.IsComplete());
						EXPECT_TRUE(Owners[0].expired() && Owners[1].expired() && Owners[2].expired());
					}
					Queue.WaitForAll();
					for (size_t I = 0; I < Points.size(); ++I)
					{
						EXPECT_TRUE(Points[I].IsComplete());
						EXPECT_TRUE(Owners[I].expired());
					}
				});
			});
		}
	}

	TEST_F(FVulkanInlineCompletionTests, SealingOwnsRecordingWithoutSubmittingAndDiscardCancels)
	{
		RunVulkanTestFrame([&] {
			const auto Result = TestVulkanSubmissionBoundary();
			EXPECT_TRUE(Result.bPayloadUsesExplicitSyncPoint);
			EXPECT_TRUE(Result.bLogicalSignalUsesRecordingSyncPoint);
			EXPECT_TRUE(Result.bQueuedStorageRetired);
			EXPECT_TRUE(Result.bQueuedStorageDiscarded);
			EXPECT_TRUE(Result.bSealDidNotSubmit);
			EXPECT_TRUE(Result.bEarlierSyncPointSubmitted);
			EXPECT_TRUE(Result.bDiscardCanceled);
			EXPECT_TRUE(Result.bStorageRetained);
			EXPECT_TRUE(Result.bStorageReleased);
			EXPECT_TRUE(Result.bAllocationRetained);
			EXPECT_TRUE(Result.bAllocationReturned);
			EXPECT_TRUE(Result.bTimingDiscarded);
		});
	}

	TEST_F(FVulkanInlineCompletionTests, UniformReservationsGrowAndReuseReleasedIntervals)
	{
		RunVulkanTestFrame([&] {
			EXPECT_TRUE(TestVulkanUniformBufferAdmission());
			std::vector<std::shared_ptr<void>> Reservations;
			constexpr uint32 Size = 17u * 1024 * 1024;
			for (int Index = 0; Index < 8; ++Index)
				Reservations.push_back(ReserveVulkanUniformBufferBackingForTest(Size));
			EXPECT_GE(GetBufferUploadStats().BackingLiveBytes, 8ull * Size);
			FRHICommandList Commands;
			const std::array<std::byte, 16> Bytes{};
			auto Buffer = Commands.CreateUniformBuffer({16}, ERHIBufferLifetimeUsage::SingleDraw, Bytes);
			ASSERT_TRUE(Buffer);
			EXPECT_EQ(Commands.WaitAndGetNumRecordedCommands(), 0u);
			Reservations.clear();
		});
	}

	TEST_F(FVulkanInlineCompletionTests, RetainedLogicalObserversReleaseReservationStorage)
	{
		RunVulkanTestFrame([&] {
			EXPECT_TRUE(TestVulkanSyncPointStorage());
		});
	}

	TEST_F(FVulkanThreadedCompletionTests, RDGDefersDispatchUntilOuterTimingQueryCloses)
	{
		RunVulkanTestFrame([&] {
			auto Timing = GDynamicRHI->RHICreateGPUTimingQuery();
			ASSERT_TRUE(Timing);
			auto& Commands = FRHICommandListImmediate::Get();
			Commands.BeginGPUTimingQuery(Timing);
			EXPECT_FALSE(Commands.CanDispatchToRHIThread());
			FRDGBuilder Graph;
			RDGTest::AddPass(Graph, "TimedPass", ERDGPassType::Copy, RDGTest::FEmpty{},
				[](FRHICommandListImmediate&) {});
			Graph.Execute(Commands);
			Commands.EndGPUTimingQuery(Timing);
			EXPECT_TRUE(Commands.CanDispatchToRHIThread());
			Commands.DispatchToRHIThread();
			Commands.ImmediateFlush(EImmediateFlushType::FlushRHIThread);
		});
	}

	TEST_F(FVulkanThreadedCompletionTests, RDGDispatchesBeforeLaterPassRecordingCompletes)
	{
		RunVulkanTestFrame([&] {
			std::atomic<bool> bReplayed = false;
			bool bOverlapped = false;
			FRDGBuilder Graph;
			RDGTest::AddPass(Graph, "Early", ERDGPassType::Copy, RDGTest::FEmpty{},
				[&](FRHICommandListImmediate& Commands) {
					Commands.EnqueueLambda([&] { bReplayed.store(true, std::memory_order_release); });
				});
			RDGTest::AddPass(Graph, "Later", ERDGPassType::Copy, RDGTest::FEmpty{},
				[&](FRHICommandListImmediate&) {
					const auto Deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
					while (!bReplayed.load(std::memory_order_acquire) && std::chrono::steady_clock::now() < Deadline)
						std::this_thread::yield();
					bOverlapped = bReplayed.load(std::memory_order_acquire);
				});
			auto& Commands = FRHICommandListImmediate::Get();
			Graph.Execute(Commands);
			Commands.ImmediateFlush(EImmediateFlushType::FlushRHIThread);
			EXPECT_TRUE(bOverlapped);
		});
	}

	TEST(FVulkanCompletionIntegrationTests, RDGEmptyEdgesKeepUnrelatedGraphicsOutsideTheFinalJoin)
	{
		Testing::FScopedEnvironmentVariable QueueOverride("DURIN_VULKAN_COMPUTE_QUEUE", "auto");
		Testing::FScopedEnvironmentVariable Events("DURIN_VULKAN_SPLIT_BARRIERS", "0");
		for (const auto Mode : {ERHIExecutionMode::Inline, ERHIExecutionMode::Threaded})
		{
			Testing::FScopedRHIEnvironment Environment(ERHIBackend::Vulkan, Mode);
			const auto& Queues = GDynamicRHI->RHIGetQueueCapabilities();
			if (!Queues.HasIndependentComputeQueue()) GTEST_SKIP() << "Independent compute unavailable";
			Testing::RunOnRHIRenderingThreadForTests([&] {
				auto& Commands = FRHICommandListImmediate::Get();
				for (bool WithConsumer : {false, true})
				RunVulkanComputeGateForTesting([&](const auto& Release) {
					FRDGBuilder Graph;
					Graph.Configure({.bEnableAsyncCompute = true});
					const auto A = RDGTest::AddPass(Graph, "Producer", ERDGPassType::Graphics, RDGTest::FEmpty{});
					const auto B = RDGTest::AddPass(Graph, "BlockedCompute", ERDGPassType::Compute, RDGTest::FEmpty{});
					Graph.SetPassAsyncComputeEligible(B);
					Graph.AddPassDependency(A, B);
					RDGTest::AddPass(Graph, "Unrelated", ERDGPassType::Graphics, RDGTest::FEmpty{});
					if (WithConsumer)
					{
						const auto C = RDGTest::AddPass(Graph, "Consumer", ERDGPassType::Graphics, RDGTest::FEmpty{});
						Graph.AddPassDependency(B, C);
					}
					Graph.Execute(Commands);
					SubmitAndWaitForDriver(Commands.GetExecutor());
					const auto Points = FRDGBuilderTestAccessor::GetSubmissionSyncPoints(Graph);
					ASSERT_EQ(Points.size(), WithConsumer ? 5u : 4u);
					ASSERT_EQ(Graph.GetGPUCompletion(), Points.back());
					EXPECT_EQ(FRHIGPUSyncPointBackend::GetPoint(Points.back()).Queue, Queues.Graphics);
					EXPECT_EQ(FRHIGPUSyncPointBackend::GetPoint(Points[1]).Queue, Queues.Compute);
					EXPECT_EQ(GDynamicRHI->RHIWaitForCompletion(Points[2], 1'000'000'000), ERHIGPUWaitResult::Complete);
					EXPECT_EQ(GDynamicRHI->RHIWaitForCompletion(Points[1], 0), ERHIGPUWaitResult::Timeout);
					if (WithConsumer) EXPECT_EQ(GDynamicRHI->RHIWaitForCompletion(Points[3], 0), ERHIGPUWaitResult::Timeout);
					EXPECT_EQ(GDynamicRHI->RHIWaitForCompletion(Graph.GetGPUCompletion(), 0), ERHIGPUWaitResult::Timeout);
					Release();
					EXPECT_EQ(GDynamicRHI->RHIWaitForCompletion(Graph.GetGPUCompletion(), 1'000'000'000), ERHIGPUWaitResult::Complete);
					EXPECT_EQ(GDynamicRHI->RHIWaitForCompletion(Points[1], 1'000'000'000), ERHIGPUWaitResult::Complete);
				});
			});
		}
	}

	TEST(FVulkanCompletionIntegrationTests, ResourceHandoffsBatchAtSubmissionBoundaries)
	{
		Testing::FScopedEnvironmentVariable QueueOverride("DURIN_VULKAN_COMPUTE_QUEUE", "auto");
		for (const auto Mode : {ERHIExecutionMode::Inline, ERHIExecutionMode::Threaded})
		{
			Testing::FScopedRHIEnvironment Environment(ERHIBackend::Vulkan, Mode);
			const auto& Queues = GDynamicRHI->RHIGetQueueCapabilities();
			if (!Queues.HasIndependentComputeQueue()) GTEST_SKIP() << "Independent compute queue unavailable";
			Testing::RunOnRHIRenderingThreadForTests([&] {
				auto& Device = *GetVulkanDeviceForTest(FVulkanDynamicRHI::Get());
				auto& Commands = FRHICommandListImmediate::Get();
				constexpr auto G = ERHIPipeline::Graphics, C = ERHIPipeline::AsyncCompute;
				constexpr auto GraphicsRead = ERHIAccess::GraphicsShaderRead;
				constexpr auto ComputeRead = ERHIAccess::ComputeShaderRead;
				constexpr FRHITextureSubresourceRange Whole{ERHITextureAspect::Color, 0, 1, 0, 1};
				enum class EBetween { Nothing, Command, Signal, BothQueues };
				for (auto Between : {EBetween::Nothing, EBetween::Command, EBetween::Signal, EBetween::BothQueues})
				{
					SCOPED_TRACE(int(Between));
					Commands.SwitchPipeline(G);
					std::array<FTextureRHIRef, 2> Textures;
					std::array<std::shared_ptr<FRHITransition>, 2> Out, Back;
					std::array<FByteBuffer, 2> Pixels{FByteBuffer(64, std::byte{17}), FByteBuffer(64, std::byte{83})};
					for (size_t I = 0; I < Textures.size(); ++I)
					{
						Textures[I] = GDynamicRHI->RHICreateTexture(Commands,
							FRHITextureCreateDesc::Create2D("ReleaseSuffix", 4, 4, EPixelFormat::RGBA8_UNORM)
								.SetFlags(ETextureCreateFlags::ShaderResource | ETextureCreateFlags::CPUReadback));
						ASSERT_TRUE(Textures[I]);
						Commands.UpdateTexture2D(Textures[I], 0, 0, FUpdateTextureRegion2D(0, 0, 0, 0, 4, 4), 16, Pixels[I]);
						if (I == 0 || (Between != EBetween::Command && Between != EBetween::BothQueues))
							Commands.Transition({Textures[I], Whole, ERHIAccess::TransferWrite, GraphicsRead});
						Out[I] = GDynamicRHI->RHICreateTransition({G, C, {FRHITransitionInfo::Whole(
							Textures[I].GetReference(), GraphicsRead, ComputeRead)}});
						Back[I] = GDynamicRHI->RHICreateTransition({C, G, {FRHITransitionInfo::Whole(
							Textures[I].GetReference(), ComputeRead, GraphicsRead)}});
						ASSERT_TRUE(Out[I] && Back[I]);
					}

					auto Edge = Between == EBetween::Signal ? GDynamicRHI->RHICreateTransition({G, C, {}}) : nullptr;
					if (Between == EBetween::Signal) ASSERT_TRUE(Edge);
					std::array<FRHIGPUSyncPointRef, 2> Release, Acquire, Return;
					auto Observe = [&](FRHIQueueId Queue, FRHIGPUSyncPointRef& Point) {
						Commands.EnqueueLambda([&Device, Queue, &Point] {
							Point = Device.GetQueueContext(Queue)->GetRecordingSyncPoint();
						});
					};
					const auto Producer = Commands.BeginGPUSubmission({.Queue = Queues.Graphics});
					Commands.BeginTransition(Out[0]);
					Observe(Queues.Graphics, Release[0]);
					if (Between == EBetween::Command || Between == EBetween::BothQueues)
						Commands.Transition({Textures[1], Whole, ERHIAccess::TransferWrite, GraphicsRead});
					if (Edge) Commands.BeginTransition(Edge);
					Commands.BeginTransition(Out[1]);
					Observe(Queues.Graphics, Release[1]);
					Commands.EndGPUSubmission();

					const auto Consumer = Commands.BeginGPUSubmission({.Queue = Queues.Compute});
					Commands.EndTransition(Out[0]);
					Observe(Queues.Compute, Acquire[0]);
					if (Between == EBetween::BothQueues)
					{
						Commands.BeginDiagnosticRegion("BetweenAcquires");
						Commands.EndDiagnosticRegion();
					}
					if (Edge) Commands.EndTransition(Edge);
					Commands.EndTransition(Out[1]);
					Observe(Queues.Compute, Acquire[1]);
					for (size_t I = 0; I < Back.size(); ++I)
					{
						Commands.BeginTransition(Back[I]);
						Observe(Queues.Compute, Return[I]);
					}
					Commands.EndGPUSubmission();

					const auto Join = Commands.BeginGPUSubmission({.Queue = Queues.Graphics});
					for (const auto& Transition : Back) Commands.EndTransition(Transition);
					Commands.SetTrackedAccess(std::array{FRHITrackedAccessInfo{Textures[0].GetReference(), GraphicsRead, G},
						FRHITrackedAccessInfo{Textures[1].GetReference(), GraphicsRead, G}});
					Commands.EndGPUSubmission();
					SubmitAndWaitForDriver(Commands.GetExecutor());
					const bool Adjacent = Device.BatchTransitions() && Between == EBetween::Nothing;
					EXPECT_EQ(Release[0] == Release[1], Adjacent);
					EXPECT_EQ(Acquire[0] == Acquire[1], Device.BatchTransitions() && Between != EBetween::BothQueues);
					EXPECT_EQ(Return[0] == Return[1], Device.BatchTransitions());
					const auto Point = [](const auto& Signal) { return FRHIGPUSyncPointBackend::GetPoint(Signal); };
					EXPECT_EQ(Point(Release[1]), Point(Producer));
					EXPECT_EQ(Point(Return[1]), Point(Consumer));
					if (!Adjacent) EXPECT_LT(Point(Release[0]).Value, Point(Producer).Value);
					for (size_t I = 0; I < Textures.size(); ++I)
					{
						FByteBuffer Actual;
						ASSERT_TRUE(GDynamicRHI->RHIReadTexture2D(Commands, Textures[I], 0, 0, Actual));
						EXPECT_EQ(Actual, Pixels[I]);
					}
					EXPECT_TRUE(Join.IsComplete());
				}
			});
		}
	}

	TEST(FVulkanCompletionIntegrationTests, ExecutionEdgesPreserveQueueOrderAcrossSubmissions)
	{
		Testing::FScopedEnvironmentVariable QueueOverride("DURIN_VULKAN_COMPUTE_QUEUE", "auto");
		Testing::FScopedEnvironmentVariable Events("DURIN_VULKAN_SPLIT_BARRIERS", "0");
		for (const auto Mode : {ERHIExecutionMode::Inline, ERHIExecutionMode::Threaded})
		{
			Testing::FScopedRHIEnvironment Environment(ERHIBackend::Vulkan, Mode);
			const auto& Queues = GDynamicRHI->RHIGetQueueCapabilities();
			if (!Queues.HasIndependentComputeQueue()) GTEST_SKIP() << "Independent compute queue unavailable";
			ASSERT_FALSE(Queues.bSplitBarriers);
			Testing::RunOnRHIRenderingThreadForTests([&] {
				auto& Commands = FRHICommandListImmediate::Get();
				auto& Executor = Commands.GetExecutor();
				constexpr auto G = ERHIPipeline::Graphics;
				constexpr auto C = ERHIPipeline::AsyncCompute;
				Commands.SwitchPipeline(G);
				RunVulkanComputeGateForTesting([&](const auto& Release) {
					auto Out = GDynamicRHI->RHICreateTransition({G, C, {}});
					auto Back = GDynamicRHI->RHICreateTransition({C, G, {}});
					ASSERT_TRUE(Out && Back);
					FRHIGPUSyncPointRef Producer, BeforeWait;
					// A signals before an unrelated suffix inside the same logical scope.
					const auto Suffix = Commands.BeginGPUSubmission({.Queue = Queues.Graphics});
					Commands.BeginTransition(Out);
					Commands.EnqueueLambda([&] { Producer = GetLastVulkanSyncPointForTesting(); });
					Commands.BeginDiagnosticRegion("AfterSignal");
					Commands.EndDiagnosticRegion();
					Commands.EndGPUSubmission();
					// B has only a wait and signal, with no resource or command buffer work.
					const auto Mid = Commands.BeginGPUSubmission({.Queue = Queues.Compute});
					Commands.EndTransition(Out);
					Commands.BeginTransition(Back);
					Commands.EndGPUSubmission();
					Executor.SubmitFence(ERHISubmitFlags::None).Wait();
					EXPECT_EQ(Producer.GetState(), ERHIGPUSubmissionState::Pending);
					EXPECT_EQ(Mid.GetState(), ERHIGPUSubmissionState::Pending);
					EXPECT_EQ(Suffix.GetState(), ERHIGPUSubmissionState::Pending);
					SubmitAndWaitForDriver(Executor);
					EXPECT_EQ(GDynamicRHI->RHIWaitForCompletion(Producer, 1'000'000'000), ERHIGPUWaitResult::Complete);
					// C waits after an independent prefix. Only its tail may block.
					const auto Join = Commands.BeginGPUSubmission({.Queue = Queues.Graphics});
					Commands.BeginDiagnosticRegion("BeforeWait");
					Commands.EndDiagnosticRegion();
					Commands.EnqueueLambda([&] { BeforeWait = GetLastVulkanSyncPointForTesting(); });
					Commands.EndTransition(Back);
					Commands.EndGPUSubmission();
					SubmitAndWaitForDriver(Executor);
					EXPECT_EQ(GDynamicRHI->RHIWaitForCompletion(BeforeWait, 1'000'000'000), ERHIGPUWaitResult::Complete);
					EXPECT_TRUE(Suffix.IsComplete());
					EXPECT_EQ(GDynamicRHI->RHIWaitForCompletion(Mid, 0), ERHIGPUWaitResult::Timeout);
					EXPECT_EQ(GDynamicRHI->RHIWaitForCompletion(Join, 0), ERHIGPUWaitResult::Timeout);
					Release();
					EXPECT_EQ(GDynamicRHI->RHIWaitForCompletion(Join, 1'000'000'000), ERHIGPUWaitResult::Complete);
					EXPECT_EQ(GDynamicRHI->RHIWaitForCompletion(Mid, 1'000'000'000), ERHIGPUWaitResult::Complete);
				});
			});
		}
	}

	TEST(FVulkanCompletionIntegrationTests, EmptyForkAndTerminalJoinSurviveLateConsumersAndFallback)
	{
		for (const char* Policy : {"disabled", "auto"})
		{
			Testing::FScopedEnvironmentVariable QueueOverride("DURIN_VULKAN_COMPUTE_QUEUE", Policy);
			Testing::FScopedEnvironmentVariable Events("DURIN_VULKAN_SPLIT_BARRIERS", "0");
			Testing::FScopedRHIEnvironment Environment(ERHIBackend::Vulkan, ERHIExecutionMode::Inline);
			Testing::RunOnRHIRenderingThreadForTests([&] {
				const auto& Queues = GDynamicRHI->RHIGetQueueCapabilities();
				constexpr auto G = ERHIPipeline::Graphics;
				constexpr auto C = ERHIPipeline::AsyncCompute;
				constexpr auto All = ERHIPipeline::All;
				auto Fork = GDynamicRHI->RHICreateTransition({G, All, {}});
				auto Second = GDynamicRHI->RHICreateTransition({G, C, {}});
				auto Join = GDynamicRHI->RHICreateTransition({All, G, {}});
				ASSERT_TRUE(Fork && Second && Join);
				auto& Commands = FRHICommandListImmediate::Get();
				auto& Executor = Commands.GetExecutor();
				Commands.SwitchPipeline(G);
				const auto Producer = Commands.BeginGPUSubmission({.Queue = Queues.Graphics});
				Commands.BeginTransition(Fork);
				Commands.BeginTransition(Second);
				Commands.EndGPUSubmission();
				SubmitAndWaitForDriver(Executor);
				ASSERT_EQ(GDynamicRHI->RHIWaitForCompletion(Producer, 1'000'000'000), ERHIGPUWaitResult::Complete);
				Commands.EndTransition(Fork);
				Commands.BeginTransition(Join);
				if (Queues.HasIndependentComputeQueue())
				{
					Commands.SwitchPipeline(C);
					Commands.EndTransition(Fork);
				}
				else
				{
					EXPECT_EQ(Fork->GetDstPipelines(), G);
					EXPECT_EQ(Join->GetSrcPipelines(), G);
				}
				Commands.EndTransition(Second);
				if (Queues.HasIndependentComputeQueue()) Commands.BeginTransition(Join);
				Commands.SwitchPipeline(G);
				const auto Done = Commands.BeginGPUSubmission({.Queue = Queues.Graphics});
				Commands.EndTransition(Join);
				Commands.EndGPUSubmission();
				SubmitAndWaitForDriver(Executor);
				EXPECT_EQ(GDynamicRHI->RHIWaitForCompletion(Done, 1'000'000'000), ERHIGPUWaitResult::Complete);
			});
		}
	}

	TEST(FVulkanCompletionIntegrationTests, DiscardingExecutionProducerRejectsConsumerBeforeSubmit)
	{
		Testing::FScopedEnvironmentVariable QueueOverride("DURIN_VULKAN_COMPUTE_QUEUE", "auto");
		Testing::FScopedRHIEnvironment Environment(ERHIBackend::Vulkan, ERHIExecutionMode::Inline);
		const auto& Queues = GDynamicRHI->RHIGetQueueCapabilities();
		if (!Queues.HasIndependentComputeQueue()) GTEST_SKIP() << "Independent compute queue unavailable";
		Testing::RunOnRHIRenderingThreadForTests([&] {
			auto& Commands = FRHICommandListImmediate::Get();
			auto& Executor = Commands.GetExecutor();
			auto Edge = GDynamicRHI->RHICreateTransition({ERHIPipeline::Graphics, ERHIPipeline::AsyncCompute, {}});
			ASSERT_TRUE(Edge);
			Commands.SwitchPipeline(ERHIPipeline::Graphics);
			const auto First = Commands.BeginGPUSubmission({.Queue = Queues.Graphics});
			Commands.BeginTransition(Edge);
			Commands.EndGPUSubmission();
			Executor.SubmitFence(ERHISubmitFlags::None).Wait();
			Executor.ExecuteSynchronousOperation(false, [&] {
				FRHISubmissionTestAccess::Discard(*GDynamicRHI->RHIGetDefaultContext());
			});
			EXPECT_EQ(First.GetState(), ERHIGPUSubmissionState::Canceled);
			const auto Second = Commands.BeginGPUSubmission({.Queue = Queues.Compute});
			Commands.EndTransition(Edge);
			Commands.EndGPUSubmission();
			Executor.SubmitFence(ERHISubmitFlags::None).Wait();
			Executor.ExecuteSynchronousOperation(false, [&] {
				auto* Context = GDynamicRHI->RHIGetDefaultContext();
				EXPECT_THROW(Context->RHISubmitCommands(), std::runtime_error);
			});
			EXPECT_EQ(Second.GetState(), ERHIGPUSubmissionState::Canceled);
			EXPECT_EQ(FRHIGPUSyncPointBackend::GetPoint(Second).Value, 0u);
		});
	}

	TEST(FVulkanCompletionIntegrationTests, DisjointPrimariesRetainAttachmentsAcrossComputeWait)
	{
		Testing::FScopedEnvironmentVariable QueueOverride("DURIN_VULKAN_COMPUTE_QUEUE", "same-family");
		for (const char* Mode : {"inline", "threaded"})
		{
			SCOPED_TRACE(Mode);
			Testing::FScopedRHIEnvironment Environment(ERHIBackend::Vulkan, ResolveRHIExecutionMode(Mode));
			const auto& Queues = GDynamicRHI->RHIGetQueueCapabilities();
			if (Queues.Compute == Queues.Graphics) GTEST_SKIP() << "Independent compute queue unavailable";
			::Durin::Testing::RunOnRHIRenderingThreadForTests([&] {
				auto& Commands = FRHICommandListImmediate::Get();
				auto& Executor = Commands.GetExecutor();
				constexpr auto Read = ERHIAccess::GraphicsShaderRead;
				constexpr auto Color = ERHIAccess::ColorAttachmentReadWrite;
				Commands.SwitchPipeline(ERHIPipeline::Graphics);
				std::array<FTextureRHIRef, 2> Targets;
				for (auto& Target : Targets)
				{
					Target = GDynamicRHI->RHICreateTexture(Commands,
						FRHITextureCreateDesc::Create2D("WaitTarget", 8, 8, EPixelFormat::RGBA8_UNORM)
							.SetFlags(ETextureCreateFlags::RenderTargetable | ETextureCreateFlags::ShaderResource));
					ASSERT_TRUE(Target);
					Commands.Transition({Target, ERHIAccess::Discard, Read});
				}
				auto Drain = [&] {
					Executor.ExecuteSynchronousOperation(false, [] {
						WaitForAllVulkanSubmissionsForTesting();
						EXPECT_EQ(GetVulkanCompletionTestStats().PendingSubmissionCount, 0u);
					});
				};
				SubmitAndWaitForDriver(Executor);
				Drain();
				auto Record = [&](FRHITexture* Target) {
					FRHIRenderPassInfo Pass;
					Pass.RenderTargetLayout.NumColorRenderTargets = 1;
					auto& Attachment = Pass.RenderTargetLayout.ColorAttachments[0].RenderTarget;
					Attachment.Format = EPixelFormat::RGBA8_UNORM;
					Attachment.LoadAction = ERHIRenderTargetLoadAction::Clear;
					Attachment.StoreAction = ERHIRenderTargetStoreAction::Store;
					Pass.ColorRenderTargets[0] = Target;
					FRHICommandList List;
					List.SwitchPipeline(ERHIPipeline::Graphics);
					List.TransitionInternal({Target, Read, Color});
					List.BeginRenderPass(Pass, "WaitTarget");
					List.EndRenderPass();
					List.TransitionInternal({Target, Color, Read});
					List.FinishRecording();
					return List;
				};
				for (const auto Order : {EPrimaryOrder::Serial, EPrimaryOrder::AFirst, EPrimaryOrder::BFirst, EPrimaryOrder::Combined})
				{
					SCOPED_TRACE(int(Order));
					RunVulkanComputeGateForTesting([&](const auto& Release) {
						auto Edge = GDynamicRHI->RHICreateTransition({ERHIPipeline::AsyncCompute, ERHIPipeline::Graphics, {}});
						ASSERT_TRUE(Edge);
						Commands.SwitchPipeline(ERHIPipeline::Graphics);
						const auto Compute = Commands.BeginGPUSubmission({.Queue = Queues.Compute});
						Commands.BeginTransition(Edge);
						Commands.EndGPUSubmission();
						const auto Graphics = Commands.BeginGPUSubmission({.Queue = Queues.Graphics});
						Commands.EndTransition(Edge);
						SubmitPrimaryPair(Record(Targets[0]), Record(Targets[1]), Order);
						Commands.EndGPUSubmission();
						SubmitAndWaitForDriver(Executor);
						EXPECT_EQ(GDynamicRHI->RHIWaitForCompletion(Compute, 0), ERHIGPUWaitResult::Timeout);
						EXPECT_EQ(GDynamicRHI->RHIWaitForCompletion(Graphics, 0), ERHIGPUWaitResult::Timeout);
						EXPECT_FALSE(Graphics.IsRetirementEligible());
						for (const auto& Target : Targets) EXPECT_GT(Target->GetRefCount(), 1u);
						Release();
						EXPECT_EQ(GDynamicRHI->RHIWaitForCompletion(Graphics, 1'000'000'000), ERHIGPUWaitResult::Complete);
						EXPECT_EQ(GDynamicRHI->RHIWaitForCompletion(Compute, 1'000'000'000), ERHIGPUWaitResult::Complete);
						Drain();
						EXPECT_TRUE(Compute.IsRetirementEligible());
						EXPECT_TRUE(Graphics.IsRetirementEligible());
						for (const auto& Target : Targets) EXPECT_EQ(Target->GetRefCount(), 1u);
					});
				}
			});
		}
	}

	TEST(FVulkanCompletionIntegrationTests, ResourceForkAndJoinRequireCompatibleOwnershipAndReads)
	{
		constexpr auto G = ERHIPipeline::Graphics;
		constexpr auto C = ERHIPipeline::AsyncCompute;
		constexpr auto All = ERHIPipeline::All;
		constexpr auto Read = ERHIAccess::TransferRead;
		constexpr auto Write = ERHIAccess::TransferWrite;
		for (const char* Policy : {"disabled", "same-family", "dedicated"})
		{
			SCOPED_TRACE(Policy);
			Testing::FScopedEnvironmentVariable QueueOverride("DURIN_VULKAN_COMPUTE_QUEUE", Policy);
			Testing::FScopedRHIEnvironment Environment(ERHIBackend::Vulkan, ERHIExecutionMode::Inline);
			Testing::RunOnRHIRenderingThreadForTests([&] {
				const auto& Queues = GDynamicRHI->RHIGetQueueCapabilities();
				auto& Commands = FRHICommandListImmediate::Get();
				Commands.SwitchPipeline(G);
				auto Texture = GDynamicRHI->RHICreateTexture(Commands,
					FRHITextureCreateDesc::Create2D("ReadFork", 4, 4, EPixelFormat::RGBA8_UNORM)
						.SetFlags(ETextureCreateFlags::SourceCopy | ETextureCreateFlags::DestinationCopy));
				ASSERT_TRUE(Texture);
				const auto Enter = FRHITransitionInfo::Whole(Texture.GetReference(), Write, Read);
				const auto Leave = FRHITransitionInfo::Whole(Texture.GetReference(), Read, Write);
				EXPECT_FALSE(GDynamicRHI->RHICreateTransition({G, All, {Leave}}));
				EXPECT_FALSE(GDynamicRHI->RHICreateTransition({All, G, {Enter}}));
				EXPECT_FALSE(GDynamicRHI->RHICreateTransition({All, All, {Enter}}));
				EXPECT_FALSE(GDynamicRHI->RHICreateTransition({G, C, {Enter, Enter}}));
				const bool Independent = Queues.HasIndependentComputeQueue();
				const auto Readers = ResolveRHIPipelines(All, Independent);
				auto Fork = GDynamicRHI->RHICreateTransition({G, Readers, {Enter}});
				auto Join = GDynamicRHI->RHICreateTransition({Readers, G, {Leave}});
				if (Independent && Queues.Queues[0].OwnershipDomain != Queues.Queues[1].OwnershipDomain)
				{
					EXPECT_FALSE(Fork);
					EXPECT_FALSE(Join);
					auto Invalid = Enter;
					Invalid.Range.NumMips = 0;
					EXPECT_FALSE(GDynamicRHI->RHICreateTransition({G, C, {Enter, Invalid}}));
					const auto& Owner = static_cast<FVulkanTexture*>(Texture.GetReference())->GetStateTracker();
					EXPECT_TRUE(Owner.CanUseOwnership(Enter.Range, Queues.Queues[0].OwnershipDomain));
					EXPECT_TRUE(Owner.CanUseOwnership(Enter.Range, Queues.Queues[1].OwnershipDomain));
					return;
				}
				ASSERT_TRUE(Fork && Join);
				Commands.Transition({Texture.GetReference(), ERHIAccess::Discard, Write});
				Commands.BeginTransition(Fork);
				Commands.EndTransition(Fork);
				if (Independent)
				{
					Commands.SwitchPipeline(C);
					Commands.EndTransition(Fork);
					Commands.SetTrackedAccess(std::array{FRHITrackedAccessInfo{Texture.GetReference(), Read, All}});
					Commands.BeginTransition(Join);
					Commands.SwitchPipeline(G);
				}
				Commands.BeginTransition(Join);
				const auto Done = Commands.BeginGPUSubmission({.Queue = Queues.Graphics});
				Commands.EndTransition(Join);
				Commands.SetTrackedAccess(std::array{FRHITrackedAccessInfo{Texture.GetReference(), Write, G}});
				Commands.EndGPUSubmission();
				SubmitAndWaitForDriver(Commands.GetExecutor());
				EXPECT_EQ(GDynamicRHI->RHIWaitForCompletion(Done, 1'000'000'000), ERHIGPUWaitResult::Complete);
				EXPECT_EQ(Texture->GetTrackedAccess().Access, Write);
				EXPECT_EQ(Texture->GetTrackedAccess().Pipelines, G);
			});
		}
	}

	TEST(FVulkanCompletionIntegrationTests, DelayedResourceAcquirePinsTheReleasedGenerationAcrossRename)
	{
		Testing::FScopedEnvironmentVariable QueueOverride("DURIN_VULKAN_COMPUTE_QUEUE", "dedicated");
		Testing::FScopedRHIEnvironment Environment(ERHIBackend::Vulkan, ERHIExecutionMode::Threaded);
		const auto& Queues = GDynamicRHI->RHIGetQueueCapabilities();
		if (!Queues.HasIndependentComputeQueue()) GTEST_SKIP() << "Dedicated compute unavailable";
		Testing::RunOnRHIRenderingThreadForTests([&] {
			auto& Commands = FRHICommandListImmediate::Get();
			auto& Executor = Commands.GetExecutor();
			Commands.SwitchPipeline(ERHIPipeline::Graphics);
			auto Desc = FRHIBufferCreateDesc::CreateVertex("RenamedHandoff", 256);
			Desc.Usage |= EBufferUsageFlags::Dynamic | EBufferUsageFlags::CPUWriteDiscard | EBufferUsageFlags::SourceCopy;
			auto Buffer = GDynamicRHI->RHICreateBuffer(Commands, Desc);
			ASSERT_TRUE(Buffer);
			auto* Logical = FVulkanBuffer::Cast(Buffer.GetReference());
			const auto Rename = [&](int Value) {
				std::memset(Commands.LockBuffer(Buffer, 0, 256, EResourceLockMode::WriteOnlyDiscard), Value, 256);
				Commands.UnlockBuffer(Buffer);
			};
			Rename(7);
			const auto Info = FRHITransitionInfo::Whole(Buffer.GetReference(), ERHIAccess::TransferWrite, ERHIAccess::TransferRead);
			auto Edge = GDynamicRHI->RHICreateTransition({ERHIPipeline::Graphics, ERHIPipeline::AsyncCompute, {Info}});
			ASSERT_TRUE(Edge);
			const auto Release = Commands.BeginGPUSubmission({.Queue = Queues.Graphics});
			Commands.BeginTransition(Edge);
			Commands.EndGPUSubmission();
			SubmitAndWaitForDriver(Executor);
			ASSERT_EQ(GDynamicRHI->RHIWaitForCompletion(Release, 1'000'000'000), ERHIGPUWaitResult::Complete);
			const auto* Released = Logical->GetBackingBuffer();
			ASSERT_NE(Released, Logical);
			std::weak_ptr<FRHIDynamicBufferWriteRange> Lease = Logical->GetWriteRange();
			Rename(8);
			const auto Acquire = Commands.BeginGPUSubmission({.Queue = Queues.Compute});
			Commands.EndTransition(Edge);
			Commands.EndGPUSubmission();
			Executor.SubmitFence(ERHISubmitFlags::None).Wait();
			ASSERT_FALSE(Lease.expired());
			EXPECT_NE(Released, Logical->GetBackingBuffer());
			EXPECT_TRUE(Released->GetStateTracker().CanUse(Queues.Queues[1].OwnershipDomain));
			EXPECT_FALSE(Released->GetStateTracker().CanUse(Queues.Queues[0].OwnershipDomain));
			EXPECT_TRUE(Logical->GetStateTracker().CanUse(Queues.Queues[0].OwnershipDomain));
			Edge.reset();
			SubmitAndWaitForDriver(Executor);
			EXPECT_EQ(GDynamicRHI->RHIWaitForCompletion(Acquire, 1'000'000'000), ERHIGPUWaitResult::Complete);
		});
	}

	TEST(FVulkanCompletionIntegrationTests, SameFamilyComputeQueueWaitsForNativeTimelineSignal)
	{ CheckNativeComputeWait("same-family", true); }
	TEST(FVulkanCompletionIntegrationTests, DedicatedComputeFamilyWaitsForNativeTimelineSignal)
	{ CheckNativeComputeWait("dedicated", false); }
	TEST(FVulkanCompletionIntegrationTests, ResourceTransitionRoundTripsOnSameFamily)
	{ CheckNativeComputeWait("same-family", true, {}, true); }
	TEST(FVulkanCompletionIntegrationTests, ResourceTransitionRoundTripsOnDedicatedFamily)
	{ CheckNativeComputeWait("dedicated", false, {}, true); }
	TEST(FVulkanCompletionIntegrationTests, ThreadedSubmissionScopesRoundTripOnSameFamily)
	{ CheckNativeComputeWait("same-family", true, {}, true, true); }
	TEST(FVulkanCompletionIntegrationTests, ThreadedSubmissionScopesRoundTripOnDedicatedFamily)
	{ CheckNativeComputeWait("dedicated", false, {}, true, true); }
	TEST(FVulkanCompletionIntegrationTests, FinitePrimaryRoundTripsOwnershipAcrossQueueFamilies)
	{ CheckNativeComputeWait("dedicated", false, {}, true, true, true); }
	TEST(FVulkanCompletionIntegrationTests, SameFamilyOwnershipReadbackMatchesWithSynchronization2)
	{ CheckNativeComputeWait("same-family", true, true); }
	TEST(FVulkanCompletionIntegrationTests, DedicatedFamilyOwnershipReadbackMatchesWithSynchronization2)
	{ CheckNativeComputeWait("dedicated", false, true); }
	TEST(FVulkanCompletionIntegrationTests, SameFamilyOwnershipReadbackMatchesWithLegacyBarriers)
	{ CheckNativeComputeWait("same-family", true, false); }
	TEST(FVulkanCompletionIntegrationTests, DedicatedFamilyOwnershipReadbackMatchesWithLegacyBarriers)
	{ CheckNativeComputeWait("dedicated", false, false); }

	TEST(FVulkanCompletionIntegrationTests, InterruptPublishesWithoutRHIPollAndJoinsAtShutdown)
	{
		for (const char* Mode : {"on", "off"})
		{
			SCOPED_TRACE(Mode);
			Testing::FScopedEnvironmentVariable Override("DURIN_VULKAN_INTERRUPT_THREAD", Mode);
			Testing::FScopedRHIEnvironment Environment(ERHIBackend::Vulkan, ERHIExecutionMode::Threaded);
			Testing::RunOnRHIRenderingThreadForTests([&] {
				GCommandListExecutor.ExecuteSynchronousOperation(false, [&] {
					const auto* Device = GetVulkanDeviceForTest(FVulkanDynamicRHI::Get());
					EXPECT_TRUE(TestVulkanInterruptProgress(Device->SupportsTimelineSemaphores() && std::string_view(Mode) == "on"));
				});
			});
		}
	}

	TEST(FVulkanCompletionIntegrationTests, FenceFallbackRetiresIndividualPayloads)
	{
		Testing::FScopedEnvironmentVariable DisableTimeline("DURIN_VULKAN_TIMELINE_SEMAPHORES", "off");
		Testing::FScopedRHIEnvironment Environment(ERHIBackend::Vulkan, ERHIExecutionMode::Inline);
		Testing::RunOnRHIRenderingThreadForTests([] {
			ASSERT_FALSE(GetVulkanDeviceForTest(FVulkanDynamicRHI::Get())->SupportsTimelineSemaphores());
			const auto Result = TestVulkanSubmissionBoundary();
			EXPECT_TRUE(Result.bQueuedStorageRetired);
			EXPECT_TRUE(Result.bQueuedStorageDiscarded);
			EXPECT_TRUE(Result.bAllocationReturned);
		});
	}

	TEST(FVulkanDescriptorPoolGrowthTests, RegistersExactTypeCountsAcrossWorkers)
	{
		FVulkanDescriptorRequirements Requirements{.MaxSets = 1};
		Requirements[vk::DescriptorType::eSampler] = 3;
		auto Worker = Tasks::Launch("Test.RegisterDescriptorUsage", [Requirements] {
			return FVulkanDescriptorPoolUsage(Requirements).GetTypesUsageID();
		});
		const auto ID = FVulkanDescriptorPoolUsage(Requirements).GetTypesUsageID();
		EXPECT_NE(ID, 0u);
		EXPECT_EQ(ID, Worker.GetResult());
		Requirements.MaxSets = 2;
		EXPECT_NE(ID, FVulkanDescriptorPoolUsage(Requirements).GetTypesUsageID());
		Requirements.MaxSets = 1;
		Requirements[vk::DescriptorType::eSampler] = 0;
		Requirements[vk::DescriptorType::eSampledImage] = 3;
		EXPECT_NE(ID, FVulkanDescriptorPoolUsage(Requirements).GetTypesUsageID());
	}

	TEST(FVulkanDescriptorPoolGrowthTests,
		ScalesEveryDescriptorTypeWithAllocationCapacity)
	{
		FVulkanDescriptorRequirements Requirements{.MaxSets = 1};
		Requirements[vk::DescriptorType::eSampledImage] = 1;
		Requirements[vk::DescriptorType::eSampler] = 2;

		const FVulkanDescriptorRequirements Scaled =
			Requirements.ScaleToSetCapacity(512);

		EXPECT_EQ(Scaled.MaxSets, 512u);
		EXPECT_EQ(Scaled.Counts[static_cast<size_t>(vk::DescriptorType::eSampledImage)], 512u);
		EXPECT_EQ(Scaled.Counts[static_cast<size_t>(vk::DescriptorType::eSampler)], 1024u);
	}

	TEST(FVulkanDescriptorPoolGrowthTests,
		RoundsToWholeAllocationsAndBoundsGeometricGrowth)
	{
		FVulkanDescriptorRequirements Requirements{.MaxSets = 3};
		Requirements[vk::DescriptorType::eUniformBuffer] = 5;

		const FVulkanDescriptorRequirements Scaled =
			Requirements.ScaleToSetCapacity(512);

		EXPECT_EQ(Scaled.MaxSets, 513u);
		EXPECT_EQ(Scaled.Counts[static_cast<size_t>(vk::DescriptorType::eUniformBuffer)], 855u);
		EXPECT_EQ(DescriptorPoolAllocations(0), 32u);
		EXPECT_EQ(DescriptorPoolAllocations(1), 64u);
		EXPECT_EQ(DescriptorPoolAllocations(2), 128u);
		EXPECT_EQ(DescriptorPoolAllocations(31), 128u);
		auto Changed = Requirements;
		++Changed.MaxSets;
		EXPECT_NE(Requirements, Changed);
		Changed = Requirements;
		++Changed[vk::DescriptorType::eUniformBuffer];
		EXPECT_NE(Requirements, Changed);
	}

	TEST(FVulkanCompletionWatermarkTests,
		AdvancesOnlyAcrossContiguousObservedTokens)
	{
		FRHIGPUQueueTimeline Timeline(FRHIQueueId{0});
		const auto First = Timeline.Reserve();
		const auto Second = Timeline.Reserve();
		const auto Third = Timeline.Reserve();
		EXPECT_EQ(FRHIGPUSyncPointBackend::GetPoint(First).Value, 1u);
		EXPECT_EQ(FRHIGPUSyncPointBackend::GetPoint(Second).Value, 2u);
		EXPECT_EQ(FRHIGPUSyncPointBackend::GetPoint(Third).Value, 3u);
		ASSERT_TRUE(Timeline.MarkSubmitted(First));
		ASSERT_TRUE(Timeline.MarkSubmitted(Second));
		ASSERT_TRUE(Timeline.MarkSubmitted(Third));
		EXPECT_FALSE(First.IsRetirementEligible());
		ASSERT_TRUE(Timeline.ObserveCompleted(Second));
		EXPECT_FALSE(Second.IsRetirementEligible());
		ASSERT_TRUE(Timeline.ObserveCompleted(First));
		EXPECT_TRUE(First.IsRetirementEligible());
		EXPECT_TRUE(Second.IsRetirementEligible());
		EXPECT_FALSE(Third.IsRetirementEligible());
		ASSERT_TRUE(Timeline.ObserveCompleted(Third));
		EXPECT_TRUE(Third.IsRetirementEligible());
	}

	TEST(FVulkanMemoryBaselineTrackerTests, DescriptorPeakSurvivesReleaseBeforeFirstSnapshot)
	{
		FVulkanMemoryBaselineTracker Tracker;
		Tracker.RecordDescriptorPoolCreated(32);
		Tracker.RecordDescriptorSetsAllocated(9);
		Tracker.RecordDescriptorPoolReset(9);
		Tracker.RecordDescriptorSetsAllocated(3);
		const auto Stats = Tracker.Snapshot();
		EXPECT_EQ(Stats.DescriptorPeakAllocatedSetCount, 9u);
		EXPECT_EQ(Stats.DescriptorAllocatedSetCount, 3u);
		Tracker.ResetCounters();
		EXPECT_EQ(Tracker.Snapshot().DescriptorPeakAllocatedSetCount, 3u);
		Tracker.RecordDescriptorPoolDestroyed(32, 3);
		EXPECT_EQ(Tracker.Snapshot().DescriptorAllocatedSetCount, 0u);
	}

	TEST(FVulkanMemoryBaselineTrackerTests,
		SaturatesCountersAndResetsWithoutClearingLiveGauges)
	{
		EXPECT_EQ(FVulkanMemoryBaselineTracker::SaturatingAdd(
			std::numeric_limits<uint64>::max() - 2, 3),
			std::numeric_limits<uint64>::max());

		FVulkanMemoryBaselineTracker Tracker;
		Tracker.RecordDescriptorPoolCreated(256);
		Tracker.RecordDescriptorSetsAllocated(3);
		Tracker.RecordDeferredDeleteEnqueued();
		const std::array<uint64, 2> HeapUsage{1024, 2048};
		const std::array<uint64, 2> HeapBudget{4096, 8192};
		Tracker.RecordHeapBudgets(HeapUsage, HeapBudget);
		Tracker.RecordAllocation(EVulkanAllocationClassCandidate::DeviceLocal,
			64, 128, false);
		Tracker.RecordUpload(32);
		Tracker.RecordReadback(16);
		Tracker.RecordFrameFenceWait(7);
		Tracker.RecordCommandBufferAllocation();
		Tracker.RecordCommandBufferReuse();

		Tracker.ResetCounters();
		const FVulkanMemoryBaselineStatistics Statistics = Tracker.Snapshot();
		EXPECT_EQ(Statistics.DescriptorPoolCount, 1u);
		EXPECT_EQ(Statistics.DescriptorPoolSetCapacity, 256u);
		EXPECT_EQ(Statistics.DescriptorAllocatedSetCount, 3u);
		EXPECT_EQ(Statistics.DeferredDeletePendingCount, 1u);
		Tracker.RecordDeferredDeletesReleased(1, 7);
		const auto Released = Tracker.Snapshot();
		EXPECT_EQ(Released.DeferredDeletePendingCount, 0u);
		EXPECT_EQ(Released.DeferredDeleteReleasedCount, 1u);
		EXPECT_EQ(Released.DeferredDeleteMaxGraphicsTokenLag, 7u);
		EXPECT_EQ(Statistics.HeapCount, 2u);
		EXPECT_EQ(Statistics.HeapUsageBytes[1], 2048u);
		EXPECT_EQ(Statistics.HeapBudgetBytes[1], 8192u);
		EXPECT_EQ(Statistics.AllocationClasses[0].AllocationCount, 0u);
		EXPECT_EQ(Statistics.AllocationClasses[0].LiveAllocationCount, 1u);
		EXPECT_EQ(Statistics.AllocationClasses[0].LiveBytes, 128u);
		EXPECT_EQ(Statistics.AllocationClasses[0].PeakLiveBytes, 128u);
		EXPECT_EQ(Statistics.UploadOperationCount, 0u);
		EXPECT_EQ(Statistics.ReadbackOperationCount, 0u);
		EXPECT_EQ(Statistics.FrameFenceWaitCount, 0u);
		EXPECT_EQ(Statistics.CommandBufferAllocationCount, 0u);
		EXPECT_EQ(Statistics.CommandBufferReuseCount, 0u);
	}

	TEST(FVulkanMappedRangeTests, AlignsToAtomsAndClampsAtAllocationEnd)
	{
		EXPECT_EQ(NormalizeVulkanMappedRange(17, 1, 1024, 64).Offset, 0u);
		EXPECT_EQ(NormalizeVulkanMappedRange(17, 1, 1024, 64).Size, 64u);
		const FVulkanMappedRange Tail =
			NormalizeVulkanMappedRange(1000, 24, 1024, 64);
		EXPECT_EQ(Tail.Offset, 960u);
		EXPECT_EQ(Tail.Size, 64u);
		const FVulkanMappedRange Whole =
			NormalizeVulkanMappedRange(128, VK_WHOLE_SIZE, 1000, 64);
		EXPECT_EQ(Whole.Offset, 128u);
		EXPECT_EQ(Whole.Size, 872u);
	}

	class FInlineVulkanMemoryTest : public TVulkanRHITest<ERHIExecutionMode::Inline>
	{
	protected:
		void TearDown() override
		{
			if (HasFailure()) return;
			Testing::RunOnRHIRenderingThreadForTests([] {
				// The idle wait completes work. Retired ranges are normally
				// reclaimed lazily on the next allocation, after references drop.
				auto* Device = GetVulkanDeviceForTest(FVulkanDynamicRHI::Get());
				ASSERT_NE(Device, nullptr);
				Device->GetUploadArena().ReclaimCompleted();
				Device->GetReadbackArena().ReclaimCompleted();
				GDynamicRHI->RHICollectCompletedResources();
				Device->WaitUntilIdle();
				const auto Completion = GetVulkanCompletionTestStats();
				EXPECT_EQ(Completion.PendingSubmissionCount, 0u);
				EXPECT_EQ(Completion.CompletedToken, Completion.LastSubmittedToken);
				const auto Memory = GDynamicRHI->RHIGetMemoryStatistics();
				EXPECT_EQ(Memory.RetirementPendingCount, 0u);
				for (const auto& Class : Memory.Classes) EXPECT_EQ(Class.ArenaLiveBytes, 0u);
			});
		}
	};

	TEST_F(FInlineVulkanMemoryTest,
		SelectsExplicitPropertiesAndPreservesLiveStatisticsAcrossReset)
	{
		RunVulkanTestFrame([&] {
			GDynamicRHI->RHIResetMemoryStatistics();
			FRHICommandListImmediate& Commands = FRHICommandListImmediate::Get();
			auto CreateBuffer = [&Commands](const char* Name, EBufferUsageFlags Usage) {
				return GDynamicRHI->RHICreateBuffer(Commands,
					FRHIBufferCreateDesc::Create(Name, 4096, 16, Usage));
			};
			FBufferRHIRef Static = CreateBuffer("ClassStatic",
				EBufferUsageFlags::VertexBuffer | EBufferUsageFlags::Static);
			FBufferRHIRef Dynamic = CreateBuffer("ClassDynamic",
				EBufferUsageFlags::UniformBuffer | EBufferUsageFlags::Dynamic);
			FBufferRHIRef Upload = CreateBuffer("ClassUpload",
				EBufferUsageFlags::Dynamic | EBufferUsageFlags::SourceCopy);
			FBufferRHIRef Readback = CreateBuffer("ClassReadback",
				EBufferUsageFlags::Dynamic | EBufferUsageFlags::DestinationCopy
					| EBufferUsageFlags::KeepCPUAccessible);
			FRHITextureCreateDesc TextureDesc = FRHITextureCreateDesc::Create2D(
				"ClassTexture", 8, 8, EPixelFormat::RGBA8_UNORM);
			TextureDesc.Flags = ETextureCreateFlags::ShaderResource;
			FTextureRHIRef Texture = GDynamicRHI->RHICreateTexture(Commands, TextureDesc);
			ASSERT_TRUE(Static && Dynamic && Upload && Readback && Texture);

			auto* VulkanStatic = static_cast<FVulkanBuffer*>(Static.GetReference());
			auto* VulkanDynamic = static_cast<FVulkanBuffer*>(Dynamic.GetReference());
			auto* VulkanUpload = static_cast<FVulkanBuffer*>(Upload.GetReference());
			auto* VulkanReadback = static_cast<FVulkanBuffer*>(Readback.GetReference());
			auto* VulkanTexture = static_cast<FVulkanTexture*>(Texture.GetReference());
			EXPECT_EQ(VulkanStatic->GetAllocationClass(),
				EVulkanAllocationClassCandidate::DeviceLocal);
			EXPECT_TRUE(static_cast<bool>(VulkanStatic->GetMemoryPropertyFlags()
				& vk::MemoryPropertyFlagBits::eDeviceLocal));
			EXPECT_EQ(VulkanDynamic->GetAllocationClass(),
				EVulkanAllocationClassCandidate::DynamicUpload);
			EXPECT_EQ(VulkanUpload->GetAllocationClass(),
				EVulkanAllocationClassCandidate::TransferUpload);
			EXPECT_EQ(VulkanReadback->GetAllocationClass(),
				EVulkanAllocationClassCandidate::TransferReadback);
			EXPECT_EQ(VulkanTexture->GetAllocationClass(),
				EVulkanAllocationClassCandidate::DeviceLocal);
			for (FVulkanBuffer* HostBuffer :
				{VulkanDynamic, VulkanUpload, VulkanReadback})
			{
				EXPECT_TRUE(static_cast<bool>(HostBuffer->GetMemoryPropertyFlags()
					& vk::MemoryPropertyFlagBits::eHostVisible));
				EXPECT_NE(HostBuffer->GetMappedPointer(), nullptr);
			}

			const FRHIMemoryStatistics BeforeReset =
				GDynamicRHI->RHIGetMemoryStatistics();
			EXPECT_GE(BeforeReset.Classes[static_cast<uint32>(
				ERHIMemoryAllocationClass::DeviceLocal)].LiveAllocationCount, 2u);
			EXPECT_GT(BeforeReset.HeapCount, 0u);
			GDynamicRHI->RHIResetMemoryStatistics();
			const FRHIMemoryStatistics AfterReset =
				GDynamicRHI->RHIGetMemoryStatistics();
			for (uint32 ClassIndex = 0; ClassIndex < AfterReset.Classes.size();
				++ClassIndex)
			{
				EXPECT_EQ(AfterReset.Classes[ClassIndex].LiveAllocationCount,
					BeforeReset.Classes[ClassIndex].LiveAllocationCount);
				EXPECT_EQ(AfterReset.Classes[ClassIndex].LiveBytes,
					BeforeReset.Classes[ClassIndex].LiveBytes);
				EXPECT_EQ(AfterReset.Classes[ClassIndex].AllocationCount, 0u);
				EXPECT_EQ(AfterReset.Classes[ClassIndex].PeakLiveBytes,
					AfterReset.Classes[ClassIndex].LiveBytes);
			}
		});
	}

	TEST_F(FInlineVulkanMemoryTest, GraphicsCopiesPreserveUploadAndReadbackMappings)
	{
		RunVulkanTestFrame([] {
			auto& Commands = FRHICommandListImmediate::Get();
			Commands.SwitchPipeline(ERHIPipeline::Graphics);
			auto Source = GDynamicRHI->RHICreateBuffer(Commands, FRHIBufferCreateDesc::Create(
				"MappedUpload", 64, 4, EBufferUsageFlags::Dynamic | EBufferUsageFlags::SourceCopy));
			auto Destination = GDynamicRHI->RHICreateBuffer(Commands, FRHIBufferCreateDesc::Create(
				"MappedReadback", 64, 4, EBufferUsageFlags::Dynamic | EBufferUsageFlags::DestinationCopy
					| EBufferUsageFlags::KeepCPUAccessible));
			ASSERT_TRUE(Source && Destination);
			auto* Upload = static_cast<FVulkanBuffer*>(Source.GetReference());
			auto* Readback = static_cast<FVulkanBuffer*>(Destination.GetReference());
			auto* Write = static_cast<std::byte*>(Upload->GetMappedPointer());
			const auto* Read = static_cast<const std::byte*>(Readback->GetMappedPointer());
			ASSERT_TRUE(Write && Read);
			auto& Graphics = *GetVulkanDeviceForTest(FVulkanDynamicRHI::Get())->GetGraphicsQueue();
			for (const auto Pattern : {std::byte{0x35}, std::byte{0xca}})
			{
				const auto Before = Graphics.GetLastSubmittedTimelineSemaphoreValue();
				std::fill_n(Write, 64, Pattern);
				Upload->FlushMappedMemory();
				Commands.Transition(std::array{
					FRHITransitionInfo{Source, ERHIAccess::Discard, ERHIAccess::TransferRead},
					FRHITransitionInfo{Destination, ERHIAccess::Discard, ERHIAccess::TransferWrite}});
				Commands.CopyBuffer(Source, Destination, std::array{FRHIBufferCopyRegion{0, 0, 64}});
				Commands.Transition({Destination, ERHIAccess::TransferWrite, ERHIAccess::HostRead});
				Commands.BlockUntilGPUIdle();
				EXPECT_GT(Graphics.GetLastSubmittedTimelineSemaphoreValue(), Before);
				ASSERT_EQ(Upload->GetMappedPointer(), Write);
				ASSERT_EQ(Readback->GetMappedPointer(), Read);
				Readback->InvalidateMappedMemory();
				EXPECT_TRUE(std::equal(Write, Write + 64, Read));
			}
		});
	}

	TEST_F(FInlineVulkanMemoryTest, BindingPagesBoundCapacityAndRetainExactLeases)
	{
		RunVulkanTestFrame([&] {
			auto* Device = GetVulkanDeviceForTest(FVulkanDynamicRHI::Get());
			auto& Commands = FRHICommandListImmediate::Get();
			const auto Signal = Commands.BeginGPUSubmission({.Queue = GDynamicRHI->RHIGetQueueCapabilities().Graphics});
			Commands.EndGPUSubmission();
			Commands.ImmediateFlush(EImmediateFlushType::FlushRHIThread);
			FVulkanTransferArena Arena(*Device, {
				.AllocationClass = EVulkanAllocationClassCandidate::DynamicUpload,
				.PageSize = 256, .MaxPageCount = 2, .DebugName = "BoundedBindingPages",
				.MaxCapacity = 768, .BindingUsage = EBufferUsageFlags::UniformBuffer});
			auto A = Arena.Acquire(256, 256, Signal);
			auto B = Arena.Acquire(512, 256, Signal);
			ASSERT_TRUE(A && B);
			EXPECT_EQ(Arena.GetCapacity(), 768u);
			auto LeaseA = A.GetAllocationOwner();
			auto LeaseB = B.GetAllocationOwner();
			auto* BufferA = A.GetBuffer();
			auto* BufferB = B.GetBuffer();
			A.Retire();
			B.Retire();
			const auto Pressure = Arena.Acquire(16, 16, Signal);
			EXPECT_FALSE(Pressure);
			EXPECT_EQ(Arena.GetCapacity(), 768u);
			const auto NextSignal = Commands.BeginGPUSubmission({.Queue = GDynamicRHI->RHIGetQueueCapabilities().Graphics});
			Commands.EndGPUSubmission();
			Commands.ImmediateFlush(EImmediateFlushType::FlushRHIThread);
			EXPECT_FALSE(Arena.Acquire(512, 256, NextSignal));
			// Neither frame age nor completion releases a separately retained CPU lease.
			Commands.ImmediateFlush(EImmediateFlushType::FlushRHIThread, ERHISubmitFlags::SubmitToGPU);
			ASSERT_EQ(GDynamicRHI->RHIWaitForCompletion(Signal, 1'000'000'000), ERHIGPUWaitResult::Complete);
			EXPECT_FALSE(Arena.Acquire(16, 16, Signal));
			LeaseA.reset();
			auto ReusedA = Arena.Acquire(256, 256, Signal);
			ASSERT_TRUE(ReusedA);
			EXPECT_EQ(ReusedA.GetBuffer(), BufferA);
			LeaseB.reset();
			auto ReusedB = Arena.Acquire(512, 256, Signal);
			ASSERT_TRUE(ReusedB);
			EXPECT_EQ(ReusedB.GetBuffer(), BufferB);
			EXPECT_EQ(Arena.GetCapacity(), 768u);
		});
	}

	TEST_F(FInlineVulkanMemoryTest,
		UploadBurstsGrowWithoutSubmissionAndTrimAfterCompletion)
	{
		RunVulkanTestFrame([&] {
			auto* Device = GetVulkanDeviceForTest(FVulkanDynamicRHI::Get());
			ASSERT_NE(Device, nullptr);

			// A small independent arena makes alignment, holes, burst growth,
			// oversize fallback and cancellation deterministic.
			auto& Recording = FRHICommandListImmediate::Get();
			const auto Signal = Recording.BeginGPUSubmission({.Queue = GDynamicRHI->RHIGetQueueCapabilities().Graphics});
			Recording.EndGPUSubmission();
			Recording.ImmediateFlush(EImmediateFlushType::FlushRHIThread);
			const auto SyncPoint = Signal;
			{
				FVulkanTransferArena Arena(*Device, {
					.AllocationClass = EVulkanAllocationClassCandidate::TransferUpload,
					.PageSize = 256,
					.MaxPageCount = 1,
					.DebugName = "TransferArenaUnitPage"});
				auto First = Arena.Acquire(48, 64, SyncPoint);
				auto Middle = Arena.Acquire(64, 64, SyncPoint);
				auto Tail = Arena.Acquire(64, 64, SyncPoint);
				ASSERT_TRUE(First && Middle && Tail);
				EXPECT_EQ(First.GetOffset(), 0u);
				EXPECT_EQ(Middle.GetOffset(), 64u);
				EXPECT_EQ(Tail.GetOffset(), 128u);
				Middle = {};
				auto Fragmented = Arena.Acquire(96, 16, SyncPoint);
				ASSERT_TRUE(Fragmented);
				EXPECT_NE(Fragmented.GetBuffer(), First.GetBuffer());
				auto Shared = Arena.Acquire(128, 16, SyncPoint);
				ASSERT_TRUE(Shared);
				EXPECT_EQ(Shared.GetBuffer(), Fragmented.GetBuffer());
				auto Lease = Shared.GetAllocationOwner();
				Shared.Retire();
				Fragmented = {};
				Arena.ReclaimCompleted();
				EXPECT_EQ(Arena.GetPageCount(), 2u);
				Lease.reset();
				Arena.ReclaimCompleted();
				EXPECT_EQ(Arena.GetPageCount(), 1u);
				auto ReusedHole = Arena.Acquire(64, 16, SyncPoint);
				ASSERT_TRUE(ReusedHole);
				EXPECT_EQ(ReusedHole.GetOffset(), 48u);
				auto Oversize = Arena.Acquire(320, 64, SyncPoint);
				ASSERT_TRUE(Oversize);
				EXPECT_EQ(Oversize.GetOffset(), 0u);
			}
			{
				FVulkanTransferArena Arena(*Device, {
					.AllocationClass = EVulkanAllocationClassCandidate::TransferUpload,
					.PageSize = 128, .MaxPageCount = 1, .DebugName = "TransferLeaseRetention", .MaxCapacity = 128});
				auto Allocation = Arena.Acquire(128, 16, SyncPoint);
				ASSERT_TRUE(Allocation);
				auto Lease = Allocation.GetAllocationOwner();
				Allocation = {};
				Recording.ImmediateFlush(EImmediateFlushType::FlushRHIThread, ERHISubmitFlags::SubmitToGPU);
				ASSERT_EQ(GDynamicRHI->RHIWaitForCompletion(SyncPoint, 1'000'000'000), ERHIGPUWaitResult::Complete);
				// Completion alone cannot reclaim storage retained outside the submission.
				EXPECT_FALSE(Arena.Acquire(128, 16, SyncPoint));
				Lease.reset();
				EXPECT_TRUE(Arena.Acquire(128, 16, SyncPoint));
			}

			{
				FVulkanTransferArena Arena(*Device, {
					.PageSize = 128, .MaxPageCount = 1, .DebugName = "CachedStaging",
					.MaxCachedUploadBytes = 512});
				auto First = Arena.Acquire(320, 16, SyncPoint);
				ASSERT_TRUE(First);
				auto Lease = First.GetAllocationOwner();
				auto* Buffer = First.GetBuffer();
				auto* Mapping = First.GetMappedPointer();
				ASSERT_NE(Mapping, nullptr);
				First.Retire();
				auto Concurrent = Arena.Acquire(320, 16, SyncPoint);
				ASSERT_TRUE(Concurrent);
				EXPECT_NE(Concurrent.GetBuffer(), Buffer);
				Concurrent = {};
				Lease.reset();
				Arena.ReclaimCompleted();
				EXPECT_EQ(Arena.GetCapacity(), 320u);
				auto Smaller = Arena.Acquire(256, 16, SyncPoint);
				EXPECT_EQ(Arena.GetCapacity(), 576u);
				auto Reused = Arena.Acquire(320, 64, SyncPoint);
				ASSERT_TRUE(Reused);
				EXPECT_EQ(Reused.GetBuffer(), Buffer);
				EXPECT_EQ(Reused.GetMappedPointer(), Mapping);
				Reused.GetMappedPointer()[0] = std::byte{0x42};
				Reused.Flush();
				Reused.Retire();
				Arena.ReclaimCompleted();
				Smaller.Retire();
				Arena.ReclaimCompleted();
				EXPECT_EQ(Arena.GetCapacity(), 256u);
				Arena.ReclaimCompleted();
				Arena.ReclaimCompleted();
				EXPECT_EQ(Arena.GetCapacity(), 256u);
				Arena.ReclaimCompleted();
				EXPECT_EQ(Arena.GetCapacity(), 0u);
			}

			GDynamicRHI->RHIResetMemoryStatistics();
			FRHICommandListImmediate& Commands = FRHICommandListImmediate::Get();
			constexpr uint32 PageSize = 8 * 1024 * 1024;
			Durin::FByteBuffer Bytes(PageSize, std::byte{0x5a});
			std::vector<FBufferRHIRef> Destinations;
			auto& Queue = *Device->GetGraphicsQueue();
			const auto BeforeBurst = Queue.GetLastSubmittedTimelineSemaphoreValue();
			for (uint32 Index = 0; Index < 5; ++Index)
			{
				FBufferRHIRef Buffer = GDynamicRHI->RHICreateBuffer(Commands,
					FRHIBufferCreateDesc::Create("ArenaCapDestination", PageSize, 4,
						EBufferUsageFlags::Static | EBufferUsageFlags::DestinationCopy));
				ASSERT_TRUE(Buffer);
				Destinations.push_back(Buffer);
				Commands.WriteBuffer(Buffer, 0, Bytes);
			}
			Commands.GetExecutor().SubmitFence(ERHISubmitFlags::None).Wait();
			EXPECT_EQ(Queue.GetLastSubmittedTimelineSemaphoreValue(), BeforeBurst);
			EXPECT_EQ(Device->GetUploadArena().GetPageCount(), 5u);
			FBufferRHIRef OversizeDestination = GDynamicRHI->RHICreateBuffer(Commands,
				FRHIBufferCreateDesc::Create("ArenaOversizeDestination", PageSize + 256,
					4, EBufferUsageFlags::Static | EBufferUsageFlags::DestinationCopy));
			ASSERT_TRUE(OversizeDestination);
			Bytes.resize(PageSize + 256, std::byte{0x7c});
			Commands.WriteBuffer(OversizeDestination.GetReference(), Bytes.data(),
				static_cast<uint32>(Bytes.size()), 0);
			Commands.ImmediateFlush(EImmediateFlushType::FlushRHIThread,
				ERHISubmitFlags::SubmitToGPU);
			WaitForAllVulkanSubmissionsForTesting();
			Device->GetUploadArena().ReclaimCompleted();

			const FRHIMemoryStatistics UploadStatistics =
				GDynamicRHI->RHIGetMemoryStatistics();
			const auto& Upload = UploadStatistics.Classes[
				static_cast<uint32>(ERHIMemoryAllocationClass::TransferUpload)];
			EXPECT_EQ(Upload.ArenaCapacityBytes, 4ull * PageSize + Bytes.size());
			EXPECT_EQ(Upload.ArenaLiveBytes, 0u);
			EXPECT_GE(Upload.ArenaHighWaterBytes, 40ull * 1024 * 1024);
			EXPECT_GE(Upload.ArenaOverflowCount, 1u);
			EXPECT_GE(Upload.ArenaOversizeCount, 1u);
			EXPECT_EQ(Upload.ArenaWaitCount, 0u);
			GDynamicRHI->RHIResetMemoryStatistics();
			const FRHIMemoryStatistics ResetStatistics =
				GDynamicRHI->RHIGetMemoryStatistics();
			const auto& ResetUpload = ResetStatistics.Classes[
				static_cast<uint32>(ERHIMemoryAllocationClass::TransferUpload)];
			EXPECT_EQ(ResetUpload.ArenaCapacityBytes, Upload.ArenaCapacityBytes);
			EXPECT_EQ(ResetUpload.ArenaLiveBytes, 0u);
			EXPECT_EQ(ResetUpload.ArenaHighWaterBytes, 0u);
			EXPECT_EQ(ResetUpload.ArenaReuseCount, 0u);
			EXPECT_EQ(ResetUpload.ArenaOverflowCount, 0u);
			EXPECT_EQ(ResetUpload.ArenaOversizeCount, 0u);
			EXPECT_EQ(ResetUpload.ArenaWaitCount, 0u);

			const FRHITextureCreateDesc TextureDesc = FRHITextureCreateDesc::Create2D(
				"ArenaReadbackTexture", 4, 4, EPixelFormat::RGBA8_UNORM)
				.SetFlags(ETextureCreateFlags::ShaderResource
					| ETextureCreateFlags::CPUReadback);
			FTextureRHIRef Texture = GDynamicRHI->RHICreateTexture(Commands, TextureDesc);
			ASSERT_TRUE(Texture);
			std::array<uint8, 64> Expected{};
			for (uint32 Index = 0; Index < Expected.size(); ++Index)
				Expected[Index] = static_cast<uint8>(Index + 17);
			Commands.UpdateTexture2D(Texture, 0, 0,
				FUpdateTextureRegion2D(0, 0, 0, 0, 4, 4), 16,
				std::as_bytes(std::span{Expected}));
			Commands.Transition({Texture, {Durin::ERHITextureAspect::Color, 0, 1, 0, 1},
				Durin::ERHIAccess::TransferWrite, Durin::ERHIAccess::GraphicsShaderRead});
			for (uint32 ReadIndex = 0; ReadIndex < 3; ++ReadIndex)
			{
				Durin::FByteBuffer Actual;
				ASSERT_TRUE(GDynamicRHI->RHIReadTexture2D(
					Commands, Texture, 0, 0, Actual));
				const Durin::FByteView ExpectedBytes =
					std::as_bytes(std::span{Expected});
				EXPECT_EQ(Actual, (Durin::FByteBuffer(
					ExpectedBytes.begin(), ExpectedBytes.end())));
			}
			const FRHIMemoryStatistics ReadbackStatistics =
				GDynamicRHI->RHIGetMemoryStatistics();
			const auto& Readback = ReadbackStatistics.Classes[
				static_cast<uint32>(ERHIMemoryAllocationClass::TransferReadback)];
			EXPECT_EQ(Readback.ArenaCapacityBytes, 4ull * 1024 * 1024);
			EXPECT_EQ(Readback.ArenaLiveBytes, 0u);
			EXPECT_GE(Readback.ArenaReuseCount, 2u);
		});
	}

	TEST_F(FVulkanThreadedCompletionTests, SerialListsKeepDefaultContextInsideAQueueSubmission)
	{
		RunVulkanTestFrame([&] {
			auto& Commands = FRHICommandListImmediate::Get();
			IRHICommandContext* ImmediateContext = nullptr;
			GCommandListExecutor.ExecuteSynchronousOperation(false, [&] {
				ImmediateContext = GDynamicRHI->RHIGetDefaultContext();
			});
			const auto Signal = Commands.BeginGPUSubmission({.Queue = GDynamicRHI->RHIGetQueueCapabilities().Graphics});
			auto Record = [&] {
				FRHICommandList List;
				List.SwitchPipeline(ERHIPipeline::Graphics);
				List.BeginDiagnosticRegion("FinitePrimary");
				List.EnqueueLambda([&] {
					EXPECT_EQ(GDynamicRHI->RHIGetDefaultContext(), ImmediateContext);
				});
				List.EndDiagnosticRegion();
				List.FinishRecording();
				return List;
			};
			Commands.QueueCommandList(Record());
			Commands.QueueCommandList(Record());
			Commands.EndGPUSubmission();
			Commands.EnqueueLambda([&] { EXPECT_EQ(GDynamicRHI->RHIGetDefaultContext(), ImmediateContext); });
			Commands.GetExecutor().SubmitFence(ERHISubmitFlags::None).Wait();
			EXPECT_EQ(Signal.GetState(), ERHIGPUSubmissionState::Pending);
			Commands.BlockUntilGPUIdle();
			EXPECT_TRUE(Signal.IsComplete());
		});
	}

	TEST_F(FVulkanInlineCompletionTests, SynchronousReadbackCompletesWhileOtherRequestsHoldEveryArenaPage)
	{
		RunVulkanTestFrame([&] {
			auto& Commands = FRHICommandListImmediate::Get();
			auto Texture = GDynamicRHI->RHICreateTexture(Commands,
				FRHITextureCreateDesc::Create2D("ReadbackPressure", 2, 2, EPixelFormat::RGBA8_UNORM)
					.SetFlags(ETextureCreateFlags::ShaderResource | ETextureCreateFlags::CPUReadback));
			ASSERT_TRUE(Texture);
			const FByteBuffer Expected(16, std::byte{0x57});
			const auto Signal = Commands.BeginGPUSubmission({.Queue = GDynamicRHI->RHIGetQueueCapabilities().Graphics});
			Commands.UpdateTexture2D(Texture, 0, 0, FUpdateTextureRegion2D(0, 0, 0, 0, 2, 2), 8, Expected);
			Commands.EndGPUSubmission();
			Commands.ImmediateFlush(EImmediateFlushType::FlushRHIThread, ERHISubmitFlags::SubmitToGPU);

			auto& Arena = GetVulkanDeviceForTest(FVulkanDynamicRHI::Get())->GetReadbackArena();
			std::vector<FVulkanTransferRange> Held;
			for (uint32 Index = 0; Index < Arena.GetConfig().MaxPageCount; ++Index)
			{
				auto Page = Arena.Acquire(Arena.GetConfig().PageSize, 16, Signal);
				ASSERT_TRUE(Page);
				Held.push_back(std::move(Page));
			}
			auto Async = Commands.EnqueueTextureReadback(Texture);
			FByteBuffer Actual;
			ASSERT_TRUE(Commands.ReadTexture2D(Texture, 0, 0, Actual));
			EXPECT_EQ(Actual, Expected);
			EXPECT_EQ(Async->GetState(), ERHITextureReadbackState::Failed);
			EXPECT_EQ(Arena.GetCapacity(), Held.size() * Arena.GetConfig().PageSize);
		});
	}

	TEST_F(FVulkanThreadedCompletionTests, AsyncTextureReadbackPreservesPixelsAndCancelsWithoutGPUWait)
	{
		RunVulkanTestFrame([&] {
			auto& Commands = FRHICommandListImmediate::Get();
			auto Texture = GDynamicRHI->RHICreateTexture(Commands,
				FRHITextureCreateDesc::Create2D("AsyncReadback", 7, 3, EPixelFormat::RGBA8_UNORM)
					.SetFlags(ETextureCreateFlags::ShaderResource | ETextureCreateFlags::CPUReadback));
			ASSERT_TRUE(Texture);
			FByteBuffer Expected(7 * 3 * 4, std::byte{0x39});
			Commands.UpdateTexture2D(Texture, 0, 0,
				FUpdateTextureRegion2D(0, 0, 0, 0, 7, 3), 28, Expected);
			Commands.Transition({Texture, {Durin::ERHITextureAspect::Color, 0, 1, 0, 1},
				Durin::ERHIAccess::TransferWrite, Durin::ERHIAccess::GraphicsShaderRead});
			auto First = Commands.EnqueueTextureReadback(Texture);
			EXPECT_EQ(First->GetState(), ERHITextureReadbackState::Pending);
			FByteBuffer Replacement(Expected.size(), std::byte{0x71});
			Commands.UpdateTexture2D(Texture, 0, 0,
				FUpdateTextureRegion2D(0, 0, 0, 0, 7, 3), 28, Replacement);
			Commands.Transition({Texture, {Durin::ERHITextureAspect::Color, 0, 1, 0, 1},
				Durin::ERHIAccess::TransferWrite, Durin::ERHIAccess::GraphicsShaderRead});
			auto Second = Commands.EnqueueTextureReadback(Texture);
			auto Canceled = Commands.EnqueueTextureReadback(Texture);
			Commands.ImmediateFlush(EImmediateFlushType::FlushRHIThread);
			Canceled->Cancel();
			Texture = nullptr; // Recorded GPU copies retain their source allocation.
			const auto Deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
			do
			{
				Commands.PollTextureReadbacks();
				Commands.ImmediateFlush(EImmediateFlushType::FlushRHIThread);
				if (First->GetState() != ERHITextureReadbackState::Pending
					&& Second->GetState() != ERHITextureReadbackState::Pending) break;
				std::this_thread::yield();
			} while (std::chrono::steady_clock::now() < Deadline);
			FByteBuffer Pixels;
			ASSERT_TRUE(First->TakePixels(Pixels));
			EXPECT_EQ(Pixels, Expected);
			EXPECT_FALSE(First->TakePixels(Pixels));
			ASSERT_TRUE(Second->TakePixels(Pixels));
			EXPECT_EQ(Pixels, Replacement);
			EXPECT_EQ(Canceled->GetState(), ERHITextureReadbackState::Canceled);
			EXPECT_FALSE(Canceled->TakePixels(Pixels));
			auto Invalid = Commands.EnqueueTextureReadback(nullptr);
			Commands.ImmediateFlush(EImmediateFlushType::FlushRHIThread);
			EXPECT_EQ(Invalid->GetState(), ERHITextureReadbackState::Failed);
		});
	}

	TEST_F(FVulkanThreadedCompletionTests, TextureSnapshotsSurviveBudgetPressureAndSourceReuse)
	{
		RunVulkanTestFrame([&] {
			auto& Commands = FRHICommandListImmediate::Get();
			constexpr uint32 W = 4096, H = 4097; // One image larger than the normal 64 MiB window.
			auto Texture = GDynamicRHI->RHICreateTexture(Commands,
				FRHITextureCreateDesc::Create2D("Snapshot", W, H, EPixelFormat::RGBA8_UNORM)
					.SetFlags(ETextureCreateFlags::ShaderResource | ETextureCreateFlags::SourceCopy));
			ASSERT_TRUE(Texture);
			auto Results = std::make_shared<std::array<FByteBuffer, 12>>();
			const auto Write = [&](std::byte Value) {
				Commands.UpdateTexture2D(Texture, 0, 0, FUpdateTextureRegion2D(0, 0, 0, 0, 2, 1), 8,
					FByteBuffer(8, Value));
				Commands.Transition({Texture, {Durin::ERHITextureAspect::Color, 0, 1, 0, 1},
					Durin::ERHIAccess::TransferWrite, Durin::ERHIAccess::TransferRead});
			};
			Write(std::byte{0x39});
			Commands.EnqueueTextureSnapshot(Texture, {}, {W, H, 1},
				[Results](FByteBuffer Data) { Results->front() = std::move(Data); });
			for (size_t I = 1; I < Results->size(); ++I)
				Commands.EnqueueTextureSnapshot(Texture, {1, 0, 0}, {1, 1, 1},
					[Results, I](FByteBuffer Data) { (*Results)[I] = std::move(Data); });
			Write(std::byte{0x71});
			Texture = nullptr;
			const auto Deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
			do
			{
				Commands.PollReadbacks();
				Commands.ImmediateFlush(EImmediateFlushType::FlushRHIThread);
				if (std::ranges::all_of(*Results, [](const auto& Bytes) { return !Bytes.empty(); })) break;
				std::this_thread::yield();
			} while (std::chrono::steady_clock::now() < Deadline);
			ASSERT_EQ(Results->front().size(), size_t(W) * H * 4);
			EXPECT_EQ(Results->front()[0], std::byte{0x39});
			for (size_t I = 1; I < Results->size(); ++I)
				EXPECT_EQ((*Results)[I], FByteBuffer(4, std::byte{0x39}));
		});
	}

	TEST_F(FInlineVulkanMemoryTest, EarlyNativeRetirementDoesNotCancelAnOpenLogicalBatch)
	{
		RunVulkanTestFrame([&] {
			auto& Commands = FRHICommandListImmediate::Get();
			const auto Signal = Commands.BeginGPUSubmission(
				{.Queue = GDynamicRHI->RHIGetQueueCapabilities().Graphics});
			Commands.ImmediateFlush(EImmediateFlushType::FlushRHIThread, ERHISubmitFlags::SubmitToGPU);
			const auto Prefix = GetLastVulkanSyncPointForTesting();
			ASSERT_EQ(GDynamicRHI->RHIWaitForCompletion(Prefix, 1'000'000'000), ERHIGPUWaitResult::Complete);
			EXPECT_EQ(Signal.GetState(), ERHIGPUSubmissionState::Pending);
			EXPECT_EQ(FRHIGPUSyncPointBackend::GetPoint(Signal).Value, 0u);
			Commands.EndGPUSubmission();
			Commands.ImmediateFlush(EImmediateFlushType::FlushRHIThread, ERHISubmitFlags::SubmitToGPU);
			ASSERT_EQ(Signal.GetState(), ERHIGPUSubmissionState::Submitted);
			EXPECT_GT(FRHIGPUSyncPointBackend::GetPoint(Signal).Value, FRHIGPUSyncPointBackend::GetPoint(Prefix).Value);
			EXPECT_EQ(GDynamicRHI->RHIWaitForCompletion(Signal, 1'000'000'000), ERHIGPUWaitResult::Complete);
		});
	}

	TEST_F(FInlineVulkanMemoryTest, LogicalBatchesCoalesceAcrossCPUReplaySegments)
	{
		RunVulkanTestFrame([&] {
			auto& Commands = FRHICommandListImmediate::Get();
			const auto Queue = GDynamicRHI->RHIGetQueueCapabilities().Graphics;
			const auto First = Commands.BeginGPUSubmission({.Queue = Queue});
			const auto Observer = First;
			EXPECT_EQ(WaitForRHIGPUSyncPoint(First, 1'000'000'000), ERHIGPUWaitResult::Pending);
			EXPECT_EQ(GDynamicRHI->RHIWaitForCompletion(First, 0), ERHIGPUWaitResult::Pending);
			Commands.DispatchToRHIThread();
			EXPECT_EQ(FRHIGPUSyncPointBackend::GetPoint(First).Value, 0u);
			Commands.EndGPUSubmission();
			const auto Second = Commands.BeginGPUSubmission({.Queue = Queue});
			Commands.EndGPUSubmission();
			Commands.DispatchToRHIThread();
			ASSERT_EQ(First.GetState(), ERHIGPUSubmissionState::Pending);
			EXPECT_EQ(First, Observer);
			EXPECT_NE(First, Second);
			EXPECT_EQ(FRHIGPUSyncPointBackend::GetPoint(Second).Value, 0u);
			EXPECT_EQ(GDynamicRHI->RHIWaitForCompletion(Second, 0), ERHIGPUWaitResult::Pending);
			Commands.ImmediateFlush(EImmediateFlushType::FlushRHIThread, ERHISubmitFlags::SubmitToGPU);
			EXPECT_EQ(FRHIGPUSyncPointBackend::GetPoint(Second), FRHIGPUSyncPointBackend::GetPoint(First));
			EXPECT_GT(FRHIGPUSyncPointBackend::GetPoint(Second).Value, 0u);
			EXPECT_EQ(Second.GetState(), ERHIGPUSubmissionState::Submitted);
			EXPECT_EQ(GDynamicRHI->RHIWaitForCompletion(Second, 1'000'000'000), ERHIGPUWaitResult::Complete);
			EXPECT_EQ(First.GetState(), ERHIGPUSubmissionState::Complete);
			EXPECT_TRUE(Observer->IsComplete());
		});
	}

	TEST_F(FVulkanInlineCompletionTests, DeletionOrdersSharedBufferAfterSerialTail)
	{
		for (bool ExplicitCollection : {false, true})
		RunVulkanTestFrame([&] {
			SCOPED_TRACE(ExplicitCollection);
			auto& Commands = FRHICommandListImmediate::Get();
			auto& Device = *GetVulkanDeviceForTest(FVulkanDynamicRHI::Get());
			auto& Queue = *Device.GetGraphicsQueue();
			auto Shared = GDynamicRHI->RHICreateBuffer(Commands, FRHIBufferCreateDesc::Create(
				"OrderedDelete", 256, 16, EBufferUsageFlags::VertexBuffer | EBufferUsageFlags::Static));
			ASSERT_TRUE(Shared);
			const std::array<uint8, 16> Bytes{};
			Commands.WriteBuffer(Shared.GetReference(), Bytes.data(), Bytes.size(), 0);
			Commands.GetExecutor().SubmitFence(ERHISubmitFlags::SubmitToGPU).Wait();
			const auto Prefix = Queue.GetLastSubmittedTimelineSemaphoreValue();
			Commands.WriteBuffer(Shared.GetReference(), Bytes.data(), Bytes.size(), 16);
			Commands.GetExecutor().SubmitFence(ERHISubmitFlags::None).Wait();
			const auto Tail = GetLastVulkanSyncPointForTesting();
			ASSERT_EQ(Tail.GetState(), ERHIGPUSubmissionState::Pending);
			auto& Context = *GDynamicRHI->RHIGetDefaultContext();
			if (&Context == &Context.GetLowestLevelContext()) ASSERT_EQ(Shared->GetRefCount(), 1u);
			Shared = nullptr;
			if (ExplicitCollection) GDynamicRHI->RHICollectCompletedResources();
			else Commands.GetExecutor().SubmitFence(ERHISubmitFlags::SubmitToGPU | ERHISubmitFlags::DeleteResources).Wait();
			const auto TailValue = FRHIGPUSyncPointBackend::GetPoint(Tail).Value;
			EXPECT_GT(TailValue, Prefix);
			EXPECT_GT(Queue.GetLastSubmittedTimelineSemaphoreValue(), TailValue);
			Device.WaitUntilIdle();
			EXPECT_TRUE(Tail.IsComplete());
			EXPECT_EQ(GDynamicRHI->RHIGetMemoryStatistics().RetirementPendingCount, 0u);
		});
	}

	TEST_F(FVulkanInlineCompletionTests, EndOfPipeTasksFollowQueuePublicationAndPreviousTask)
	{
		RunVulkanTestFrame([] {
			auto& Device = *GetVulkanDeviceForTest(FVulkanDynamicRHI::Get());
			Device.WaitUntilIdle();
			auto& Coordinator = Device.GetSubmissionCoordinator();
			std::vector<uint32> Observed;
			for (uint32 Index = 0; Index < 3; ++Index)
			{
				std::vector<uint64> Before;
				for (auto* Queue : Device.GetPhysicalQueues())
					Before.push_back(Queue->GetLastSubmittedTimelineSemaphoreValue());
				Coordinator.EnqueueEndOfPipeTask([&, Index, Before](bool Completed) {
					EXPECT_TRUE(Completed);
					for (size_t I = 0; I < Before.size(); ++I)
						EXPECT_GT(Device.GetPhysicalQueues()[I]->GetCompletedTimelineSemaphoreValue(), Before[I]);
					Observed.push_back(Index);
				});
			}
			Device.WaitUntilIdle();
			EXPECT_EQ(Observed, (std::vector<uint32>{0, 1, 2}));
		});
	}

	TEST_F(FVulkanInlineCompletionTests, OneMarkerPerDeletionBatchIgnoresUnboundSignalIdentities)
	{
		RunVulkanTestFrame([] {
			auto& Device = *GetVulkanDeviceForTest(FVulkanDynamicRHI::Get());
			auto& Queue = *Device.GetGraphicsQueue();
			auto& Commands = FRHICommandListImmediate::Get();
			auto Delete = [&] {
				Commands.GetExecutor().SubmitFence(ERHISubmitFlags::SubmitToGPU | ERHISubmitFlags::DeleteResources).Wait();
			};
			Commands.BlockUntilGPUIdle();
			Delete();
			Device.WaitUntilIdle();
			const auto Baseline = GDynamicRHI->RHIGetMemoryStatistics().RetirementReleasedCount;
			const auto Before = Queue.GetLastSubmittedTimelineSemaphoreValue();
			auto Unused = std::make_unique<FVulkanPayload>(Queue, Queue.CreateSyncPoint());
			for (int Index = 0; Index < 16; ++Index)
			{
				auto Buffer = GDynamicRHI->RHICreateBuffer(Commands, FRHIBufferCreateDesc::Create(
					"BatchDelete", 256, 16, EBufferUsageFlags::VertexBuffer | EBufferUsageFlags::Static));
				ASSERT_TRUE(Buffer);
			}
			Delete();
			Delete();
			Device.WaitUntilIdle();
			EXPECT_EQ(Queue.GetLastSubmittedTimelineSemaphoreValue(), Before + 1);
			EXPECT_EQ(Unused->GetSyncPoint().GetState(), ERHIGPUSubmissionState::Pending);
			EXPECT_EQ(GDynamicRHI->RHIGetMemoryStatistics().RetirementPendingCount, 0u);
			EXPECT_GE(GDynamicRHI->RHIGetMemoryStatistics().RetirementReleasedCount, Baseline + 16);
		});
	}

	TEST_F(FVulkanInlineCompletionTests,
		SubmissionPublishesTokenAndRetirementWaitsForItsFence)
	{
		RunVulkanTestFrame([&] {
			ResetVulkanMemoryBaselineStatistics();
			FRHICommandListImmediate& Commands = FRHICommandListImmediate::Get();
			FBufferRHIRef Buffer = GDynamicRHI->RHICreateBuffer(Commands,
				FRHIBufferCreateDesc::Create("CompletionTokenBuffer", 256, 16,
					EBufferUsageFlags::VertexBuffer | EBufferUsageFlags::Static));
			ASSERT_TRUE(Buffer);
			const std::array<uint8, 16> Bytes{};
			Commands.WriteBuffer(Buffer.GetReference(), Bytes.data(), Bytes.size(), 0);
			Commands.DispatchToRHIThread();
			const auto Pending = GetLastVulkanSyncPointForTesting();
			EXPECT_EQ(Pending.GetState(), ERHIGPUSubmissionState::Pending);
			EXPECT_EQ(GDynamicRHI->RHIWaitForCompletion(Pending, 0), ERHIGPUWaitResult::Pending);
			Commands.ImmediateFlush(EImmediateFlushType::FlushRHIThread,
				ERHISubmitFlags::SubmitToGPU);

			const FVulkanCompletionTestStats Submitted =
				GetVulkanCompletionTestStats();
			EXPECT_GT(Submitted.LastSubmittedToken, 0u);
			EXPECT_EQ(FRHIGPUSyncPointBackend::GetPoint(Pending).Value, Submitted.LastSubmittedToken);
			EXPECT_GT(Submitted.PendingSubmissionCount, 0u);
			const auto SyncPoint = GetLastVulkanSyncPointForTesting();
			EXPECT_EQ(SyncPoint.GetState(), ERHIGPUSubmissionState::Submitted);
			EXPECT_EQ(FRHIGPUSyncPointBackend::GetPoint(SyncPoint).Value, Submitted.LastSubmittedToken);
			const auto& Queues = GDynamicRHI->RHIGetQueueCapabilities();
			ASSERT_EQ(Queues.Queues.size(), 1u);
			EXPECT_EQ(Queues.Graphics, Queues.Compute);
			EXPECT_FALSE(Queues.bSplitBarriers);
			EXPECT_EQ(Queues.Graphics, FRHIGPUSyncPointBackend::GetPoint(SyncPoint).Queue);
			EXPECT_EQ(GDynamicRHI->RHIGetCompletionStatus(SyncPoint), ERHIGPUSubmissionState::Submitted);
			EXPECT_EQ(GDynamicRHI->RHIGetCompletionStatus({}), ERHIGPUSubmissionState::Invalid);
			EXPECT_FALSE(SyncPoint.IsRetirementEligible());
			// Only the caller owns the wrapper. Its allocation is protected
			// independently by the physical queue's end-of-pipe cut.
			EXPECT_EQ(Buffer->GetRefCount(), 1u);
			auto& Device = *GetVulkanDeviceForTest(FVulkanDynamicRHI::Get());

			Buffer = nullptr;
			Commands.GetExecutor().SubmitFence(ERHISubmitFlags::SubmitToGPU | ERHISubmitFlags::DeleteResources).Wait();
			EXPECT_FALSE(SyncPoint.IsRetirementEligible());
			EXPECT_GT(GDynamicRHI->RHIGetMemoryStatistics().RetirementPendingCount, 0u);
			const auto Marker = Device.GetGraphicsQueue()->GetLastSubmittedTimelineSemaphoreValue();
			EXPECT_GT(Marker, Submitted.LastSubmittedToken);

			EXPECT_EQ(GDynamicRHI->RHIWaitForCompletion(SyncPoint, 1'000'000'000), ERHIGPUWaitResult::Complete);
			ReleaseCompletedVulkanResourcesForTesting();
			Device.WaitUntilIdle();
			EXPECT_EQ(GDynamicRHI->RHIGetMemoryStatistics().RetirementPendingCount, 0u);
			const FVulkanCompletionTestStats Completed =
				GetVulkanCompletionTestStats();
			EXPECT_EQ(Completed.CompletedToken, Marker);
			EXPECT_EQ(Completed.PendingSubmissionCount, 0u);
			EXPECT_EQ(SyncPoint.GetState(), ERHIGPUSubmissionState::Complete);
			EXPECT_TRUE(SyncPoint.IsRetirementEligible());
		});
	}

	TEST_F(FVulkanInlineCompletionTests,
		EmptyFramesAdvanceSubmissionCompletion)
	{
		::Durin::Testing::RunOnRHIRenderingThreadForTests([&] {
			auto& Commands = FRHICommandListImmediate::Get();
			uint64 PreviousSubmittedToken = GetVulkanCompletionTestStats().LastSubmittedToken;
			for (uint32 Frame = 0; Frame < 5; ++Frame)
			{
				// The executor owns the monotonic frame number used in production.
				Commands.ImmediateFlush(EImmediateFlushType::FlushRHIThread,
					ERHISubmitFlags::BeginFrame);
				Commands.ImmediateFlush(EImmediateFlushType::FlushRHIThread,
					ERHISubmitFlags::EndFrame | ERHISubmitFlags::DeleteResources);
				const FVulkanCompletionTestStats Statistics =
					GetVulkanCompletionTestStats();
				EXPECT_GT(Statistics.LastSubmittedToken, PreviousSubmittedToken);
				EXPECT_LE(Statistics.CompletedToken, Statistics.LastSubmittedToken);
				PreviousSubmittedToken = Statistics.LastSubmittedToken;
			}

			WaitForAllVulkanSubmissionsForTesting();
			const FVulkanCompletionTestStats Completed =
				GetVulkanCompletionTestStats();
			EXPECT_EQ(Completed.LastSubmittedToken, PreviousSubmittedToken);
			EXPECT_EQ(Completed.CompletedToken, PreviousSubmittedToken);
			EXPECT_EQ(Completed.PendingSubmissionCount, 0u);
		});
	}
} // namespace Durin::VulkanRHI
