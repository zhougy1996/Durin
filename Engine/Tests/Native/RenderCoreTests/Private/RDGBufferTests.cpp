#include "../../RDGTestAccess.h"
#include "../../RDGTestParameters.h"
#include "NativeTaskEnvironment.h"
#include "RDG/RDGBufferTransfer.h"
#include "RHICommandList.h"
#include "Threading/ThreadEvent.h"

#include <gtest/gtest.h>

namespace Durin
{
	using FScheduledRDGBufferTests = Testing::FTaskTest;

	TEST_F(FScheduledRDGBufferTests, SharedSetupFeedsCapacityViewsAndCopyOnce)
	{
		FThreadEvent Started, Release;
		FRDGBuilder Graph;
		Graph.BeginCapture();
		auto* Count = Graph.AllocObject<uint64>(0);
		auto Producer = Graph.AddSetupTask([&] {
			Started.Trigger();
			EXPECT_TRUE(Release.WaitFor(10.0));
			*Count = 8;
		}, true, ERDGSetupTaskWaitPoint::Resources);
		uint32 Counts = 0;
		const auto Buffer = Graph.CreateBuffer({.Buffer = FRHIBufferDesc(0, 4, EBufferUsageFlags::SourceCopy
			| EBufferUsageFlags::DestinationCopy | EBufferUsageFlags::UnorderedAccess)}, "Data", 8,
			[&] { ++Counts; EXPECT_TRUE(Producer.IsCompleted()); return *Count; });
		Graph.QueueBufferUploadOwned(Buffer, 0, FByteBuffer(64));
		const auto Read = Graph.CreateSRV({Buffer, 32, 32});
		const auto Write = Graph.CreateUAV(FRDGBufferViewDesc::Prefix(Buffer, 32));
		const auto Whole = Graph.CreateUAV(FRDGBufferViewDesc::Prefix(Buffer, 128));
		AddCopyBufferPass(Graph, "Copy", Buffer, 0, Buffer, 32, 32);
		EXPECT_EQ(Counts, 0u);
		Release.Trigger();
		const auto Result = FRDGBuilderTestAccessor::Compile(Graph);
		ASSERT_TRUE(Result) << Result.error();
		EXPECT_EQ(Counts, 1u);
		EXPECT_EQ(Buffer->GetDesc().Size, 64u);
		EXPECT_EQ(Read->GetRange().Offset, 32u);
		EXPECT_EQ(Write->GetRange().Size, 32u);
		EXPECT_EQ(Whole->GetRange().Size, 64u);
		const auto Capture = Graph.Capture();
		const auto& Fields = Capture.Parameters;
		ASSERT_EQ(Fields.size(), 3u);
		EXPECT_EQ(Fields[1].BufferOffset, 32u);
		EXPECT_EQ(Fields[2].BufferOffset, 0u);
	}

	TEST(FRDGBufferTests, MissingLogicalProducerFailsBeforeResolvingCapacity)
	{
		bool Resolved = false;
		FBufferRHIRef Export;
		FRDGBuilder Graph;
		const auto Buffer = Graph.CreateBuffer({.Buffer = FRHIBufferDesc(0, 4, EBufferUsageFlags::SourceCopy)},
			"Missing", 4, [&] { Resolved = true; return 4u; });
		Graph.QueueBufferExtraction(Buffer, &Export, ERHIAccess::TransferRead);
		const auto Result = FRDGBuilderTestAccessor::Compile(Graph);
		ASSERT_FALSE(Result);
		EXPECT_TRUE(Result.error().contains("resource producer missing"));
		EXPECT_FALSE(Resolved);
		EXPECT_FALSE(Export);
		EXPECT_FALSE(Graph.HasCompiledPlan());
		EXPECT_FALSE(FRDGBuilderTestAccessor::Compile(Graph));
	}

	TEST(FRDGBufferTests, CopyRejectsOverlapAndOverflow)
	{
		FRDGBuilder Graph;
		const auto Buffer = Graph.CreateBuffer({.Buffer = FRHIBufferDesc(64, 4,
			EBufferUsageFlags::SourceCopy | EBufferUsageFlags::DestinationCopy)}, "Data");
		EXPECT_DEATH(AddCopyBufferPass(Graph, "Overlap", Buffer, 16, Buffer, 0, 32), "buffer copy ranges overlap");
		EXPECT_DEATH(AddCopyBufferPass(Graph, "Overflow", Buffer, 48, Buffer, 0, 32), "buffer copy range invalid");
	}

