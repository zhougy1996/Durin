#include "RenderingThreadTest.h"
#include "RDGAllocationTestRHI.h"
#include "../../RDGTestAccess.h"
#include "../../RDGBarrierTestSupport.h"
#include "../../RDGTestParameters.h"
#include "Backend/RHICompletionBackend.h"
#include "RDG/RDG.h"
#include "RDG/RDGParameterStruct.h"
#include "RenderingThread.h"
#include "RHICommandList.h"
#include "Renderers/RendererRDGAllocator.h"
#include <gtest/gtest.h>

namespace Durin::Tests
{
	namespace
	{
		constexpr uint64 MiB = 1024ull * 1024ull;

		struct FDelayedQueue final : FBarrierRecordingContext
		{
			FRHIGPUQueueTimeline Timeline{FRHIQueueId{0}};
			std::vector<FRHIGPUSyncPointRef> Submitted;
			auto RHIGetQueueContext(FRHIQueueId) -> IRHICommandContext* override { return this; }
			void RHIBeginGPUSubmission(const FRHIGPUSubmissionDesc&) override {}
			void RHIBeginRenderPass(const FRHIRenderPassInfo&, FName) override {}
			void RHIEndRenderPass() override {}
			void RHIAliasingBarrier(const FRHITransientAliasingBarrier&) override {}
			void RHIEndGPUSubmission(const FRHIGPUSyncPointRef& Signal) override
			{
				ASSERT_TRUE(Timeline.RegisterSyncPoint(Signal));
				ASSERT_TRUE(Timeline.AssignTimelineValue(Signal));
				ASSERT_TRUE(Timeline.MarkSubmitted(Signal));
				Submitted.push_back(Signal);
			}
		};

		struct FJoinRecordingContext final : FBarrierRecordingContext
		{
			uint32 Joins = 0;
			auto RHIGetQueueContext(FRHIQueueId) -> IRHICommandContext* override { return this; }
			void RHIBeginGPUSubmission(const FRHIGPUSubmissionDesc&) override {}
			void RHIEndGPUSubmission(const FRHIGPUSyncPointRef&) override {}
			void RHIEndTransition(const std::shared_ptr<FRHITransition>& Transition) override
			{
				if (Transition->GetSrcPipelines() == ERHIPipeline::All)
				{
					EXPECT_EQ(GetPipeline(), ERHIPipeline::Graphics);
					++Joins;
				}
			}
		};

		class FUnpublishedAllocator final : public FRDGResourceAllocator
		{
		public:
			explicit FUnpublishedAllocator(FRendererRDGAllocator& InPool) : Pool(InPool) {}
			auto Acquire(const FRDGAllocationRequest& Request, const FRDGResourceBacking* Source,
				std::shared_ptr<const FRDGAllocationRetirement>, FRDGResourceBacking& Backing, FRDGAllocationStatistics& Statistics) -> void override
			{
				Pool.Acquire(Request, Source, std::make_shared<FRDGAllocationRetirement>(), Backing, Statistics);
			}
			auto Release(const FRDGAllocationRequest& Request, const FRDGResourceBacking& Backing) -> void override { Pool.Release(Request, Backing); }
		private:
			FRendererRDGAllocator& Pool;
		};

		class FInjectedRetirementAllocator final : public FRDGResourceAllocator
		{
		public:
			FInjectedRetirementAllocator(FRendererRDGAllocator& InPool,
				std::shared_ptr<const FRDGAllocationRetirement> InRetirement)
				: Pool(InPool), Retirement(std::move(InRetirement)) {}
			auto Acquire(const FRDGAllocationRequest& Request, const FRDGResourceBacking* Source,
				std::shared_ptr<const FRDGAllocationRetirement>, FRDGResourceBacking& Backing, FRDGAllocationStatistics& Statistics) -> void override
			{
				Pool.Acquire(Request, Source, Retirement, Backing, Statistics);
			}
			auto Release(const FRDGAllocationRequest& Request, const FRDGResourceBacking& Backing) -> void override { Pool.Release(Request, Backing); }
		private:
			FRendererRDGAllocator& Pool;
			std::shared_ptr<const FRDGAllocationRetirement> Retirement;
		};

