#include "RDGTestAllocator.h"
#include "../../RDGTestParameters.h"
#include "NativeTaskEnvironment.h"
#include "RDG/RDGBufferTransfer.h"
#include "RHICommandList.h"
#include "Threading/ThreadEvent.h"

#include <gtest/gtest.h>

namespace Durin
{
	using FScheduledRDGBufferTests = Testing::FTaskTest;

	TEST_F(FScheduledRDGBufferTests, SetupSuppliesBufferCapacityAndViewRanges)
	{
		FThreadEvent Release;
		FRDGBuilder Graph;
		auto* Count = Graph.AllocObject<uint64>(0);
		auto Producer = Graph.AddSetupTask([&] {
			EXPECT_TRUE(Release.WaitFor(10.0));
			*Count = 8;
		}, true, ERDGSetupTaskWaitPoint::Resources);
		const auto Buffer = Graph.CreateBuffer({.Buffer = FRHIBufferDesc(0, 4, EBufferUsageFlags::UnorderedAccess)}, "Data", 8,
			[&] { EXPECT_TRUE(Producer.IsCompleted()); return *Count; });
		const auto Read = Graph.CreateSRV({Buffer, 32, 32});
		const auto Write = Graph.CreateUAV(FRDGBufferViewDesc::Prefix(Buffer, 32));
		const auto Whole = Graph.CreateUAV(FRDGBufferViewDesc::Prefix(Buffer, 128));
		Graph.MarkPassRoot(RDGTest::AddPass(Graph, "Write", ERDGPassType::Compute,
			RDGTest::FBuffer{{Buffer, ERDGUse::Write, ERHIAccess::ComputeShaderReadWrite, true}}));
		Release.Trigger();
		RDGTest::Execute(Graph);
		EXPECT_EQ(Buffer->GetDesc().Size, 64u);
		EXPECT_EQ(Read->GetRange().Offset, 32u);
		EXPECT_EQ(Write->GetRange().Size, 32u);
		EXPECT_EQ(Whole->GetRange().Size, 64u);
	}

	TEST(FRDGBufferTests, ExtractionRejectsMissingProducer)
	{
		FBufferRHIRef Export;
		FRDGBuilder Graph;
		const auto Buffer = Graph.CreateBuffer({.Buffer = FRHIBufferDesc(0, 4, EBufferUsageFlags::SourceCopy)},
			"Missing", 4, [] { return 4u; });
		Graph.QueueBufferExtraction(Buffer, &Export, ERHIAccess::TransferRead);
		EXPECT_DEATH(RDGTest::Execute(Graph), "resource producer missing");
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
		const auto Buffer = Graph.CreateBuffer({.Buffer = FRHIBufferDesc(0, 4, EBufferUsageFlags::UnorderedAccess)},
			"Data", 4, [] { return 16u; });
		EXPECT_DEATH((void)Buffer->GetDesc(), "not been resolved");
		EXPECT_DEATH({ Graph.CreateSRV({Buffer, 2, 4}); RDGTest::Execute(Graph); }, "Invalid RDG storage buffer view");
		EXPECT_DEATH({ Graph.CreateUAV({Buffer, 60, 8}); RDGTest::Execute(Graph); }, "buffer view range invalid");
		EXPECT_DEATH({ Graph.CreateStructuredBufferOwned("Invalid", 4, [] { return FByteBuffer(7); }); RDGTest::Execute(Graph); },
			"buffer range invalid");
		EXPECT_DEATH({ Graph.CreateBuffer({}, "Overflow", 8, [] { return UINT64_MAX; }); RDGTest::Execute(Graph); },
			"buffer element count invalid");
	}

	TEST_F(FScheduledRDGBufferTests, AbandonedGraphDrainsTasksBeforeReleasingStorage)
	{
		for (auto Point : {ERDGSetupTaskWaitPoint::Resources, ERDGSetupTaskWaitPoint::Execute})
		{
			Tasks::FTask Done;
			std::weak_ptr<int> Borrowed;
			{
				FRDGBuilder Graph;
				auto& Input = Graph.GetBlackboard().GetOrCreate<std::shared_ptr<int>>();
				Input = std::make_shared<int>(42);
				Borrowed = Input;
				Done = Graph.AddSetupTask([Borrowed] {
					auto Pin = Borrowed.lock();
					ASSERT_TRUE(Pin);
					EXPECT_EQ(*Pin, 42);
				}, true, Point);

			}
			EXPECT_TRUE(Done.IsCompleted());
			EXPECT_TRUE(Borrowed.expired());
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
			RDGTest::Execute(Builder);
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
			Builder.MarkPassRoot(RDGTest::AddPass(Builder, "Read", ERDGPassType::Compute,
				RDGTest::FBuffer{{Buffer, ERDGUse::Read, ERHIAccess::ComputeShaderRead}}));
			if (bInitialize)
			{
				RDGTest::Execute(Builder);
			}
			else
			{
				EXPECT_DEATH(RDGTest::Execute(Builder), "resource producer missing");
			}
		}
	}
}