	TEST(FRDGBufferTests, DeferredResourcesValidateBeforeAllocation)
	{
		FRDGBuilder Graph;
		Graph.Configure({.bEnablePassCulling = true});
		const auto Buffer = Graph.CreateBuffer({.Buffer = FRHIBufferDesc(0, 4, EBufferUsageFlags::UnorderedAccess)},
			"Data", 4, [] { return 16u; });
		EXPECT_DEATH((void)Buffer->GetDesc(), "not been resolved");
		auto Compile = [&] { (void)FRDGBuilderTestAccessor::Compile(Graph); };
		EXPECT_DEATH({ Graph.CreateSRV({Buffer, 2, 4}); Compile(); }, "Invalid RDG storage buffer view");
		EXPECT_DEATH({ Graph.CreateUAV({Buffer, 60, 8}); Compile(); }, "buffer view range invalid");
		EXPECT_DEATH({ Graph.CreateStructuredBufferOwned("Invalid", 4, [] { return FByteBuffer(7); }); Compile(); },
			"buffer range invalid");
		EXPECT_DEATH({ Graph.CreateBuffer({}, "Overflow", 8, [] { return UINT64_MAX; }); Compile(); },
			"buffer element count invalid");
	}

	TEST_F(FScheduledRDGBufferTests, AbandonAndFailedCompileDrainBeforeGraphStorage)
	{
		for (auto Point : {ERDGSetupTaskWaitPoint::Resources, ERDGSetupTaskWaitPoint::Execute})
		for (bool bFailCompile : {false, true})
		{
			Tasks::FTask Done;
			std::weak_ptr<int> Borrowed;
			{
				FRDGBuilder Graph;
				Graph.Configure({.Budget = {.MaxPasses = 0}});
				RDGTest::AddPass(Graph, "ExceedsBudget", ERDGPassType::Copy, RDGTest::FEmpty{});
				auto& Input = Graph.GetBlackboard().GetOrCreate<std::shared_ptr<int>>();
				Input = std::make_shared<int>(42);
				Borrowed = Input;
				Done = Graph.AddSetupTask([Borrowed] {
					auto Pin = Borrowed.lock();
					ASSERT_TRUE(Pin);
					EXPECT_EQ(*Pin, 42);
				}, true, Point);
				if (bFailCompile)
				{
					EXPECT_FALSE(FRDGBuilderTestAccessor::Compile(Graph));
					EXPECT_TRUE(Done.IsCompleted());
				}
			}
			EXPECT_TRUE(Done.IsCompleted());
			EXPECT_TRUE(Borrowed.expired());
		}
	}