		struct FRDGTestRequest final
		{
			bool bTexture;
			uint32 Megabytes;
			bool bExtracted = false;
		};

		auto ExecuteAllocationBatch(FRDGResourceAllocator& Allocator,
			std::span<const FRDGTestRequest> Requests) -> FRDGCapture
		{
			FRHICommandListExecutor Executor;
			FRDGBuilder Builder;
			Builder.BeginCapture();
			std::vector<FTextureRHIRef> ExportedTextures(Requests.size());
			std::vector<FBufferRHIRef> ExportedBuffers(Requests.size());
			uint32 Index = 0;
			for (const auto& Request : Requests)
			{
				const auto Name = "Resource" + std::to_string(Index++);
				if (Request.bTexture)
				{
					const auto Texture = Builder.CreateTexture({.Texture =
						FRHITextureCreateDesc::Create2D("BudgetTest", 8192,
							Request.Megabytes * 32, EPixelFormat::RGBA8_UNORM)
							.SetFlags(ETextureCreateFlags::RenderTargetable)}, Name);
					RDGTest::AddPass(Builder, "Write" + Name, ERDGPassType::Graphics,
						RDGTest::FClearColor{{Texture, {ERHITextureAspect::Color, 0, 1, 0, 1}}});
					if (Request.bExtracted)
						Builder.QueueTextureExtraction(Texture, &ExportedTextures[Index - 1],
							ERHIAccess::ColorAttachmentReadWrite);
				}
				else
				{
					const auto Buffer = Builder.CreateBuffer({.Buffer = FRHIBufferDesc(
						Request.Megabytes * uint32(MiB), 4, EBufferUsageFlags::UnorderedAccess)}, Name);
					RDGTest::AddPass(Builder, "Write" + Name, ERDGPassType::Compute,
						RDGTest::FBuffer{{Buffer, 0, Request.Megabytes * MiB, ERDGUse::Write, ERHIAccess::ComputeShaderReadWrite, true}});
					if (Request.bExtracted)
						Builder.QueueBufferExtraction(Buffer, &ExportedBuffers[Index - 1],
							ERHIAccess::ComputeShaderReadWrite);
				}
			}

			Builder.Execute(Executor.GetImmediateCommandList(), &Allocator);
			return Builder.Capture();
		}

		auto ExecuteAllocationBatch(FRDGResourceAllocator& Allocator,
			std::initializer_list<FRDGTestRequest> Requests) -> FRDGCapture
		{
			return ExecuteAllocationBatch(Allocator,
				std::span<const FRDGTestRequest>(Requests.begin(), Requests.size()));
		}
	}

	using FRendererRDGAllocatorTests = Durin::Testing::FRenderingThreadTest;

