#include "../../StubDynamicRHI.h"
#include "../../RDGTestAccess.h"
#include "../../RDGTestParameters.h"
#include "../../RDGBarrierTestSupport.h"
#include "RDG/RDGTransitionSchedule.h"
#include "Templates/GuardValue.h"

namespace Durin
{
	TEST_F(FRDGTests, CoveredTerminalJoinKeepsDependencyAndLocalFallback)
	{
		struct FContext final : FBarrierRecordingContext
		{
			uint32 Batch = UINT32_MAX;
			std::vector<std::pair<uint32, uint32>> Edges;
			std::unordered_map<const FRHITransition*, uint32> Open;
			auto RHIGetQueueContext(FRHIQueueId) -> IRHICommandContext* override { return this; }
			void RHIBeginGPUSubmission(const FRHIGPUSubmissionDesc&) override
			{
				++Batch;
			}
			void RHIEndGPUSubmission(const FRHIGPUSyncPointRef&) override {}
			void RHIBeginTransition(const std::shared_ptr<FRHITransition>& Edge) override
			{
				EXPECT_EQ(Edge->GetSrcPipelines(), GetPipeline());
				EXPECT_TRUE(Edge->GetInfos().empty());
				EXPECT_TRUE(Open.emplace(Edge.get(), Batch).second);
			}
			void RHIEndTransition(const std::shared_ptr<FRHITransition>& Edge) override
			{
				EXPECT_EQ(Edge->GetDstPipelines(), GetPipeline());
				ASSERT_TRUE(Open.contains(Edge.get()));
				Edges.emplace_back(Open.at(Edge.get()), Batch);
				Open.erase(Edge.get());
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
			Graph.Configure({.bEnablePassCulling = true, .bEnableAsyncCompute = true});
			const auto A = RDGTest::AddPass(Graph, "Producer", ERDGPassType::Graphics, RDGTest::FEmpty{});
			const auto B = RDGTest::AddPass(Graph, "Compute", ERDGPassType::Compute, RDGTest::FEmpty{});
			Graph.SetPassAsyncComputeEligible(B);
			Graph.AddPassDependency(A, B);
			const auto Culled = RDGTest::AddPass(Graph, "Culled", ERDGPassType::Graphics, RDGTest::FEmpty{});
			Graph.AddPassDependency(B, Culled);
			Graph.MarkPassRoot(RDGTest::AddPass(Graph, "Unrelated", ERDGPassType::Graphics, RDGTest::FEmpty{}));
			const auto C = RDGTest::AddPass(Graph, "Consumer", ERDGPassType::Graphics, RDGTest::FEmpty{});
			Graph.AddPassDependency(B, C);
			Graph.MarkPassRoot(C);
			Graph.Execute(Executor.GetImmediateCommandList());
			Executor.GetImmediateCommandList().ImmediateFlush(EImmediateFlushType::FlushRHIThread);
			EXPECT_FALSE(Graph.GetPassQueueInfo(Culled));
			const auto& Plan = Graph.GetExecutionPlan();
			ASSERT_EQ(Plan.Batches.size(), 5u);
			EXPECT_TRUE(Plan.Handoffs.empty());
			EXPECT_TRUE(Backend.Open.empty());
			std::vector<std::pair<uint32, uint32>> Compiled;
			for (const auto& Batch : Plan.Batches)
				for (const auto& Edge : Batch.Transitions)
					Compiled.emplace_back(Batch.Id.Index, Edge.Consumer.Index);
			EXPECT_EQ(Compiled, (std::vector<std::pair<uint32, uint32>>{{0, 1}, {1, 3}, {1, 4}}));
			auto Executed = Compiled;
			for (const auto& Batch : Plan.Batches)
				for (const auto& Edge : Batch.Transitions)
				{
					if (Edge.Consumer.Index != 4)
					{
						EXPECT_FALSE(Edge.CoveredBy);
						continue;
					}
					ASSERT_TRUE(Edge.CoveredBy);
					EXPECT_EQ(Edge.CoveredBy->Producer.Index, 1u);
					EXPECT_EQ(Edge.CoveredBy->Consumer.Index, 3u);
				}
			if (Independent) Executed.pop_back();
			EXPECT_EQ(Backend.Edges, Executed);
		}
	}

	TEST_F(FRDGTests, EarlierWaitCannotCoverNewComputeTail)
	{
		FRDGBuilder Graph;
		Graph.Configure({.bEnableAsyncCompute = true});
		const auto First = RDGTest::AddPass(Graph, "First", ERDGPassType::Compute, RDGTest::FEmpty{});
		Graph.SetPassAsyncComputeEligible(First);
		const auto Wait = RDGTest::AddPass(Graph, "Wait", ERDGPassType::Graphics, RDGTest::FEmpty{});
		Graph.AddPassDependency(First, Wait);
		const auto Tail = RDGTest::AddPass(Graph, "Tail", ERDGPassType::Compute, RDGTest::FEmpty{});
		Graph.SetPassAsyncComputeEligible(Tail);
		Graph.AddPassDependency(Wait, Tail);
		ASSERT_TRUE(FRDGBuilderTestAccessor::Compile(Graph));
		const auto& Plan = Graph.GetExecutionPlan();
		ASSERT_EQ(Plan.Batches.size(), 4u);
		for (uint32 Index = 0; Index < 3; ++Index)
		{
			const auto& Edges = Plan.Batches[Index].Transitions;
			ASSERT_EQ(Edges.size(), 1u);
			EXPECT_EQ(Edges.front().Consumer.Index, Index + 1);
			EXPECT_FALSE(Edges.front().CoveredBy);
		}
	}

	namespace
	{
		struct FParticipantContext final : FBarrierRecordingContext
		{
			using FCall = std::tuple<const FRHITransition*, ERHIPipeline, bool>;
			std::vector<FCall> Calls;
			std::vector<std::shared_ptr<FRHITransition>> Recorded;
			auto RHIGetQueueContext(FRHIQueueId) -> IRHICommandContext* override { return this; }
			void RHIBeginGPUSubmission(const FRHIGPUSubmissionDesc&) override {}
			void RHIEndGPUSubmission(const FRHIGPUSyncPointRef&) override {}
			void RHIBeginTransition(const std::shared_ptr<FRHITransition>& Transition) override
			{ Recorded.push_back(Transition); Calls.emplace_back(Transition.get(), GetPipeline(), true); }
			void RHIEndTransition(const std::shared_ptr<FRHITransition>& Transition) override
			{ Calls.emplace_back(Transition.get(), GetPipeline(), false); }
		};
	}

	TEST_F(FRDGTests, SharedTransitionParticipantsReplayOneObjectPerForkAndJoin)
	{
		constexpr auto G = ERHIPipeline::Graphics;
		constexpr auto C = ERHIPipeline::AsyncCompute;
		const auto Queues = SubmissionQueues(true);
		Testing::FStubDynamicRHI RHI(Queues);
		TGuardValue<FDynamicRHI*> Override(GDynamicRHI, &RHI);
		FParticipantContext Backend;
		FRHICommandListExecutor Executor(Backend);
		auto& Commands = Executor.GetImmediateCommandList();
		auto Buffer = MakeRefCount<FRHIBuffer>(FRHIBufferCreateDesc::Create(
			"Shared", 64, 4, EBufferUsageFlags::ShaderResource | EBufferUsageFlags::UnorderedAccess));
		constexpr auto Read = ERHIAccess::GraphicsShaderRead | ERHIAccess::ComputeShaderRead;
		constexpr auto Write = ERHIAccess::ComputeShaderReadWrite;
		SeedExternalAccess(Buffer.GetReference(), Write);
		FRDGExecutionPlan Plan;
		Plan.Batches = {{{0}}, {{1}}, {{2}, ERDGQueueAssignment::AsyncCompute}, {{3}}};
		FRDGTransitionEndpoints Writer, Readers, LastReaders, NextWriter;
		Writer.Locations[0] = FRDGSubmissionId{0};
		Readers.Locations = {FRDGSubmissionId{0}, FRDGSubmissionId{2}};
		LastReaders.Locations = {FRDGSubmissionId{1}, FRDGSubmissionId{2}};
		NextWriter.Locations[0] = FRDGSubmissionId{3};
		const auto Fork = RDGPrivate::AddResourceBatch(Plan, Writer, Readers);
		const auto Join = RDGPrivate::AddResourceBatch(Plan, LastReaders, NextWriter);
		RDGPrivate::FResourceTransitions Resources;
		Resources.Handles.resize(Plan.ResourceTransitions.size());
		std::vector<std::shared_ptr<FRHITransition>> Created;
		for (const auto& Batch : Plan.Batches)
		{
			Resources.Prepare(Plan, Batch.Schedule, [&](const FRDGResourceTransitionBatch& Transition) {
				const bool bFork = Transition.Ends.Pipelines() == ERHIPipeline::All;
				return Created.emplace_back(RHI.RHICreateTransition({Transition.Begins.Pipelines(), Transition.Ends.Pipelines(),
					{FRHITransitionInfo::Whole(Buffer.GetReference(), bFork ? Write : Read, bFork ? Read : Write)}}));
			});
			const bool bCompute = Batch.Queue == ERDGQueueAssignment::AsyncCompute;
			Commands.BeginGPUSubmission({.Queue = bCompute ? Queues.Compute : Queues.Graphics});
			Commands.SwitchPipeline(bCompute ? C : G);
			Resources.RecordPrologue(Commands, Batch.Schedule);
			Resources.RecordEpilogue(Commands, Batch.Schedule);
			Commands.EndGPUSubmission();
		}
		Commands.ImmediateFlush(EImmediateFlushType::FlushRHIThread);
		ASSERT_EQ(Created.size(), 2u);
		EXPECT_FALSE(Resources.Handles[Fork]);
		EXPECT_FALSE(Resources.Handles[Join]);
		const auto* A = Created[0].get();
		const auto* B = Created[1].get();
		ASSERT_NE(A, B);
		EXPECT_EQ(Backend.Calls, (std::vector<FParticipantContext::FCall>{
			{A, G, true}, {A, G, false}, {B, G, true}, {A, C, false}, {B, C, true}, {B, G, false}}));
		EXPECT_TRUE(Backend.BarrierOperations.empty());
	}

	TEST_F(FRDGTests, SharedReadsRecordExactForkAndJoinWithoutOrderingReaders)
	{
		constexpr auto G = ERHIPipeline::Graphics;
		constexpr auto C = ERHIPipeline::AsyncCompute;
		constexpr auto All = ERHIPipeline::All;
		constexpr auto Write = ERHIAccess::ComputeShaderReadWrite;
		constexpr auto ReadG = ERHIAccess::GraphicsShaderRead;
		constexpr auto ReadC = ERHIAccess::ComputeShaderRead;
		Testing::FStubDynamicRHI Device(SubmissionQueues(true));
		TGuardValue<FDynamicRHI*> Override(GDynamicRHI, &Device);
		for (bool bComputeFirst : {false, true})
		for (bool bAsyncWriter : {false, true})
		for (bool bAsyncJoin : {false, true})
		for (bool bOrderReaders : {false, true})
		{
			SCOPED_TRACE(std::format("compute first {} async writer {} async join {} ordered {}",
				bComputeFirst, bAsyncWriter, bAsyncJoin, bOrderReaders));
			auto Physical = MakeRefCount<FRHIBuffer>(FRHIBufferCreateDesc::Create(
				"Input", 64, 4, EBufferUsageFlags::UnorderedAccess | EBufferUsageFlags::ShaderResource));
			SeedExternalAccess(Physical.GetReference(), Write);
			FParticipantContext Backend;
			FRHICommandListExecutor Executor(Backend);
			FRDGBuilder Graph;
			Graph.BeginCapture();
			Graph.Configure({.bEnableAsyncCompute = true});
			const auto Buffer = Graph.RegisterExternalBuffer(Physical, "Input", Write, Write);
			auto Add = [&](const char* Name, bool bAsync, ERHIAccess Access) {
				const auto Pass = RDGTest::AddPass(Graph, Name,
					Access == ReadG ? ERDGPassType::Graphics : ERDGPassType::Compute,
					RDGTest::FBuffer{{Buffer, 0, 64, Access == Write ? ERDGUse::Write : ERDGUse::Read, Access, Access == Write}});
				if (bAsync) Graph.SetPassAsyncComputeEligible(Pass);
				return Pass;
			};
			Add("Writer", bAsyncWriter, Write);
			const auto First = Add("First", bComputeFirst, bComputeFirst ? ReadC : ReadG);
			RDGTest::AddPass(Graph, "Unrelated", ERDGPassType::Graphics, RDGTest::FEmpty{});
			const auto Second = Add("Second", !bComputeFirst, bComputeFirst ? ReadG : ReadC);
			if (bOrderReaders) Graph.AddPassDependency(First, Second);
			Add("NextWriter", bAsyncJoin, Write);
			Graph.Execute(Executor.GetImmediateCommandList());
			Executor.GetImmediateCommandList().ImmediateFlush(EImmediateFlushType::FlushRHIThread);
			const auto Capture = Graph.Capture();
			const auto& Plan = Capture.ExecutionPlan;
			auto Submission = [&](uint32 Pass) {
				return std::ranges::find_if(Plan.Batches, [&](const auto& Batch) {
					return Batch.FirstPass <= Pass && Pass < Batch.FirstPass + Batch.NumPasses;
				})->Id;
			};
			std::vector<bool> Reached(Plan.Batches.size());
			for (const auto& Batch : Plan.Batches)
				Reached[Batch.Id.Index] = Batch.Id == Submission(1) || std::ranges::any_of(Batch.Predecessors,
					[&](auto Id) { return bool(Reached[Id.Index]); });
			EXPECT_EQ(Reached[Submission(3).Index], bOrderReaders);
			ASSERT_EQ(Capture.Parameters.size(), 4u);
			EXPECT_EQ(Capture.Parameters[1].Access, bComputeFirst ? ReadC : ReadG);
			EXPECT_EQ(Capture.Parameters[2].Access, bComputeFirst ? ReadG : ReadC);
			const auto Fork = std::ranges::find(Capture.Transitions, All, &FRDGTransition::DstPipelines);
			const auto Join = std::ranges::find(Capture.Transitions, All, &FRDGTransition::SrcPipelines);
			ASSERT_NE(Fork, Capture.Transitions.end());
			ASSERT_NE(Join, Capture.Transitions.end());
			EXPECT_EQ(Fork->SrcPipelines, bAsyncWriter ? C : G);
			EXPECT_EQ(Join->DstPipelines, bAsyncJoin ? C : G);
			EXPECT_EQ(Fork->After, ReadG | ReadC);
			EXPECT_EQ(Join->Before, Fork->After);
			ASSERT_TRUE(Fork->BatchIndex && Join->BatchIndex);
			const auto& Release = Plan.ResourceTransitions.at(*Fork->BatchIndex);
			const auto& Acquire = Plan.ResourceTransitions.at(*Join->BatchIndex);
			EXPECT_EQ(Release.Begins.Locations[bAsyncWriter], Submission(0));
			EXPECT_EQ(Release.Ends.Locations[bAsyncWriter], Submission(0));
			EXPECT_EQ(Release.Ends.Locations[!bAsyncWriter], Submission(bComputeFirst != bAsyncWriter ? 1 : 3));
			EXPECT_EQ(Acquire.Begins.Locations[bComputeFirst], Submission(1));
			EXPECT_EQ(Acquire.Begins.Locations[!bComputeFirst], Submission(3));
			EXPECT_EQ(Acquire.Ends.Locations[bAsyncJoin], Submission(4));
			std::vector<FParticipantContext::FCall> Shared;
			for (const auto& Call : Backend.Calls)
			{
				const auto* Object = std::get<0>(Call);
				if (Object->GetDstPipelines() == All || Object->GetSrcPipelines() == All) Shared.push_back(Call);
			}
			ASSERT_EQ(Shared.size(), 6u);
			const auto* A = std::get<0>(Shared.front());
			const auto* B = std::get<0>(Shared.back());
			ASSERT_NE(A, B);
			ASSERT_EQ(A->GetInfos().size(), 1u);
			ASSERT_EQ(B->GetInfos().size(), 1u);
			EXPECT_EQ(A->GetInfos()[0].RequiredAfter, Fork->After);
			EXPECT_EQ(B->GetInfos()[0].ExpectedBefore, Join->Before);
			const auto W = bAsyncWriter ? C : G;
			const auto X = bAsyncJoin ? C : G;
			EXPECT_EQ(Shared.front(), FParticipantContext::FCall(A, W, true));
			EXPECT_EQ(Shared[1], FParticipantContext::FCall(A, W, false));
			EXPECT_EQ(Shared.back(), FParticipantContext::FCall(B, X, false));
			EXPECT_TRUE(std::ranges::contains(Shared, FParticipantContext::FCall(A, bAsyncWriter ? G : C, false)));
			for (auto Pipeline : {G, C})
				EXPECT_TRUE(std::ranges::contains(Shared, FParticipantContext::FCall(B, Pipeline, true)));
		}
	}

	TEST_F(FRDGTests, SharedTrackedTextureUsesExactMipLayerAndRejectsDiscardExit)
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
			Graph.BeginCapture();
			Graph.Configure({.bEnableAsyncCompute = true});
			const auto Texture = Graph.RegisterExternalTexture(Physical, "Tracked", ERHIAccess::Tracked, G);
			RDGTest::AddPass(Graph, "Sample", ERDGPassType::Graphics,
				RDGTest::FTexture{{Texture, Both, ERDGUse::Read, G}});
			const auto Async = RDGTest::AddPass(Graph, "Inspect", ERDGPassType::Compute,
				RDGTest::FTexture{{Texture, Shared, ERDGUse::Read, C}});
			Graph.SetPassAsyncComputeEligible(Async);
			if (bDiscard)
				RDGTest::AddPass(Graph, "Overwrite", ERDGPassType::Compute,
					RDGTest::FTexture{{Texture, Shared, ERDGUse::Write, Write, true}});
			Graph.Execute(Executor.GetImmediateCommandList());
			Executor.GetImmediateCommandList().ImmediateFlush(EImmediateFlushType::FlushRHIThread);
			const auto Capture = Graph.Capture();
			uint32 Forks = 0, Joins = 0;
			for (const auto& Event : Capture.Transitions)
			{
				if (Event.DstPipelines == ERHIPipeline::All)
				{
					++Forks;
					EXPECT_EQ(Event.TextureRange, Shared);
					EXPECT_EQ(Event.Before, ERHIAccess::Tracked);
					EXPECT_EQ(Event.After, G | C);
				}
				if (Event.SrcPipelines == ERHIPipeline::All)
				{
					++Joins;
					EXPECT_TRUE(Event.bFinal);
					EXPECT_EQ(Event.TextureRange, Shared);
					EXPECT_EQ(Event.Before, G | C);
				}
			}
			EXPECT_EQ(Forks, bDiscard ? 0u : 1u);
			EXPECT_EQ(Joins, Forks);
			if (bDiscard)
				EXPECT_TRUE(std::ranges::any_of(Capture.Transitions, [&](const auto& Event) {
					return Event.TextureRange == Shared && Event.bDiscardTextureContents && Event.After == Write;
				}));
			else
			{
				const auto& Preamble = Capture.ExecutionPlan.Preamble;
				ASSERT_EQ(Preamble.EpilogueBegins.size(), 1u);
				EXPECT_EQ(Preamble.EpilogueEnds, Preamble.EpilogueBegins);
			}
		}
	}

	TEST_F(FRDGTests, SharedBufferIntervalsRespectBackingRetentionAndCompleteReadUnion)
	{
		struct FRestricted final : FRHIBuffer
		{
			using FRHIBuffer::FRHIBuffer;
			bool SupportsQueueHandoffs() const override { return false; }
		};
		constexpr auto G = ERHIAccess::GraphicsUniformRead;
		constexpr auto C = ERHIAccess::ComputeUniformRead;
		const auto Desc = FRHIBufferCreateDesc::Create("Uniform", 64, 4,
			EBufferUsageFlags::UniformBuffer | EBufferUsageFlags::VertexBuffer);
		const auto Queues = SubmissionQueues(true);
		for (bool bRestricted : {false, true})
		for (bool bCullAsync : {false, true})
		for (bool bMixedFirst : {false, true})
		{
			FRDGBuilder Graph;
			Graph.BeginCapture();
			Graph.Configure({.bEnablePassCulling = true, .bEnableAsyncCompute = true});
			FBufferRHIRef Physical;
			if (bRestricted) Physical = MakeRefCount<FRestricted>(Desc);
			else Physical = MakeRefCount<FRHIBuffer>(Desc);
			const FRHITransitionDesc Fork{ERHIPipeline::Graphics, ERHIPipeline::All,
				{FRHITransitionInfo::Whole(Physical.GetReference(), G, G | C)}};
			EXPECT_EQ(Fork.IsSupported(Queues), !bRestricted);
			const auto Buffer = Graph.RegisterExternalBuffer(Physical, "Uniform", G, G);
			auto Add = [&](const char* Name, ERHIAccess Access, bool bKeep = true) {
				const auto Pass = RDGTest::AddPass(Graph, Name, Access == C ? ERDGPassType::Compute : ERDGPassType::Graphics,
					RDGTest::FBuffer{{Buffer, 0, 64, ERDGUse::Read, Access}});
				if (Access == C) Graph.SetPassAsyncComputeEligible(Pass);
				if (bKeep) Graph.MarkPassRoot(Pass);
			};
			if (bMixedFirst) Add("Vertex", ERHIAccess::VertexBufferRead);
			Add("Graphics", G);
			Add("Async", C, !bCullAsync);
			if (!bMixedFirst) Add("Again", G);
			if (!bMixedFirst) Add("Vertex", ERHIAccess::VertexBufferRead);
			const auto Result = FRDGBuilderTestAccessor::Compile(Graph, &Queues);
			ASSERT_TRUE(Result) << Result.error();
			const auto Capture = Graph.Capture();
			const bool bShared = !bRestricted && !bCullAsync && !bMixedFirst;
			EXPECT_EQ(std::ranges::count(Capture.Transitions, ERHIPipeline::All, &FRDGTransition::DstPipelines), bShared ? 1 : 0);
			if (bShared)
			{
				ASSERT_GE(Capture.Transitions.size(), 2u);
				EXPECT_EQ(Capture.Transitions[0].After, G | C);
				EXPECT_EQ(Capture.Transitions[1].SrcPipelines, ERHIPipeline::All);
				EXPECT_EQ(Capture.Transitions[1].After, ERHIAccess::VertexBufferRead);
			}
		}
	}

	TEST_F(FRDGTests, EqualAccessForksKeepDifferentRemoteLayerWaits)
	{
		constexpr auto G = ERHIAccess::GraphicsShaderRead;
		constexpr auto C = ERHIAccess::ComputeShaderRead;
		auto Physical = MakeRefCount<FRHITexture>(FRHITextureCreateDesc::Create2DArray("Layers")
			.SetExtent(16, 16).SetArraySize(2).SetFormat(EPixelFormat::RGBA8_UNORM)
			.SetFlags(ETextureCreateFlags::ShaderResource));
		FRDGBuilder Graph;
		Graph.BeginCapture();
		Graph.Configure({.bEnableAsyncCompute = true, .Budget = {.MaxTextureTransitions = 4}});
		const auto Texture = Graph.RegisterExternalTexture(Physical, "Layers", G | C, G | C);
		RDGTest::AddPass(Graph, "Graphics", ERDGPassType::Graphics,
			RDGTest::FTexture{{Texture, {ERHITextureAspect::Color, 0, 1, 0, 2}, ERDGUse::Read, G}});
		for (uint32 Layer : {0u, 1u})
		{
			const auto Pass = RDGTest::AddPass(Graph, "Compute", ERDGPassType::Compute,
				RDGTest::FTexture{{Texture, {ERHITextureAspect::Color, 0, 1, Layer, 1}, ERDGUse::Read, C}});
			Graph.SetPassAsyncComputeEligible(Pass);
		}
		const auto Queues = SubmissionQueues(true);
		const auto Result = FRDGBuilderTestAccessor::Compile(Graph, &Queues);
		ASSERT_TRUE(Result) << Result.error();
		const auto Capture = Graph.Capture();
		ASSERT_EQ(Capture.Transitions.size(), 4u);
		EXPECT_EQ(Capture.ExecutionPlan.Preamble.EpilogueBegins.size(), 2u);
		for (const auto& Event : Capture.Transitions)
		{
			EXPECT_EQ(Event.Before, G | C);
			EXPECT_EQ(Event.After, G | C);
			EXPECT_EQ(Event.TextureRange.NumArrayLayers, 1u);
			ASSERT_TRUE(Event.BatchIndex);
			const auto& Batch = Capture.ExecutionPlan.ResourceTransitions.at(*Event.BatchIndex);
			const auto Remote = Event.bFinal ? Batch.Begins.Locations[1] : Batch.Ends.Locations[1];
			ASSERT_TRUE(Remote);
			EXPECT_EQ(Capture.ExecutionPlan.Batches.at(Remote->Index).FirstPass, Event.TextureRange.FirstArrayLayer + 1);
			EXPECT_EQ(Event.bFinal ? Event.SrcPipelines : Event.DstPipelines, ERHIPipeline::All);
		}
	}
}
