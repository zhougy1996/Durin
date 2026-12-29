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
			auto RHIGetQueueContext(FRHIQueueId) -> IRHICommandContext* override { return this; }
			void RHIBeginGPUSubmission(const FRHIGPUSubmissionDesc&) override {}
			void RHIEndGPUSubmission(const FRHIGPUSyncPointRef&) override {}
			void RHIBeginTransition(const std::shared_ptr<FRHITransition>& Edge) override
			{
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
			bool Producer = false, Compute = false, Consumer = false;
			const auto A = RDGTest::AddPass(Graph, "Producer", ERDGPassType::Graphics, RDGTest::FEmpty{},
				[&](FRHICommandListImmediate&) { Producer = true; });
			const auto B = RDGTest::AddPass(Graph, "Compute", ERDGPassType::Compute, RDGTest::FEmpty{},
				[&](FRHICommandListImmediate&) { Compute = true; });
			Graph.SetPassAsyncComputeEligible(B);
			Graph.AddPassDependency(A, B);
			const auto Culled = RDGTest::AddPass(Graph, "Culled", ERDGPassType::Graphics, RDGTest::FEmpty{},
				[](FRHICommandListImmediate&) { ADD_FAILURE() << "Unreachable pass executed"; });
			Graph.AddPassDependency(B, Culled);
			Graph.MarkPassRoot(RDGTest::AddPass(Graph, "Unrelated", ERDGPassType::Graphics, RDGTest::FEmpty{}));
			const auto C = RDGTest::AddPass(Graph, "Consumer", ERDGPassType::Graphics, RDGTest::FEmpty{},
				[&](FRHICommandListImmediate&) { Consumer = true; });
			Graph.AddPassDependency(B, C);
			const auto Tail = RDGTest::AddPass(Graph, "Tail", ERDGPassType::Compute, RDGTest::FEmpty{});
			Graph.SetPassAsyncComputeEligible(Tail);
			Graph.AddPassDependency(C, Tail);
			Graph.MarkPassRoot(Tail);
			Graph.Execute(Executor.GetImmediateCommandList());
			Executor.GetImmediateCommandList().ImmediateFlush(EImmediateFlushType::FlushRHIThread);
			EXPECT_TRUE(Producer);
			EXPECT_TRUE(Compute);
			EXPECT_TRUE(Consumer);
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
			Graph.MarkPassRoot(RDGTest::AddPass(Graph, "Sample", ERDGPassType::Graphics,
				RDGTest::FTexture{{Texture, Both, ERDGUse::Read, G}}));
			const auto Async = RDGTest::AddPass(Graph, "Inspect", ERDGPassType::Compute,
				RDGTest::FTexture{{Texture, Shared, ERDGUse::Read, C}});
			Graph.MarkPassRoot(Async);
			Graph.SetPassAsyncComputeEligible(Async);
			if (bDiscard)
				RDGTest::AddPass(Graph, "Overwrite", ERDGPassType::Compute,
					RDGTest::FTexture{{Texture, Shared, ERDGUse::Write, Write, true}});
			Graph.Execute(Executor.GetImmediateCommandList());
			Executor.GetImmediateCommandList().ImmediateFlush(EImmediateFlushType::FlushRHIThread);
			EXPECT_EQ(Physical->GetTrackedAccess().Access, G);
		}
	}
}