	TEST_F(FRendererRDGAllocatorTests, TerminalSharedReadsJoinBeforePoolReturnOrExtraction)
	{
		EnqueueRenderCommand("SharedReadRetirement", [](FRHICommandListImmediate&) {
			FRDGAllocationTestRHI RHI;
			RHI.Queues = SubmissionQueues(true);
			RHI.bSupportAliasing = true;
			FRendererRDGAllocator Allocator;
			for (bool bExtract : {false, true})
			{
				FJoinRecordingContext Backend;
				FRHICommandListExecutor Executor(Backend);
				FBufferRHIRef Output;
				FRDGBuilder Graph;
				Graph.BeginCapture();
				Graph.Configure({.bEnableAsyncCompute = true, .bEnableTransientAliasing = true});
				const FRHIBufferDesc Desc(64, 4, EBufferUsageFlags::UnorderedAccess | EBufferUsageFlags::ShaderResource);
				const auto A = Graph.CreateBuffer({.Buffer = Desc}, "Shared");
				const auto B = Graph.CreateBuffer({.Buffer = Desc}, "Later");
				auto Write = [&](FRDGBufferRef Buffer) {
					RDGTest::AddPass(Graph, "Write", ERDGPassType::Compute,
						RDGTest::FBuffer{{Buffer, 0, 64, ERDGUse::Write, ERHIAccess::ComputeShaderReadWrite, true}});
				};
				Write(A);
				const auto Async = RDGTest::AddPass(Graph, "Compute", ERDGPassType::Compute,
					RDGTest::FBuffer{{A, 0, 64, ERDGUse::Read, ERHIAccess::ComputeShaderRead}});
				Graph.SetPassAsyncComputeEligible(Async);
				const auto Graphics = RDGTest::AddPass(Graph, "Graphics", ERDGPassType::Graphics,
					RDGTest::FBuffer{{A, 0, 64, ERDGUse::Read, ERHIAccess::GraphicsShaderRead}});
				// Even a wait covering both readers does not cover the terminal join.
				Graph.AddPassDependency(Async, Graphics);
				Write(B);
				if (bExtract) Graph.QueueBufferExtraction(A, &Output, ERHIAccess::GraphicsShaderRead);
				Graph.Execute(Executor.GetImmediateCommandList(), &Allocator);
				Executor.GetImmediateCommandList().ImmediateFlush(EImmediateFlushType::FlushRHIThread);
				EXPECT_EQ(Backend.Joins, 1u);
				EXPECT_EQ(bool(Output), bExtract);
				const auto Capture = Graph.Capture();
				EXPECT_NE(Capture.Resources[0].PhysicalAllocationId, Capture.Resources[1].PhysicalAllocationId);
				EXPECT_TRUE(Capture.ExecutionPlan.AliasingHandoffs.empty());
				EXPECT_EQ(std::ranges::contains(Capture.ExecutionPlan.EpilogueReleases, 0u), !bExtract);
			}
			Allocator.Release_RenderThread();
		});
		FlushRenderingCommands();
	}

	TEST_F(FRendererRDGAllocatorTests, GraphAliasingSharesOnePoolEntryAcrossExecutions)
	{
		EnqueueRenderCommand("RDGAllocatorTest", [](FRHICommandListImmediate&) {
			FRDGAllocationTestRHI RHI;
			RHI.bSupportAliasing = true;
			FRendererRDGAllocator Allocator;
			uint32 Callbacks = 0;
			auto Execute = [&]() {
				FRHICommandListExecutor Executor;
				FRDGBuilder Graph;
				Graph.BeginCapture();
				Graph.Configure({.bEnableTransientAliasing = true});
				for (uint32 Index = 0; Index != 3; ++Index)
				{
					const auto Buffer = Graph.CreateBuffer({.Buffer = FRHIBufferDesc(64, 4, EBufferUsageFlags::UnorderedAccess)}, std::format("Buffer{}", Index));
					RDGTest::AddPass(Graph, std::format("Write{}", Index), ERDGPassType::Compute,
						RDGTest::FBuffer{{Buffer, 0, 64, ERDGUse::Write, ERHIAccess::ComputeShaderReadWrite, true}},
						[&](FRHICommandListImmediate&) { ++Callbacks; });
				}
				Graph.Execute(Executor.GetImmediateCommandList(), &Allocator);
				const auto Capture = Graph.Capture();
				ASSERT_EQ(Capture.ExecutionPlan.AliasingHandoffs.size(), 2u);
				ASSERT_EQ(Capture.Resources.size(), 3u);
				if (!RHI.bSupportAliasing || RHI.bRejectRoot)
				{
					for (const auto& Resource : Capture.Resources)
						EXPECT_EQ(Resource.AliasSourceId, UINT32_MAX);
					return;
				}
				EXPECT_EQ(Capture.AllocationStatistics.ActiveBytes, 64u);
				EXPECT_EQ(Capture.AllocationStatistics.RetainedResources, 1u);
				EXPECT_EQ(Capture.Resources[0].PhysicalAllocationId, Capture.Resources[2].PhysicalAllocationId);
			};
			Execute();
			Execute();
			EXPECT_EQ(RHI.Creates, 1u);
			EXPECT_EQ(RHI.AliasCreates, 4u);
			EXPECT_EQ(Callbacks, 6u);

			Allocator.Release_RenderThread();
			Execute();
			EXPECT_EQ(RHI.Creates, 2u);
			EXPECT_EQ(RHI.AliasCreates, 6u);
			EXPECT_EQ(Callbacks, 9u);

			Allocator.Release_RenderThread();
			RHI.bSupportAliasing = false;
			Execute();
			EXPECT_EQ(RHI.AliasCreates, 6u);
			EXPECT_EQ(Callbacks, 12u);
			EXPECT_EQ(RHI.RootAttempts, 2u);
			Allocator.Release_RenderThread();
			RHI.bSupportAliasing = true;
			RHI.bRejectRoot = true;
			Execute();
			EXPECT_EQ(RHI.RootAttempts, 3u);
			EXPECT_EQ(RHI.AliasCreates, 6u);
			EXPECT_EQ(Callbacks, 15u);
		});
		FlushRenderingCommands();
	}