	TEST(FRDGBufferTests, TransientAliasingRequiresAllTerminalQueueUsersAndExcludesExports)
	{
		for (uint32 Scenario = 0; Scenario != 6; ++Scenario)
		{
			FRDGBuilder Builder;
			Builder.Configure({.bEnableAsyncCompute = Scenario != 0, .bEnableTransientAliasing = true});
			const FRDGBufferDesc Desc{.Buffer = FRHIBufferDesc{64, 4, EBufferUsageFlags::UnorderedAccess}};
			const auto A = Builder.CreateBuffer(Desc, "A");
			const auto B = Builder.CreateBuffer({.Buffer = FRHIBufferDesc(0, 4, Desc.Buffer.Usage)}, "B", 4, [] { return 16u; });
			const auto Write = RDGTest::AddPass(Builder, "WriteA", ERDGPassType::Compute,
				RDGTest::FBuffer{{A, ERDGUse::Write, ERHIAccess::ComputeShaderReadWrite, true}});
			Builder.SetPassAsyncComputeEligible(Write);
			RDGTest::AddPass(Builder, "GraphicsReadA", ERDGPassType::Graphics,
				RDGTest::FBuffer{{A, ERDGUse::Read, ERHIAccess::GraphicsShaderRead}});
			const auto AsyncRead = RDGTest::AddPass(Builder, "AsyncReadA", ERDGPassType::Compute,
				RDGTest::FBuffer{{A, ERDGUse::Read, ERHIAccess::ComputeShaderRead}});
			Builder.SetPassAsyncComputeEligible(AsyncRead);
			if (Scenario >= 2)
			{
				RDGTest::AddPass(Builder, "GraphicsJoinA", ERDGPassType::Graphics,
					RDGTest::FBuffer{{A, ERDGUse::Read, ERHIAccess::GraphicsShaderRead}});
			}
			const auto WriteB = RDGTest::AddPass(Builder, "WriteB", ERDGPassType::Compute,
				RDGTest::FBuffer{{B, ERDGUse::Write, ERHIAccess::ComputeShaderReadWrite, true}});
			if (Scenario >= 2) Builder.AddPassDependency(AsyncRead, WriteB);
			// B's release would be recorded before A's very first use.
			if (Scenario == 5) Builder.SetPassAsyncComputeEligible(WriteB);
			FBufferRHIRef Export;
			if (Scenario == 3) Builder.QueueBufferExtraction(A, &Export, ERHIAccess::GraphicsShaderRead);
			if (Scenario == 4) Builder.QueueBufferExtraction(B, &Export, ERHIAccess::GraphicsShaderRead);
			ASSERT_TRUE(FRDGBuilderTestAccessor::Compile(Builder));
			const auto& Plan = Builder.GetExecutionPlan();
			ASSERT_EQ(Plan.PassResourceEvents.size(), Builder.GetPasses().size());
			ASSERT_EQ(Plan.AliasingHandoffs.size(), Scenario == 0 || Scenario == 2 ? 1u : 0u);
			EXPECT_EQ(Plan.PassResourceEvents.front().Acquire, (std::vector<uint32>{0u}));
			if (!Plan.AliasingHandoffs.empty())
			{
				const auto& Events = Plan.PassResourceEvents[Plan.AliasingHandoffs.front().ConsumerPass];
				EXPECT_EQ(Events.Acquire, (std::vector<uint32>{1u}));
				EXPECT_EQ(Events.Release, (std::vector<uint32>{0u, 1u}));
			}
			if (Scenario == 1) EXPECT_EQ(Plan.EpilogueReleases, (std::vector<uint32>{0u}));
			if (Scenario == 3 || Scenario == 4)
			{
				const uint32 ExportId = Scenario == 3 ? 0u : 1u;
				for (const auto& Events : Plan.PassResourceEvents)
					EXPECT_FALSE(std::ranges::contains(Events.Release, ExportId));
				EXPECT_FALSE(std::ranges::contains(Plan.EpilogueReleases, ExportId));
			}
		}
	}

	TEST(FRDGBufferTests, QueuedBufferUploadRejectsOutOfRangeData)
	{
		FRDGBuilder Builder;
		const auto Buffer = Builder.CreateBuffer({.Buffer = FRHIBufferDesc(
			16, 4, EBufferUsageFlags::DestinationCopy)}, "UploadTarget");
		const std::array Data{std::byte{1}, std::byte{2}};
		EXPECT_DEATH(Builder.QueueBufferUpload(Buffer, 15, Data), "buffer range invalid");
		EXPECT_DEATH({
			Builder.QueueBufferUploadOwned(Buffer, 15, [] { return FByteBuffer(2); });
			(void)FRDGBuilderTestAccessor::Compile(Builder);
		}, "buffer range invalid");
		FRDGBuilder EmptyBuilder;
		const auto EmptyBuffer = EmptyBuilder.CreateBuffer({.Buffer = FRHIBufferDesc(
			16, 4, EBufferUsageFlags::DestinationCopy)}, "EmptyTarget");
		EXPECT_DEATH(EmptyBuilder.QueueBufferUpload(EmptyBuffer, 0, {}), "Data.empty");
		EXPECT_DEATH(EmptyBuilder.QueueBufferUploadOwned(EmptyBuffer, 0, FByteBuffer{}), "Data.empty");
	}

	TEST(FRDGBufferTests, BufferReadsRequireAnEarlierProducer)
	{
		for (const bool bInitialize : {false, true})
		{
			FRDGBuilder Builder;
			const auto Buffer = Builder.CreateBuffer({.Buffer = FRHIBufferDesc(
				64, 4, EBufferUsageFlags::UnorderedAccess)}, "Input");
			if (bInitialize)
			{
				RDGTest::AddPass(Builder, "Initialize", ERDGPassType::Compute,
					RDGTest::FBuffer{{Buffer, ERDGUse::Write, ERHIAccess::ComputeShaderReadWrite, true}});
			}
			RDGTest::AddPass(Builder, "Read", ERDGPassType::Compute,
				RDGTest::FBuffer{{Buffer, ERDGUse::Read, ERHIAccess::ComputeShaderRead}});
			const auto Result = FRDGBuilderTestAccessor::Compile(Builder);
			EXPECT_EQ(Result.has_value(), bInitialize) << (Result ? "success" : Result.error());
			if (!Result.has_value()) EXPECT_TRUE(Result.error().contains("resource producer missing"));
		}
	}
}
