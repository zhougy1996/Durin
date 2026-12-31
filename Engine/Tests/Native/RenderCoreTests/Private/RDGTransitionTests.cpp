#include "../../StubDynamicRHI.h"
#include "RDG/RDG.h"
#include "../../RDGTestParameters.h"
#include "../../RDGBarrierTestSupport.h"
#include "Templates/GuardValue.h"

namespace Durin
{
	TEST_F(FRDGTests, LiveDependenciesExecuteAndTransitionsCloseAcrossQueueModes)
	{
		struct FContext final : FBarrierRecordingContext
		{
			std::unordered_set<const FRHITransition*> Open;
			bool bSawTransition = false;
			auto RHIGetQueueContext(FRHIQueueId) -> IRHICommandContext* override { return this; }
			void RHIBeginGPUSubmission(const FRHIGPUSubmissionDesc&) override {}
			void RHIEndGPUSubmission(const FRHIGPUSyncPointRef&) override {}
			void RHIBeginTransition(const std::shared_ptr<FRHITransition>& Edge) override
			{
				bSawTransition = true;
				EXPECT_TRUE(Open.insert(Edge.get()).second);
			}
			void RHIEndTransition(const std::shared_ptr<FRHITransition>& Edge) override
			{
				EXPECT_EQ(Open.erase(Edge.get()), 1u);
			}
		};
		for (bool Independent : {false, true})
		for (bool Events : {false, true})
		{
			auto Queues = SubmissionQueues(Independent);
			Queues.bSplitBarriers = Events;
			Testing::FStubDynamicRHI RHI(Queues);
			TGuardValue<FDynamicRHI*> Override(GDynamicRHI, &RHI);
			FContext Backend;
			FRHICommandListExecutor Executor(Backend);
			FRDGBuilder Graph;
			Graph.BeginCapture();
			bool Producer = false, Compute = false, Consumer = false;
			const auto A = RDGTest::AddPass(Graph, "Producer", RDGTest::FEmpty{}, ERDGPassFlags::Raster | ERDGPassFlags::SkipRenderPass,
				[&](FRHICommandListImmediate&) { Producer = true; });
			const auto B = RDGTest::AddPass(Graph, "Compute", RDGTest::FEmpty{}, ERDGPassFlags::AsyncCompute,
				[&](FRHICommandListImmediate&) { Compute = true; });
			Graph.AddPassDependency(A, B);
			const auto Culled = RDGTest::AddPass(Graph, "Culled", RDGTest::FEmpty{}, ERDGPassFlags::Raster | ERDGPassFlags::SkipRenderPass,
				[](FRHICommandListImmediate&) { ADD_FAILURE() << "Unreachable pass executed"; });
			Graph.AddPassDependency(B, Culled);
			RDGTest::AddPass(Graph, "Unrelated", RDGTest::FEmpty{}, ERDGPassFlags::Raster | ERDGPassFlags::SkipRenderPass | ERDGPassFlags::NeverCull);
			const auto C = RDGTest::AddPass(Graph, "Consumer", RDGTest::FEmpty{}, ERDGPassFlags::Raster | ERDGPassFlags::SkipRenderPass,
				[&](FRHICommandListImmediate&) { Consumer = true; });
			Graph.AddPassDependency(B, C);
			const auto Tail = RDGTest::AddPass(Graph, "Tail", RDGTest::FEmpty{}, ERDGPassFlags::AsyncCompute | ERDGPassFlags::NeverCull);
			Graph.AddPassDependency(C, Tail);
			Graph.Execute(Executor.GetImmediateCommandList());
			Executor.GetImmediateCommandList().ImmediateFlush(EImmediateFlushType::FlushRHIThread);
			const auto Capture = Graph.Capture();
			ASSERT_EQ(Capture.Passes.size(), 5u);
			const auto& Async = Capture.Passes[1];
			EXPECT_EQ(Async.Type, ERDGAccessDomain::Compute);
			EXPECT_EQ(Async.RequestedQueue, ERDGQueueAssignment::AsyncCompute);
			EXPECT_EQ(Async.ResolvedQueue, Independent ? ERDGQueueAssignment::AsyncCompute : ERDGQueueAssignment::Graphics);
			EXPECT_TRUE(Producer);
			EXPECT_TRUE(Compute);
			EXPECT_TRUE(Consumer);
			// With no resources the only possible transitions are cross-queue waits.
			EXPECT_EQ(Backend.bSawTransition, Independent);
			EXPECT_TRUE(Backend.Open.empty());
		}
	}

	namespace
	{
		struct FParticipantContext final : FBarrierRecordingContext
		{
			auto RHIGetQueueContext(FRHIQueueId) -> IRHICommandContext* override { return this; }
			void RHIBeginGPUSubmission(const FRHIGPUSubmissionDesc&) override {}
			void RHIEndGPUSubmission(const FRHIGPUSyncPointRef&) override {}
			void RHIBeginTransition(const std::shared_ptr<FRHITransition>&) override {}
			void RHIEndTransition(const std::shared_ptr<FRHITransition>&) override {}
		};
	}

	TEST_F(FRDGTests, SharedTextureReturnsToDeclaredAccessAfterReadsOrOverwrite)
	{
		constexpr auto G = ERHIAccess::GraphicsShaderRead;
		constexpr auto C = ERHIAccess::ComputeShaderRead;
		constexpr auto Write = ERHIAccess::ComputeShaderReadWrite;
		constexpr FRHITextureSubresourceRange Both{ERHITextureAspect::Color, 1, 1, 0, 2};
		constexpr FRHITextureSubresourceRange Shared{ERHITextureAspect::Color, 1, 1, 1, 1};
		Testing::FStubDynamicRHI Device(SubmissionQueues(true));
		TGuardValue<FDynamicRHI*> Override(GDynamicRHI, &Device);
		for (bool bDiscard : {false, true})
		{
			FParticipantContext Backend;
			FRHICommandListExecutor Executor(Backend);
			auto Physical = MakeRefCount<FRHITexture>(FRHITextureCreateDesc::Create2DArray("Tracked")
				.SetExtent(16, 16).SetArraySize(2).SetNumMips(2).SetFormat(EPixelFormat::RGBA8_UNORM)
				.SetFlags(ETextureCreateFlags::ShaderResource | ETextureCreateFlags::Storage));
			SeedExternalAccess(Physical.GetReference(), G);
			Backend.RHISetTrackedAccess(std::array{FRHITrackedAccessInfo{Physical.GetReference(), G, ERHIPipeline::Graphics}});
			FRDGBuilder Graph;
			const auto Texture = Graph.RegisterExternalTexture(Physical, "Tracked", ERHIAccess::Tracked, G);
			RDGTest::AddPass(Graph, "Sample",
				RDGTest::FTexture{{Texture, Both, G}}, ERDGPassFlags::Raster | ERDGPassFlags::SkipRenderPass | ERDGPassFlags::NeverCull);
			RDGTest::AddPass(Graph, "Inspect",
				RDGTest::FTexture{{Texture, Shared, C}}, ERDGPassFlags::AsyncCompute | ERDGPassFlags::NeverCull);
			if (bDiscard)
				RDGTest::AddPass(Graph, "Overwrite",
					RDGTest::FTexture{{Texture, Shared, Write, true}}, ERDGPassFlags::Compute);
			Graph.Execute(Executor.GetImmediateCommandList());
			Executor.GetImmediateCommandList().ImmediateFlush(EImmediateFlushType::FlushRHIThread);
			EXPECT_EQ(Physical->GetTrackedAccess().Access, G);
		}
	}
}
