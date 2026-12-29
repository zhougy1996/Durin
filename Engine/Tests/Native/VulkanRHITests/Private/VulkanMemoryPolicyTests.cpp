#include "NativeRHIExecutionTestSupport.h"
#include "RHITransition.h"
#include "Tasks/Task.h"
#include <gtest/gtest.h>
#include "NativeGPUCompletion.h"
#include "RHIGPUReadback.h"

#include "../../RDGTestParameters.h"
#include "RDG/RDG.h"
#include "RDG/RDGParameterStruct.h"

#include "PCH.VulkanRHI.h"
#include "DynamicRHI.h"
#include "RHICommandList.h"
#include "RHIGlobals.h"
#include "VulkanDescriptorSets.h"
#include "VulkanMemory.h"
#include "VulkanSubmitPlan.h"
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

		auto CheckQueueRoundTrip(const char* Policy, bool bSameFamily, bool bThreaded = false, bool bFinite = false) -> void
		{
			Testing::FScopedEnvironmentVariable QueueOverride("DURIN_VULKAN_COMPUTE_QUEUE", Policy);
			Testing::FScopedRHIEnvironment Environment(bThreaded ? ERHIExecutionMode::Threaded : ERHIExecutionMode::Inline);
			::Durin::Testing::RunOnRHIRenderingThreadForTests([&] {
				const auto& Queues = GDynamicRHI->RHIGetQueueCapabilities();
				if (Queues.Compute == Queues.Graphics) GTEST_SKIP() << "Requested independent compute topology unavailable: " << Policy;
				ASSERT_EQ(Queues.Queues.size(), 2u);
				EXPECT_EQ(Queues.Queues[0].OwnershipDomain == Queues.Queues[1].OwnershipDomain, bSameFamily);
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
				const auto Reject = [&](const FRHITransitionDesc& Invalid) {
					EXPECT_FALSE(GDynamicRHI->RHICreateTransition(Invalid));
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
				Handoff.BeginBreadcrumb("ComputeHandoff");
				Handoff.EndTransition(ToCompute);
				Handoff.BeginTransition(ToGraphics);
				Handoff.EndBreadcrumb();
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
				EXPECT_NE(Join, Release);
				ToCompute.reset(); ToGraphics.reset();
				FByteBuffer Actual;
				ASSERT_TRUE(GDynamicRHI->RHIReadTexture2D(Commands, Texture, 0, 0, Actual));
				const auto Bytes = std::as_bytes(std::span{Expected});
				EXPECT_EQ(Actual, (FByteBuffer(Bytes.begin(), Bytes.end())));
				EXPECT_EQ(Join.GetState(), ERHIGPUSubmissionState::Complete);
				FRDGBuilder Graph;
				const auto Imported = Graph.RegisterExternalTexture(Texture, "Imported",
					ERHIAccess::GraphicsShaderRead, ERHIAccess::GraphicsShaderRead);
				for (uint32 Index = 0; Index < 3; ++Index)
				{
					const bool bCompute = Index != 1;
					auto Params = Graph.AllocParameters<FOwnershipReadParameters>();
					Params->Texture = {Imported, {ERHITextureAspect::Color, 0, 1, 0, 1}, ERDGUse::Read,
						bCompute ? ERHIAccess::ComputeShaderRead : ERHIAccess::GraphicsShaderRead};
					Graph.AddPass(std::to_string(Index), Params, (bCompute ? ERDGPassFlags::AsyncCompute : ERDGPassFlags::Raster | ERDGPassFlags::SkipRenderPass) | ERDGPassFlags::NeverCull,
						[](FRHICommandList& List, const FOwnershipReadParameters& Values) {
							EXPECT_NE(Values.Texture.Texture->GetRHI(), nullptr);
							List.BeginBreadcrumb("RDGOwnershipRead");
							List.EndBreadcrumb();
						});
				}
				Graph.Execute(Commands);

				Commands.GetExecutor().SubmitFence(ERHISubmitFlags::None).Wait();
				Actual.clear();
				ASSERT_TRUE(GDynamicRHI->RHIReadTexture2D(Commands, Texture, 0, 0, Actual));
				EXPECT_EQ(Actual, (FByteBuffer(Bytes.begin(), Bytes.end())));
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

	TEST(FVulkanCompletionIntegrationTests, ThreadedTextureAndBufferReadbacksPreserveBytes)
	{
		Testing::FScopedEnvironmentVariable Worker("DURIN_VULKAN_SUBMISSION_THREAD", "on");
		Testing::FScopedRHIEnvironment Environment(ERHIExecutionMode::Threaded);
		Testing::RunOnRHIRenderingThreadForTests([&] {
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

			const auto Pixels = Commands.EnqueueTextureReadback(Texture);
			auto First = Commands.GetExecutor().SubmitFence(ERHISubmitFlags::None);
			FRHIGPUBufferReadback Copy;
			Copy.EnqueueCopy(Commands, Buffer, 64);
			auto Fence = Commands.GetExecutor().SubmitFence(ERHISubmitFlags::None);
			Fence.Wait();
			EXPECT_TRUE(First.IsComplete());
			Commands.BlockUntilGPUIdle();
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

	TEST_F(FVulkanThreadedCompletionTests, RDGDefersDispatchUntilOuterTimingQueryCloses)
	{
		RunVulkanTestFrame([&] {
			auto Timing = GDynamicRHI->RHICreateGPUTimingQuery();
			ASSERT_TRUE(Timing);
			auto& Commands = FRHICommandListImmediate::Get();
			Commands.BeginBreadcrumb("Timing", Timing);
			EXPECT_FALSE(Commands.CanDispatchToRHIThread());
			FRDGBuilder Graph;
			RDGTest::AddPass(Graph, "TimedPass", RDGTest::FEmpty{}, ERDGPassFlags::Copy | ERDGPassFlags::NeverCull,
				[](FRHICommandListImmediate&) {});
			Graph.Execute(Commands);
			Commands.EndBreadcrumb();
			EXPECT_TRUE(Commands.CanDispatchToRHIThread());
			Commands.DispatchToRHIThread();
			Commands.ImmediateFlush(EImmediateFlushType::FlushRHIThread);
		});
	}

	TEST(FVulkanCompletionIntegrationTests, GraphCompletionCoversComputeWithOrWithoutAConsumer)
	{
		Testing::FScopedEnvironmentVariable QueueOverride("DURIN_VULKAN_COMPUTE_QUEUE", "auto");
		Testing::FScopedEnvironmentVariable Events("DURIN_VULKAN_SPLIT_BARRIERS", "0");
		for (const auto Mode : {ERHIExecutionMode::Inline, ERHIExecutionMode::Threaded})
		{
			Testing::FScopedRHIEnvironment Environment(Mode);
			const auto& Queues = GDynamicRHI->RHIGetQueueCapabilities();
			if (!Queues.HasIndependentComputeQueue()) GTEST_SKIP() << "Independent compute unavailable";
			Testing::RunOnRHIRenderingThreadForTests([&] {
				auto& Commands = FRHICommandListImmediate::Get();
				for (bool WithConsumer : {false, true})
				{
					FRDGBuilder Graph;
					const auto A = RDGTest::AddPass(Graph, "Producer", RDGTest::FEmpty{}, ERDGPassFlags::Raster | ERDGPassFlags::SkipRenderPass);
					const auto B = RDGTest::AddPass(Graph, "AsyncCompute", RDGTest::FEmpty{}, ERDGPassFlags::AsyncCompute | ERDGPassFlags::NeverCull);
					Graph.AddPassDependency(A, B);
					RDGTest::AddPass(Graph, "Unrelated", RDGTest::FEmpty{}, ERDGPassFlags::Raster | ERDGPassFlags::SkipRenderPass | ERDGPassFlags::NeverCull);
					if (WithConsumer)
					{
						const auto C = RDGTest::AddPass(Graph, "Consumer", RDGTest::FEmpty{}, ERDGPassFlags::Raster | ERDGPassFlags::SkipRenderPass | ERDGPassFlags::NeverCull);
						Graph.AddPassDependency(B, C);
					}
					Graph.Execute(Commands);
					Commands.GetExecutor().SubmitFence(ERHISubmitFlags::SubmitToGPU).Wait();
					EXPECT_EQ(Testing::WaitForGPUCompletion(Graph.GetGPUCompletion()), ERHIGPUWaitResult::Complete);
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
			Testing::FScopedRHIEnvironment Environment(Mode);
			const auto& Queues = GDynamicRHI->RHIGetQueueCapabilities();
			if (!Queues.HasIndependentComputeQueue()) GTEST_SKIP() << "Independent compute queue unavailable";
			ASSERT_FALSE(Queues.bSplitBarriers);
			Testing::RunOnRHIRenderingThreadForTests([&] {
				auto& Commands = FRHICommandListImmediate::Get();
				auto& Executor = Commands.GetExecutor();
				constexpr auto G = ERHIPipeline::Graphics;
				constexpr auto C = ERHIPipeline::AsyncCompute;
				Commands.SwitchPipeline(G);
				auto Out = GDynamicRHI->RHICreateTransition({G, C, {}});
				auto Back = GDynamicRHI->RHICreateTransition({C, G, {}});
				ASSERT_TRUE(Out && Back);
				const auto Suffix = Commands.BeginGPUSubmission({.Queue = Queues.Graphics});
				Commands.BeginTransition(Out);
				Commands.EndGPUSubmission();
				// B has only a wait and signal, with no resource or command buffer work.
				const auto Mid = Commands.BeginGPUSubmission({.Queue = Queues.Compute});
				Commands.EndTransition(Out);
				Commands.BeginTransition(Back);
				Commands.EndGPUSubmission();
				Executor.SubmitFence(ERHISubmitFlags::None).Wait();
				EXPECT_EQ(Mid.GetState(), ERHIGPUSubmissionState::Pending);
				EXPECT_EQ(Suffix.GetState(), ERHIGPUSubmissionState::Pending);
				Executor.SubmitFence(ERHISubmitFlags::SubmitToGPU).Wait();
				const auto Join = Commands.BeginGPUSubmission({.Queue = Queues.Graphics});
				Commands.EndTransition(Back);
				Commands.EndGPUSubmission();
				Executor.SubmitFence(ERHISubmitFlags::SubmitToGPU).Wait();
				EXPECT_EQ(Testing::WaitForGPUCompletion(Suffix), ERHIGPUWaitResult::Complete);
				EXPECT_EQ(Testing::WaitForGPUCompletion(Join), ERHIGPUWaitResult::Complete);
				EXPECT_EQ(Testing::WaitForGPUCompletion(Mid), ERHIGPUWaitResult::Complete);
			});
		}
	}

	TEST(FVulkanCompletionIntegrationTests, EmptyForkAndTerminalJoinSurviveLateConsumersAndFallback)
	{
		for (const char* Policy : {"disabled", "auto"})
		{
			Testing::FScopedEnvironmentVariable QueueOverride("DURIN_VULKAN_COMPUTE_QUEUE", Policy);
			Testing::FScopedEnvironmentVariable Events("DURIN_VULKAN_SPLIT_BARRIERS", "0");
			Testing::FScopedRHIEnvironment Environment(ERHIExecutionMode::Inline);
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
				Executor.SubmitFence(ERHISubmitFlags::SubmitToGPU).Wait();
				ASSERT_EQ(Testing::WaitForGPUCompletion(Producer), ERHIGPUWaitResult::Complete);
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
				Executor.SubmitFence(ERHISubmitFlags::SubmitToGPU).Wait();
				EXPECT_EQ(Testing::WaitForGPUCompletion(Done), ERHIGPUWaitResult::Complete);
			});
		}
	}

	TEST(FVulkanCompletionIntegrationTests, DisjointPrimariesCompleteAfterComputeWait)
	{
		Testing::FScopedEnvironmentVariable QueueOverride("DURIN_VULKAN_COMPUTE_QUEUE", "same-family");
		for (const char* Mode : {"inline", "threaded"})
		{
			SCOPED_TRACE(Mode);
			Testing::FScopedRHIEnvironment Environment(ResolveRHIExecutionMode(Mode));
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
				auto Edge = GDynamicRHI->RHICreateTransition({ERHIPipeline::AsyncCompute, ERHIPipeline::Graphics, {}});
				ASSERT_TRUE(Edge);
				Commands.SwitchPipeline(ERHIPipeline::Graphics);
				const auto Compute = Commands.BeginGPUSubmission({.Queue = Queues.Compute});
				Commands.BeginTransition(Edge);
				Commands.EndGPUSubmission();
				const auto Graphics = Commands.BeginGPUSubmission({.Queue = Queues.Graphics});
				Commands.EndTransition(Edge);
				Commands.QueueCommandList(Record(Targets[0]));
					Commands.QueueCommandList(Record(Targets[1]));
					Executor.SubmitFence(ERHISubmitFlags::None).Wait();
				Commands.EndGPUSubmission();
				Executor.SubmitFence(ERHISubmitFlags::SubmitToGPU).Wait();
				EXPECT_EQ(Testing::WaitForGPUCompletion(Graphics), ERHIGPUWaitResult::Complete);
				EXPECT_EQ(Testing::WaitForGPUCompletion(Compute), ERHIGPUWaitResult::Complete);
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
			Testing::FScopedRHIEnvironment Environment(ERHIExecutionMode::Inline);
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
				Commands.GetExecutor().SubmitFence(ERHISubmitFlags::SubmitToGPU).Wait();
				EXPECT_EQ(Testing::WaitForGPUCompletion(Done), ERHIGPUWaitResult::Complete);
			});
		}
	}

	TEST(FVulkanCompletionIntegrationTests, DelayedAcquirePreservesDiscardWritesOnTheGraphicsQueue)
	{
		Testing::FScopedEnvironmentVariable QueueOverride("DURIN_VULKAN_COMPUTE_QUEUE", "dedicated");
		Testing::FScopedRHIEnvironment Environment(ERHIExecutionMode::Threaded);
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
			Executor.SubmitFence(ERHISubmitFlags::SubmitToGPU).Wait();
			ASSERT_EQ(Testing::WaitForGPUCompletion(Release), ERHIGPUWaitResult::Complete);
			Rename(8);
			const auto Acquire = Commands.BeginGPUSubmission({.Queue = Queues.Compute});
			Commands.EndTransition(Edge);
			Commands.EndGPUSubmission();
			Edge.reset();
			Executor.SubmitFence(ERHISubmitFlags::SubmitToGPU).Wait();
			ASSERT_EQ(Testing::WaitForGPUCompletion(Acquire), ERHIGPUWaitResult::Complete);
			Commands.SwitchPipeline(ERHIPipeline::Graphics);
			Commands.Transition({Buffer, ERHIAccess::TransferWrite, ERHIAccess::TransferRead});
			FRHIGPUBufferReadback Copy;
			Copy.EnqueueCopy(Commands, Buffer);
			ASSERT_TRUE(Copy.Wait(Commands));
			const auto* Bytes = static_cast<const uint8*>(Copy.Lock(256));
			ASSERT_TRUE(Bytes);
			EXPECT_TRUE(std::all_of(Bytes, Bytes + 256, [](uint8 Value) { return Value == 8; }));
			Copy.Unlock();
		});
	}

	TEST(FVulkanCompletionIntegrationTests, ResourceTransitionRoundTripsOnSameFamily)
	{ CheckQueueRoundTrip("same-family", true); }
	TEST(FVulkanCompletionIntegrationTests, ResourceTransitionRoundTripsOnDedicatedFamily)
	{ CheckQueueRoundTrip("dedicated", false); }
	TEST(FVulkanCompletionIntegrationTests, ThreadedSubmissionScopesRoundTripOnSameFamily)
	{ CheckQueueRoundTrip("same-family", true, true); }
	TEST(FVulkanCompletionIntegrationTests, ThreadedSubmissionScopesRoundTripOnDedicatedFamily)
	{ CheckQueueRoundTrip("dedicated", false, true); }
	TEST(FVulkanCompletionIntegrationTests, FinitePrimaryRoundTripsOwnershipAcrossQueueFamilies)
	{ CheckQueueRoundTrip("dedicated", false, true, true); }
	TEST(FVulkanCompletionIntegrationTests, ThreadedSubmissionsCompleteWithAndWithoutInterrupts)
	{
		for (const char* Mode : {"on", "off"})
		{
			SCOPED_TRACE(Mode);
			Testing::FScopedEnvironmentVariable Override("DURIN_VULKAN_INTERRUPT_THREAD", Mode);
			Testing::FScopedRHIEnvironment Environment(ERHIExecutionMode::Threaded);
			Testing::RunOnRHIRenderingThreadForTests([] {
				auto& Commands = FRHICommandListImmediate::Get();
				const auto Point = Commands.BeginGPUSubmission({.Queue = GDynamicRHI->RHIGetQueueCapabilities().Graphics});
				Commands.EndGPUSubmission();
				Commands.GetExecutor().SubmitFence(ERHISubmitFlags::SubmitToGPU).Wait();
				EXPECT_EQ(Testing::WaitForGPUCompletion(Point), ERHIGPUWaitResult::Complete);
			});
		}
	}

	TEST(FVulkanCompletionIntegrationTests, FenceFallbackRetiresSuccessiveSubmissions)
	{
		Testing::FScopedEnvironmentVariable DisableTimeline("DURIN_VULKAN_TIMELINE_SEMAPHORES", "off");
		Testing::FScopedRHIEnvironment Environment(ERHIExecutionMode::Inline);
		Testing::RunOnRHIRenderingThreadForTests([] {
			auto& Commands = FRHICommandListImmediate::Get();
			std::array<FRHIGPUSyncPointRef, 2> Points;
			for (auto& Point : Points)
			{
				Point = Commands.BeginGPUSubmission({.Queue = GDynamicRHI->RHIGetQueueCapabilities().Graphics});
				Commands.EndGPUSubmission();
				Commands.GetExecutor().SubmitFence(ERHISubmitFlags::SubmitToGPU).Wait();
			}
			for (const auto& Point : Points)
				EXPECT_EQ(Testing::WaitForGPUCompletion(Point), ERHIGPUWaitResult::Complete);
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

	TEST_F(FVulkanInlineCompletionTests,
		CreatesBuffersAndTexturesAndReportsHeapBudgets)
	{
		RunVulkanTestFrame([&] {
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
			const auto Memory = GDynamicRHI->RHIGetMemoryStatistics();
			ASSERT_GT(Memory.HeapCount, 0u);
			for (uint32 Index = 0; Index < Memory.HeapCount; ++Index)
				EXPECT_GT(Memory.Heaps[Index].BudgetBytes, 0u);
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

	TEST_F(FVulkanInlineCompletionTests, LogicalBatchesCompleteAfterCPUReplayAndSubmission)
	{
		RunVulkanTestFrame([&] {
			auto& Commands = FRHICommandListImmediate::Get();
			const auto Queue = GDynamicRHI->RHIGetQueueCapabilities().Graphics;
			const auto First = Commands.BeginGPUSubmission({.Queue = Queue});
			const auto Observer = First;
			EXPECT_EQ(WaitForRHIGPUSyncPoint(First, 1'000'000'000), ERHIGPUWaitResult::Pending);
			EXPECT_EQ(GDynamicRHI->RHIWaitForCompletion(First, 0), ERHIGPUWaitResult::Pending);
			Commands.DispatchToRHIThread();
			Commands.EndGPUSubmission();
			const auto Second = Commands.BeginGPUSubmission({.Queue = Queue});
			Commands.EndGPUSubmission();
			Commands.DispatchToRHIThread();
			ASSERT_EQ(First.GetState(), ERHIGPUSubmissionState::Pending);
			EXPECT_EQ(First, Observer);
			EXPECT_NE(First, Second);
			EXPECT_EQ(GDynamicRHI->RHIWaitForCompletion(Second, 0), ERHIGPUWaitResult::Pending);
			Commands.ImmediateFlush(EImmediateFlushType::FlushRHIThread, ERHISubmitFlags::SubmitToGPU);
			EXPECT_EQ(Testing::WaitForGPUCompletion(Second), ERHIGPUWaitResult::Complete);
			EXPECT_EQ(First.GetState(), ERHIGPUSubmissionState::Complete);
			EXPECT_TRUE(Observer->IsComplete());
		});
	}

} // namespace Durin::VulkanRHI