	TEST_F(FRendererRDGAllocatorTests, SerialAliasRootsWaitForPublishedGPUCompletion)
	{
		EnqueueRenderCommand("SerialAliasRetirement", [](FRHICommandListImmediate&) {
			FRDGAllocationTestRHI RHI;
			RHI.Queues = SubmissionQueues(false);
			RHI.bSupportAliasing = true;
			FDelayedQueue Backend;
			FRHICommandListExecutor Executor(Backend);
			FRendererRDGAllocator Allocator;
			auto Execute = [&](std::initializer_list<float> Clears) {
				FRDGBuilder Graph;
				Graph.BeginCapture();
				Graph.Configure({.bEnableTransientAliasing = true});
				for (float Clear : Clears)
				{
					auto Texture = Graph.CreateTexture({.Texture = FRHITextureCreateDesc::Create2D("Scratch", 64, 64,
						EPixelFormat::RGBA8_UNORM).SetFlags(ETextureCreateFlags::RenderTargetable)
						.SetClearValue(FClearValueBinding(Clear, Clear, Clear, Clear))}, "Scratch");
					RDGTest::AddPass(Graph, "Write", ERDGPassType::Graphics,
						RDGTest::FClearColor{{Texture, {ERHITextureAspect::Color, 0, 1, 0, 1}}});
				}
				Graph.Execute(Executor.GetImmediateCommandList(), &Allocator);
				Executor.GetImmediateCommandList().ImmediateFlush(EImmediateFlushType::FlushRHIThread);
				return Graph.Capture();
			};
			const auto Same = Execute({0.f, -0.f});
			EXPECT_TRUE(Same.ExecutionPlan.AliasingHandoffs.empty());
			EXPECT_EQ(Same.Resources[0].PhysicalAllocationId, Same.Resources[1].PhysicalAllocationId);
			EXPECT_EQ(Same.AllocationStatistics.RetainedResources, 1u);
			EXPECT_EQ(RHI.RootAttempts, 0u);
			Allocator.Release_RenderThread();

			const auto First = Execute({1.f, 1.f, 0.f});
			ASSERT_EQ(First.ExecutionPlan.AliasingHandoffs.size(), 2u);
			EXPECT_EQ(First.Resources[2].AliasSourceId, 1u);
			EXPECT_EQ(First.AllocationStatistics.RetainedResources, 1u);
			const auto Completed = Backend.Submitted.size();
			ASSERT_GT(Completed, 0u);
			for (const auto& Signal : Backend.Submitted)
				ASSERT_TRUE(Backend.Timeline.ObserveCompleted(Signal));
			const auto Reused = Execute({1.f, 0.f});
			EXPECT_EQ(Reused.Resources[0].PhysicalAllocationId, First.Resources[0].PhysicalAllocationId);
			EXPECT_EQ(Reused.Resources[1].AliasSourceId, 0u);
			const auto End = Backend.Submitted.size();
			ASSERT_GT(End, Completed);
			const auto Fallback = Execute({1.f, 0.f});
			EXPECT_EQ(Fallback.Resources[1].AliasSourceId, UINT32_MAX);
			EXPECT_NE(Fallback.Resources[0].PhysicalAllocationId, First.Resources[0].PhysicalAllocationId);
			EXPECT_NE(Fallback.Resources[0].PhysicalAllocationId, Fallback.Resources[1].PhysicalAllocationId);
			const auto Pending = Execute({1.f, 0.f});
			EXPECT_TRUE(Pending.ExecutionPlan.AliasingHandoffs.empty());
			EXPECT_EQ(Pending.AllocationStatistics.RetainedResources, 3u);
			for (size_t Index = Completed; Index < End; ++Index)
				ASSERT_TRUE(Backend.Timeline.ObserveCompleted(Backend.Submitted[Index]));
			const auto Warm = Execute({1.f, 0.f});
			EXPECT_TRUE(Warm.ExecutionPlan.AliasingHandoffs.empty());
			EXPECT_EQ(Warm.AllocationStatistics.RetainedResources, 2u);
			EXPECT_EQ(Warm.AllocationStatistics.RetainedBytes, 2u * 64 * 64 * 4);
			EXPECT_EQ(Warm.AllocationStatistics.Evictions, 1u);
			for (size_t Index = 0; Index < 2; ++Index)
				EXPECT_EQ(Warm.Resources[Index].PhysicalAllocationId, Fallback.Resources[Index].PhysicalAllocationId);
			EXPECT_EQ(RHI.RootAttempts, 1u);
			EXPECT_EQ(RHI.AliasCreates, 3u);
			for (size_t Index = End; Index < Backend.Submitted.size(); ++Index)
				ASSERT_TRUE(Backend.Timeline.ObserveCompleted(Backend.Submitted[Index]));
			Allocator.Release_RenderThread();
		});
		FlushRenderingCommands();
	}

