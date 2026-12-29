#include "RenderingThreadTest.h"
#include "RDGAllocationTestRHI.h"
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
			FRHIGPUQueueTimeline Compute{FRHIQueueId{1}};
			std::vector<FRHIGPUSyncPointRef> Submitted;
			FRHIQueueId Current;
			auto Queue(FRHIQueueId Id) -> FRHIGPUQueueTimeline&
			{
				return Id == FRHIQueueId{0} ? Timeline : Compute;
			}
			void Complete()
			{
				for (const auto& Signal : Submitted)
					ASSERT_TRUE(Queue(FRHIGPUSyncPointBackend::GetPoint(Signal).Queue).ObserveCompleted(Signal));
				Submitted.clear();
			}
			auto RHIGetQueueContext(FRHIQueueId) -> IRHICommandContext* override { return this; }
			void RHIBeginGPUSubmission(const FRHIGPUSubmissionDesc& Desc) override { Current = Desc.Queue; }
			void RHIBeginRenderPass(const FRHIRenderPassInfo&, FName) override {}
			void RHIEndRenderPass() override {}
			void RHIAliasingBarrier(const FRHITransientAliasingBarrier&) override {}
			void RHIEndGPUSubmission(const FRHIGPUSyncPointRef& Signal) override
			{
				auto& Target = Queue(Current);
				ASSERT_TRUE(Target.RegisterSyncPoint(Signal));
				ASSERT_TRUE(Target.MarkSubmitted(Signal));
				Submitted.push_back(Signal);
			}
		};

		class FUnpublishedAllocator final : public FRDGResourceAllocator
		{
		public:
			explicit FUnpublishedAllocator(FRendererRDGAllocator& InPool) : Pool(InPool) {}
			auto Acquire(const FRDGAllocationRequest& Request,
				std::shared_ptr<const FRDGAllocationRetirement>, FRDGResourceBacking& Backing) -> void override
			{
				Pool.Acquire(Request, std::make_shared<FRDGAllocationRetirement>(), Backing);
			}
			auto Release(const FRDGAllocationRequest& Request, const FRDGResourceBacking& Backing) -> void override { Pool.Release(Request, Backing); }
		private:
			FRendererRDGAllocator& Pool;
		};

		struct FRDGTestRequest final
		{
			bool bTexture;
			uint32 Megabytes;
		};

		auto ExecuteAllocationBatch(FRDGResourceAllocator& Allocator,
			std::initializer_list<FRDGTestRequest> Requests) -> FRDGCapture
		{
			FRHICommandListExecutor Executor;
			FRDGBuilder Builder;
			Builder.BeginCapture();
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
					Builder.MarkPassRoot(RDGTest::AddPass(Builder, "Write" + Name, ERDGPassType::Graphics,
						RDGTest::ColorTarget({Texture, {ERHITextureAspect::Color, 0, 1, 0, 1}})));
				}
				else
				{
					const auto Buffer = Builder.CreateBuffer({.Buffer = FRHIBufferDesc(
						Request.Megabytes * uint32(MiB), 4, EBufferUsageFlags::UnorderedAccess)}, Name);
					Builder.MarkPassRoot(RDGTest::AddPass(Builder, "Write" + Name, ERDGPassType::Compute,
						RDGTest::FBuffer{{Buffer, ERDGUse::Write, ERHIAccess::ComputeShaderReadWrite, true}}));
				}
			}

			Builder.Execute(Executor.GetImmediateCommandList(), &Allocator);
			return Builder.Capture();
		}
	}

	using FRendererRDGAllocatorTests = Durin::Testing::FRenderingThreadTest;

	TEST_F(FRendererRDGAllocatorTests, ExtractionKeepsSharedBufferAliveAcrossPoolRelease)
	{
		EnqueueRenderCommand("SharedReadRetirement", [](FRHICommandListImmediate&) {
			FRDGAllocationTestRHI RHI;
			RHI.Queues = SubmissionQueues(true);
			FRendererRDGAllocator Allocator;
			FBufferRHIRef Output;
			{
				FDelayedQueue Backend;
				FRHICommandListExecutor Executor(Backend);
				FRDGBuilder Graph;
				const FRHIBufferDesc Desc(64, 4, EBufferUsageFlags::UnorderedAccess | EBufferUsageFlags::ShaderResource);
				const auto Buffer = Graph.CreateBuffer({.Buffer = Desc}, "Shared");
				RDGTest::AddPass(Graph, "Write", ERDGPassType::Compute,
					RDGTest::FBuffer{{Buffer, ERDGUse::Write, ERHIAccess::ComputeShaderReadWrite, true}});
				const auto Async = RDGTest::AddPass(Graph, "Compute", ERDGPassType::Compute,
					RDGTest::FBuffer{{Buffer, ERDGUse::Read, ERHIAccess::ComputeShaderRead}});
				Graph.MarkPassRoot(Async);
				Graph.SetPassAsyncComputeEligible(Async);
				Graph.MarkPassRoot(RDGTest::AddPass(Graph, "Graphics", ERDGPassType::Graphics,
					RDGTest::FBuffer{{Buffer, ERDGUse::Read, ERHIAccess::GraphicsShaderRead}}));
				Graph.QueueBufferExtraction(Buffer, &Output, ERHIAccess::GraphicsShaderRead);
				Graph.Execute(Executor.GetImmediateCommandList(), &Allocator);
				Executor.GetImmediateCommandList().ImmediateFlush(EImmediateFlushType::FlushRHIThread);
				Backend.Complete();
			}
			Allocator.Release_RenderThread();
			RHIFlushDeferredResources();
			ASSERT_TRUE(Output);
			EXPECT_EQ(RHI.LiveBytes, 64u);
		});
		FlushRenderingCommands();
	}

	TEST_F(FRendererRDGAllocatorTests, PassesResolveBuffersWithOrWithoutTransientAliasing)
	{
		EnqueueRenderCommand("RDGAllocatorTest", [](FRHICommandListImmediate&) {
			FRDGAllocationTestRHI RHI;
			RHI.bSupportAliasing = true;
			FRendererRDGAllocator Allocator;
			auto Execute = [&]() {
				uint32 Callbacks = 0;
				FRHICommandListExecutor Executor;
				FRDGBuilder Graph;
				for (uint32 Index = 0; Index != 3; ++Index)
				{
					const auto Buffer = Graph.CreateBuffer({.Buffer = FRHIBufferDesc(64, 4, EBufferUsageFlags::UnorderedAccess)}, std::format("Buffer{}", Index));
					Graph.MarkPassRoot(RDGTest::AddPass(Graph, std::format("Write{}", Index), ERDGPassType::Compute,
						RDGTest::FBuffer{{Buffer, ERDGUse::Write, ERHIAccess::ComputeShaderReadWrite, true}},
						[Buffer, &Callbacks](FRHICommandListImmediate&) {
							ASSERT_NE(Buffer->GetRHI(), nullptr);
							EXPECT_GE(Buffer->GetRHI()->GetDesc().Size, 64u);
							++Callbacks;
						}));
				}
				Graph.Execute(Executor.GetImmediateCommandList(), &Allocator);
				EXPECT_EQ(Callbacks, 3u);
			};
			Execute();
			Allocator.Release_RenderThread();
			RHI.bSupportAliasing = false;
			Execute();
			Allocator.Release_RenderThread();
			RHI.bSupportAliasing = true;
			RHI.bRejectRoot = true;
			Execute();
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
				for (float Clear : Clears)
				{
					auto Texture = Graph.CreateTexture({.Texture = FRHITextureCreateDesc::Create2D("Scratch", 64, 64,
						EPixelFormat::RGBA8_UNORM).SetFlags(ETextureCreateFlags::RenderTargetable)
						.SetClearValue(FClearValueBinding(Clear, Clear, Clear, Clear))}, "Scratch");
					Graph.MarkPassRoot(RDGTest::AddPass(Graph, "Write", ERDGPassType::Graphics,
						RDGTest::ColorTarget({Texture, {ERHITextureAspect::Color, 0, 1, 0, 1}})));
				}
				Graph.Execute(Executor.GetImmediateCommandList(), &Allocator);
				Executor.GetImmediateCommandList().ImmediateFlush(EImmediateFlushType::FlushRHIThread);
				return Graph.Capture();
			};
			const auto First = Execute({1.f, 0.f});
			ASSERT_FALSE(Backend.Submitted.empty());
			const auto Pending = Execute({1.f, 0.f});
			ASSERT_EQ(First.Resources.size(), 2u);
			ASSERT_EQ(Pending.Resources.size(), 2u);
			for (const auto& Resource : Pending.Resources)
				EXPECT_NE(Resource.PhysicalAllocationId, First.Resources.front().PhysicalAllocationId);
			Backend.Complete();
			Execute({1.f, 0.f});
			Backend.Complete();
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
			const auto Held = ExecuteAllocationBatch(Unpublished, {{false, 320}});
			ExecuteAllocationBatch(Allocator, {{true, 400}});
			const auto Next = ExecuteAllocationBatch(Allocator, {{false, 320}});
			ASSERT_EQ(Held.Resources.size(), 1u);
			ASSERT_EQ(Next.Resources.size(), 1u);
			EXPECT_NE(Held.Resources.front().PhysicalAllocationId, Next.Resources.front().PhysicalAllocationId);
			RHIFlushDeferredResources();
			EXPECT_GE(RHI.LiveBytes, 320 * MiB);
		});
		FlushRenderingCommands();
	}

	TEST_F(FRendererRDGAllocatorTests, FailedSubmissionRemainsQuarantinedUnderPoolPressure)
	{
		EnqueueRenderCommand("RDGAllocatorTest", [](FRHICommandListImmediate&) {
			FRDGAllocationTestRHI RHI;
			FRendererRDGAllocator Allocator;
			RHI.Queues = SubmissionQueues(true);
			const auto Submit = [&](FDelayedQueue& Backend, uint32 Size) {
				FRHICommandListExecutor Executor(Backend);
				FRDGBuilder Graph;
				Graph.BeginCapture();
				const auto Buffer = Graph.CreateBuffer({.Buffer = FRHIBufferDesc(
					Size, 4, EBufferUsageFlags::UnorderedAccess)}, "Scratch");
				const auto Write = RDGTest::AddPass(Graph, "Write", ERDGPassType::Compute,
					RDGTest::FBuffer{{Buffer, ERDGUse::Write, ERHIAccess::ComputeShaderReadWrite, true}});
				Graph.MarkPassRoot(Write);
				Graph.SetPassAsyncComputeEligible(Write);
				Graph.Execute(Executor.GetImmediateCommandList(), &Allocator);
				Executor.GetImmediateCommandList().ImmediateFlush(EImmediateFlushType::FlushRHIThread);
				return Graph.Capture();
			};
			FDelayedQueue Failed;
			const auto First = Submit(Failed, 320 * MiB);
			ASSERT_FALSE(Failed.Submitted.empty());
			Failed.Timeline.Fail();
			Failed.Compute.Fail();
			for (const auto& Signal : Failed.Submitted)
				ASSERT_EQ(Signal.GetState(), ERHIGPUSubmissionState::Failed);
			FDelayedQueue Healthy;
			Submit(Healthy, 400 * MiB);
			Healthy.Complete();
			const auto Next = Submit(Healthy, 320 * MiB);
			Healthy.Complete();
			ASSERT_EQ(First.Resources.size(), 1u);
			ASSERT_EQ(Next.Resources.size(), 1u);
			EXPECT_NE(First.Resources.front().PhysicalAllocationId, Next.Resources.front().PhysicalAllocationId);
			RHIFlushDeferredResources();
			EXPECT_GE(RHI.LiveBytes, 320 * MiB);
			Allocator.Release_RenderThread();
		});
		FlushRenderingCommands();
	}

	TEST_F(FRendererRDGAllocatorTests, IdleResourcesStayWithinBudgetAndDrainOnRelease)
	{
		EnqueueRenderCommand("PoolPressure", [](FRHICommandListImmediate&) {
			FRDGAllocationTestRHI RHI;
			FRendererRDGAllocator Allocator;
			ExecuteAllocationBatch(Allocator, {{true, 98}, {false, 99}, {true, 100}, {false, 101},
				{true, 102}, {false, 103}});
			ExecuteAllocationBatch(Allocator, {{false, 240}, {true, 102}});
			RHIFlushDeferredResources();
			EXPECT_LE(RHI.LiveBytes, 640 * MiB);
			Allocator.Release_RenderThread();
			RHIFlushDeferredResources();
			EXPECT_EQ(RHI.LiveBytes, 0u);
		});
		FlushRenderingCommands();
	}
}
