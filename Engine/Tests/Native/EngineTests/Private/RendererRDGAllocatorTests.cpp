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
					RDGTest::AddPass(Builder, "Write" + Name,
						RDGTest::ColorTarget({Texture, {ERHITextureAspect::Color, 0, 1, 0, 1}}), ERDGPassFlags::Raster | ERDGPassFlags::NeverCull);
				}
				else
				{
					const auto Buffer = Builder.CreateBuffer({.Buffer = FRHIBufferDesc(
						Request.Megabytes * uint32(MiB), 4, EBufferUsageFlags::UnorderedAccess)}, Name);
					RDGTest::AddPass(Builder, "Write" + Name,
						RDGTest::FBuffer{{Buffer, ERHIAccess::ComputeShaderReadWrite, true}}, ERDGPassFlags::Compute | ERDGPassFlags::NeverCull);
				}
			}

			Builder.Execute(Executor.GetImmediateCommandList(), &Allocator);
			return Builder.Capture();
		}
	}

	using FRendererRDGAllocatorTests = Durin::Testing::FRenderingThreadTest;

	TEST_F(FRendererRDGAllocatorTests, RecordingReferencesProtectStorageAcrossPoolRelease)
	{
		EnqueueRenderCommand("PoolRecordingLifetime", [](FRHICommandListImmediate&) {
			FRDGAllocationTestRHI RHI;
			auto Allocate = [](FRendererRDGAllocator& Pool, FRDGAllocation& Allocation) {
				Allocation.Request.Kind = ERDGResourceKind::Buffer;
				Allocation.Request.BufferDesc = FRHIBufferDesc(64, 4, EBufferUsageFlags::UnorderedAccess);
				return Pool.AllocateResources({&Allocation, 1});
			};
			std::unique_ptr<FRDGAllocationScope> Recording;
			{
				FRendererRDGAllocator Pool;
				FRDGAllocation First, Second, Third;
				auto FirstScope = Allocate(Pool, First);
				auto SecondScope = Allocate(Pool, Second);
				EXPECT_NE(First.Buffer.GetReference(), Second.Buffer.GetReference());

				std::thread([Scope = std::move(FirstScope)]() mutable { Scope.reset(); }).join();
				Recording = Allocate(Pool, Third);
				EXPECT_EQ(First.Buffer.GetReference(), Third.Buffer.GetReference());
				Pool.Release_RenderThread();
			}
			RHIFlushDeferredResources();
			EXPECT_EQ(RHI.LiveBytes, 64u);
			std::thread([Scope = std::move(Recording)]() mutable { Scope.reset(); }).join();
			RHIFlushDeferredResources();
			EXPECT_EQ(RHI.LiveBytes, 0u);
		});
		FlushRenderingCommands();
	}

	TEST_F(FRendererRDGAllocatorTests, ExtractionKeepsSharedBufferAliveAcrossPoolRelease)
	{
		EnqueueRenderCommand("ExtractedBufferOwnership", [](FRHICommandListImmediate&) {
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
				RDGTest::AddPass(Graph, "Write",
					RDGTest::FBuffer{{Buffer, ERHIAccess::ComputeShaderReadWrite, true}}, ERDGPassFlags::Compute);
				RDGTest::AddPass(Graph, "Compute",
					RDGTest::FBuffer{{Buffer, ERHIAccess::ComputeShaderRead}}, ERDGPassFlags::AsyncCompute | ERDGPassFlags::NeverCull);
				RDGTest::AddPass(Graph, "Graphics",
					RDGTest::FBuffer{{Buffer, ERHIAccess::GraphicsShaderRead}}, ERDGPassFlags::Raster | ERDGPassFlags::SkipRenderPass | ERDGPassFlags::NeverCull);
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
					RDGTest::AddPass(Graph, std::format("Write{}", Index),
						RDGTest::FBuffer{{Buffer, ERHIAccess::ComputeShaderReadWrite, true}}, ERDGPassFlags::Compute | ERDGPassFlags::NeverCull,
						[Buffer, &Callbacks](FRHICommandListImmediate&) {
							ASSERT_NE(Buffer->GetRHI(), nullptr);
							EXPECT_GE(Buffer->GetRHI()->GetDesc().Size, 64u);
							++Callbacks;
						});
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