	TEST_F(FRendererRDGAllocatorTests, UnpublishedRetirementStaysProtectedAbovePoolBudget)
	{
		EnqueueRenderCommand("RDGAllocatorTest", [](FRHICommandListImmediate&) {
			FRDGAllocationTestRHI RHI;
			FRendererRDGAllocator Allocator;
			FUnpublishedAllocator Unpublished(Allocator);
			const auto Held = ExecuteAllocationBatch(Unpublished, {{true, 160}, {false, 320}});
			EXPECT_EQ(Held.AllocationStatistics.RetainedBytes, 480 * MiB);
			const auto Full = ExecuteAllocationBatch(Allocator, {{false, 160}});
			EXPECT_EQ(Full.AllocationStatistics.RetainedBytes, 640 * MiB);
			const auto OverBudget = ExecuteAllocationBatch(Allocator, {{false, 161}});
			EXPECT_EQ(OverBudget.AllocationStatistics.ActiveResources, 1u);
			EXPECT_EQ(OverBudget.AllocationStatistics.Evictions, 1u);
			EXPECT_EQ(OverBudget.AllocationStatistics.RetainedBytes, 641 * MiB);
			EXPECT_EQ(OverBudget.AllocationStatistics.RetainedResources, 3u);
			EXPECT_EQ(RHI.Creates, 4u);
			Allocator.Release_RenderThread();
			const auto Recovered = ExecuteAllocationBatch(Allocator, {{false, 641}});
			EXPECT_EQ(Recovered.AllocationStatistics.ActiveBytes, 641 * MiB);
			EXPECT_EQ(Recovered.AllocationStatistics.ActiveResources, 1u);
		});
		FlushRenderingCommands();
	}

