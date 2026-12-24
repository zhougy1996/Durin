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

	TEST_F(FScheduledRDGBufferTests, SharedSetupFeedsCountSliceViewsAndCopyOnce)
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
		ASSERT_TRUE(Started.WaitFor(5.0));
		uint32 Counts = 0, Slices = 0;
		const auto Buffer = Graph.CreateBuffer({.Buffer = FRHIBufferDesc(0, 4, EBufferUsageFlags::SourceCopy
			| EBufferUsageFlags::DestinationCopy | EBufferUsageFlags::UnorderedAccess)}, "Data", 8,
			[&] { ++Counts; EXPECT_TRUE(Producer.IsCompleted()); return *Count; });
		Graph.QueueBufferUploadOwned(Buffer, 0, FByteBuffer(64));
		const auto Slice = Graph.CreateBufferRange(Buffer, [&] {
			++Slices;
			return FRDGBufferInterval{*Count * 4, *Count * 4};
		});
		const auto Read = Graph.CreateSRV(Slice);
		const auto Write = Graph.CreateUAV(Slice);
		AddCopyBufferPass(Graph, "Copy", Slice, {Buffer, 0, 32});
		EXPECT_FALSE(Slice.IsResolved());
		EXPECT_EQ(Counts + Slices, 0u);
		Release.Trigger();
		const auto Result = FRDGBuilderTestAccessor::Compile(Graph);
		ASSERT_TRUE(Result) << Result.error();
		EXPECT_EQ(Counts, 1u);
		EXPECT_EQ(Slices, 1u);
		EXPECT_EQ(Buffer->GetDesc().Size, 64u);
		EXPECT_EQ(Read->GetRange().Offset, 32u);
		EXPECT_EQ(Write->GetRange().Size, 32u);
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

	TEST(FRDGBufferTests, DeferredCopyRejectsOverlapAndUnequalLengths)
	{
		FRDGBuilder Graph;
		const auto Buffer = Graph.CreateBuffer({.Buffer = FRHIBufferDesc(64, 4,
			EBufferUsageFlags::SourceCopy | EBufferUsageFlags::DestinationCopy)}, "Data");
		Graph.QueueBufferUploadOwned(Buffer, 0, FByteBuffer(64));
		const auto Source = Graph.CreateBufferRange(Buffer, [] { return FRDGBufferInterval{0, 32}; });
		auto Copy = [&](FRDGBufferParameter Target) {
			AddCopyBufferPass(Graph, "Copy", Source, Target);
			(void)FRDGBuilderTestAccessor::Compile(Graph);
		};
		EXPECT_DEATH(Copy({Buffer, 16, 32}), "buffer copy ranges overlap");
		EXPECT_DEATH(Copy({Buffer, 32, 16}), "buffer copy size mismatch");
	}

	TEST(FRDGBufferTests, DeferredDeclarationsValidateEvenWhenCulled)
	{
		FRDGBuilder Graph;
		Graph.Configure({.bEnablePassCulling = true});
		const auto Buffer = Graph.CreateBuffer({.Buffer = FRHIBufferDesc(0, 4, EBufferUsageFlags::UnorderedAccess)},
			"Data", 4, [] { return 16u; });
		EXPECT_DEATH((void)Buffer->GetDesc(), "not been resolved");
		EXPECT_DEATH((void)FRDGBufferParameter(Buffer).GetRange(), "not been resolved");
		auto Compile = [&] { (void)FRDGBuilderTestAccessor::Compile(Graph); };
		EXPECT_DEATH({ Graph.CreateSRV({Buffer, 2, 4}); Compile(); }, "Invalid RDG storage buffer view");
		EXPECT_DEATH({ Graph.CreateBufferRange(Buffer, [] { return FRDGBufferInterval{UINT64_MAX, 8}; }); Compile(); },
			"buffer range invalid");
		EXPECT_DEATH({ Graph.CreateStructuredBufferOwned("Invalid", 4, [] { return FByteBuffer(7); }); Compile(); },
			"buffer range invalid");
		EXPECT_DEATH({ Graph.CreateBuffer({}, "Overflow", 8, [] { return UINT64_MAX; }); Compile(); },
			"buffer element count invalid");
		const auto Write = [](FRDGBufferParameter Binding) {
			return FRDGBufferAccess(Binding, ERDGUse::Write, ERHIAccess::ComputeShaderReadWrite, true);
		};
		const auto Slice = Graph.CreateBufferRange(Buffer, [] { return FRDGBufferInterval{32, 32}; });
		auto Pair = [&](FRDGBufferParameter A, FRDGBufferParameter B) {
			RDGTest::AddPass(Graph, "Culled", ERDGPassType::Compute, RDGTest::FBufferPair{Write(A), Write(B)});
			Compile();
		};
		EXPECT_DEATH(Pair(Slice, {Buffer, 64, 1}), "buffer range invalid");
#if DO_CHECK
		EXPECT_DEATH(Pair(Slice, {Buffer, 16, 20}), "uses overlap");
		EXPECT_DEATH(Pair({Buffer, 16, 20}, Slice), "uses overlap");
#endif
		Pair(Slice, {Buffer, 0, 32});
		EXPECT_TRUE(Graph.HasCompiledPlan());
		EXPECT_TRUE(Graph.GetPasses().empty());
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
				RDGTest::FBuffer{{A, 0, 64, ERDGUse::Write, ERHIAccess::ComputeShaderReadWrite, true}});
			Builder.SetPassAsyncComputeEligible(Write);
			RDGTest::AddPass(Builder, "GraphicsReadA", ERDGPassType::Graphics,
				RDGTest::FBuffer{{A, 0, 64, ERDGUse::Read, ERHIAccess::GraphicsShaderRead}});
			const auto AsyncRead = RDGTest::AddPass(Builder, "AsyncReadA", ERDGPassType::Compute,
				RDGTest::FBuffer{{A, 0, 64, ERDGUse::Read, ERHIAccess::ComputeShaderRead}});
			Builder.SetPassAsyncComputeEligible(AsyncRead);
			if (Scenario >= 2)
			{
				RDGTest::AddPass(Builder, "GraphicsJoinA", ERDGPassType::Graphics,
					RDGTest::FBuffer{{A, 0, 64, ERDGUse::Read, ERHIAccess::GraphicsShaderRead}});
			}
			const auto WriteB = RDGTest::AddPass(Builder, "WriteB", ERDGPassType::Compute,
				RDGTest::FBuffer{{B, 0, 64, ERDGUse::Write, ERHIAccess::ComputeShaderReadWrite, true}});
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
		FRDGBuilder EmptyBuilder;
		const auto EmptyBuffer = EmptyBuilder.CreateBuffer({.Buffer = FRHIBufferDesc(
			16, 4, EBufferUsageFlags::DestinationCopy)}, "EmptyTarget");
		EXPECT_DEATH(EmptyBuilder.QueueBufferUpload(EmptyBuffer, 0, {}), "Data.empty");
		EXPECT_DEATH(EmptyBuilder.QueueBufferUploadOwned(EmptyBuffer, 0, FByteBuffer{}), "Data.empty");
	}

	TEST(FRDGBufferTests, PartialBufferWritesRetainPriorProducersAcrossGapsAtExport)
	{
		for (const bool bCull : {false, true})
			for (const bool bCloseGap : {false, true})
			{
				FRDGBuilder Builder;
				Builder.Configure({.bEnablePassCulling = bCull});
				const auto Buffer = Builder.CreateBuffer({.Buffer = FRHIBufferDesc(
					64, 4, EBufferUsageFlags::UnorderedAccess)}, "PartialOutput");
				// Initialize out of order, then optionally bridge the middle gap.
				const std::array<std::pair<uint64, uint64>, 3> Ranges{{{32, 32}, {0, 16}, {16, 16}}};
				for (uint32 Index = 0; Index < (bCloseGap ? 3u : 2u); ++Index)
				{
					const auto Write = RDGTest::AddPass(Builder, "Write" + std::to_string(Index), ERDGPassType::Compute,
						RDGTest::FBuffer{{Buffer, Ranges[Index].first, Ranges[Index].second, ERDGUse::Write, ERHIAccess::ComputeShaderReadWrite, true}});
				}
				FBufferRHIRef Destination;
				Builder.QueueBufferExtraction(Buffer, &Destination, ERHIAccess::ComputeShaderRead);
				const auto Result = FRDGBuilderTestAccessor::Compile(Builder);
				ASSERT_TRUE(Result.has_value()) << Result.error();
				EXPECT_EQ(Builder.GetPasses().size(), bCloseGap ? 4u : 3u);
			}
	}

	TEST(FRDGBufferTests, BufferReadsRequireAnEarlierProducerRegardlessOfBindingRange)
	{
		for (const bool bInitialize : {false, true})
			for (const uint64 ReadOffset : {0u, 8u, 16u})
			{
				FRDGBuilder Builder;
				const auto Buffer = Builder.CreateBuffer({.Buffer = FRHIBufferDesc(
					64, 4, EBufferUsageFlags::UnorderedAccess)}, "PartialInput");
				if (bInitialize)
				{
					RDGTest::AddPass(Builder, "Initialize", ERDGPassType::Compute,
						RDGTest::FBuffer{{Buffer, 0, 16, ERDGUse::Write, ERHIAccess::ComputeShaderReadWrite, true}});
				}
				RDGTest::AddPass(Builder, "Mixed", ERDGPassType::Compute,
					RDGTest::FBufferPair{
						{Buffer, 32, 32, ERDGUse::Write, ERHIAccess::ComputeShaderReadWrite, true},
						{Buffer, ReadOffset, 16, ERDGUse::Read, ERHIAccess::ComputeShaderRead}});
				const auto Result = FRDGBuilderTestAccessor::Compile(Builder);
				EXPECT_EQ(Result.has_value(), bInitialize) << (Result ? "success" : Result.error());
				if (!Result.has_value()) EXPECT_TRUE(Result.error().contains("resource producer missing"));
			}
	}
}