	TEST_F(FRendererRDGAllocatorTests, FailedSubmissionRemainsQuarantinedUnderPoolPressure)
	{
		EnqueueRenderCommand("RDGAllocatorTest", [](FRHICommandListImmediate&) {
			FRDGAllocationTestRHI RHI;
			FRendererRDGAllocator Allocator;


			auto FailedRetirement = std::make_shared<FRDGAllocationRetirement>();
			FRHIGPUQueueTimeline FailedQueue(FRHIQueueId{0});
			const auto FailedSignal = FailedQueue.Reserve();
			ASSERT_TRUE(FailedQueue.MarkSubmitted(FailedSignal));
			FailedQueue.Fail();
			ASSERT_EQ(FailedSignal.GetState(), ERHIGPUSubmissionState::Failed);
			FRDGBuilderTestAccessor::SetAllocationRetirementCompletion(
				*FailedRetirement, FailedSignal);
			FInjectedRetirementAllocator Failed(Allocator, FailedRetirement);
			const auto Quarantined = ExecuteAllocationBatch(Failed, {{false, 320}});
			ASSERT_EQ(Quarantined.Resources.size(), 1u);
			const uint64 QuarantinedId = Quarantined.Resources[0].PhysicalAllocationId;

			auto CompleteRetirement = std::make_shared<FRDGAllocationRetirement>();
			FRHIGPUQueueTimeline CompleteQueue(FRHIQueueId{1});
			const auto CompleteSignal = CompleteQueue.Reserve();
			ASSERT_TRUE(CompleteQueue.MarkSubmitted(CompleteSignal));
			ASSERT_TRUE(CompleteQueue.ObserveCompleted(CompleteSignal));
			FRDGBuilderTestAccessor::SetAllocationRetirementCompletion(
				*CompleteRetirement, CompleteSignal);
			FInjectedRetirementAllocator Complete(Allocator, CompleteRetirement);
			const auto Unrelated = ExecuteAllocationBatch(Complete, {{false, 320}});
			ASSERT_EQ(Unrelated.Resources.size(), 1u);
			EXPECT_NE(Unrelated.Resources[0].PhysicalAllocationId, QuarantinedId);
			const auto Reused = ExecuteAllocationBatch(Complete, {{false, 320}});
			ASSERT_EQ(Reused.Resources.size(), 1u);
			EXPECT_EQ(Reused.Resources[0].PhysicalAllocationId,
				Unrelated.Resources[0].PhysicalAllocationId);

			const auto Pressured = ExecuteAllocationBatch(Complete, {{false, 321}});
			EXPECT_EQ(Pressured.AllocationStatistics.ActiveResources, 1u);
			EXPECT_EQ(Pressured.AllocationStatistics.RetainedResources, 2u);
			EXPECT_EQ(Pressured.AllocationStatistics.RetainedBytes, 641 * MiB);
			Allocator.Release_RenderThread();
			const auto Recovered = ExecuteAllocationBatch(Complete, {{false, 321}});
			EXPECT_EQ(Recovered.AllocationStatistics.ActiveResources, 1u);
		});
		FlushRenderingCommands();
	}

	TEST_F(FRendererRDGAllocatorTests, DepthClearKeyReusesAcrossFramesIgnoringInactiveBytes)
	{
		EnqueueRenderCommand("RDGAllocatorTest", [](FRHICommandListImmediate&) {
			FRDGAllocationTestRHI RHI;
			FRendererRDGAllocator Allocator;
			auto Frame = [&](float Depth, uint32 Stencil, std::byte Pattern) {
				FRHICommandListExecutor Executor;
				FRDGBuilder Graph;
				Graph.BeginCapture();
				auto Desc = FRHITextureCreateDesc::Create2D("SceneDepth", 256, 256, EPixelFormat::D32)
					.SetFlags(ETextureCreateFlags::DepthStencilTargetable | ETextureCreateFlags::ShaderResource)
					.SetClearValue(FClearValueBinding(Depth, Stencil));
				// Simulate different prior storage without changing the active depth/stencil fields.
				auto Bytes = std::as_writable_bytes(std::span(&Desc.ClearValue.ClearValue, 1));
				std::ranges::fill(Bytes.subspan(sizeof(FClearValueBinding::FDepthStencilValue)), Pattern);
				auto Targets = Graph.AllocParameters<FRenderTargetBindingSlots>();
				Targets->DepthStencil = {Graph.CreateTexture({.Texture = Desc}, "Scene.Depth"),
					{ERHITextureAspect::Depth, 0, 1, 0, 1}, ERHIRenderTargetLoadAction::Clear};
				Graph.AddRasterPass("Depth", Targets, [](FRHICommandListImmediate&, const FRenderTargetBindingSlots&) {});
				Graph.Execute(Executor.GetImmediateCommandList(), &Allocator);
				return Graph.Capture();
			};

			const auto First = Frame(0.0f, 0, std::byte{0x11});
			const auto Reused = Frame(0.0f, 0, std::byte{0xee});
			const auto Id = First.Resources.at(0).PhysicalAllocationId;
			EXPECT_EQ(Reused.Resources.at(0).PhysicalAllocationId, Id);
			EXPECT_EQ(Reused.AllocationStatistics.ReuseHits, 1u);
			EXPECT_EQ(Reused.AllocationStatistics.ReuseMisses, 1u);
			EXPECT_EQ(RHI.Creates, 1u);
			EXPECT_EQ(Frame(-0.0f, 0, std::byte{}).Resources.at(0).PhysicalAllocationId, Id);
			EXPECT_NE(Frame(1.0f, 0, std::byte{0x11}).Resources.at(0).PhysicalAllocationId, Id);
			EXPECT_NE(Frame(0.0f, 1, std::byte{0x11}).Resources.at(0).PhysicalAllocationId, Id);
		});
		FlushRenderingCommands();
	}

	TEST_F(FRendererRDGAllocatorTests, DisjointLifetimesReuseOneEntryPerDescriptor)
	{
		EnqueueRenderCommand("RDGAllocatorTest", [](FRHICommandListImmediate&) {
			FRDGAllocationTestRHI RHI;
			FRendererRDGAllocator Allocator;
			std::vector<FRDGTestRequest> Requests;
			for (uint32 Index = 0; Index < 64; ++Index)
			{
				Requests.push_back({true, 1});
				Requests.push_back({false, 1});
			}
			const auto First = ExecuteAllocationBatch(Allocator, Requests);
			ASSERT_EQ(First.AllocationStatistics.ActiveResources, 1u);
			for (auto& Request : Requests) Request.bTexture = !Request.bTexture;
			for (uint32 Batch = 0; Batch < 3; ++Batch)
			{
				const auto Reused = ExecuteAllocationBatch(Allocator, Requests);
				ASSERT_EQ(Reused.AllocationStatistics.ActiveResources, 1u);
				for (size_t Index = 0; Index < Requests.size(); ++Index)
					EXPECT_EQ(Reused.Resources[Index].PhysicalAllocationId,
						First.Resources[Index ^ 1].PhysicalAllocationId);
			}
			EXPECT_EQ(RHI.Creates, 2u);
			const auto Replaced = ExecuteAllocationBatch(Allocator, {{false, 640}});
			EXPECT_EQ(Replaced.AllocationStatistics.Evictions, 2u);
			EXPECT_EQ(Replaced.AllocationStatistics.RetainedResources, 1u);
			const auto Restored = ExecuteAllocationBatch(Allocator, Requests);
			EXPECT_EQ(Restored.AllocationStatistics.ActiveResources, 1u);
			EXPECT_EQ(Restored.AllocationStatistics.Evictions, 3u);
			EXPECT_EQ(RHI.Creates, 5u);
			EXPECT_EQ(RHI.Collections, 0u);
			EXPECT_EQ(Restored.AllocationStatistics.RetainedBytes, 2 * MiB);
			RHIFlushDeferredResources();
			EXPECT_EQ(RHI.LiveBytes, 2 * MiB);
		});
		FlushRenderingCommands();
	}

	TEST_F(FRendererRDGAllocatorTests, PressureEvictsOldestIdleEntriesAcrossKinds)
	{
		EnqueueRenderCommand("RDGAllocatorTest", [](FRHICommandListImmediate&) {
			FRDGAllocationTestRHI RHI;
			FRendererRDGAllocator Allocator;
			const auto First = ExecuteAllocationBatch(Allocator,
				{{true, 98}, {false, 99}, {true, 100}, {false, 101},
					{true, 102}, {false, 103}});
			const auto Evicted = ExecuteAllocationBatch(Allocator,
				{{false, 240}, {true, 102}});
			ASSERT_EQ(Evicted.AllocationStatistics.ActiveResources, 1u);
			EXPECT_EQ(Evicted.AllocationStatistics.Evictions, 3u);
			EXPECT_EQ(Evicted.AllocationStatistics.RetainedBytes, 546 * MiB);
			// The pool gives up ownership immediately, but the old allocations
			// remain live until the RHI drains its normal deferred deletion queue.
			EXPECT_EQ(RHI.Collections, 0u);
			EXPECT_EQ(RHI.LiveBytes, (546 + 98 + 99 + 100) * MiB);
			RHIFlushDeferredResources();
			EXPECT_EQ(RHI.LiveBytes, Evicted.AllocationStatistics.RetainedBytes);
			const auto Reused = ExecuteAllocationBatch(Allocator,
				{{true, 102}, {false, 101}, {false, 103}, {false, 240}});
			ASSERT_EQ(Reused.AllocationStatistics.ActiveResources, 1u);
			EXPECT_EQ(Reused.Resources[0].PhysicalAllocationId, First.Resources[4].PhysicalAllocationId);
			EXPECT_EQ(Reused.Resources[1].PhysicalAllocationId, First.Resources[3].PhysicalAllocationId);
			EXPECT_EQ(Reused.Resources[2].PhysicalAllocationId, First.Resources[5].PhysicalAllocationId);
			EXPECT_EQ(Reused.Resources[3].PhysicalAllocationId, Evicted.Resources[0].PhysicalAllocationId);
			EXPECT_EQ(RHI.Creates, 7u);
			EXPECT_EQ(RHI.LiveBytes, 546 * MiB);
		});
		FlushRenderingCommands();
	}

	TEST_F(FRendererRDGAllocatorTests, ExportCompactionRemovesIdsAndPreservesBucketOrder)
	{
		EnqueueRenderCommand("RDGAllocatorTest", [](FRHICommandListImmediate&) {
			FRDGAllocationTestRHI RHI;
			FRendererRDGAllocator Allocator;
			const auto First = ExecuteAllocationBatch(Allocator,
				{{true, 1, true}, {true, 1}, {false, 1, true}, {false, 1}});
			ASSERT_EQ(First.AllocationStatistics.ActiveResources, 3u);
			EXPECT_EQ(First.AllocationStatistics.RetainedResources, 2u);
			const auto Second = ExecuteAllocationBatch(Allocator,
				{{true, 1}, {true, 1}, {false, 1}, {false, 1}});
			ASSERT_EQ(Second.AllocationStatistics.ActiveResources, 1u);
			EXPECT_EQ(Second.Resources[0].PhysicalAllocationId, First.Resources[1].PhysicalAllocationId);
			EXPECT_EQ(Second.Resources[2].PhysicalAllocationId, First.Resources[3].PhysicalAllocationId);
			EXPECT_EQ(Second.Resources[1].PhysicalAllocationId, Second.Resources[0].PhysicalAllocationId);
			EXPECT_EQ(Second.Resources[3].PhysicalAllocationId, Second.Resources[2].PhysicalAllocationId);
			EXPECT_EQ(RHI.Creates, 4u);
			Allocator.Release_RenderThread();
			const auto Released = ExecuteAllocationBatch(Allocator, {{true, 1}, {false, 1}});
			EXPECT_EQ(Released.AllocationStatistics.ActiveResources, 1u);
			EXPECT_EQ(RHI.Creates, 6u);
		});
		FlushRenderingCommands();
	}

	TEST_F(FRendererRDGAllocatorTests, NonOverlappingRequestsUsePeakLiveBytes)
	{
		EnqueueRenderCommand("RDGAllocatorTest", [](FRHICommandListImmediate&) {
			FRDGAllocationTestRHI RHI;
			FRendererRDGAllocator Allocator;
			const auto First = ExecuteAllocationBatch(Allocator,
				{{true, 200}, {true, 200}, {false, 200}});
			ASSERT_EQ(First.AllocationStatistics.ActiveBytes, 200 * MiB);
			const auto Second = ExecuteAllocationBatch(Allocator,
				{{false, 240}, {true, 200}, {true, 200}});
			EXPECT_EQ(Second.AllocationStatistics.ActiveBytes, 240 * MiB);
			EXPECT_EQ(RHI.Creates, 3u);
			EXPECT_EQ(RHI.Collections, 0u);
			EXPECT_LE(RHI.PeakBytes, 640 * MiB);
			EXPECT_EQ(Second.AllocationStatistics.Evictions, 0u);
			EXPECT_EQ(First.Resources[0].PhysicalAllocationId, Second.Resources[1].PhysicalAllocationId);
			EXPECT_EQ(First.Resources[1].PhysicalAllocationId, Second.Resources[2].PhysicalAllocationId);
			EXPECT_EQ(Second.Resources[1].PhysicalAllocationId, Second.Resources[2].PhysicalAllocationId);
		});
		FlushRenderingCommands();
	}
}
