#include "../../RHISubmissionTestAccess.h"
#include "RenderTracing.h"
#include "Templates/GuardValue.h"
#include "RHICommandListTestSupport.h"

#include "Backend/RHICreation.h"
#include "Backend/RHICompletionBackend.h"
#include "Backend/RHIShaderParameterValidationInternal.h"
#include "Backend/RHIValidation.h"
#include "RHITransition.h"
#include "RHI.h"
#include "ShaderCore.h"
#include "Tasks/Task.h"
#include "Threading/ThreadEvent.h"
#if defined(_WIN32)
#include "Windows/WindowsPlatform.h"
#endif

namespace Durin::RHICommandListTest
{
	template<class T>
	concept CCanDetachPending = requires(T& Context) { Context.RHIFinalizePendingCommands(); };
	template<class T>
	concept CCanAcquirePrimary = requires(T& RHI) { RHI.RHIGetCommandContext(ERHIPipeline::Graphics); };
	static_assert(!CCanDetachPending<IRHICommandContext>);
	static_assert(!CCanAcquirePrimary<FDynamicRHI>);

	namespace
	{
		template<class T>
		concept CDrawContext = requires(T& Context, const FRHIDrawArguments& Args) { Context.RHIDraw(Args); };

		static_assert(std::derived_from<IRHICommandContext, IRHIComputeContext>);
		static_assert(requires(IRHIComputeContext& Context) { Context.RHIDispatch(1, 1, 1); });
		static_assert(CDrawContext<IRHICommandContext> && !CDrawContext<IRHIComputeContext>);

		template<class T>
		concept CDispatchList = requires(T& List) { List.Dispatch(1, 1, 1); };

		template<class T>
		concept CDrawList = requires(T& List, const FRHIDrawArguments& Args) { List.Draw(Args); };

		template<class T>
		concept CRenderPassList = requires(T& List, const FRHIRenderPassInfo& Pass) { List.BeginRenderPass(Pass, FName{}); };

		static_assert(std::derived_from<FRHIComputeCommandList, FRHICommandListBase>);
		static_assert(std::derived_from<FRHICommandList, FRHIComputeCommandList>);
		static_assert(!CDispatchList<FRHICommandListBase> && CDispatchList<FRHIComputeCommandList>);
		static_assert(!CDrawList<FRHIComputeCommandList> && CDrawList<FRHICommandList>);
		static_assert(!CRenderPassList<FRHIComputeCommandList> && CRenderPassList<FRHICommandList>);

		struct FCountedDelete
		{
			void operator()(int* Value) const
			{
				delete Value;
				++*Count;
			}

			int* Count = nullptr;
		};

		class FTrackedRHIResource final : public FRHIResource
		{
		public:
			explicit FTrackedRHIResource(bool& InDestroyed)
				: FRHIResource(ERHIResourceType::Buffer)
				, Destroyed(InDestroyed)
			{
			}

			~FTrackedRHIResource() override
			{
				Destroyed = true;
			}

		private:
			bool& Destroyed;
		};

		class FTestGPUTimingQuery final : public FRHIGPUTimingQuery
		{
		public:
			using FRHIGPUTimingQuery::PublishInvalid;
			~FTestGPUTimingQuery() override = default;
		};

	}

	TEST_F(FScheduledCommandListTests, SubmissionQueuesShareGPUResourcesWithoutRetainingCPUCommands)
	{
		for (bool bThreaded : {false, true})
		{
			FRecordingCommandContext Primary, Secondary;
			Primary.SecondaryQueue = &Secondary;
			Primary.bRetainGPUStorage = Secondary.bRetainGPUStorage = true;
			FRHIThread Thread;
			FRHICommandListExecutor Executor(Primary);
			if (bThreaded)
			{
				ASSERT_TRUE(Thread.Start());
				Executor.SetThreadedMode(Thread);
			}
			auto& Commands = Executor.GetImmediateCommandList();
			Commands.SwitchPipeline(ERHIPipeline::Graphics);
			Commands.BeginGPUSubmission({.Queue = {1}});
			EXPECT_FALSE(Commands.CanDispatchToRHIThread());
			auto Buffer = MakeRefCount<FTestBuffer>(16);
			Commands.BindVertexBuffer(0, Buffer, 0);
			Commands.BindVertexBuffer(0, nullptr, 0);
			auto Capture = std::make_shared<int>(7);
			std::weak_ptr<int> CPU = Capture;
			Commands.EnqueueLambda([Capture] { EXPECT_EQ(*Capture, 7); }, sizeof(int));
			Capture.reset();
			Commands.SetViewport(1, 0, 0, 16, 16, 1);
			Commands.BeginDiagnosticRegion("Secondary");
			Commands.EndDiagnosticRegion();
			Commands.SwitchPipeline(ERHIPipeline::None);
			Commands.SwitchPipeline(ERHIPipeline::Graphics);
			Commands.SetViewport(2, 0, 0, 16, 16, 1);
			Commands.EndGPUSubmission();
			EXPECT_TRUE(Commands.CanDispatchToRHIThread());
			Commands.SetViewport(3, 0, 0, 16, 16, 1);
			Executor.Submit(ERHISubmitFlags::SubmitToGPU);
			Executor.CreateFence().Wait();
			EXPECT_EQ(Secondary.Operations, (std::vector<std::string>{
				"BeginSubmission", "VertexBuffer", "VertexBuffer", "Viewport1", "BeginRegion:Secondary", "EndRegion", "Viewport2", "EndSubmission"}));
			EXPECT_EQ(Primary.Operations, (std::vector<std::string>{"Viewport3", "SubmitToGPU"}));
			EXPECT_FALSE(Primary.bStorageAttached);
			EXPECT_FALSE(Secondary.bStorageAttached);
			ASSERT_EQ(Primary.GPUStorage.size(), 1u);
			ASSERT_EQ(Secondary.GPUStorage.size(), 1u);
			EXPECT_EQ(Primary.GPUStorage.front(), Secondary.GPUStorage.front());
			std::weak_ptr<void> Owner = Primary.GPUStorage.front();
			EXPECT_TRUE(CPU.expired());
			Primary.GPUStorage.clear();
			EXPECT_EQ(Buffer->GetRefCount(), 2u);
			EXPECT_FALSE(Owner.expired());
			Secondary.GPUStorage.clear();
			EXPECT_EQ(Buffer->GetRefCount(), 1u);
			EXPECT_TRUE(Owner.expired());
			if (bThreaded) { Executor.SetInlineMode(); Thread.Stop(); }
		}
	}

	TEST(FRHICommandListTests, UnwindingFinishedRecordingCancelsItsUnresolvedGPUSignal)
	{
		FRHIGPUSyncPointRef Signal;
		EXPECT_THROW({
			FRHICommandList Commands;
			Signal = Commands.BeginGPUSubmission({});
			Commands.EndGPUSubmission();
			Commands.FinishRecording();
			EXPECT_EQ(Signal.GetState(), ERHIGPUSubmissionState::Pending);
			throw std::runtime_error("Submission interrupted");
		}, std::runtime_error);
		EXPECT_EQ(Signal.GetState(), ERHIGPUSubmissionState::Canceled);
	}

	TEST_F(FScheduledCommandListTests, AsyncFiniteListsPublishOutOfOrderAndReplayInRegistrationOrder)
	{
		FRecordingCommandContext Context;
		FRHIThread Thread;
		ASSERT_TRUE(Thread.Start());
		FRHICommandListExecutor Executor(Context, Thread);
		auto& Immediate = Executor.GetImmediateCommandList();
		Immediate.SwitchPipeline(ERHIPipeline::Graphics);
		auto Record = [](FRHICommandList& List, float X) {
			List.SwitchPipeline(ERHIPipeline::Graphics);
			List.SetViewport(X, 0, 0, 16, 16, 1);
			List.SwitchPipeline(ERHIPipeline::None);
			List.FinishRecording();
		};
		FThreadEvent PrefixRan;
		Immediate.EnqueueLambda([&] { PrefixRan.Trigger(); });
		Tasks::FTaskEvent AllowFirst("Test.PublishFirst");
		auto [First, Writer] = FRHICommandList::CreateRecording();
		auto Task = Tasks::Launch("Test.RecordFirst", [Record, Writer = std::move(Writer)] {
			Record(Writer.Get(), 1);
		}, Tasks::Prerequisites(AllowFirst));
		FRHICommandList Second;
		Record(Second, 2);
		Immediate.QueueCommandList(std::move(First));
		Immediate.QueueCommandList(std::move(Second));
		EXPECT_EQ(Executor.GetStats().PendingBatchCount, 3u);
		Immediate.SetViewport(3, 0, 0, 16, 16, 1);
		Tasks::FTaskEvent ReleaseTail("Test.SerialTranslation");
		FThreadEvent TailRan;
		Immediate.EnqueueLambda([&] {
			EXPECT_TRUE(IsInRHIThread());
			Tasks::AddNested(ReleaseTail);
			TailRan.Trigger();
		});
		const auto Completion = Immediate.DispatchToRHIThread();
		EXPECT_FALSE(Completion.IsCompleted());
		auto Fence = Executor.CreateFence();
		EXPECT_TRUE(PrefixRan.WaitFor(5));
		EXPECT_FALSE(Fence.IsComplete());
		EXPECT_GT(Executor.GetStats().PendingPayloadBytes, 0u);
		FRHIThreadWork LaterWork;
		std::atomic<bool> LaterRan = false;
		LaterWork.Execute = [&] { LaterRan.store(true); };
		const auto LaterSerial = Thread.Enqueue(std::move(LaterWork));
		FThreadEvent IndependentRan;
		auto Independent = Tasks::Launch("Test.RHIOwnerAvailable", [&] { IndependentRan.Trigger(); },
			Tasks::ETaskPriority::Default, Tasks::EExtendedTaskPriority::RHIThreadNormalPri);
		EXPECT_TRUE(IndependentRan.WaitFor(5));
		EXPECT_FALSE(LaterRan.load());
		AllowFirst.Trigger();
		EXPECT_TRUE(Task.Wait(5));
		EXPECT_TRUE(TailRan.WaitFor(5));
		EXPECT_FALSE(Completion.IsCompleted());
		EXPECT_FALSE(LaterRan.load());
		ReleaseTail.Trigger();
		Fence.Wait();
		Thread.WaitForSerial(LaterSerial);
		EXPECT_TRUE(LaterRan.load());
		EXPECT_EQ(Context.Operations, (std::vector<std::string>{"Viewport1", "Viewport2", "Viewport3"}));
		const auto Stats = Executor.GetStats();
		EXPECT_EQ(Stats.RecordedCommandCount, 10u);
		EXPECT_EQ(Stats.PendingPayloadBytes, 0u);
		EXPECT_EQ(Stats.PeakQueuePayloadBytes, Stats.RecordedPayloadBytes);
		Executor.SetInlineMode();
		Thread.Stop();
	}

	TEST_F(FScheduledCommandListTests, InlineDrainsCountLateRecordingsOnce)
	{
		FRecordingCommandContext Context;
		FRHICommandListExecutor Executor(Context);
		auto& Immediate = Executor.GetImmediateCommandList();
		size_t BytesPerDrain = 0;
		uint32 Replayed = 0;
		for (uint32 Index = 1; Index <= 3; ++Index)
		{
			auto [Owner, Writer] = FRHICommandList::CreateRecording();
			// Only the ready prefix can publish the suffix, after submission classified it as late.
			Immediate.EnqueueLambda([&] {
				Writer.Get().EnqueueLambda([&] { ++Replayed; });
				Writer.Get().FinishRecording();
			});
			Immediate.QueueCommandList(std::move(Owner));
			Executor.Submit(ERHISubmitFlags::None);
			EXPECT_EQ(Replayed, Index);
			const auto Stats = Executor.GetStats();
			if (Index == 1) BytesPerDrain = Stats.RecordedPayloadBytes;
			EXPECT_GT(BytesPerDrain, 0u);
			EXPECT_EQ(Stats.RecordedCommandCount, 2u * Index);
			EXPECT_EQ(Stats.RecordedPayloadBytes, BytesPerDrain * Index);
		}
		Executor.SubmitFence(ERHISubmitFlags::None).Wait();
		EXPECT_EQ(Executor.GetStats().RecordedCommandCount, 6u);
		EXPECT_EQ(Executor.GetStats().RecordedPayloadBytes, BytesPerDrain * 3);
	}

	TEST_F(FScheduledCommandListTests, EmptyPendingListStillOrdersItsSuffix)
	{
		FRecordingCommandContext Context;
		FRHIThread Thread;
		ASSERT_TRUE(Thread.Start());
		FRHICommandListExecutor Executor(Context, Thread);
		auto& Immediate = Executor.GetImmediateCommandList();
		auto [Owner, Writer] = FRHICommandList::CreateRecording();
		FThreadEvent Prefix, Suffix;
		Immediate.EnqueueLambda([&] { Prefix.Trigger(); });
		Immediate.QueueCommandList(std::move(Owner));
		Immediate.EnqueueLambda([&] { Suffix.Trigger(); });
		auto Fence = Executor.SubmitFence(ERHISubmitFlags::None);
		EXPECT_TRUE(Prefix.WaitFor(5));
		EXPECT_FALSE(Suffix.IsTriggered());
		EXPECT_FALSE(Fence.IsComplete());
		Writer.Get().FinishRecording();
		Fence.Wait();
		EXPECT_TRUE(Suffix.IsTriggered());
		EXPECT_EQ(Executor.GetStats().RecordedCommandCount, 2u);
	}

	TEST_F(FScheduledCommandListTests, DispatchResumesAcrossTwoGapsBeforeLaterBatches)
	{
		FRecordingCommandContext Context;
		FRHIThread Thread;
		ASSERT_TRUE(Thread.Start());
		FRHICommandListExecutor Executor(Context, Thread);
		auto& Immediate = Executor.GetImmediateCommandList();
		auto [First, FirstWriter] = FRHICommandList::CreateRecording();
		auto [Second, SecondWriter] = FRHICommandList::CreateRecording();
		FThreadEvent Prefix, Middle, Tail;
		std::vector<int> Order;
		Immediate.EnqueueLambda([&] { Order.push_back(1); Prefix.Trigger(); });
		Immediate.QueueCommandList(std::move(First));
		Immediate.EnqueueLambda([&] { Order.push_back(3); Middle.Trigger(); });
		Immediate.QueueCommandList(std::move(Second));
		Immediate.EnqueueLambda([&] { Order.push_back(5); });
		Immediate.DispatchToRHIThread();
		Immediate.EnqueueLambda([&] { Order.push_back(6); Tail.Trigger(); });
		auto Fence = Executor.SubmitFence(ERHISubmitFlags::None);

		EXPECT_TRUE(Prefix.WaitFor(5));
		EXPECT_FALSE(Middle.IsTriggered());
		FirstWriter.Get().EnqueueLambda([&] { Order.push_back(2); });
		FirstWriter.Get().FinishRecording();
		EXPECT_TRUE(Middle.WaitFor(5));
		EXPECT_FALSE(Tail.IsTriggered());
		EXPECT_FALSE(Fence.IsComplete());
		SecondWriter.Get().EnqueueLambda([&] { Order.push_back(4); });
		SecondWriter.Get().FinishRecording();
		Fence.Wait();
		EXPECT_EQ(Order, (std::vector<int>{1, 2, 3, 4, 5, 6}));
		EXPECT_EQ(Executor.GetStats().RecordedCommandCount, 6u);
		Executor.SetInlineMode();
		Thread.Stop();
	}

	TEST(FRHICommandListTests, RecordingWriterPublishesOnlyOnceAndAbandonmentNeverReplays)
	{
		static_assert(!std::is_copy_constructible_v<FRHICommandList::TWriter<FRHICommandList>>);
		auto [Owner, Writer] = FRHICommandList::CreateRecording();
		auto Moved = std::move(Writer);
		EXPECT_DEATH((void)Writer.Get(), "List");
		Moved.Get().FinishRecording();
		EXPECT_DEATH((void)Moved.Get(), "Done");
		EXPECT_DEATH(Owner->FinishRecording(), "FinishRecording");
		EXPECT_DEATH(FRHICommandList Invalid(std::move(*Owner)), "DispatchEvent");

		int Destroyed = 0;
		FRHICommandList::FOwner Canceled;
		{
			auto Pair = FRHICommandList::CreateRecording();
			Canceled = std::move(Pair.first);
			Pair.second.Get().EnqueueLambda([Capture = std::unique_ptr<int, FCountedDelete>(
				new int(1), {&Destroyed})] { ADD_FAILURE(); }, sizeof(int));
		}
		EXPECT_FALSE(Canceled->IsRecording());
		EXPECT_FALSE(Canceled->IsFinished());
		EXPECT_DEATH({
			FRHICommandListExecutor Executor;
			Executor.GetImmediateCommandList().QueueCommandList(std::move(Canceled));
			Executor.SubmitFence(ERHISubmitFlags::None);
		}, "canceled recording");
		Canceled.reset();
		EXPECT_EQ(Destroyed, 1);
	}

	TEST_F(FScheduledCommandListTests, OwnedRecorderKeepsIdentityAcrossSplitsAndBothQueueOrders)
	{
		for (bool QueueFirst : {false, true})
		{
			FRecordingCommandContext Context;
			FRHICommandListExecutor Executor(Context);
			auto& Immediate = Executor.GetImmediateCommandList();
			auto [Owner, Writer] = FRHICommandList::CreateRecording();
			auto* Identity = Owner.get();
			if (QueueFirst) Immediate.QueueCommandList(std::move(Owner));
			auto& List = Writer.Get();
			List.SwitchPipeline(ERHIPipeline::Graphics);
			for (int Index = 0; Index < 2; ++Index)
			{
				auto Pass = std::make_shared<FRHIParallelRenderPassInfo>(FRHIRenderPassInfo{}, "Split");
				List.InsertParallelRenderPass(Pass, {});
				EXPECT_EQ(&Writer.Get(), Identity);
				EXPECT_EQ(Executor.GetStats().PendingPayloadBytes, 0u);
			}
			List.FinishRecording();
			if (!QueueFirst) Immediate.QueueCommandList(std::move(Owner));
			EXPECT_GT(Executor.GetStats().PendingPayloadBytes, 0u);
			Executor.SubmitFence(ERHISubmitFlags::None).Wait();
			EXPECT_EQ(Context.Operations, (std::vector<std::string>{"BeginRenderPass", "EndRenderPass", "BeginRenderPass", "EndRenderPass"}));
			EXPECT_EQ(Executor.GetStats().RecordedCommandCount, 5u);
		}
	}

	TEST_F(FScheduledCommandListTests, DiscardBeforeQueueingIncludesChildrenAttachedAfterDiscard)
	{
		auto [Owner, Writer] = FRHICommandList::CreateRecording();
		Owner.reset();
		auto& Root = Writer.Get();
		Root.SwitchPipeline(ERHIPipeline::Graphics);
		auto Pass = std::make_shared<FRHIParallelRenderPassInfo>(FRHIRenderPassInfo{}, "DiscardBeforeQueue");
		FRHICommandList::FChildren Children;
		auto& Child = *Children.emplace_back(std::make_unique<FRHISubCommandList>(Pass));
		auto ChildWriter = Child.AcquireWriter();
		EXPECT_DEATH((void)Child.AcquireWriter(), "Publication");
		int Destroyed = 0;
		Root.EnqueueLambda([Capture = std::unique_ptr<int, FCountedDelete>(
			new int(1), {&Destroyed})] { ADD_FAILURE(); }, sizeof(int));
		Root.InsertParallelRenderPass(Pass, std::move(Children));
		Root.FinishRecording();
		EXPECT_EQ(Destroyed, 0);
		ChildWriter.Get().FinishRecording();
		EXPECT_EQ(Destroyed, 1);
	}

	TEST(FRHICommandListTests, FiniteListsFinalizeBeforeBackendSubmission)
	{
		struct FBatch final : IRHIPlatformCommandBatch
		{
			std::shared_ptr<void> Storage;
		};
		struct FContext final : FRecordingCommandContext
		{
			std::shared_ptr<void> Storage;
			std::unique_ptr<IRHIPlatformCommandBatch> InFlight;
			auto RHISetReplayStorageOwner(std::shared_ptr<void> Owner) -> void override
			{ Storage = std::move(Owner); }
			auto RHIFinalizePendingCommands() -> std::unique_ptr<IRHIPlatformCommandBatch> override
			{
				Operations.emplace_back("Finalize");
				auto Batch = std::make_unique<FBatch>();
				Batch->Storage = Storage;
				return Batch;
			}
			void Submit(FBatches Batches) override
			{
				Operations.emplace_back("Submit");
				ASSERT_EQ(Batches.size(), 1u);
				InFlight = std::move(Batches.front());
			}
		} Context;
		FRHICommandListExecutor Executor(Context);
		FRHICommandList First, Second;
		for (auto* List : {&First, &Second})
		{
			List->SwitchPipeline(ERHIPipeline::Graphics);
			List->SetViewport(List == &First ? 1.f : 2.f, 0, 0, 16, 16, 1);
			List->FinishRecording();
		}
		EXPECT_TRUE(Context.Operations.empty());
		Executor.GetImmediateCommandList().QueueCommandList(std::move(First));
		Executor.GetImmediateCommandList().QueueCommandList(std::move(Second));
		const auto Completion = Executor.Submit(ERHISubmitFlags::SubmitToGPU);
		EXPECT_EQ(Context.Operations, (std::vector<std::string>{"Viewport1", "Viewport2", "Finalize", "Submit"}));
		EXPECT_TRUE(Completion.IsCompleted());
		ASSERT_TRUE(Context.InFlight);
		std::weak_ptr<void> Owner = static_cast<FBatch&>(*Context.InFlight).Storage;
		EXPECT_FALSE(Owner.expired());
		Context.InFlight.reset();
		EXPECT_TRUE(Owner.expired());
	}

	TEST(FRHICommandListTests, FinishRecordingDoesNotSubmitOrExecute)
	{
		FRHICommandListExecutor Executor;
		FRHICommandList CommandList;
		bool bExecuted = false;
		CommandList.EnqueueLambda([&bExecuted]() { bExecuted = true; });

		CommandList.FinishRecording();

		EXPECT_TRUE(CommandList.IsFinished());
		EXPECT_FALSE(bExecuted);
		EXPECT_EQ(Executor.GetLastSubmittedSerial(), 0u);
		Executor.GetImmediateCommandList().QueueCommandList(std::move(CommandList));
		Executor.Submit(ERHISubmitFlags::None);
		EXPECT_TRUE(bExecuted);
	}

	TEST(FRHICommandListTests, FinishedNonemptyListsRequireSubmission)
	{
		EXPECT_DEATH({
			FRHICommandList List;
			List.EnqueueLambda([] {});
			List.FinishRecording();
		}, "not submitted");
		EXPECT_DEATH({
			auto Pair = FRHICommandList::CreateRecording();
			Pair.second.Get().EnqueueLambda([] {});
			Pair.second.Get().FinishRecording();
			Pair.first.reset();
		}, "not submitted");
		EXPECT_DEATH({
			FRHICommandListExecutor Executor;
			FRHICommandList List;
			List.EnqueueLambda([] {});
			List.FinishRecording();
			Executor.GetImmediateCommandList().QueueCommandList(std::move(List));
		}, "not submitted");
	}

	TEST(FRHICommandListTests, SubCommandListsPreserveOnePassAndOrderedPayloadOwnership)
	{
		FRecordingCommandContext Context;
		FRHICommandListExecutor Executor(Context);
		auto& Parent = Executor.GetImmediateCommandList();
		Parent.SwitchPipeline(ERHIPipeline::Graphics);
		Parent.BeginDiagnosticRegion("ParallelPass");
		auto Pass = std::make_shared<FRHIParallelRenderPassInfo>(FRHIRenderPassInfo{}, "Parent");
		std::vector<int> Order;
		int Destroyed = 0;
		Parent.EnqueueLambda([&] { Order.push_back(0); });
		const auto Before = Parent.WaitAndGetNumRecordedCommands();
		FRHICommandList::FChildren Children;
		auto& First = *Children.emplace_back(std::make_unique<FRHISubCommandList>(Pass));
		auto& Second = *Children.emplace_back(std::make_unique<FRHISubCommandList>(Pass));
		Second.EnqueueLambda([&] { Order.push_back(2); });
		Second.SetGraphicsPipelineState(*MakeRefCount<FRHIGraphicsPipelineState>());
		Second.Draw(FRHIDrawArguments{.VertexCount = 3});
		Second.FinishRecording();
		First.EnqueueLambda([Owned = std::unique_ptr<int, FCountedDelete>(new int(1), FCountedDelete{&Destroyed}), &Order] { Order.push_back(*Owned); }, sizeof(int));
		First.FinishRecording();
		Parent.InsertParallelRenderPass(Pass, std::move(Children));
		Pass.reset();
		EXPECT_EQ(Parent.WaitAndGetNumRecordedCommands(), Before + 6); // Begin, four child commands and end.
		EXPECT_EQ(Parent.WaitAndGetNumRecordedDrawCommands(), 1u);
		EXPECT_FALSE(Parent.IsInsideRenderPass());
		EXPECT_EQ(Destroyed, 0);
		EXPECT_TRUE(Order.empty());
		Parent.EnqueueLambda([&] { Order.push_back(3); });
		Parent.EndDiagnosticRegion();
		Executor.Submit(ERHISubmitFlags::None);
		EXPECT_EQ(Order, (std::vector<int>{0, 1, 2, 3}));
		EXPECT_EQ(Destroyed, 1);
		EXPECT_EQ(std::ranges::count(Context.Operations, "BeginRenderPass"), 1);
		EXPECT_EQ(std::ranges::count(Context.Operations, "EndRenderPass"), 1);
		EXPECT_TRUE(Context.ObservedDrawArguments.has_value());
	}

	namespace
	{
		void BeginIndexedDraw(FRHICommandList& List)
		{
			auto Indices = MakeRefCount<FRHIBuffer>(FRHIBufferCreateDesc::Create("Indices", 128, 4, EBufferUsageFlags::IndexBuffer));
#if ENABLE_RHI_VALIDATION
			if (RHIValidation::IsEnabled()) Indices->GetValidationState().Apply(ERHIAccess::IndexBufferRead);
#endif
			List.BeginRenderPass({}, "IndexedDraw");
			List.SetGraphicsPipelineState(*MakeRefCount<FRHIGraphicsPipelineState>());
			List.BindIndexBuffer(Indices, 0);
		}

		// Recording fixtures capture commands without executing the producer transitions.
		void PrepareRecordedCopy(FRHIBuffer* Source, FRHIBuffer* Destination)
		{
#if ENABLE_RHI_VALIDATION
			if (!RHIValidation::IsEnabled()) return;
			Source->GetValidationState().Apply(ERHIAccess::TransferRead);
			Destination->GetValidationState().Apply(ERHIAccess::TransferWrite);
#endif
		}

		class FParallelTestContext : public FRecordingCommandContext, public FIndirectTestRHI
		{
		public:
			auto RHISupportsParallelRenderPasses() const -> bool override { return true; }
			FThreadEvent FirstEntered, SecondFinalized;
			std::array<std::thread::id, 2> TranslateThreads;
			std::thread::id ParentThread;
			std::vector<uint32> Finalized;
			std::mutex FinalizeMutex;
			bool bExpectSecondFinalize = true;
			uint32 ParallelBegins = 0;
#if ENABLE_RHI_VALIDATION
			FRHIBuffer* ChildHistory = nullptr;
#endif
			std::atomic<uint32> ChildAcquisitions = 0;

			struct FChildResult final : IRHIPlatformRenderPassChild
			{
				std::vector<std::string> Operations;
				std::vector<std::shared_ptr<void>> GPUStorage;
			};

			class FChild final : public FRecordingCommandContext
			{
			public:
				explicit FChild(FParallelTestContext& InParent) : Parent(InParent)
				{ bRetainGPUStorage = Parent.bRetainGPUStorage; }
				// The synthetic history below participates in replay only.
				void RHITransition(std::span<const FRHITransitionInfo>) override {}
				auto RHIDraw(const FRHIDrawArguments& Args) -> void override
				{
					EXPECT_TRUE(IsExecutingRHICommands());
					EXPECT_TRUE(bStorageAttached);
					// A waiting thread may claim the translation task. Acquisition must
					// follow the first replay, not the thread that grouped the lists.
					if (!ObservedDrawArguments) EXPECT_EQ(AcquiredOn, std::this_thread::get_id());
					if (Args.VertexCount > 2)
					{
						FRecordingCommandContext::RHIDraw(Args);
						return;
					}
					Parent.TranslateThreads[Args.VertexCount - 1] = std::this_thread::get_id();
#if ENABLE_RHI_VALIDATION
					if (Parent.ChildHistory)
					{
						const bool First = Args.VertexCount == 1;
						GetHighestLevelContext().RHITransition(std::array{FRHITransitionInfo{Parent.ChildHistory, First ? ERHIAccess::Discard : ERHIAccess::TransferRead,
							First ? ERHIAccess::TransferRead : ERHIAccess::TransferWrite}});
					}
#endif
					if (Args.VertexCount == 1)
					{
						Parent.FirstEntered.Trigger();
						if (Parent.bExpectSecondFinalize) EXPECT_TRUE(Parent.SecondFinalized.WaitFor(5));
					}
					else EXPECT_TRUE(Parent.FirstEntered.WaitFor(5));
					FRecordingCommandContext::RHIDraw(Args);
				}
				FParallelTestContext& Parent;
				const std::thread::id AcquiredOn = std::this_thread::get_id();
			};

			auto RHIGetParallelCommandContext(const FRHIParallelRenderPassState&) noexcept -> FRecordingContext override
			{
				EXPECT_TRUE(IsExecutingRHICommands());
				++ChildAcquisitions;
				return FRecordingContext(std::make_unique<FChild>(*this));
			}
			auto RHIFinalizeContexts(FRHIFinalizeContextsArgs&& Args) noexcept -> FRHIFinalizeContextsResult override
			{
				require(Args.bRenderPassChild && Args.Graphics.Native && !Args.AsyncCompute.Native);
				auto Context = std::move(Args.Graphics.Native);
				auto& Child = static_cast<FChild&>(*Context);
				require(Child.ObservedDrawArguments);
				const uint32 Id = Child.ObservedDrawArguments->VertexCount;
				std::lock_guard Lock(FinalizeMutex);
				Finalized.push_back(Id);
				if (Id == 2) SecondFinalized.Trigger();
				EXPECT_FALSE(Child.bStorageAttached);
				auto Result = std::make_unique<FChildResult>();
				Result->Operations = std::move(Child.Operations);
				Result->GPUStorage = std::move(Child.GPUStorage);
				return {.RenderPassChild = std::move(Result)};
			}
			auto RHIEndParallelRenderPass(FRHIParallelRenderPassState&,
				std::span<std::unique_ptr<IRHIPlatformRenderPassChild>> Children) -> void override
			{
				EXPECT_EQ(std::this_thread::get_id(), ParentThread);
				for (auto& Result : Children)
				{
					auto& Child = static_cast<FChildResult&>(*Result);
					GPUStorage.append_range(Child.GPUStorage);
					Operations.append_range(Child.Operations);
				}
				RHIEndRenderPass();
			}
			auto RHIBeginParallelRenderPass(const FRHIRenderPassInfo& Info, FName Name)
				-> std::unique_ptr<FRHIParallelRenderPassState> override
			{
				++ParallelBegins;
				ParentThread = std::this_thread::get_id();
				RHIBeginRenderPass(Info, Name);
				return std::make_unique<FRHIParallelRenderPassState>();
			}
		};

		using ERetiredList = FRHIRenderPassTranslationProbe::ERetiredList;

		struct FScopedTranslateBudget
		{
			FRHIRenderPassTranslationProbe Probe;
			explicit FScopedTranslateBudget(int32 Budget) : Probe{.MaxCommandsPerTranslate = Budget}
			{ SetRenderPassTranslationProbe(&Probe); }
			~FScopedTranslateBudget() { SetRenderPassTranslationProbe(nullptr); }
		};

		auto RecordTwoChildDraws(FRHICommandList& Parent, bool* LambdaExecuted = nullptr) -> void
		{
			Parent.SwitchPipeline(ERHIPipeline::Graphics);
			auto Pass = std::make_shared<FRHIParallelRenderPassInfo>(FRHIRenderPassInfo{}, "Children");
			FRHICommandList::FChildren Children;
			for (uint32 Id : {1u, 2u})
			{
				auto& Child = *Children.emplace_back(std::make_unique<FRHISubCommandList>(Pass));
				Child.SetGraphicsPipelineState(*MakeRefCount<FRHIGraphicsPipelineState>());
				Child.Draw({.VertexCount = Id});
				if (Id == 2 && LambdaExecuted) Child.EnqueueLambda([LambdaExecuted] { *LambdaExecuted = true; });
				Child.FinishRecording();
			}
			Parent.InsertParallelRenderPass(std::move(Pass), std::move(Children));
		}
	}

	TEST_F(FScheduledCommandListTests, PrimaryAndChildTranslationUseSeparateBackendCapabilities)
	{
		struct FContext final : FParallelTestContext
		{
			bool Primary = false, Children = false;
			std::atomic<int> Primaries = 0;
			struct FResult final : IRHIPlatformCommandBatch
			{
				explicit FResult(int InIndex) : Index(InIndex) {}
				int Index;
			};
			struct FSubmission final : IRHICommandSubmission
			{
				std::vector<int> Order;
				void Submit(FBatches Batches) override
				{
					for (auto& Batch : Batches) Order.push_back(static_cast<FResult&>(*Batch).Index);
				}
			} Backend;
			auto RHIGetCommandSubmission() -> IRHICommandSubmission& override { return Backend; }
			auto RHIFinalizeLocalCommands() -> std::unique_ptr<IRHIPlatformCommandBatch> override
			{ return std::make_unique<FResult>(0); }
			auto RHISupportsParallelTranslate() const -> bool override { return Primary; }
			auto RHISupportsParallelRenderPasses() const -> bool override { return Children; }
			auto RHICanTranslateShaderParameters(std::span<const FRHIShaderParameterResource>) const -> bool override
			{ return false; }
			auto RHIGetCommandContext(ERHIPipeline) noexcept -> FRecordingContext override
			{
				++Primaries;
				return FRecordingContext(std::make_unique<FRecordingCommandContext>());
			}
			auto RHIFinalizeContexts(FRHIFinalizeContextsArgs&& Args) noexcept -> FRHIFinalizeContextsResult override
			{
				if (Args.bRenderPassChild) return FParallelTestContext::RHIFinalizeContexts(std::move(Args));
				Args.Graphics.Native.reset();
				return {.Graphics = std::make_unique<FResult>(1), .AsyncCompute = std::make_unique<FResult>(2)};
			}
		};
		struct FExternal final : FRHITexture
		{
			auto HasExternalBacking() const -> bool override { return true; }
		};
		auto External = MakeRefCount<FExternal>();
		auto Source = MakeRefCount<FRHIBuffer>(FRHIBufferCreateDesc::Create("Source", 64, 4, EBufferUsageFlags::SourceCopy));
		auto Dest = MakeRefCount<FRHIBuffer>(FRHIBufferCreateDesc::Create("Dest", 64, 4, EBufferUsageFlags::DestinationCopy));
		PrepareRecordedCopy(Source, Dest);
		auto Shader = MakeRefCount<FRHIShader>(FRHIShaderDesc(EShaderFrequency::Fragment, FXxHash128{}));
		auto Batch = FRHIShaderParameterBatch::Create(Shader, {});
		ASSERT_TRUE(Batch);
		for (int Mask = 0; Mask <= 4; ++Mask)
		{
			SCOPED_TRACE(Mask);
			FScopedTranslateBudget Budget(-1);
			Budget.Probe.bForceSerial = Mask == 4;
			auto Device = RHIValidation::CreateDevice(std::make_unique<FContext>());
			auto& Context = *CastDynamicRHI<FContext>(Device.get());
			Context.bExpectSecondFinalize = false;
			Context.Primary = (Mask & 1) || Mask == 4;
			Context.Children = (Mask & 2) || Mask == 4;
			TGuardValue<FDynamicRHI*> Active(GDynamicRHI, Device.get());
			if (!Context.Primary && !Context.Children)
			{
				// Parent-only bindings may fall back on ordinary children, but independent recording must reject them.
				auto Pass = std::make_shared<FRHIParallelRenderPassInfo>(FRHIRenderPassInfo{}, "Bindings");
				FRHISubCommandList Ordinary(Pass);
				Ordinary.SetPreparedShaderParameters(Batch);
				Ordinary.FinishRecording();
				EXPECT_FALSE(Ordinary.AllowsIndependentTranslation());
				FRHIIndependentSubCommandList Independent(Pass);
				EXPECT_DEATH(Independent.SetPreparedShaderParameters(Batch), "Independent child recording");
				Independent.FinishRecording();
			}
			FRHICommandListExecutor Executor(Context);
			auto& Parent = Executor.GetImmediateCommandList();
			auto Copy = [&](FRHICommandList& List) {
				List.CopyBuffer(Source, Dest, std::array{FRHIBufferCopyRegion{0, 0, 16}});
			};
			auto Raster = [](FRHICommandList& List) {
				List.BeginRenderPass({}, "Raster");
				List.EndRenderPass();
			};
			auto Check = [&](const char* Name, bool Eligible, auto Record) {
				SCOPED_TRACE(Name);
				const auto Before = Context.Primaries.load();
				FRHICommandList List;
				List.SwitchPipeline(ERHIPipeline::Graphics);
				Record(List);
				List.FinishRecording();
				Parent.QueueCommandList(std::move(List));
				Executor.SubmitFence(ERHISubmitFlags::None).Wait();
				const bool Primary = Eligible && (Mask & 1);
				EXPECT_EQ(Context.Primaries.load() - Before, Primary ? 1 : 0);
				EXPECT_EQ(Context.Backend.Order, (Primary ? std::vector<int>{0, 1, 2} : std::vector<int>{}));
				Context.Backend.Order.clear();
			};
			auto Barrier = [&](FRHICommandList& List) {
				List.TransitionInternal({Dest, ERHIAccess::TransferWrite, ERHIAccess::TransferWrite});
			};
			auto Wrapped = [&](FRHICommandList& List) { Barrier(List); Raster(List); Barrier(List); };
			Check("pipeline only", false, [](auto&) {});
			Check("copy", true, Copy);
			Check("copies separated by a barrier", true, [&](auto& List) { Copy(List); Barrier(List); Copy(List); });
			Check("graphics", true, Raster);
			Check("barrier only", true, Barrier);
			Check("raster with barriers", true, Wrapped);
			Check("copy with barriers", true, [&](auto& List) { Barrier(List); Copy(List); Barrier(List); });
			Check("barrier cannot hide a copy", false, [&](auto& List) { Copy(List); Wrapped(List); });
			Check("copy after raster", false, [&](auto& List) { Wrapped(List); Copy(List); });
			Check("multiple passes with barriers", true, [&](auto& List) { Wrapped(List); Raster(List); });
			Check("ordered prologue", false, [&](auto& List) {
				List.TransitionInternal({Dest, ERHIAccess::Discard, ERHIAccess::TransferWrite});
				Wrapped(List);
			});
			Check("ordered epilogue", false, [&](auto& List) {
				Wrapped(List);
				List.SetTrackedAccess(std::array{FRHITrackedAccessInfo{Dest, ERHIAccess::TransferWrite, ERHIPipeline::Graphics}});
			});
			Check("mixed", false, [&](auto& List) { Copy(List); Raster(List); });
			Check("ordered command between passes", false, [&](auto& List) {
				Raster(List);
				List.EnqueueLambda([] {});
				Wrapped(List);
			});
			Check("two passes", true, [&](auto& List) { Raster(List); Raster(List); });
			Check("pre-pass state", false, [&](auto& List) { List.SetViewport(0, 0, 0, 1, 1, 1); Raster(List); });
			Check("mutation", false, [&](auto& List) {
				List.EnqueueLambda(FRHICommandListBase::EThreadFence::Enabled, [] {}, 0);
				Copy(List);
			});
			Check("external second pass", false, [&](auto& List) {
				Raster(List);
				FRHIRenderPassInfo Info;
				Info.ColorRenderTargets[0] = External.GetReference();
				List.BeginRenderPass(Info, "External");
				List.EndRenderPass();
			});
			Check("binding", false, [&](auto& List) {
				List.BeginRenderPass({}, "Binding");
				List.SetGraphicsPipelineState(*MakeRefCount<FRHIGraphicsPipelineState>());
				List.SetPreparedShaderParameters(Batch);
				List.EndRenderPass();
			});
			Parent.BeginDiagnosticRegion("Outer");
			Check("diagnostic", false, Raster);
			Check("diagnostic with barriers", false, Wrapped);
			Parent.EndDiagnosticRegion();
			Parent.BeginGPUSubmission({});
			Check("scoped copy", false, Copy);
			Check("scoped graphics", true, Raster);
			Check("scoped barriers only", false, Barrier);
			Check("scoped barrier and copy", false, [&](auto& List) { Barrier(List); Copy(List); });
			Check("scoped graphics with barriers", true, Wrapped);
			Check("scoped multiple passes", true, [&](auto& List) { Wrapped(List); Wrapped(List); });
			Parent.EndGPUSubmission();
			Executor.SubmitFence(ERHISubmitFlags::None).Wait();
			Context.Operations.clear();
			RecordTwoChildDraws(Parent);
			Executor.SubmitFence(ERHISubmitFlags::None).Wait();
			EXPECT_EQ(Context.ChildAcquisitions.load(), Mask & 2 ? 2u : 0u);
			EXPECT_TRUE(Context.Backend.Order.empty());
			EXPECT_EQ(Context.Operations, (std::vector<std::string>{"BeginRenderPass", "PipelineState", "Draw1", "PipelineState", "Draw2", "EndRenderPass"}));
		}
	}

	TEST_F(FScheduledCommandListTests, CommandStorageAcrossOpenSubmissionWaves)
	{
		for (bool Paced : {false, true})
		{
			std::atomic<int64> Live = 0, Peak = 0;
			std::atomic<int> Storages = 0, Allocations = 0;
			FScopedTranslateBudget Budget(0);
			Budget.Probe.OnStorage = [&](int Delta) { Storages += Delta; };
			Budget.Probe.OnBlockBytes = [&](int64 Delta) {
				const auto Bytes = Live.fetch_add(Delta) + Delta;
				if (Delta > 0) ++Allocations;
				auto Max = Peak.load();
				while (Bytes > Max && !Peak.compare_exchange_weak(Max, Bytes)) {}
			};
			{
				FRecordingCommandContext Context;
				FRHIThread Thread;
				ASSERT_TRUE(Thread.Start());
				FRHICommandListExecutor Executor(Context, Thread);
				auto& Immediate = Executor.GetImmediateCommandList();
				std::array<FThreadEvent, 8> Markers;
				for (size_t Wave = 0; Wave < Markers.size(); ++Wave)
				{
					for (int Index = 0; Index < 8; ++Index)
					{
						FRHICommandList List;
						for (int Part = 0; Part < 3; ++Part)
							List.EnqueueLambda([Payload = std::array<uint8, 12000>{}] { EXPECT_EQ(Payload.back(), 0); });
						if (!Index)
							List.EnqueueLambda([Large = std::array<uint8, 20000>{}] { EXPECT_EQ(Large.back(), 0); });
						List.FinishRecording();
						Immediate.QueueCommandList(std::move(List));
					}
					Immediate.EnqueueLambda([&Marker = Markers[Wave]] { Marker.Trigger(); });
					if (Paced)
					{
						Immediate.DispatchToRHIThread();
						EXPECT_TRUE(Markers[Wave].WaitFor(5));
					}
				}
				auto [Owner, Writer] = FRHICommandList::CreateRecording();
				Immediate.QueueCommandList(std::move(Owner));
				std::atomic<bool> Suffix = false;
				Immediate.EnqueueLambda([&] { Suffix = true; });
				auto Open = Immediate.DispatchToRHIThread();
				if (!Paced) EXPECT_TRUE(Markers.back().WaitFor(5));
				// Sample after the marker has returned, with the producer gate still closed.
				auto Checkpoint = Tasks::Launch("Test.AfterMarker", [] {}, Tasks::ETaskPriority::Default,
					Tasks::EExtendedTaskPriority::RHIThreadNormalPri);
				EXPECT_TRUE(Checkpoint.Wait(5));
				EXPECT_FALSE(Suffix.load());
				EXPECT_FALSE(Open.IsCompleted());
				// Only the suffix block, pending root and reusable immediate recorder remain.
				EXPECT_EQ(Live.load(), 16 * 1024);
				EXPECT_EQ(Storages.load(), 3);
				EXPECT_EQ(Allocations.load(), 209);
				if (Paced) EXPECT_LT(Peak.load(), 512 * 1024);
				printf("RHIStorage paced=%d peak_bytes=%lld blocked_bytes=%lld storages=%d allocations=%d\n",
					int(Paced), static_cast<long long>(Peak.load()), static_cast<long long>(Live.load()),
					Storages.load(), Allocations.load());
				Writer.Get().FinishRecording();
				Executor.CreateFence().Wait();
				EXPECT_TRUE(Suffix.load());
				EXPECT_EQ(Live.load(), 0);
				EXPECT_EQ(Storages.load(), 1);
			}
			EXPECT_EQ(Storages.load(), 0);
		}
	}

	TEST_F(FScheduledCommandListTests, ParallelWorkersTransferIndependentBindingLeases)
	{
		FScopedTranslateBudget Budget(-1);
		auto Device = RHIValidation::CreateDevice(std::make_unique<FParallelTestContext>());
		auto& Context = *CastDynamicRHI<FParallelTestContext>(Device.get());
		Context.bRetainGPUStorage = true;
		TGuardValue<FDynamicRHI*> Active(GDynamicRHI, Device.get());
		FRHICommandListExecutor Executor(Context);
		auto& Parent = Executor.GetImmediateCommandList();
		Parent.SwitchPipeline(ERHIPipeline::Graphics);
		auto Pass = std::make_shared<FRHIParallelRenderPassInfo>(FRHIRenderPassInfo{}, "ChildLeases");
		FRHICommandList::FChildren Children;
		auto First = MakeRefCount<FTestBuffer>(16);
		auto Second = MakeRefCount<FTestBuffer>(16);
		for (uint32 Id : {1u, 2u})
		{
			auto& Child = *Children.emplace_back(std::make_unique<FRHISubCommandList>(Pass));
			Child.BindVertexBuffer(0, Id == 1 ? First : Second, 0);
			Child.SetGraphicsPipelineState(*MakeRefCount<FRHIGraphicsPipelineState>());
			Child.Draw({.VertexCount = Id});
			Child.FinishRecording();
		}
		Parent.InsertParallelRenderPass(std::move(Pass), std::move(Children));
		Executor.Submit(ERHISubmitFlags::None);
		ASSERT_EQ(Context.GPUStorage.size(), 3u);
		EXPECT_EQ(First->GetRefCount(), 2u);
		EXPECT_EQ(Second->GetRefCount(), 2u);
		Context.GPUStorage[1].reset();
		EXPECT_EQ(First->GetRefCount(), 1u);
		EXPECT_EQ(Second->GetRefCount(), 2u);
		Context.GPUStorage.clear();
		EXPECT_EQ(Second->GetRefCount(), 1u);
	}

	TEST_F(FScheduledCommandListTests, GroupedTranslatePreservesUnevenChildRangesWhenSecondContextFinishesFirst)
	{
		auto Device = RHIValidation::CreateDevice(std::make_unique<FParallelTestContext>());
		auto& Context = *CastDynamicRHI<FParallelTestContext>(Device.get());
		TGuardValue<FDynamicRHI*> ScopedRHI(GDynamicRHI, Device.get());
		FRHICommandListExecutor Executor(Context);
		auto& Parent = Executor.GetImmediateCommandList();
		Parent.SwitchPipeline(ERHIPipeline::Graphics);
		auto Pass = std::make_shared<FRHIParallelRenderPassInfo>(FRHIRenderPassInfo{}, "Grouped");
		FRHICommandList::FChildren Children;
		for (uint32 Id : {9u, 8u, 7u, 1u, 6u, 5u, 2u})
		{
			auto& Child = *Children.emplace_back(std::make_unique<FRHISubCommandList>(Pass));
			Child.SetGraphicsPipelineState(*MakeRefCount<FRHIGraphicsPipelineState>());
			Child.Draw({.VertexCount = Id});
			Child.FinishRecording();
		}
		Parent.InsertParallelRenderPass(std::move(Pass), std::move(Children));
		FScopedTranslateBudget Budget(8);
		Executor.Submit(ERHISubmitFlags::FlushRHIThread);
		EXPECT_EQ(Context.Finalized, (std::vector<uint32>{2, 1}));
		EXPECT_EQ(Context.Operations, (std::vector<std::string>{"BeginRenderPass", "PipelineState", "Draw9", "PipelineState", "Draw8", "PipelineState", "Draw7",
			"PipelineState", "Draw1", "PipelineState", "Draw6", "PipelineState", "Draw5", "PipelineState", "Draw2", "EndRenderPass"}));
	}

	TEST_F(FScheduledCommandListTests, TranslationBudgetKeepsExactFitAndOversizedListsIntact)
	{
		auto Device = RHIValidation::CreateDevice(std::make_unique<FParallelTestContext>());
		auto& Context = *CastDynamicRHI<FParallelTestContext>(Device.get());
		TGuardValue<FDynamicRHI*> ScopedRHI(GDynamicRHI, Device.get());
		FRHICommandListExecutor Executor(Context);
		auto& Parent = Executor.GetImmediateCommandList();
		Parent.SwitchPipeline(ERHIPipeline::Graphics);
		auto Pass = std::make_shared<FRHIParallelRenderPassInfo>(FRHIRenderPassInfo{}, "Budget");
		FRHICommandList::FChildren Children;
		constexpr uint32 Limit = 4;
		FScopedTranslateBudget Budget(2 * Limit);
		std::vector<std::string> Expected{"BeginRenderPass"};
		uint32 Id = 3;
		for (const uint32 Commands : {1u, Limit - 1, Limit + 1, 1u})
		{
			auto& Child = *Children.emplace_back(std::make_unique<FRHISubCommandList>(Pass));
			for (uint32 Index = 0; Index < Commands; ++Index)
			{
				Child.SetGraphicsPipelineState(*MakeRefCount<FRHIGraphicsPipelineState>());
				Child.Draw({.VertexCount = Id});
				Expected.emplace_back("PipelineState");
				Expected.push_back(std::format("Draw{}", Id));
			}
			Child.FinishRecording();
			ASSERT_EQ(Child.WaitAndGetNumRecordedCommands(), 2 * Commands);
			++Id;
		}
		Parent.InsertParallelRenderPass(Pass, std::move(Children));
		Executor.Submit(ERHISubmitFlags::FlushRHIThread);
		// Each finalized context reports its last draw. Only the first two lists fit together.
		std::ranges::sort(Context.Finalized);
		EXPECT_EQ(Context.Finalized, (std::vector<uint32>{4, 5, 6}));
		Expected.emplace_back("EndRenderPass");
		EXPECT_EQ(Context.Operations, Expected);
	}

	template<typename T>
	constexpr bool ExposesParentRecording =
		requires(T& List) { List.EnqueueLambda([] {}); } ||
		requires(T& List) { List.SwitchPipeline(ERHIPipeline::AsyncCompute); } ||
		requires(T& List) { List.EndRenderPass(); } ||
		requires(T& List, FGraphicsPipelineStateRef PSO) { List.SetGraphicsPipelineState(PSO); } ||
		requires(T& List) { List.SetShaderParameters(nullptr, {}); };

	static_assert(!ExposesParentRecording<FRHIIndependentSubCommandList>);
	static_assert(!std::is_convertible_v<FRHIIndependentSubCommandList&, FRHICommandListBase&>);

	TEST_F(FScheduledCommandListTests, IndependentChildTranslatesBeforeLaterChildFinishesRecording)
	{
		for (int32 Budget : {256, -1})
		{
			FScopedTranslateBudget ScopedBudget(Budget);
			FThreadEvent FirstRetired;
			std::atomic<int> Retired = 0;
			ScopedBudget.Probe.OnListRetired = [&](ERetiredList Role) {
				if (Role == ERetiredList::Child && ++Retired == 1) FirstRetired.Trigger();
			};
			auto Device = RHIValidation::CreateDevice(std::make_unique<FParallelTestContext>());
			auto& Context = *CastDynamicRHI<FParallelTestContext>(Device.get());
			Context.bExpectSecondFinalize = false;
			TGuardValue<FDynamicRHI*> ScopedRHI(GDynamicRHI, Device.get());
			FRHIThread Thread;
			ASSERT_TRUE(Thread.Start());
			FRHICommandListExecutor Executor(Context, Thread);
			auto& Parent = Executor.GetImmediateCommandList();
			Parent.SwitchPipeline(ERHIPipeline::Graphics);
			auto Pass = std::make_shared<FRHIParallelRenderPassInfo>(FRHIRenderPassInfo{}, "EarlyTranslation");
			FRHICommandList::FIndependentChildren Children;
			auto& A = *Children.emplace_back(std::make_unique<FRHIIndependentSubCommandList>(Pass));
			auto& B = *Children.emplace_back(std::make_unique<FRHIIndependentSubCommandList>(Pass));
			auto& C = *Children.emplace_back(std::make_unique<FRHIIndependentSubCommandList>(Pass));
			auto WriterA = A.AcquireWriter();
			auto WriterB = B.AcquireWriter();
			auto WriterC = C.AcquireWriter();
			Parent.InsertIndependentRenderPass(Pass, std::move(Children));
			std::atomic<bool> SuffixExecuted = false;
			Parent.EnqueueLambda([&] { SuffixExecuted = true; });
			auto Fence = Executor.SubmitFence(ERHISubmitFlags::None);
			WriterA.Get().SetGraphicsPipelineState(*MakeRefCount<FRHIGraphicsPipelineState>());
			WriterA.Get().Draw({.VertexCount = 1});
			WriterA.Get().FinishRecording();
			EXPECT_TRUE(Context.FirstEntered.WaitFor(5));
			EXPECT_TRUE(FirstRetired.WaitFor(5));
			EXPECT_EQ(Retired.load(), 1);
			EXPECT_FALSE(Parent.TryGetNumRecordedDrawCommands());
			EXPECT_EQ(Context.ChildAcquisitions.load(), 1u);
			WriterC.Get().SetGraphicsPipelineState(*MakeRefCount<FRHIGraphicsPipelineState>());
			WriterC.Get().Draw({.VertexCount = 3});
			WriterC.Get().FinishRecording();
			FThreadEvent LocalRan;
			auto Local = Tasks::Launch("Test.IndependentRHILocalWork", [&] {
				EXPECT_TRUE(IsInRHIThread());
				EXPECT_FALSE(IsExecutingRHICommands());
				LocalRan.Trigger();
			}, Tasks::ETaskPriority::Default, Tasks::EExtendedTaskPriority::RHIThreadNormalPriLocalQueue);
			EXPECT_TRUE(LocalRan.WaitFor(5));
			FThreadEvent MainRan;
			auto Main = Tasks::Launch("Test.IndependentRHIMainWork", [&] {
				EXPECT_TRUE(IsInRHIThread());
				EXPECT_FALSE(IsExecutingRHICommands());
				MainRan.Trigger();
			}, Tasks::ETaskPriority::Default, Tasks::EExtendedTaskPriority::RHIThreadNormalPri);
			EXPECT_TRUE(MainRan.WaitFor(5));
			EXPECT_FALSE(SuffixExecuted.load());
			Thread.BeginDrain();
			WriterB.Get().SetGraphicsPipelineState(*MakeRefCount<FRHIGraphicsPipelineState>());
			WriterB.Get().Draw({.VertexCount = 2});
			WriterB.Get().FinishRecording();
			Fence.Wait();
			EXPECT_TRUE(SuffixExecuted.load());
			EXPECT_EQ(Retired.load(), 3);
			EXPECT_EQ(Parent.TryGetNumRecordedDrawCommands(), 3u);
			EXPECT_TRUE(Local.Wait());
			EXPECT_TRUE(Main.Wait());
			EXPECT_NE(Context.TranslateThreads[0], Context.ParentThread);
			EXPECT_EQ(Context.ChildAcquisitions.load(), Budget < 0 ? 3u : 1u);
			EXPECT_EQ(Context.Finalized.size(), Budget < 0 ? 3u : 1u);
			EXPECT_EQ(Context.Operations, (std::vector<std::string>{"BeginRenderPass", "PipelineState", "Draw1", "PipelineState", "Draw2", "PipelineState", "Draw3", "EndRenderPass"}));
		}
	}

	TEST_F(FScheduledCommandListTests, CountsPublishBeforeDispatchAndDrawsSurviveSealing)
	{
		FRecordingCommandContext Context;
		FRHICommandListExecutor Executor(Context);
		auto& Parent = Executor.GetImmediateCommandList();
		Parent.SwitchPipeline(ERHIPipeline::Graphics);
		const auto Before = Parent.WaitAndGetNumRecordedCommands();
		auto AddPass = [&] {
			auto Pass = std::make_shared<FRHIParallelRenderPassInfo>(FRHIRenderPassInfo{}, "Counts");
			FRHICommandList::FChildren Children;
			auto* Child = Children.emplace_back(std::make_unique<FRHISubCommandList>(Pass)).get();
			auto Writer = Child->AcquireWriter();
			Parent.InsertParallelRenderPass(Pass, std::move(Children));
			return Writer;
		};
		auto First = AddPass();
		auto Second = AddPass();
		EXPECT_FALSE(Parent.TryGetNumRecordedCommands());
		Second.Get().SetGraphicsPipelineState(*MakeRefCount<FRHIGraphicsPipelineState>());
		Second.Get().Draw({.VertexCount = 2});
		Second.Get().FinishRecording();
		// The second dispatch prerequisite sealed the first pass. Draws still span both.
		EXPECT_EQ(Parent.TryGetNumRecordedCommands(), 4u);
		EXPECT_FALSE(Parent.TryGetNumRecordedDrawCommands());
		First.Get().SetGraphicsPipelineState(*MakeRefCount<FRHIGraphicsPipelineState>());
		First.Get().Draw({.VertexCount = 1});
		First.Get().FinishRecording();
		for (int Index = 0; Index < 2; ++Index)
		{
			EXPECT_EQ(Parent.TryGetNumRecordedCommands(), 4u);
			EXPECT_EQ(Parent.TryGetNumRecordedDrawCommands(), 2u);
			EXPECT_EQ(Parent.WaitAndGetNumRecordedCommands(), 4u);
			EXPECT_EQ(Parent.WaitAndGetNumRecordedDrawCommands(), 2u);
		}
		auto Third = AddPass();
		FRHICommandList Tail;
		Tail.EnqueueLambda([] {});
		Tail.FinishRecording();
		Parent.QueueCommandList(std::move(Tail));
		EXPECT_EQ(Parent.TryGetNumRecordedCommands(), 0u);
		EXPECT_FALSE(Parent.TryGetNumRecordedDrawCommands());
		Third.Get().SetGraphicsPipelineState(*MakeRefCount<FRHIGraphicsPipelineState>());
		Third.Get().Draw({.VertexCount = 3});
		Third.Get().FinishRecording();
		EXPECT_EQ(Parent.TryGetNumRecordedDrawCommands(), 3u);
		Executor.SubmitFence(ERHISubmitFlags::None).Wait();
		EXPECT_EQ(Parent.WaitAndGetNumRecordedDrawCommands(), 3u);
		EXPECT_EQ(Executor.GetStats().RecordedCommandCount, Before + 13);
	}

	TEST_F(FScheduledCommandListTests, RecordingWaitIncludesRestrictedChildrenWithoutWaitingForReplay)
	{
		for (bool LateParent : {false, true})
		{
			SCOPED_TRACE(LateParent);
			FScopedTranslateBudget Budget(-1);
			auto Device = RHIValidation::CreateDevice(std::make_unique<FParallelTestContext>());
			auto& Context = *CastDynamicRHI<FParallelTestContext>(Device.get());
			Context.bExpectSecondFinalize = false;
			TGuardValue<FDynamicRHI*> ScopedRHI(GDynamicRHI, Device.get());
			FRHIThread Thread;
			ASSERT_TRUE(Thread.Start());
			FRHICommandListExecutor Executor(Context, Thread);
			auto& Immediate = Executor.GetImmediateCommandList();
			auto Pass = std::make_shared<FRHIParallelRenderPassInfo>(FRHIRenderPassInfo{}, "ProducerWait");
			FRHICommandList::FIndependentChildren Children;
			auto& A = *Children.emplace_back(std::make_unique<FRHIIndependentSubCommandList>(Pass));
			auto& B = *Children.emplace_back(std::make_unique<FRHIIndependentSubCommandList>(Pass));
			auto& C = *Children.emplace_back(std::make_unique<FRHIIndependentSubCommandList>(Pass));
			auto WriterB = B.AcquireWriter();
			auto WriterC = C.AcquireWriter();
			A.SetGraphicsPipelineState(*MakeRefCount<FRHIGraphicsPipelineState>());
			A.Draw({.VertexCount = 1});
			A.FinishRecording();
			FThreadEvent ReleaseReplay, ReleaseB;
			std::atomic<int> Suffix = 0;
			auto FinishParent = [&](FRHICommandList& Parent) {
				Parent.SwitchPipeline(ERHIPipeline::Graphics);
				Parent.InsertIndependentRenderPass(Pass, std::move(Children));
				Parent.EnqueueLambda([&] {
					EXPECT_TRUE(ReleaseReplay.WaitFor(5));
					++Suffix;
				});
				Parent.FinishRecording();
			};
			Tasks::FTaskEvent Publish("Test.PublishParent");
			if (LateParent)
			{
				auto [Owner, Writer] = FRHICommandList::CreateRecording();
				Tasks::Launch("Test.Parent", [&, Writer = std::move(Writer)] {
					FinishParent(Writer.Get());
				}, Tasks::Prerequisites(Publish));
				Immediate.QueueCommandList(std::move(Owner));
			}
			else
			{
				FRHICommandList Parent;
				FinishParent(Parent);
				Immediate.QueueCommandList(std::move(Parent));
			}

			int Waits = 0;
			Budget.Probe.OnRecordingWait = [&] { ++Waits; ReleaseB.Trigger(); };
			Immediate.ImmediateFlush(EImmediateFlushType::WaitForOutstandingTasksOnly);
			EXPECT_EQ(Waits, 0);
			const auto Open = Immediate.DispatchToRHIThread();
			Publish.Trigger();
			EXPECT_TRUE(Context.FirstEntered.WaitFor(5));
			FThreadEvent Named;
			auto Work = Tasks::Launch("Test.SiblingPending", [&] { Named.Trigger(); },
				Tasks::ETaskPriority::Default, Tasks::EExtendedTaskPriority::RHIThreadNormalPri);
			EXPECT_TRUE(Named.WaitFor(5));
			EXPECT_TRUE(Work.Wait(5));
			WriterC.Get().SetGraphicsPipelineState(*MakeRefCount<FRHIGraphicsPipelineState>());
			WriterC.Get().Draw({.VertexCount = 3});
			WriterC.Get().FinishRecording();
			std::atomic<bool> Recorded = false;
			std::jthread Producer([&] {
				EXPECT_TRUE(ReleaseB.WaitFor(5));
				WriterB.Get().SetGraphicsPipelineState(*MakeRefCount<FRHIGraphicsPipelineState>());
				WriterB.Get().Draw({.VertexCount = 2});
				Recorded = true;
				WriterB.Get().FinishRecording();
			});
			Immediate.ImmediateFlush(EImmediateFlushType::WaitForOutstandingTasksOnly);
			EXPECT_TRUE(Recorded.load());
			EXPECT_EQ(Waits, 1);
			ReleaseB.Trigger();
			Producer.join();
			Immediate.ImmediateFlush(EImmediateFlushType::WaitForOutstandingTasksOnly);
			EXPECT_EQ(Waits, 1);
			EXPECT_FALSE(Open.IsCompleted());
			EXPECT_EQ(Suffix.load(), 0);
			ReleaseReplay.Trigger();
			Executor.CreateFence().Wait();
			EXPECT_TRUE(Open.IsCompleted());
			EXPECT_EQ(Suffix.load(), 1);
			EXPECT_EQ(Context.Operations, (std::vector<std::string>{"BeginRenderPass", "PipelineState", "Draw1", "PipelineState", "Draw2", "PipelineState", "Draw3", "EndRenderPass"}));
		}
	}

	TEST_F(FScheduledCommandListTests, PendingChildPublishesAfterSubmitAndParentSuffixWaits)
	{
		FScopedTranslateBudget Budget(-1);
		for (bool LateSerial : {false, true})
		{
			int Released = 0;
			Budget.Probe.OnListRetired = [&](ERetiredList Role) { if (Role == ERetiredList::Prefix) ++Released; };
			auto Device = RHIValidation::CreateDevice(std::make_unique<FParallelTestContext>());
			auto& Context = *CastDynamicRHI<FParallelTestContext>(Device.get());
			TGuardValue<FDynamicRHI*> ScopedRHI(GDynamicRHI, Device.get());
			FRHIThread Thread;
			ASSERT_TRUE(Thread.Start());
			FRHICommandListExecutor Executor(Context, Thread);
			auto& Parent = Executor.GetImmediateCommandList();
			Parent.SwitchPipeline(ERHIPipeline::Graphics);
			auto Pass = std::make_shared<FRHIParallelRenderPassInfo>(FRHIRenderPassInfo{}, "Pending");
			Tasks::FTaskEvent AllowRecording("Test.SecondChild");
			Context.bExpectSecondFinalize = !LateSerial;
			FRHICommandList::FChildren Children;
			auto& First = *Children.emplace_back(std::make_unique<FRHISubCommandList>(Pass));
			First.SetGraphicsPipelineState(*MakeRefCount<FRHIGraphicsPipelineState>());
			First.Draw({.VertexCount = 1});
			First.FinishRecording();
			auto& Second = *Children.emplace_back(std::make_unique<FRHISubCommandList>(Pass));
			bool SerialCommand = false;
			auto SecondDone = Tasks::Launch("Test.RecordSecond", [&, Writer = Second.AcquireWriter()] {
				auto& Recorder = Writer.Get();
				Recorder.SetGraphicsPipelineState(*MakeRefCount<FRHIGraphicsPipelineState>());
				Recorder.Draw({.VertexCount = 2});
				if (LateSerial) Recorder.EnqueueLambda([&] { SerialCommand = true; });
				Recorder.FinishRecording();
			}, Tasks::Prerequisites(AllowRecording));
			Parent.InsertParallelRenderPass(Pass, std::move(Children));
			bool Suffix = false;
			Parent.EnqueueLambda([&] {
				EXPECT_EQ(Context.Operations, (std::vector<std::string>{"BeginRenderPass", "PipelineState", "Draw1", "PipelineState", "Draw2", "EndRenderPass"}));
				Suffix = true;
			});
			auto Fence = Executor.SubmitFence(ERHISubmitFlags::None);
			AllowRecording.Trigger();
			Parent.ImmediateFlush(EImmediateFlushType::WaitForOutstandingTasksOnly);
			EXPECT_TRUE(SecondDone.Wait());
			Fence.Wait();
			EXPECT_TRUE(Suffix);
			EXPECT_EQ(Released, 1);
			EXPECT_EQ(Parent.WaitAndGetNumRecordedDrawCommands(), 2u);
			EXPECT_EQ(SerialCommand, LateSerial);
			const auto Stats = Executor.GetStats();
			EXPECT_EQ(Stats.PendingPayloadBytes, 0u);
			EXPECT_EQ(Stats.PeakQueuePayloadBytes, Stats.RecordedPayloadBytes);
			EXPECT_EQ(Context.ParallelBegins, LateSerial ? 0u : 1u);
			if (!LateSerial) EXPECT_EQ(Context.Finalized, (std::vector<uint32>{2, 1}));
		}
	}

	TEST_F(FScheduledCommandListTests, SerialListsAndReversedChildChainsShareOneOrderedSubmission)
	{
		FScopedTranslateBudget Budget(-1);
		for (bool bThreaded : {false, true})
		{
			auto Device = RHIValidation::CreateDevice(std::make_unique<FParallelTestContext>());
			auto& Context = *CastDynamicRHI<FParallelTestContext>(Device.get());
			TGuardValue<FDynamicRHI*> ScopedRHI(GDynamicRHI, Device.get());
			FRHIThread Thread;
			FRHICommandListExecutor Executor(Context);
			if (bThreaded)
			{
				ASSERT_TRUE(Thread.Start());
				Executor.SetThreadedMode(Thread);
			}
			auto& Parent = Executor.GetImmediateCommandList();
			auto QueuePrimary = [&] {
				FRHICommandList List;
				List.EnqueueLambda([&] { Context.Operations.emplace_back("Primary"); });
				List.SwitchPipeline(ERHIPipeline::Graphics);
				List.FinishRecording();
				Parent.QueueCommandList(std::move(List));
			};
			FRHICommandList CPU;
			CPU.EnqueueLambda([&] { Context.Operations.emplace_back("CPU"); });
			CPU.FinishRecording();
			Parent.QueueCommandList(std::move(CPU));
			QueuePrimary();
#if ENABLE_RHI_VALIDATION
			auto History = MakeRefCount<FTestBuffer>(16);
			Context.ChildHistory = History.GetReference();
#endif
			RecordTwoChildDraws(Parent);
			QueuePrimary();
			Parent.EnqueueLambda([&] { Context.Operations.emplace_back("Suffix"); });
			auto Fence = Executor.SubmitFence(ERHISubmitFlags::SubmitToGPU);
			Fence.Wait();
			EXPECT_EQ(Context.ParallelBegins, 1u);
			EXPECT_NE(Context.TranslateThreads[0], Context.TranslateThreads[1]);
			EXPECT_EQ(Context.Finalized, (std::vector<uint32>{2, 1}));
#if ENABLE_RHI_VALIDATION
			if (RHIValidation::IsEnabled())
			{
				EXPECT_TRUE(RHIValidation::FResourceIdentity(History, 0, 16).Validate(
					ERHIAccess::TransferWrite, ERHIPipeline::Graphics));
				EXPECT_EQ(History->GetRefCount(), 1u);
			}
#endif
			EXPECT_EQ(Context.Operations, (std::vector<std::string>{
				"CPU", "Primary", "BeginRenderPass", "PipelineState", "Draw1", "PipelineState", "Draw2", "EndRenderPass",
				"Primary", "Suffix", "SubmitToGPU"}));
		}
	}

	TEST_F(FScheduledCommandListTests, ChildCloseGatesParentAndLaterSubmissionsWithoutBlockingRHITasks)
	{
		struct FContext final : FParallelTestContext
		{
			FThreadEvent Closing, Release;
			std::atomic<int> Released = 0, ChildrenRetired = 0;
			auto RHIGetParallelCommandContext(const FRHIParallelRenderPassState& Pass) noexcept -> FRecordingContext override
			{
				EXPECT_EQ(Released.load(), 1);
				return FParallelTestContext::RHIGetParallelCommandContext(Pass);
			}
			auto RHIFinalizeContexts(FRHIFinalizeContextsArgs&& Args) noexcept -> FRHIFinalizeContextsResult override
			{
				EXPECT_TRUE(IsInWorkerThread());
				EXPECT_EQ(ChildrenRetired.load(), 2);
				Closing.Trigger();
				EXPECT_TRUE(Release.WaitFor(5));
				return FParallelTestContext::RHIFinalizeContexts(std::move(Args));
			}
		};
		auto Device = RHIValidation::CreateDevice(std::make_unique<FContext>());
		auto& Context = *CastDynamicRHI<FContext>(Device.get());
		TGuardValue<FDynamicRHI*> Active(GDynamicRHI, Device.get());
		FScopedTranslateBudget Budget(0);
		Budget.Probe.OnListRetired = [&](ERetiredList Role) {
			if (Role == ERetiredList::Prefix) ++Context.Released;
			if (Role == ERetiredList::Child) ++Context.ChildrenRetired;
		};
		Context.bExpectSecondFinalize = false;
		FRHIThread Thread;
		ASSERT_TRUE(Thread.Start());
		FRHICommandListExecutor Executor(Context, Thread);
		auto& Parent = Executor.GetImmediateCommandList();
		RecordTwoChildDraws(Parent);
		Parent.EnqueueLambda([&] { Context.Operations.emplace_back("Suffix"); });
		auto First = Executor.SubmitFence(ERHISubmitFlags::SubmitToGPU);
		Parent.EnqueueLambda([&] { Context.Operations.emplace_back("Later"); });
		auto Later = Executor.SubmitFence(ERHISubmitFlags::None);
		EXPECT_TRUE(Context.Closing.WaitFor(5));
		EXPECT_EQ(Context.Released.load(), 1);
		FThreadEvent Available;
		auto Independent = Tasks::Launch("Test.RHIAvailableDuringChildClose", [&] {
			EXPECT_TRUE(IsInRHIThread());
			EXPECT_FALSE(IsExecutingRHICommands());
			EXPECT_EQ(Context.Operations, (std::vector<std::string>{"BeginRenderPass"}));
			Available.Trigger();
		}, Tasks::ETaskPriority::Default, Tasks::EExtendedTaskPriority::RHIThreadNormalPri);
		EXPECT_TRUE(Available.WaitFor(5));
		EXPECT_FALSE(First.IsComplete());
		EXPECT_FALSE(Later.IsComplete());
		Context.Release.Trigger();
		Later.Wait();
		EXPECT_TRUE(Independent.Wait());
		EXPECT_TRUE(First.IsComplete());
		EXPECT_EQ(Context.Operations, (std::vector<std::string>{"BeginRenderPass", "PipelineState", "Draw1", "PipelineState", "Draw2",
			"EndRenderPass", "Suffix", "SubmitToGPU", "Later"}));
	}

	TEST_F(FScheduledCommandListTests, AttachedListsResumeFiniteParentAcrossParallelAndInlinePasses)
	{
		for (int32 Budget : {0, -1})
		{
			FScopedTranslateBudget ScopedBudget(Budget);
			auto Device = RHIValidation::CreateDevice(std::make_unique<FParallelTestContext>());
			auto& Context = *CastDynamicRHI<FParallelTestContext>(Device.get());
			Context.bExpectSecondFinalize = false;
			TGuardValue<FDynamicRHI*> Active(GDynamicRHI, Device.get());
			FRHICommandListExecutor Executor(Context);
			FRHICommandList Parent;
			Parent.BeginGPUSubmission({});
			RecordTwoChildDraws(Parent);
			Parent.BeginRenderPass({}, "Inline");
			for (uint32 Id : {3u, 4u})
			{
				FRHICommandList::FChildren Children;
				auto& Child = *Children.emplace_back(std::make_unique<FRHISubCommandList>(Parent.GetActiveRenderPass()));
				Child.SetGraphicsPipelineState(*MakeRefCount<FRHIGraphicsPipelineState>());
				Child.Draw({.VertexCount = Id});
				Child.FinishRecording();
				Parent.ExecuteRenderPassChildren(std::move(Children));
			}
			Parent.SetGraphicsPipelineState(*MakeRefCount<FRHIGraphicsPipelineState>());
			Parent.Draw({.VertexCount = 5});
			Parent.EndRenderPass();
			RecordTwoChildDraws(Parent);
			Parent.EndGPUSubmission();
			Parent.FinishRecording();
			EXPECT_EQ(Parent.WaitAndGetNumRecordedDrawCommands(), 7u);
			const auto Commands = Parent.WaitAndGetNumRecordedCommands();
			Executor.GetImmediateCommandList().QueueCommandList(std::move(Parent));
			Executor.Submit(ERHISubmitFlags::SubmitToGPU);
			EXPECT_EQ(Executor.GetStats().RecordedCommandCount, Commands);
			EXPECT_EQ(Context.ParallelBegins, 2u);
			EXPECT_EQ(Context.ChildAcquisitions.load(), Budget < 0 ? 4u : 2u);
			EXPECT_EQ(Context.Operations, (std::vector<std::string>{
				"BeginSubmission", "BeginRenderPass", "PipelineState", "Draw1", "PipelineState", "Draw2", "EndRenderPass",
				"BeginRenderPass", "PipelineState", "Draw3", "PipelineState", "Draw4", "PipelineState", "Draw5", "EndRenderPass",
				"BeginRenderPass", "PipelineState", "Draw1", "PipelineState", "Draw2", "EndRenderPass", "EndSubmission", "SubmitToGPU"}));
		}
	}

	TEST_F(FScheduledCommandListTests, SplitParentsKeepTheirSubmissionEncoderAndReleaseItAtEnd)
	{
		struct FDefaultContext final : FRecordingCommandContext
		{
			auto RHIGetQueueContext(FRHIQueueId) -> IRHICommandContext* override
			{
				++Selections;
				return SecondaryQueue;
			}
			int Selections = 0;
		};
		struct FSubmission final : FParallelTestContext
		{
			int Released = 0;
			std::vector<int> ReleasedAtDraw;
			auto RHIDraw(const FRHIDrawArguments& Args) -> void override
			{
				ReleasedAtDraw.push_back(Released);
				FRecordingCommandContext::RHIDraw(Args);
			}
		};
		size_t ImmediateBytes = 0;
		for (bool Finite : {false, true})
		{
			SCOPED_TRACE(Finite);
			FDefaultContext Default;
			auto Device = RHIValidation::CreateDevice(std::make_unique<FSubmission>());
			auto& Submission = *CastDynamicRHI<FSubmission>(Device.get());
			FScopedTranslateBudget Budget(0);
			Budget.Probe.OnListRetired = [&](ERetiredList Role) { if (Role == ERetiredList::Prefix) ++Submission.Released; };
			Submission.bExpectSecondFinalize = false;
			Default.SecondaryQueue = &Submission;
			TGuardValue<FDynamicRHI*> Active(GDynamicRHI, Device.get());
			FRHICommandListExecutor Executor(Default);
			auto& Immediate = Executor.GetImmediateCommandList();
			FRHICommandList List;
			FRHICommandList& Parent = Finite ? List : Immediate;
			Parent.BeginGPUSubmission({});
			Parent.SwitchPipeline(ERHIPipeline::Graphics);
			auto Pass = std::make_shared<FRHIParallelRenderPassInfo>(FRHIRenderPassInfo{}, "Repeated");
			auto Insert = [&](uint32 Count) {
				FRHICommandList::FChildren Children;
				for (uint32 Id = 1; Id <= Count; ++Id)
				{
					auto& Child = *Children.emplace_back(std::make_unique<FRHISubCommandList>(Pass));
					Child.SetGraphicsPipelineState(*MakeRefCount<FRHIGraphicsPipelineState>());
					Child.Draw({.VertexCount = Id});
					Child.FinishRecording();
				}
				Parent.InsertParallelRenderPass(Pass, std::move(Children));
			};
			Insert(2);
			Insert(0);
			Insert(1);
			Parent.BeginRenderPass({}, "Open");
			for (uint32 Id : {3u, 4u})
			{
				FRHICommandList::FChildren Children;
				auto& Child = *Children.emplace_back(std::make_unique<FRHISubCommandList>(Parent.GetActiveRenderPass()));
				Child.SetGraphicsPipelineState(*MakeRefCount<FRHIGraphicsPipelineState>());
				Child.Draw({.VertexCount = Id});
				Child.FinishRecording();
				Parent.ExecuteRenderPassChildren(std::move(Children));
			}
			Parent.SetGraphicsPipelineState(*MakeRefCount<FRHIGraphicsPipelineState>());
			Parent.Draw({.VertexCount = 5});
			Parent.EndRenderPass();
			Parent.SetViewport(6, 0, 0, 16, 16, 1);
			Parent.EndGPUSubmission();
			const auto Commands = Parent.WaitAndGetNumRecordedCommands();
			if (Finite)
			{
				List.FinishRecording();
				Immediate.QueueCommandList(std::move(List));
			}
			const auto Bytes = Executor.GetStats().PendingPayloadBytes;
			Executor.SubmitFence(ERHISubmitFlags::None).Wait();
			EXPECT_EQ(Executor.GetStats().RecordedCommandCount, Commands);
			EXPECT_EQ(Submission.Released, 5);
			EXPECT_EQ(Submission.ReleasedAtDraw, (std::vector<int>{3, 4, 5, 5}));
			if (Finite)
			{
				EXPECT_EQ(Bytes, ImmediateBytes);
				EXPECT_EQ(Executor.GetStats().RecordedPayloadBytes, Bytes);
			}
			else ImmediateBytes = Executor.GetStats().RecordedPayloadBytes;
			Immediate.SwitchPipeline(ERHIPipeline::Graphics);
			Immediate.SetViewport(7, 0, 0, 16, 16, 1);
			Executor.SubmitFence(ERHISubmitFlags::None).Wait();
			EXPECT_EQ(Default.Selections, 1);
			EXPECT_EQ(Default.Operations, (std::vector<std::string>{"Viewport7"}));
			EXPECT_EQ(Submission.ParallelBegins, 1u);
			EXPECT_EQ(Submission.Operations, (std::vector<std::string>{
				"BeginSubmission", "BeginRenderPass", "PipelineState", "Draw1", "PipelineState", "Draw2", "EndRenderPass",
				"BeginRenderPass", "EndRenderPass", "BeginRenderPass", "PipelineState", "Draw1", "EndRenderPass",
				"BeginRenderPass", "PipelineState", "Draw3", "PipelineState", "Draw4", "PipelineState", "Draw5", "EndRenderPass", "Viewport6", "EndSubmission"}));
		}
	}

	TEST_F(FScheduledCommandListTests, UnsupportedContextReplaysEligibleChildrenOnParent)
	{
		FRecordingCommandContext Context;
		FRHICommandListExecutor Executor(Context);
		RecordTwoChildDraws(Executor.GetImmediateCommandList());
		Executor.Submit(ERHISubmitFlags::None);
		EXPECT_EQ(Context.Operations, (std::vector<std::string>{"BeginRenderPass", "PipelineState", "Draw1", "PipelineState", "Draw2", "EndRenderPass"}));
	}

	TEST_F(FScheduledCommandListTests, ChildLambdaKeepsTheEntirePassOnSerialReplay)
	{
		auto Device = RHIValidation::CreateDevice(std::make_unique<FParallelTestContext>());
		auto& Context = *CastDynamicRHI<FParallelTestContext>(Device.get());
		TGuardValue<FDynamicRHI*> ScopedRHI(GDynamicRHI, Device.get());
		FRHICommandListExecutor Executor(Context);
		bool bExecuted = false;
		RecordTwoChildDraws(Executor.GetImmediateCommandList(), &bExecuted);
		Executor.Submit(ERHISubmitFlags::None);
		EXPECT_TRUE(bExecuted);
		EXPECT_EQ(Context.ParallelBegins, 0u);
		EXPECT_EQ(Context.Operations, (std::vector<std::string>{"BeginRenderPass", "PipelineState", "Draw1", "PipelineState", "Draw2", "EndRenderPass"}));
	}

	TEST(FRHICommandListTests, AbandonedParallelPassReleasesAttachmentsAndChildrenWithoutReplay)
	{
		auto Texture = MakeRefCount<FRHITexture>();
		FRHIRenderPassInfo Info;
		Info.ColorRenderTargets[0] = Texture.GetReference();
		std::weak_ptr<const FRHIParallelRenderPassInfo> Lifetime;
		int Destroyed = 0;
		bool bExecuted = false;
		{
			FRHICommandList Parent;
			Parent.SwitchPipeline(ERHIPipeline::Graphics);
			auto Pass = std::make_shared<FRHIParallelRenderPassInfo>(Info, "Abandoned");
			Lifetime = Pass;
			FRHICommandList::FChildren Children;
			auto& Child = *Children.emplace_back(std::make_unique<FRHISubCommandList>(Pass));
			Child.EnqueueLambda([Owned = std::unique_ptr<int, FCountedDelete>(new int(1), FCountedDelete{&Destroyed}),
				&bExecuted] { bExecuted = true; }, sizeof(int));
			Child.FinishRecording();
			Parent.InsertParallelRenderPass(std::move(Pass), std::move(Children));
			EXPECT_FALSE(Lifetime.expired());
			EXPECT_GT(Texture->GetRefCount(), 1u);
			EXPECT_EQ(Destroyed, 0);
		}
		EXPECT_TRUE(Lifetime.expired());
		EXPECT_EQ(Texture->GetRefCount(), 1u);
		EXPECT_EQ(Destroyed, 1);
		EXPECT_FALSE(bExecuted);
	}

	TEST_F(FScheduledCommandListTests, AbandonedPendingPassDrainsItsRecordingBeforeDestroyingChildStorage)
	{
		Tasks::FTaskEvent AllowRecording("Test.AllowAbandonedRecording");
		auto Parent = std::make_unique<FRHICommandList>();
		Parent->SwitchPipeline(ERHIPipeline::Graphics);
		auto Pass = std::make_shared<FRHIParallelRenderPassInfo>(FRHIRenderPassInfo{}, "AbandonedPending");
		FRHICommandList::FChildren Children;
		auto& Child = *Children.emplace_back(std::make_unique<FRHISubCommandList>(Pass));
		int Destroyed = 0;
		auto Done = Tasks::Launch("Test.AbandonedRecording", [&, Writer = Child.AcquireWriter()] {
			auto& Recorder = Writer.Get();
			Recorder.EnqueueLambda([Owner = std::unique_ptr<int, FCountedDelete>(new int(1), {&Destroyed})] { ADD_FAILURE(); }, sizeof(int));
			Recorder.FinishRecording();
		}, Tasks::Prerequisites(AllowRecording));
		Parent->InsertParallelRenderPass(Pass, std::move(Children));
		FThreadEvent Dropping;
		std::thread Discard([&] { Dropping.Trigger(); Parent.reset(); });
		EXPECT_TRUE(Dropping.WaitFor(5));
		AllowRecording.Trigger();
		Discard.join();
		EXPECT_TRUE(Done.Wait(5));
		EXPECT_EQ(Destroyed, 1);
	}

	TEST(FRHICommandListTests, EmptyParallelPassStillExecutesItsAttachmentOperations)
	{
		FRecordingCommandContext Context;
		FRHICommandListExecutor Executor(Context);
		auto& Parent = Executor.GetImmediateCommandList();
		Parent.SwitchPipeline(ERHIPipeline::Graphics);
		Parent.InsertParallelRenderPass(std::make_shared<FRHIParallelRenderPassInfo>(FRHIRenderPassInfo{}, "Empty"), {});
		Executor.Submit(ERHISubmitFlags::None);
		EXPECT_EQ(Context.Operations, (std::vector<std::string>{"BeginRenderPass", "EndRenderPass"}));
	}

	TEST(FRHICommandListTests, SubCommandListsCannotBeSubmittedIndependently)
	{
		FRHICommandList Parent;
		Parent.SwitchPipeline(ERHIPipeline::Graphics);
		Parent.BeginRenderPass({}, "Parent");
		FRHISubCommandList Child(Parent.GetActiveRenderPass());
		Child.FinishRecording();
		FRHICommandListExecutor Executor;
		EXPECT_DEATH(Executor.GetImmediateCommandList().QueueCommandList(std::move(Child)), "Command list is not finished or is a render-pass child");
		Parent.EndRenderPass();
	}

	TEST(FRHICommandListTests, SubCommandListsRejectWrongPass)
	{
		FRHICommandList Parent;
		Parent.SwitchPipeline(ERHIPipeline::Graphics);
		auto Pass = std::make_shared<FRHIParallelRenderPassInfo>(FRHIRenderPassInfo{}, "First");
		auto Other = std::make_shared<FRHIParallelRenderPassInfo>(FRHIRenderPassInfo{}, "Other");
		FRHICommandList::FChildren Children;
		auto& Child = *Children.emplace_back(std::make_unique<FRHISubCommandList>(Pass));
		Child.FinishRecording();
		EXPECT_DEATH(Parent.InsertParallelRenderPass(Other, std::move(Children)), "ActiveRenderPass");
	}

	TEST(FRHICommandListTests, SmallCommandsReplayAcrossStorageBlocks)
	{
		struct FStep
		{
			size_t* Counter;
			void operator()() const { ++*Counter; }
		};
		FRHICommandListExecutor Executor;
		auto& Commands = Executor.GetImmediateCommandList();
		size_t Counts[1024]{};
		for (auto& Count : Counts) Commands.EnqueueLambda(FStep{&Count});
		EXPECT_EQ(Commands.WaitAndGetNumRecordedCommands(), std::size(Counts));
		Executor.Submit(ERHISubmitFlags::None);
		for (auto Count : Counts) EXPECT_EQ(Count, 1u);
		EXPECT_EQ(Executor.GetStats().RecordedPayloadBytes, sizeof(FStep) * std::size(Counts));
	}

	TEST_F(FScheduledCommandListTests, ExecuteAndDestructReleasesCapturesBeforeNextCommand)
	{
		ForEachReplayMode([](FRHICommandListExecutor& Executor, FRecordingCommandContext& Context, bool) {
			Context.bRetainGPUStorage = true;
			auto& Commands = Executor.GetImmediateCommandList();
			auto Buffer = MakeRefCount<FTestBuffer>(16);
			Commands.SwitchPipeline(ERHIPipeline::Graphics);
			Commands.BindVertexBuffer(0, Buffer, 0);
			Commands.BindVertexBuffer(0, nullptr, 0);
			int Releases = 0;
			Commands.EnqueueLambda([Owned = std::unique_ptr<int, FCountedDelete>(new int(7), {&Releases})]
			{
				EXPECT_EQ(*Owned, 7);
			}, sizeof(int));
			Commands.EnqueueLambda([&]
			{
				EXPECT_EQ(Releases, 1);
				EXPECT_EQ(Buffer->GetRefCount(), 2u);
			});
			Executor.Submit(ERHISubmitFlags::FlushRHIThread);
			EXPECT_EQ(Releases, 1);
			EXPECT_EQ(Buffer->GetRefCount(), 2u);
			Context.GPUStorage.clear();
			EXPECT_EQ(Buffer->GetRefCount(), 1u);
		});
	}

	TEST(FRHICommandListTests, AlignedCommandsRetireOnceOnReplayAndDiscard)
	{
		struct alignas(std::max_align_t) FCommand
		{
			int& Calls;
			int& Releases;
			int Index;

			FCommand(int& InCalls, int& InReleases, int InIndex)
				: Calls(InCalls), Releases(InReleases), Index(InIndex) {}
			FCommand(FCommand&& Other) noexcept
				: Calls(Other.Calls), Releases(Other.Releases), Index(std::exchange(Other.Index, -1)) {}
			~FCommand() { if (Index >= 0) ++Releases; }
			void operator()() const
			{
				EXPECT_EQ(reinterpret_cast<uintptr_t>(this) % alignof(FCommand), 0u);
				EXPECT_EQ(Calls++, Index);
			}
		};

		enum class EPath { Replay, Discard };
		for (auto Path : {EPath::Replay, EPath::Discard})
		{
			int Calls = 0;
			int Releases[2]{};
			{
				FRHICommandListExecutor Executor;
				auto& Commands = Executor.GetImmediateCommandList();
				Commands.EnqueueLambda([] {});
				Commands.EnqueueLambda(FCommand(Calls, Releases[0], 0), 0);
				Commands.EnqueueLambda(FCommand(Calls, Releases[1], 1), 0);
				if (Path == EPath::Replay)
				{
					Executor.Submit(ERHISubmitFlags::None);
				}
			}
			EXPECT_EQ(Calls, Path == EPath::Replay ? 2 : 0);
			EXPECT_EQ(Releases[0], 1);
			EXPECT_EQ(Releases[1], 1);
		}
	}

	TEST(FRHICommandListTests, OwnedCallableSurvivesCreatingScope)
	{
		FRHICommandListExecutor Executor;
		FByteBuffer Replayed;
		{
			FByteBuffer Owned = MakeByteVector({1, 2, 3, 4});
			const size_t OwnedPayloadBytes = Owned.capacity();
			auto Callable = [Owned = std::move(Owned), &Replayed]() { Replayed = Owned; };
			Executor.GetImmediateCommandList().EnqueueLambda(
				std::move(Callable), OwnedPayloadBytes);
		}
		EXPECT_TRUE(Replayed.empty());

		Executor.Submit(ERHISubmitFlags::None);

		EXPECT_EQ(Replayed, MakeByteVector({1, 2, 3, 4}));
	}

	TEST(FRHICommandListTests, BatchRetainsResourcesUntilReplayCompletes)
	{
		FRHICommandListExecutor Executor;
		bool bDestroyed = false;
		bool bObservedDuringReplay = false;
		TRefCountPtr<FTrackedRHIResource> Resource =
			MakeRefCount<FTrackedRHIResource>(bDestroyed);
		Executor.GetImmediateCommandList().EnqueueLambda(
			[Owned = Resource, &bObservedDuringReplay]() {
				bObservedDuringReplay = Owned.GetReference() != nullptr;
			}, 0);
		Resource = nullptr;

		EXPECT_FALSE(bDestroyed);
		Executor.Submit(ERHISubmitFlags::SubmitToGPU | ERHISubmitFlags::DeleteResources);

		EXPECT_TRUE(bObservedDuringReplay);
		EXPECT_TRUE(bDestroyed);
	}

	TEST(FRHICommandListTests, DeletionCloseHandsOffBeforeDroppingReplayReferences)
	{
		FRecordingCommandContext Context;
		Context.bRetainGPUStorage = true;
		FRHICommandListExecutor Executor(Context);
		bool bDestroyed = false;
		Context.ResourceDestroyed = &bDestroyed;
		auto Resource = MakeRefCount<FTrackedRHIResource>(bDestroyed);
		Executor.GetImmediateCommandList().EnqueueLambda([Owned = Resource] {}, 0);
		auto Buffer = MakeRefCount<FTestBuffer>(16);
		Executor.GetImmediateCommandList().SwitchPipeline(ERHIPipeline::Graphics);
		Executor.GetImmediateCommandList().BindVertexBuffer(0, Buffer, 0);
		Executor.GetImmediateCommandList().BindVertexBuffer(0, nullptr, 0);
		Resource = nullptr;
		Executor.Submit(ERHISubmitFlags::SubmitToGPU | ERHISubmitFlags::DeleteResources);
		EXPECT_EQ(Executor.GetCompletedSerial(), Executor.GetLastSubmittedSerial());
		EXPECT_TRUE(Context.ObservedResourceAliveAtSubmit);
		EXPECT_TRUE(bDestroyed);
		EXPECT_EQ(Buffer->GetRefCount(), 2u);
		ASSERT_EQ(Context.GPUStorage.size(), 1u);
		Context.GPUStorage.clear();
		EXPECT_EQ(Buffer->GetRefCount(), 1u);
	}

	TEST(FRHICommandListTests, FinalReleasePermanentlyClosesResourceLifetime)
	{
		bool bDestroyed = false;
		auto* Resource = new FTrackedRHIResource(bDestroyed);
		EXPECT_EQ(Resource->AddRef(), 1u);
		EXPECT_EQ(Resource->Release(), 0u);
		EXPECT_EQ(Resource->GetRefCount(), 0u);

		EXPECT_DEATH_IF_SUPPORTED(Resource->AddRef(), "");
		RHIFlushDeferredResources();

		EXPECT_TRUE(bDestroyed);
		EXPECT_EQ(FRHIResource::GetNumPendingDeletes(), 0u);
	}

	TEST(FRHICommandListTests, RejectsQueueBeforeFinishAndDoubleAdmission)
	{
		FRHICommandListExecutor Executor;
		FRHICommandList CommandList;

		EXPECT_DEATH(Executor.GetImmediateCommandList().QueueCommandList(
			std::move(CommandList)), "Command list is not finished or is a render-pass child");
		CommandList.FinishRecording();
		Executor.GetImmediateCommandList().QueueCommandList(
			std::move(CommandList));
		EXPECT_DEATH(Executor.GetImmediateCommandList().QueueCommandList(
			std::move(CommandList)), "Command list is not finished or is a render-pass child");
	}

	TEST(FRHICommandListTests, FinishedListsMoveWithoutCopyingTheirCommands)
	{
		FRHICommandListExecutor Executor;
		bool bExecuted = false;
		FRHICommandList Source;
		Source.EnqueueLambda([&bExecuted]() { bExecuted = true; });
		Source.FinishRecording();

		FRHICommandList Destination(std::move(Source));
		EXPECT_FALSE(Source.IsRecording());
		EXPECT_TRUE(Destination.IsFinished());
		Executor.GetImmediateCommandList().QueueCommandList(
			std::move(Destination));
		EXPECT_FALSE(Destination.IsFinished());
		EXPECT_EQ(Destination.WaitAndGetNumRecordedCommands(), 0u);
		Executor.Submit(ERHISubmitFlags::None);

		EXPECT_TRUE(bExecuted);
	}

	TEST(FRHICommandListTests, DestroysOwnedCommandsOnceAfterReplay)
	{
		FRHICommandListExecutor Executor;
		int DestructionCount = 0;
		Executor.GetImmediateCommandList().EnqueueLambda(
			[Owned = std::unique_ptr<int, FCountedDelete>(
				new int(1), FCountedDelete{&DestructionCount})]() {},
			sizeof(int));

		Executor.Submit(ERHISubmitFlags::None);

		EXPECT_EQ(DestructionCount, 1);
	}

	TEST(FRHICommandListTests, AbandonedListReleasesOwnedCommandsOnce)
	{
		int DestructionCount = 0;
		{
			FRHICommandList Abandoned;
			Abandoned.EnqueueLambda(
				[Owned = std::unique_ptr<int, FCountedDelete>(
					new int(1), FCountedDelete{&DestructionCount})]() {},
				sizeof(int));
			EXPECT_EQ(DestructionCount, 0);
		}

		EXPECT_EQ(DestructionCount, 1);
	}

	TEST(FRHICommandListTests, FenceTargetsTheLatestCompletedSubmission)
	{
		FRHICommandListExecutor Executor;
		Executor.GetImmediateCommandList().EnqueueLambda([]() {});
		const auto Completion = Executor.Submit(ERHISubmitFlags::None);
		const FRHICommandListFence Fence = Executor.CreateFence();

		EXPECT_TRUE(Completion.IsCompleted());
		EXPECT_TRUE(Fence.IsComplete());
		Fence.Wait();
	}

	TEST(FRHICommandListTests, FlushTypesDistinguishProducerDispatchAndCompletionWait)
	{
		FRecordingCommandContext Context;
		FRHICommandListExecutor Executor(Context);
		FRHICommandListImmediate& Immediate = Executor.GetImmediateCommandList();
		bool bExecuted = false;
		FRHICommandList Queued;
		Queued.EnqueueLambda([&bExecuted]() { bExecuted = true; });
		Queued.FinishRecording();
		Immediate.QueueCommandList(std::move(Queued));

		Immediate.ImmediateFlush(EImmediateFlushType::WaitForOutstandingTasksOnly);
		EXPECT_FALSE(bExecuted);
		EXPECT_EQ(Executor.GetLastSubmittedSerial(), 0u);
		EXPECT_EQ(Executor.GetStats().WaitCount, 0u);

		const auto Open = Immediate.DispatchToRHIThread();
		EXPECT_TRUE(bExecuted);
		bool bTail = false;
		Immediate.EnqueueLambda([&] { bTail = true; });
		Immediate.ImmediateFlush(EImmediateFlushType::WaitForOutstandingTasksOnly);
		EXPECT_FALSE(bTail);
		EXPECT_FALSE(Open.IsCompleted());
		EXPECT_EQ(Executor.GetLastSubmittedSerial(), 0u);
		EXPECT_TRUE(Context.Operations.empty());

		Immediate.ImmediateFlush(EImmediateFlushType::DispatchToRHIThread);
		EXPECT_TRUE(bTail);
		EXPECT_TRUE(Open.IsCompleted());
		EXPECT_EQ(Context.Operations, (std::vector<std::string>{"SubmitToGPU"}));
		EXPECT_EQ(Executor.GetLastSubmittedSerial(), 1u);
		EXPECT_EQ(Executor.GetStats().WaitCount, 0u);

		Immediate.EnqueueLambda([]() {});
		Immediate.ImmediateFlush(EImmediateFlushType::FlushRHIThread);
		EXPECT_EQ(Executor.GetLastSubmittedSerial(), 2u);
		EXPECT_EQ(Executor.GetCompletedSerial(), 2u);
		EXPECT_EQ(Executor.GetStats().WaitCount, 1u);

		Immediate.EnqueueLambda([]() {});
		Immediate.ImmediateFlush(EImmediateFlushType::FlushRHIThread,
			ERHISubmitFlags::FlushRHIThread);
		EXPECT_EQ(Executor.GetLastSubmittedSerial(), 3u);
		EXPECT_EQ(Executor.GetCompletedSerial(), 3u);
		EXPECT_EQ(Executor.GetStats().WaitCount, 2u);
	}

	TEST_F(FScheduledCommandListTests, ThreadedDispatchReturnsBeforeReplayAndFenceWaits)
	{
		FRecordingCommandContext Context;
		FThreadEvent ReplayStarted, ReleaseReplay;
		FRHIThread RHIThread;
		ASSERT_TRUE(RHIThread.Start());
		FRHICommandListExecutor Executor(Context, RHIThread);
		Executor.GetImmediateCommandList().EnqueueLambda([&] {
			EXPECT_TRUE(IsInRHIThread());
			ReplayStarted.Trigger();
			EXPECT_TRUE(ReleaseReplay.WaitFor(10.0));
		}, 0);

		EXPECT_TRUE(Executor.GetImmediateCommandList().IsRHIThreadEnabled());
		const auto Completion = Executor.GetImmediateCommandList().DispatchToRHIThread();
		EXPECT_TRUE(ReplayStarted.WaitFor(5.0));
		EXPECT_FALSE(Completion.IsCompleted());
		EXPECT_EQ(Executor.GetStats().Mode, ERHICommandListExecutorMode::Threaded);

		ReleaseReplay.Trigger();
		Executor.CreateFence().Wait();
		EXPECT_TRUE(Completion.IsCompleted());
	}

	TEST_F(FScheduledCommandListTests,
		ThreadedRapidDispatchAndFlushStressCompletesEverySubmission)
	{
		FRecordingCommandContext Context;
		FRHIThread RHIThread;
		ASSERT_TRUE(RHIThread.Start());
		FRHICommandListExecutor Executor(Context, RHIThread);
		FRHICommandListImmediate& Immediate = Executor.GetImmediateCommandList();
		constexpr uint32 SubmissionCount = 256;
		std::atomic<uint32> NextExpectedIndex = 0;
		std::atomic<bool> bObservedFIFO = true;

		for (uint32 Index = 0; Index < SubmissionCount; ++Index)
		{
			Immediate.EnqueueLambda([Index, &NextExpectedIndex, &bObservedFIFO]() {
				const uint32 ObservedIndex = NextExpectedIndex.fetch_add(
					1, std::memory_order_relaxed);
				if (ObservedIndex != Index)
				{
					bObservedFIFO.store(false, std::memory_order_relaxed);
				}
			});
			if (Index % 8 == 7) Immediate.ImmediateFlush(EImmediateFlushType::FlushRHIThread);
			else Immediate.DispatchToRHIThread();
		}
		Immediate.ImmediateFlush(EImmediateFlushType::FlushRHIThread);

		const FRHICommandListExecutorStats Stats = Executor.GetStats();
		EXPECT_TRUE(bObservedFIFO.load(std::memory_order_relaxed));
		EXPECT_EQ(NextExpectedIndex.load(std::memory_order_relaxed), SubmissionCount);
		EXPECT_EQ(Stats.RecordedCommandCount, SubmissionCount);
		EXPECT_EQ(Stats.SubmissionGroupCount, SubmissionCount / 8 + 1);
		EXPECT_EQ(Stats.PendingBatchCount, 0u);
		EXPECT_EQ(Stats.LastSubmittedSerial, Stats.CompletedSerial);
		EXPECT_GT(Stats.PeakQueueEntryCount, 0u);
	}

	TEST_F(FScheduledCommandListTests, PresentSubmitsTheFinalDrawBeforeFrameRetirement)
	{
		class FBoundaryContext final : public FRecordingCommandContext
		{
			auto RHIFinalizeBeforeBeginDrawingViewport() -> std::unique_ptr<IRHIPlatformCommandBatch> override
			{
				Operations.emplace_back("SealOffscreen");
				return std::make_unique<IRHIPlatformCommandBatch>();
			}
			auto RHIFinalizeForPresent(FRHIViewport*) -> std::unique_ptr<IRHIPlatformCommandBatch> override
			{
				Operations.emplace_back("SealPresent");
				return std::make_unique<IRHIPlatformCommandBatch>();
			}
			auto RHIFinalizeForEndFrame() -> std::unique_ptr<IRHIPlatformCommandBatch> override
			{
				Operations.emplace_back("SealFrame");
				return std::make_unique<IRHIPlatformCommandBatch>();
			}
		};
		ForEachReplayMode<FBoundaryContext>([](FRHICommandListExecutor& Executor, FRecordingCommandContext& Context, bool) {
			Executor.SubmitBeginFrame();
			auto& Commands = Executor.GetImmediateCommandList();
			Commands.SwitchPipeline(ERHIPipeline::Graphics);
			Commands.BeginDrawingViewport(nullptr, nullptr);
			FRHICommandList LastDraw;
			LastDraw.SwitchPipeline(ERHIPipeline::Graphics);
			LastDraw.BeginRenderPass({}, "LastDraw");
			LastDraw.SetGraphicsPipelineState(*MakeRefCount<FRHIGraphicsPipelineState>());
			LastDraw.Draw({.VertexCount = 3});
			LastDraw.EndRenderPass();
			LastDraw.FinishRecording();
			Commands.QueueCommandList(std::move(LastDraw));
			const uint64 SerialBeforePresent = Executor.GetLastSubmittedSerial();
			Commands.EndDrawingViewport(nullptr, true, false);
			EXPECT_EQ(Executor.GetLastSubmittedSerial(), SerialBeforePresent);
			Executor.SubmitFence(ERHISubmitFlags::None).Wait();
			EXPECT_EQ(Executor.GetFrameNumber(), 0u);
			Commands.EndDrawingViewport(nullptr, false, false);
			Executor.SubmitEndFrame();
			Executor.CreateFence().Wait();
			EXPECT_EQ(Executor.GetFrameNumber(), 1u);
			EXPECT_EQ(Context.Operations, (std::vector<std::string>{
				"BeginFrame", "SealOffscreen", "SubmitToGPU", "BeginDrawingViewport", "BeginRenderPass", "PipelineState", "Draw3", "EndRenderPass",
				"SealPresent", "SubmitToGPU", "EndDrawingViewport", "EndDrawingViewport",
				"SealFrame", "SubmitToGPU", "EndFrame"}));
		});
	}

	TEST_F(FScheduledCommandListTests, FrameReplayPreservesEventOrderAndThreadAffinity)
	{
		ForEachReplayMode([](FRHICommandListExecutor& Executor, FRecordingCommandContext& Context, bool bThreaded) {
			FBufferRHIRef Source = MakeRefCount<FRHIBuffer>(FRHIBufferCreateDesc::Create(
				"Source", 64, 4, EBufferUsageFlags::SourceCopy));
			FBufferRHIRef Destination = MakeRefCount<FRHIBuffer>(FRHIBufferCreateDesc::Create(
				"Destination", 64, 4, EBufferUsageFlags::DestinationCopy));
			PrepareRecordedCopy(Source, Destination);
			auto& Commands = Executor.GetImmediateCommandList();
			Commands.SwitchPipeline(ERHIPipeline::Graphics);
			Commands.Transition({Source.GetReference(), ERHIAccess::Discard, ERHIAccess::TransferRead});
			Commands.EnqueueLambda([&Context] { Context.Operations.emplace_back("AfterTransition"); });
			Commands.CopyBuffer(Source, Destination, std::array{FRHIBufferCopyRegion{0, 16, 16}});
			Commands.BeginDrawingViewport(nullptr, nullptr);
			Commands.EndDrawingViewport(nullptr, true, true);
			FRHICommandList Additional;
			Additional.EnqueueLambda([&Context] { Context.Operations.emplace_back("Additional"); });
			Additional.FinishRecording();
			Commands.QueueCommandList(std::move(Additional));
			const auto Completion = Executor.Submit(ERHISubmitFlags::BeginFrame
				| ERHISubmitFlags::SubmitToGPU | ERHISubmitFlags::EndFrame);
			Executor.CreateFence().Wait();
			EXPECT_EQ(Context.OperationThreadRoles, (std::vector<bool>{bThreaded, bThreaded}));
			EXPECT_TRUE(Completion.IsCompleted());
			EXPECT_EQ(Context.ObservedBeginFrameNumber, 0);
			EXPECT_EQ(Executor.GetFrameNumber(), 1u);
			EXPECT_TRUE(Context.ObservedPresent);
			EXPECT_TRUE(Context.ObservedLockToVsync);
			EXPECT_EQ(Context.Operations, (std::vector<std::string>{
				"BeginFrame", "Transition", "AfterTransition", "CopyBuffer", "BeginDrawingViewport",
				"EndDrawingViewport", "Additional", "SubmitToGPU", "EndFrame"}));
		});
	}

	TEST_F(FScheduledCommandListTests, NestedTimingQueriesReplayInStackOrderAndCanBeReused)
	{
		ForEachReplayMode([](FRHICommandListExecutor& Executor, FRecordingCommandContext& Context, bool) {
			auto Outer = MakeRefCount<FTestGPUTimingQuery>();
			auto Inner = MakeRefCount<FTestGPUTimingQuery>();
			auto& Immediate = Executor.GetImmediateCommandList();
			Immediate.BeginGPUTimingQuery(Outer);
			Immediate.BeginGPUTimingQuery(Inner);
			Immediate.EnqueueLambda([] {});
			Immediate.EndGPUTimingQuery(Inner);
			Immediate.EndGPUTimingQuery(Outer);
			Executor.SubmitFence(ERHISubmitFlags::None).Wait();
			EXPECT_EQ(Context.Operations, (std::vector<std::string>{
				"BeginTiming", "BeginTiming", "EndTiming", "EndTiming"}));
			EXPECT_EQ(Context.TimingQueries, (std::vector<FRHIGPUTimingQuery*>{
				Outer.GetReference(), Inner.GetReference(), Inner.GetReference(), Outer.GetReference()}));
			EXPECT_EQ(Outer->GetResult().State, ERHIGPUTimingResultState::Invalid);
			Immediate.BeginGPUTimingQuery(Outer);
			Immediate.EndGPUTimingQuery(Outer);
			Executor.SubmitFence(ERHISubmitFlags::None).Wait();
			EXPECT_EQ(Context.TimingQueries.size(), 6u);
		});
	}

	TEST(FRHICommandListTests, GPUTimingReservationSurvivesRecordingAndCancelsOnDiscard)
	{
		auto Query = MakeRefCount<FTestGPUTimingQuery>();
		{
			FRHICommandList Commands;
			Commands.BeginGPUTimingQuery(Query);
			EXPECT_EQ(Query->GetResult().State, ERHIGPUTimingResultState::Pending);
			// This must execute even when Shipping removes check/checkf expressions.
			EXPECT_FALSE(Query->TryReserveRecording());
			Commands.EndGPUTimingQuery(Query);
		}
		EXPECT_EQ(Query->GetResult().State, ERHIGPUTimingResultState::Invalid);
		EXPECT_TRUE(Query->TryReserveRecording());
		EXPECT_TRUE(Query->CommitRecording());
		EXPECT_FALSE(Query->TryReserveRecording());
		Query->PublishInvalid();
	}

	TEST(FRHICommandListTests, AsyncReadbackRecordsWithoutExecutingAndRejectsUnsupportedBackend)
	{
		FRecordingCommandContext Context;
		FRHICommandListExecutor Executor(Context);
		auto Texture = MakeRefCount<FRHITexture>();
		auto Request = Executor.GetImmediateCommandList().EnqueueTextureReadback(Texture);
		EXPECT_TRUE(Context.Operations.empty());
		EXPECT_EQ(Request->GetState(), ERHITextureReadbackState::Pending);
		Executor.Submit(ERHISubmitFlags::None);
		EXPECT_EQ(Request->GetState(), ERHITextureReadbackState::Failed);
		EXPECT_TRUE(Context.Operations.empty()); // Never falls back to synchronous readback.
	}

	TEST(FRHICommandListTests, BufferReadbackIsDeferredAndRejectsInvalidRanges)
	{
		FRecordingCommandContext Context;
		FRHICommandListExecutor Executor(Context);
		auto Buffer = MakeRefCount<FRHIBuffer>(FRHIBufferCreateDesc::Create("ReadbackSource", 16, 4, EBufferUsageFlags::SourceCopy));
		auto Request = std::make_shared<FRHIGPUBufferReadback>();
		Request->EnqueueCopy(Executor.GetImmediateCommandList(), Buffer, 8, 4);
		EXPECT_EQ(Request->GetState(), ERHIGPUReadbackState::Pending); EXPECT_TRUE(Context.Operations.empty());
		Executor.Submit(ERHISubmitFlags::None);
		EXPECT_EQ(Request->GetState(), ERHIGPUReadbackState::Failed);
		for (const auto Offset : {1u, 16u, UINT32_MAX})
		{
			auto Invalid = std::make_shared<FRHIGPUBufferReadback>();
			Invalid->EnqueueCopy(Executor.GetImmediateCommandList(), Buffer, 4, Offset);
			EXPECT_EQ(Invalid->GetState(), ERHIGPUReadbackState::Failed);
		}
	}
	TEST(FRHICommandListTests, BufferReadbackLockSurvivesCancellation)
	{
		FRecordingCommandContext Context; Context.bCaptureBufferReadbacks = true;
		FRHICommandListExecutor Executor(Context);
		auto Buffer = MakeRefCount<FRHIBuffer>(FRHIBufferCreateDesc::Create("Borrow", 4, 4, EBufferUsageFlags::SourceCopy));
		FRHIGPUBufferReadback Request;
		EXPECT_FALSE(Request.Lock(4));
		Request.EnqueueCopy(Executor.GetImmediateCommandList(), Buffer, 4);
		Executor.Submit(ERHISubmitFlags::None);
		ASSERT_EQ(Context.BufferReadbacks.size(), 1u);
		Context.BufferReadbacks.front()->Complete(MakeByteVector({1, 2, 3, 4}));
		EXPECT_TRUE(Request.IsReady()); EXPECT_FALSE(Request.Lock(8));
		const auto* Data = static_cast<const std::byte*>(Request.Lock(4)); ASSERT_TRUE(Data);
		Request.Cancel(); EXPECT_EQ(Data[2], std::byte{3}); EXPECT_FALSE(Request.Lock(4));
		Request.Unlock(); EXPECT_EQ(Request.GetDataSize(), 0u);
		EXPECT_EQ(Request.GetState(), ERHIGPUReadbackState::Canceled);
	}

	TEST(FRHICommandListTests, BufferReadbackWaitTargetsOneCopy)
	{
		FRecordingCommandContext Context;
		Context.bCaptureBufferReadbacks = true;
		FRHICommandListExecutor Executor(Context);
		auto& Commands = Executor.GetImmediateCommandList();
		auto Buffer = MakeRefCount<FRHIBuffer>(FRHIBufferCreateDesc::Create("WaitReadback", 8, 4, EBufferUsageFlags::SourceCopy));
		FRHIGPUBufferReadback First;
		FRHIGPUBufferReadback Second;
		EXPECT_FALSE(First.Wait(Commands));
		First.EnqueueCopy(Commands, Buffer, 4);
		Second.EnqueueCopy(Commands, Buffer, 4, 4);
		int Waits = 0;
		Context.OnWaitForBufferReadback = [&](RHIPrivate::FReadbackState& Request)
		{
			++Waits;
			ASSERT_EQ(Context.BufferReadbacks.size(), 2u);
			ASSERT_EQ(&Request, Context.BufferReadbacks.front().get());
			Request.Complete(MakeByteVector({1, 2, 3, 4}));
		};

		EXPECT_TRUE(First.Wait(Commands));
		EXPECT_TRUE(First.Wait(Commands));
		EXPECT_EQ(Second.GetState(), ERHIGPUReadbackState::Pending);
		Second.Cancel();
		EXPECT_FALSE(Second.Wait(Commands));
		EXPECT_EQ(Waits, 1);
	}

	TEST_F(FScheduledCommandListTests, ThreadedReadbackWaitReturnsOnPublicationBeforeQueuedFallback)
	{
		FRecordingCommandContext Context;
		Context.bCaptureBufferReadbacks = true;
		FRHIThread RHIThread;
		ASSERT_TRUE(RHIThread.Start());
		FRHICommandListExecutor Executor(Context, RHIThread);
		auto& Commands = Executor.GetImmediateCommandList();
		auto Buffer = MakeRefCount<FRHIBuffer>(FRHIBufferCreateDesc::Create("WaitReadback", 8, 4, EBufferUsageFlags::SourceCopy));
		FRHIGPUBufferReadback Request;
		Request.EnqueueCopy(Commands, Buffer, 4);
		Executor.Submit(ERHISubmitFlags::None);
		Executor.CreateFence().Wait();
		ASSERT_EQ(Context.BufferReadbacks.size(), 1u);
		const auto Pending = Context.BufferReadbacks.front();

		FThreadEvent ReleaseTail;
		FRHIThreadWork Tail;
		Tail.Execute = [&] { ReleaseTail.WaitFor(3.0); };
		const uint64 TailSerial = RHIThread.Enqueue(std::move(Tail));
		ASSERT_NE(TailSerial, 0u);
		bool bFallbackQueued = false;
		std::jthread Publisher([&] {
			const auto Deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
			while (Executor.GetLastSubmittedSerial() == TailSerial && std::chrono::steady_clock::now() < Deadline)
				std::this_thread::yield();
			bFallbackQueued = Executor.GetLastSubmittedSerial() > TailSerial;
			Pending->Complete(MakeByteVector({1, 2, 3, 4}));
		});

		EXPECT_TRUE(Request.Wait(Commands));
		EXPECT_LT(Executor.GetCompletedSerial(), TailSerial);
		Publisher.join();
		EXPECT_TRUE(bFallbackQueued);

		int FallbackCalls = 0;
		Context.OnWaitForBufferReadback = [&](RHIPrivate::FReadbackState& State) {
			++FallbackCalls;
			// The first queued fallback must skip this new, as-yet unrecorded copy.
			EXPECT_EQ(Context.BufferReadbacks.size(), 2u);
			State.Complete(MakeByteVector({5, 6, 7, 8}));
		};
		Request.EnqueueCopy(Commands, Buffer, 4, 4);
		ReleaseTail.Trigger();
		EXPECT_TRUE(Request.Wait(Commands));
		Executor.CreateFence().Wait();
		EXPECT_EQ(FallbackCalls, 1);
	}

	TEST(FRHICommandListTests, ReusableReadbackWaitsForRetirementAndPreservesAnEarlierLock)
	{
		FRecordingCommandContext Context; Context.bCaptureBufferReadbacks = true;
		FRHICommandListExecutor Executor(Context);
		auto Buffer = MakeRefCount<FRHIBuffer>(FRHIBufferCreateDesc::Create("Reuse", 16, 4, EBufferUsageFlags::SourceCopy));
		FRHIGPUBufferReadback Readback;
		Readback.EnqueueCopy(Executor.GetImmediateCommandList(), Buffer, 4);
		EXPECT_TRUE(Readback.IsInFlight());
		Executor.Submit(ERHISubmitFlags::None);
		ASSERT_EQ(Context.BufferReadbacks.size(), 1u);
		Context.BufferReadbacks[0]->Complete(MakeByteVector({1, 2, 3, 4}));
		EXPECT_FALSE(Readback.IsInFlight());
		const auto* Old = static_cast<const std::byte*>(Readback.Lock(4)); ASSERT_TRUE(Old);
		Readback.EnqueueCopy(Executor.GetImmediateCommandList(), Buffer, 4, 4);
		Executor.Submit(ERHISubmitFlags::None);
		EXPECT_EQ(Old[2], std::byte{3});
		Context.BufferReadbacks.back()->Complete(MakeByteVector({9, 8, 7, 6}));
		EXPECT_FALSE(Readback.Lock(4)); // Unlock still refers to the original borrow.
		Readback.Unlock();
		for (int Repeat = 0; Repeat < 2; ++Repeat) {
			const auto* Latest = static_cast<const std::byte*>(Readback.Lock(4)); ASSERT_TRUE(Latest);
			EXPECT_EQ(Latest[0], std::byte{9}); Readback.Unlock();
		}
		Readback.ResetReady(); EXPECT_FALSE(Readback.IsReady());
		Readback.EnqueueCopy(Executor.GetImmediateCommandList(), Buffer, 4);
		Readback.Cancel(); EXPECT_TRUE(Readback.IsInFlight());
		EXPECT_DEATH(Readback.EnqueueCopy(Executor.GetImmediateCommandList(), Buffer, 4), "previous copy to retire");
		Executor.Submit(ERHISubmitFlags::None);
		Context.BufferReadbacks.back()->Complete(MakeByteVector({5, 5, 5, 5}));
		EXPECT_FALSE(Readback.IsInFlight()); EXPECT_EQ(Readback.GetState(), ERHIGPUReadbackState::Canceled);
		Readback.EnqueueCopy(Executor.GetImmediateCommandList(), Buffer, 4);
		Executor.Submit(ERHISubmitFlags::None);
		Context.BufferReadbacks.back()->Complete(MakeByteVector({6, 6, 6, 6}));
		EXPECT_TRUE(Readback.IsReady());
	}

	TEST(FRHICommandListTests, ReadbackStorageSurvivesFacadeDestructionAndAbandonedCommandsCanBeReused)
	{
		FRecordingCommandContext Context; Context.bCaptureBufferReadbacks = true;
		FRHICommandListExecutor Executor(Context);
		auto Buffer = MakeRefCount<FRHIBuffer>(FRHIBufferCreateDesc::Create("Lifetime", 16, 4, EBufferUsageFlags::SourceCopy));
		{
			FRHIGPUBufferReadback Local;
			Local.EnqueueCopy(Executor.GetImmediateCommandList(), Buffer, 4);
			Executor.Submit(ERHISubmitFlags::None);
		}
		ASSERT_EQ(Context.BufferReadbacks.size(), 1u);
		auto Pending = Context.BufferReadbacks.front();
		EXPECT_EQ(Pending->GetState(), ERHIGPUReadbackState::Canceled); EXPECT_TRUE(Pending->IsInFlight());
		Pending->Complete(MakeByteVector({1, 2, 3, 4}));
		EXPECT_FALSE(Pending->IsInFlight()); EXPECT_EQ(Pending->GetDataSize(), 0u);
		FRHIGPUBufferReadback Reusable;
		{ FRHICommandList Abandoned; Reusable.EnqueueCopy(Abandoned, Buffer, 4); }
		EXPECT_FALSE(Reusable.IsInFlight()); EXPECT_EQ(Reusable.GetState(), ERHIGPUReadbackState::Canceled);
		Reusable.EnqueueCopy(Executor.GetImmediateCommandList(), Buffer, 4);
		Executor.Submit(ERHISubmitFlags::None);
		Context.BufferReadbacks.back()->Complete(MakeByteVector({8, 8, 8, 8}));
		EXPECT_TRUE(Reusable.IsReady());
	}

	TEST(FRHICommandListTests, TextureReadbackConsumesPixelsOnceAndDiscardsCanceledCopies)
	{
		FRecordingCommandContext Context; Context.bCaptureTextureReadbacks = true;
		FRHICommandListExecutor Executor(Context);
		auto Texture = MakeRefCount<FRHITexture>();
		auto Request = std::make_shared<FRHITextureReadback>();
		FByteBuffer Pixels = MakeByteVector({9});
		auto Enqueue = [&] {
			Executor.GetImmediateCommandList().EnqueueTextureReadback(Texture, 0, 0, Request);
			EXPECT_FALSE(Request->TakePixels(Pixels));
			Executor.Submit(ERHISubmitFlags::None);
		};
		Enqueue();
		ASSERT_EQ(Context.TextureReadbacks.size(), 1u);
		EXPECT_EQ(Pixels, MakeByteVector({9}));
		Context.TextureReadbacks.back()->Complete(MakeByteVector({1, 2, 3}));
		ASSERT_TRUE(Request->TakePixels(Pixels));
		EXPECT_EQ(Pixels, MakeByteVector({1, 2, 3}));
		EXPECT_TRUE(Request->IsReady()); // Completion remains true after consuming the bytes.
		EXPECT_EQ(Request->GetDataSize(), 0u);
		EXPECT_FALSE(Request->TakePixels(Pixels));
		EXPECT_EQ(Pixels, MakeByteVector({1, 2, 3}));
		Enqueue();
		Request->Cancel();
		EXPECT_TRUE(Request->IsInFlight());
		Context.TextureReadbacks.back()->Complete(MakeByteVector({4, 5, 6}));
		EXPECT_FALSE(Request->IsInFlight());
		EXPECT_FALSE(Request->TakePixels(Pixels));
		EXPECT_EQ(Request->GetState(), ERHITextureReadbackState::Canceled);
		EXPECT_EQ(Pixels, MakeByteVector({1, 2, 3}));
		Enqueue();
		Context.TextureReadbacks.back()->Complete(MakeByteVector({7, 8}));
		ASSERT_TRUE(Request->TakePixels(Pixels));
		EXPECT_EQ(Pixels, MakeByteVector({7, 8}));
	}

	TEST_F(FScheduledCommandListTests, ThreadedImmediateOperationsStayOnRHIThread)
	{
		FRecordingCommandContext Context;
		FRHIThread RHIThread;
		ASSERT_TRUE(RHIThread.Start());
		FRHICommandListExecutor Executor(Context, RHIThread);
		FRHICommandListImmediate& Immediate = Executor.GetImmediateCommandList();
		TRefCountPtr<FRHITexture> Texture = MakeRefCount<FRHITexture>();
		const std::array<uint8, 16> UniformData{1, 2, 3, 4};
		Durin::FByteBuffer Readback;

		Immediate.CreateUniformBufferRange(
			UniformData.data(), static_cast<uint32>(UniformData.size()));
		EXPECT_TRUE(Immediate.ReadTexture2D(
			Texture.GetReference(), 0, 0, Readback));
		Immediate.BlockUntilGPUIdle();

		EXPECT_EQ(Readback, MakeByteVector({7, 8, 9}));
		EXPECT_EQ(Context.Operations, (std::vector<std::string>{
			"ReadTexture2D", "BlockUntilGPUIdle"}));
		EXPECT_EQ(Context.OperationThreadRoles,
			(std::vector<bool>{true, true}));
	}

	TEST_F(FScheduledCommandListTests, EmptySubmitFlushFlagWaitsForOutstandingSerial)
	{
		FRecordingCommandContext Context;
		FThreadEvent ReplayStarted, ReleaseReplay;
		FRHIThread RHIThread;
		ASSERT_TRUE(RHIThread.Start());
		FRHICommandListExecutor Executor(Context, RHIThread);
		Executor.GetImmediateCommandList().EnqueueLambda([&] {
			ReplayStarted.Trigger();
			EXPECT_TRUE(ReleaseReplay.WaitFor(10.0));
		}, 0);
		const auto Completion = Executor.Submit(ERHISubmitFlags::None);
		EXPECT_TRUE(ReplayStarted.WaitFor(5.0));

		FThreadEvent FlushStarted;
		auto Flush = std::async(std::launch::async, [&] {
			FlushStarted.Trigger();
			return Executor.Submit(ERHISubmitFlags::FlushRHIThread);
		});
		EXPECT_TRUE(FlushStarted.WaitFor(5.0));
		EXPECT_EQ(Flush.wait_for(std::chrono::milliseconds(0)),
			std::future_status::timeout);
		ReleaseReplay.Trigger();
		EXPECT_EQ(Flush.get().GetTaskId(), Completion.GetTaskId());
		EXPECT_TRUE(Completion.IsCompleted());
		EXPECT_EQ(Executor.GetStats().WaitCount, 1u);
	}

	TEST(FRHICommandListTests, OrderedEventsReleaseBatchesBeforeDeferredDeletion)
	{
		FRecordingCommandContext Context;
		FRHICommandListExecutor Executor(Context);
		bool bDestroyed = false;
		Context.ResourceDestroyed = &bDestroyed;
		TRefCountPtr<FTrackedRHIResource> Resource =
			MakeRefCount<FTrackedRHIResource>(bDestroyed);
		Executor.GetImmediateCommandList().EnqueueLambda(
			[Owned = Resource, &Context]() {
				Context.Operations.emplace_back("Replay");
				EXPECT_NE(Owned.GetReference(), nullptr);
			}, 0);
		Resource = nullptr;

		const auto Completion = Executor.Submit(ERHISubmitFlags::SubmitToGPU
				| ERHISubmitFlags::EndFrame
				| ERHISubmitFlags::DeleteResources);

		EXPECT_EQ(Context.Operations, (std::vector<std::string>{
			"Replay", "SubmitToGPU", "EndFrame"}));
		EXPECT_TRUE(Context.ObservedResourceAliveAtSubmit);
		EXPECT_TRUE(Context.ObservedResourceAliveAtEndFrame);
		EXPECT_TRUE(bDestroyed);
		EXPECT_TRUE(Completion.IsCompleted());
	}

	TEST(FRHICommandListTests, ExecutorStatsCoverBatchesAndPayloads)
	{
		FRHICommandListExecutor Executor;
		FRHICommandListImmediate& Immediate = Executor.GetImmediateCommandList();
		Immediate.EnqueueLambda([]() {});
		FRHICommandList Inserted;
		Inserted.EnqueueLambda([]() {});
		Inserted.FinishRecording();
		Immediate.QueueCommandList(std::move(Inserted));
		Immediate.EnqueueLambda([]() {});

		Executor.SubmitFence(ERHISubmitFlags::None);
		const FRHICommandListExecutorStats Stats = Executor.GetStats();
		EXPECT_EQ(Stats.RecordedCommandCount, 3u);
		EXPECT_GT(Stats.RecordedPayloadBytes, 0u);
		EXPECT_EQ(Stats.SubmittedBatchCount, 3u);
		EXPECT_EQ(Stats.SubmissionGroupCount, 1u);
		EXPECT_EQ(Stats.PendingBatchCount, 0u);
	}

	TEST_F(FScheduledCommandListTests, SubmissionBeyondBatchBudgetPreservesRecordedOrder)
	{
		FRecordingCommandContext Context;
		FRHIThread RHIThread;
		ASSERT_TRUE(RHIThread.Start());
		FRHICommandListExecutor Executor(Context, RHIThread);
		std::vector<uint32> Executed;
		auto& Immediate = Executor.GetImmediateCommandList();
		for (uint32 Index = 0; Index < 64; ++Index)
		{
			Immediate.EnqueueLambda([&, Index] { Executed.push_back(Index * 2); });
			FRHICommandList Recorded;
			Recorded.EnqueueLambda([&, Index] { Executed.push_back(Index * 2 + 1); });
			Recorded.FinishRecording();
			Immediate.QueueCommandList(std::move(Recorded));
		}
		Executor.SubmitFence(ERHISubmitFlags::None).Wait();
		RHIThread.Stop();
		ASSERT_EQ(Executed.size(), 128u);
		for (uint32 Index = 0; Index < Executed.size(); ++Index)
			EXPECT_EQ(Executed[Index], Index);
	}

	TEST_F(FScheduledCommandListTests, SynchronousOperationsCompleteOnTheExecutingThread)
	{
		ForEachReplayMode([](FRHICommandListExecutor& Executor, FRecordingCommandContext&, bool bThreaded) {
			std::vector<bool> Roles;
			for (int Index = 0; Index < 2; ++Index)
			{
				Executor.ExecuteSynchronousOperation(false, [&] { Roles.push_back(IsInRHIThread()); });
			}
			EXPECT_EQ(Roles, (std::vector<bool>{bThreaded, bThreaded}));
			const auto Stats = Executor.GetStats();
			EXPECT_EQ(Stats.SynchronousOperationCount, 2u);
			EXPECT_EQ(Stats.LastSubmittedSerial, Stats.CompletedSerial);
		});
	}

	TEST_F(FScheduledCommandListTests, SynchronousOperationWaitsOnlyForItsSerialAndHonorsPrefixPolicy)
	{
		FRecordingCommandContext Context;
		FRHIThread Thread;
		ASSERT_TRUE(Thread.Start());
		FRHICommandListExecutor Executor(Context, Thread);
		for (const bool FlushPrefix : {false, true})
		{
			std::atomic<bool> PrefixRan = false;
			FThreadEvent Entered, ReleaseOperation, ReleaseLater;
			Executor.GetImmediateCommandList().EnqueueLambda([&] { PrefixRan = true; });
			auto Caller = std::async(std::launch::async, [&] {
				Executor.ExecuteSynchronousOperation(FlushPrefix, [&] {
					EXPECT_EQ(PrefixRan.load(), FlushPrefix);
					Entered.Trigger();
					ReleaseOperation.Wait();
				});
			});
			EXPECT_TRUE(Entered.WaitFor(5));
			FRHIThreadWork Later;
			Later.Execute = [&] { ReleaseLater.Wait(); };
			const auto LaterSerial = Thread.Enqueue(std::move(Later));
			ReleaseOperation.Trigger();
			EXPECT_EQ(Caller.wait_for(std::chrono::seconds(5)), std::future_status::ready);
			EXPECT_LT(Executor.GetCompletedSerial(), LaterSerial);
			ReleaseLater.Trigger();
			Caller.get();
			const auto Fence = Executor.SubmitFence(ERHISubmitFlags::None);
			EXPECT_EQ(Executor.GetLastSubmittedSerial(), LaterSerial + 1);
			Fence.Wait();
			EXPECT_TRUE(PrefixRan.load());
		}
	}

	TEST(FRHICommandListTests, ClosedFenceRemainsCompleteWhileNextSubmissionIsOpen)
	{
		FRecordingCommandContext Context;
		FRHICommandListExecutor Executor(Context);
		auto& Commands = Executor.GetImmediateCommandList();
		Commands.EnqueueLambda([] {});
		Executor.Submit(ERHISubmitFlags::None);
		auto Fence = Executor.CreateFence();
		for (uint32 Index = 0; Index < 4097; ++Index)
		{
			Commands.EnqueueLambda([] {});
			Executor.Submit(ERHISubmitFlags::None);
		}
		EXPECT_TRUE(Fence.IsComplete());
		Fence.Wait();
		EXPECT_EQ(Executor.GetLastSubmittedSerial(), 1u);
		Executor.CreateFence().Wait();
		EXPECT_EQ(Executor.GetCompletedSerial(), 2u);
	}

	TEST(FRHICommandListTests, EmptySubmitDoesNotCreateASerial)
	{
		for (bool bQueueEmptyList : {false, true})
		{
			SCOPED_TRACE(bQueueEmptyList);
			FRHICommandListExecutor Executor;
			if (bQueueEmptyList)
			{
				FRHICommandList Empty;
				Empty.FinishRecording();
				Executor.GetImmediateCommandList().QueueCommandList(std::move(Empty));
			}
			const auto Open = Executor.Submit(ERHISubmitFlags::None);
			EXPECT_TRUE(Open.IsValid());
			EXPECT_FALSE(Open.IsCompleted());
			EXPECT_EQ(Executor.GetLastSubmittedSerial(), 0u);
			EXPECT_EQ(Executor.GetCompletedSerial(), 0u);
			EXPECT_EQ(Executor.GetFrameNumber(), 0u);
		}
	}

	TEST_F(FScheduledCommandListTests, CloseReleasesRecordedResourcesAndAccountsLatePayloads)
	{
		FRecordingCommandContext Context;
		FRHIThread Thread;
		ASSERT_TRUE(Thread.Start());
		FRHICommandListExecutor Executor(Context, Thread);
		auto& Commands = Executor.GetImmediateCommandList();
		auto Buffer = MakeRefCount<FTestBuffer>(16);
		Commands.SwitchPipeline(ERHIPipeline::Graphics);
		Commands.BindVertexBuffer(0, Buffer, 0);
		Commands.BindVertexBuffer(0, nullptr, 0);
		auto A = Executor.SubmitFence(ERHISubmitFlags::None);

		auto [List, Writer] = FRHICommandList::CreateRecording();
		Commands.QueueCommandList(std::move(List));
		auto B = Executor.SubmitFence(ERHISubmitFlags::None);
		FThreadEvent Resumed;
		Commands.EnqueueLambda([&] { Resumed.Trigger(); });
		auto C = Executor.SubmitFence(ERHISubmitFlags::None);
		Writer.Get().EnqueueLambda([] {}, 128 * 1024);
		Writer.Get().FinishRecording();

		EXPECT_TRUE(Resumed.WaitFor(3));
		C.Wait();
		EXPECT_TRUE(A.IsComplete());
		EXPECT_TRUE(B.IsComplete());
		EXPECT_EQ(Buffer->GetRefCount(), 1u);
		EXPECT_EQ(Thread.GetStats().OutstandingPayloadBytes, 0u);
		EXPECT_GE(Thread.GetStats().PeakOutstandingPayloadBytes, 128u * 1024);
		EXPECT_GE(Executor.GetStats().RecordedPayloadBytes, 128u * 1024);
		Executor.SetInlineMode();
		Thread.Stop();
	}

	TEST_F(FScheduledCommandListTests, NestedReplayDelaysLaterReplayAndNativeCommands)
	{
		FRecordingCommandContext Context;
		FRHIThread Thread;
		ASSERT_TRUE(Thread.Start());
		FRHICommandListExecutor Executor(Context, Thread);
		auto& Commands = Executor.GetImmediateCommandList();
		Tasks::FTaskEvent Nested("Test.NestedReplay");
		FThreadEvent Started;
		Commands.EnqueueLambda([&] {
			Tasks::AddNested(Nested);
			Started.Trigger();
		});
		auto A = Executor.SubmitFence(ERHISubmitFlags::None);
		FThreadEvent Replayed;
		Commands.EnqueueLambda([&] { Replayed.Trigger(); });
		auto B = Executor.SubmitFence(ERHISubmitFlags::SubmitToGPU);
		FThreadEvent Native;
		FRHIThreadWork Work;
		Work.Execute = [&] { Native.Trigger(); };
		const auto Last = Thread.Enqueue(std::move(Work));

		EXPECT_TRUE(Started.WaitFor(3));
		EXPECT_FALSE(Replayed.WaitFor(0.02));
		EXPECT_FALSE(Native.WaitFor(0.02));
		EXPECT_FALSE(A.IsComplete());
		EXPECT_FALSE(B.IsComplete());
		EXPECT_EQ(Thread.GetStats().CompletedSerial, 0u);
		Nested.Trigger();
		Thread.WaitForSerial(Last);
		EXPECT_TRUE(Replayed.WaitFor(1));
		EXPECT_TRUE(A.IsComplete());
		EXPECT_TRUE(B.IsComplete());
		EXPECT_TRUE(Native.WaitFor(1));
		EXPECT_EQ(Thread.GetStats().CompletedSerial, Last);
		Executor.SetInlineMode();
		Thread.Stop();
	}

	TEST_F(FScheduledCommandListTests,
		EmptyDispatchCompletesAfterEarlierNativeWork)
	{
		FRecordingCommandContext Context;
		FRHIThread RHIThread;
		ASSERT_TRUE(RHIThread.Start());
		FRHICommandListExecutor Executor(Context, RHIThread);
		FThreadEvent WorkStarted;
		FThreadEvent ReleaseWork;

		FRHIThreadWork LifecycleWork;
		LifecycleWork.Execute = [&]() {
			WorkStarted.Trigger();
			ReleaseWork.Wait();
		};
		const uint64 LifecycleSubmission =
			RHIThread.Enqueue(std::move(LifecycleWork));
		ASSERT_TRUE(bool(LifecycleSubmission));
		if (!WorkStarted.WaitFor(1.0))
		{
			ReleaseWork.Trigger();
			Executor.SetInlineMode();
			RHIThread.Stop();
			FAIL() << "lifecycle work did not start";
		}

		const auto EmptySubmission =
			Executor.Submit(ERHISubmitFlags::None);

		EXPECT_FALSE(EmptySubmission.IsCompleted());
		const FRHICommandListFence Fence = Executor.CreateFence();
		EXPECT_FALSE(Fence.IsComplete());

		ReleaseWork.Trigger();
		Fence.Wait();
		EXPECT_TRUE(EmptySubmission.IsCompleted());
		Executor.SetInlineMode();
		RHIThread.Stop();
	}

	TEST(FRHICommandListTests, ExecutorOwnsFrameNumberAcrossEmptyFrames)
	{
		FRecordingCommandContext Context;
		FRHICommandListExecutor Executor(Context);

		EXPECT_EQ(Executor.GetFrameNumber(), 0u);
		Executor.Submit(ERHISubmitFlags::BeginFrame);
		EXPECT_EQ(Context.ObservedBeginFrameNumber, 0);
		EXPECT_EQ(Executor.GetFrameNumber(), 0u);

		Executor.Submit(ERHISubmitFlags::EndFrame);
		EXPECT_EQ(Executor.GetFrameNumber(), 1u);
		Executor.Submit(ERHISubmitFlags::BeginFrame | ERHISubmitFlags::EndFrame);
		EXPECT_EQ(Context.ObservedBeginFrameNumber, 1);
		EXPECT_EQ(Executor.GetFrameNumber(), 2u);
	}

	TEST_F(FScheduledCommandListTests, FrameNumberSurvivesExecutorModeTransitions)
	{
		FRecordingCommandContext Context;
		FRHICommandListExecutor Executor(Context);
		Executor.Submit(ERHISubmitFlags::EndFrame);
		EXPECT_EQ(Executor.GetFrameNumber(), 1u);

		FRHIThread RHIThread;
		ASSERT_TRUE(RHIThread.Start());
		Executor.SetThreadedMode(RHIThread);
		Executor.Submit(ERHISubmitFlags::BeginFrame | ERHISubmitFlags::EndFrame);
		Executor.CreateFence().Wait();
		EXPECT_EQ(Context.ObservedBeginFrameNumber, 1);
		EXPECT_EQ(Executor.GetFrameNumber(), 2u);

		Executor.SetInlineMode();
		EXPECT_EQ(Executor.GetFrameNumber(), 2u);
		RHIThread.Stop();
	}

	TEST_F(FScheduledCommandListTests, ImmediateAndQueuedGraphicsCommandsReplayInInsertionOrder)
	{
		ForEachReplayMode([](FRHICommandListExecutor& Executor, FRecordingCommandContext& Context, bool) {
			auto& Immediate = Executor.GetImmediateCommandList();
			Immediate.SwitchPipeline(ERHIPipeline::Graphics);
			Immediate.SetViewport(1, 2, 0, 3, 4, 1);
			Immediate.SetDepthBias(3, 4, 5);
			FRHICommandList First, Second;
			First.SwitchPipeline(ERHIPipeline::Graphics);
			First.SetScissor(2, 0, 8, 8);
			First.SwitchPipeline(ERHIPipeline::None);
			First.FinishRecording();
			Second.SwitchPipeline(ERHIPipeline::Graphics);
			BeginIndexedDraw(Second);
			Second.DrawIndexed(2, 0, 0);
			Second.EndRenderPass();
			Second.FinishRecording();
			Immediate.QueueCommandList(std::move(First));
			Immediate.QueueCommandList(std::move(Second));
			BeginIndexedDraw(Immediate);
			Immediate.DrawIndexed(3, 0, 0);
			Immediate.EndRenderPass();

			EXPECT_TRUE(Context.Operations.empty());
			const auto Completion = Executor.Submit(ERHISubmitFlags::None);
			Executor.CreateFence().Wait();
			EXPECT_EQ(Executor.GetCompletedSerial(), 1u);
			EXPECT_TRUE(Completion.IsCompleted());
			EXPECT_EQ(Context.Operations, (std::vector<std::string>{
				"Viewport1", "DepthBias3", "Scissor2",
				"BeginRenderPass", "PipelineState", "IndexBuffer", "Draw2", "EndRenderPass",
				"BeginRenderPass", "PipelineState", "IndexBuffer", "Draw3", "EndRenderPass"}));
		});
	}

	TEST(FRHICommandListTests, CompleteDrawArgumentsReplayWithoutLoss)
	{
		FRecordingCommandContext Context;
		FRHICommandListExecutor Executor(Context);
		FRHICommandListImmediate& Immediate = Executor.GetImmediateCommandList();
		Immediate.SwitchPipeline(ERHIPipeline::Graphics);
		const size_t BeforeNoOps = Immediate.WaitAndGetNumRecordedCommands();
		const uint64 DrawsBeforeNoOps = Immediate.WaitAndGetNumRecordedDrawCommands();
		Immediate.Draw({.VertexCount = 0, .InstanceCount = 4});
		Immediate.DrawIndexed({.IndexCount = 4, .InstanceCount = 0});
		EXPECT_EQ(Immediate.WaitAndGetNumRecordedCommands(), BeforeNoOps);
		EXPECT_EQ(Immediate.WaitAndGetNumRecordedDrawCommands(), DrawsBeforeNoOps);

		const FRHIDrawArguments DrawArguments{7, 3, 2, 5};
		const FRHIDrawIndexedArguments IndexedArguments{9, 4, 6, -2, 8};
		BeginIndexedDraw(Immediate);
		Immediate.Draw(DrawArguments);
		Immediate.DrawIndexed(IndexedArguments);
		Immediate.EndRenderPass();
		EXPECT_EQ(Immediate.WaitAndGetNumRecordedDrawCommands(), DrawsBeforeNoOps + 2);
		Executor.Submit(ERHISubmitFlags::None);
		EXPECT_EQ(Immediate.WaitAndGetNumRecordedDrawCommands(), DrawsBeforeNoOps + 2);

		EXPECT_EQ(Context.ObservedDrawArguments, DrawArguments);
		EXPECT_EQ(Context.ObservedDrawIndexedArguments, IndexedArguments);
	}

	TEST(FRHICommandListTests, RecordedDrawCountMovesWithFiniteCommandList)
	{
		FRHICommandList Source;
		Source.SwitchPipeline(ERHIPipeline::Graphics);
		BeginIndexedDraw(Source);
		Source.Draw({.VertexCount = 3});
		Source.DrawIndexed({.IndexCount = 6, .InstanceCount = 2});
		Source.EndRenderPass();
		EXPECT_EQ(Source.WaitAndGetNumRecordedDrawCommands(), 2u);

		FRHICommandList Destination(std::move(Source));
		EXPECT_EQ(Destination.WaitAndGetNumRecordedDrawCommands(), 2u);
		EXPECT_EQ(Source.WaitAndGetNumRecordedDrawCommands(), 0u);

		FRecordingCommandContext Context;
		FRHICommandListExecutor Executor(Context);
		Destination.FinishRecording();
		Executor.GetImmediateCommandList().QueueCommandList(std::move(Destination));
		EXPECT_EQ(Destination.GetPipeline(), ERHIPipeline::None);
		EXPECT_EQ(Destination.WaitAndGetNumRecordedDrawCommands(), 0u);
		Executor.Submit(ERHISubmitFlags::None);
		ASSERT_TRUE(Context.ObservedDrawArguments);
		ASSERT_TRUE(Context.ObservedDrawIndexedArguments);
		EXPECT_EQ(Context.ObservedDrawArguments->VertexCount, 3u);
		EXPECT_EQ(Context.ObservedDrawIndexedArguments->IndexCount, 6u);
	}

	TEST(FRHICommandListTests, RepeatedBindingsOwnArenaSnapshots)
	{
		struct FContext final : FRecordingCommandContext
		{
			uint32 Calls = 0;
			FRHIResource* Expected = nullptr;
			void RHISetShaderParameters(FRHIShader*, const std::span<const FRHIShaderParameterResource>& Parameters) override
			{
				ASSERT_EQ(Parameters.size(), 2u);
				EXPECT_EQ(Parameters[0].Resource, Expected);
				EXPECT_EQ(Parameters[1].Resource, Expected);
				EXPECT_EQ(Parameters[1].BindingIndex, 1u);
				++Calls;
			}
		} Context;
		auto Shader = MakeRefCount<FRHIShader>(FRHIShaderDesc(EShaderFrequency::Vertex, FXxHash128{}));
		auto Buffer = MakeRefCount<FRHIBuffer>(FRHIBufferCreateDesc::Create(
			"RepeatedBuffer", 64, 16, EBufferUsageFlags::UniformBuffer));
		Context.Expected = Buffer.GetReference();
		FRHICommandListExecutor Executor(Context);
		auto& Commands = Executor.GetImmediateCommandList();
		Commands.SwitchPipeline(ERHIPipeline::Graphics);
		FRHIShaderParameterResource Bindings[]{
			{.Resource = Context.Expected, .Size = 16},
			{.Resource = Context.Expected, .BindingIndex = 1, .Size = 16}};
		Commands.SetGraphicsPipelineState(*MakeRefCount<FRHIGraphicsPipelineState>());
		for (uint32 Index = 0; Index < 1024; ++Index)
			Commands.SetShaderParameters(Shader, Bindings);
		Bindings[0] = {};
		Bindings[1] = {};
		EXPECT_EQ(Buffer->GetRefCount(), 2049u);
		Executor.Submit(ERHISubmitFlags::None);
		EXPECT_EQ(Context.Calls, 1024u);
		EXPECT_EQ(Buffer->GetRefCount(), 1u);
	}

	TEST(FRHICommandListTests, PartialBindingsRetainResolvedSlotsUntilStorageRetires)
	{
		FRecordingCommandContext Context;
		Context.bRetainGPUStorage = true;
		FRHICommandListExecutor Executor(Context);
		auto Shader = MakeRefCount<FRHIShader>(FRHIShaderDesc(EShaderFrequency::Vertex, FXxHash128{}));
		auto Buffer = MakeRefCount<FRHIBuffer>(FRHIBufferCreateDesc::Create(
			"PartialBuffer", 64, 16, EBufferUsageFlags::UniformBuffer));
		FRHIShaderParameterResource Bindings[]{
			{.Resource = Buffer.GetReference(), .Size = 16},
			{.BindingIndex = 3}};
		{
			FRHICommandList Discarded;
			Discarded.SwitchPipeline(ERHIPipeline::Graphics);
			Discarded.SetShaderParameters(Shader, Bindings);
			EXPECT_EQ(Buffer->GetRefCount(), 2u);
		}
		EXPECT_EQ(Buffer->GetRefCount(), 1u);

		auto& Commands = Executor.GetImmediateCommandList();
		Commands.SwitchPipeline(ERHIPipeline::Graphics);
		Commands.SetGraphicsPipelineState(*MakeRefCount<FRHIGraphicsPipelineState>());
		Commands.SetShaderParameters(Shader, Bindings);
		Commands.SetShaderParameters(Shader, std::span(Bindings).last(1));
		Executor.Submit(ERHISubmitFlags::None);
		ASSERT_EQ(Context.ObservedShaderParameters.size(), 1u);
		EXPECT_EQ(Context.ObservedShaderParameters[0].BindingIndex, 3u);
		EXPECT_EQ(Context.ObservedShaderParameters[0].Resource, nullptr);
		EXPECT_EQ(Buffer->GetRefCount(), 2u);
		Context.GPUStorage.clear();
		EXPECT_EQ(Buffer->GetRefCount(), 1u);
	}

	TEST(FRHICommandListTests, VariablePayloadBytesAreChargedOnce)
	{
		auto Shader = MakeRefCount<FRHIShader>(FRHIShaderDesc(EShaderFrequency::Vertex, FXxHash128{}));
		auto Measure = [&](size_t Count) {
			FRecordingCommandContext Context;
			FRHICommandListExecutor Executor(Context);
			auto& Commands = Executor.GetImmediateCommandList();
			Commands.SwitchPipeline(ERHIPipeline::Graphics);
			FRHIShaderParameterResource Bindings[2]{};
			uint32 Words[2]{};
			Commands.SetGraphicsPipelineState(*MakeRefCount<FRHIGraphicsPipelineState>());
			Commands.SetShaderParameters(Shader, std::span(Bindings).first(Count));
			Commands.PushConstants(EShaderStageFlags::Vertex, 0, static_cast<uint32>(Count * sizeof(uint32)), Words);
			Executor.Submit(ERHISubmitFlags::None);
			return Executor.GetStats().RecordedPayloadBytes;
		};
		EXPECT_EQ(Measure(2) - Measure(1), sizeof(FRHIShaderParameterResource) + sizeof(uint32));
	}

	TEST(FRHICommandListTests, PreparedTextureBindingsKeepDefaultTextureAndExplicitView)
	{
		auto Shader = MakeRefCount<FRHIShader>(FRHIShaderDesc(EShaderFrequency::Vertex, FXxHash128{}));
		auto Texture = MakeRefCount<FRHITexture>(FRHITextureCreateDesc::Create2D(
			"ShaderTexture", 4, 4, EPixelFormat::RGBA8_UNORM).SetFlags(ETextureCreateFlags::ShaderResource));
		auto View = MakeRefCount<FRHIShaderResourceView>(Texture.GetReference(), FRHIViewDesc::CreateTextureSRV());
		const FRHIShaderParameterResource Parameters[]{
			{.Resource = Texture.GetReference(), .Type = ERHIBindingType::Texture},
			{.Resource = View.GetReference(), .BindingIndex = 1, .Type = ERHIBindingType::Texture}};
		const auto Batch = FRHIShaderParameterBatch::Create(Shader.GetReference(), Parameters);
		ASSERT_TRUE(Batch);
		EXPECT_EQ(Batch->GetParameters()[0].Resource, Texture.GetReference());
		EXPECT_EQ(Batch->GetParameters()[1].Resource, View.GetReference());
	}

	TEST(FRHICommandListTests, PreparedParametersRetainCanonicalResourcesAcrossRepeatedReplay)
	{
		FRecordingCommandContext Context;
		FRHICommandListExecutor Executor(Context);
		auto& Immediate = Executor.GetImmediateCommandList();
		auto Buffer = MakeRefCount<FRHIBuffer>(FRHIBufferCreateDesc::Create(
			"PreparedBuffer", 64, 16, EBufferUsageFlags::UniformBuffer));
		auto Shader = MakeRefCount<FRHIShader>(FRHIShaderDesc(EShaderFrequency::Vertex, FXxHash128{}));
		std::vector<FRHIShaderParameterResource> Parameters{{
			.Resource = Buffer.GetReference(), .SetIndex = 1, .BindingIndex = 2,
			.Type = ERHIBindingType::UniformBufferDynamic, .Offset = 16, .Size = 32}};
		auto Batch = FRHIShaderParameterBatch::Create(Shader.GetReference(), Parameters);
		ASSERT_TRUE(Batch);
		ASSERT_EQ(Batch->GetParameters().size(), 1u);
		ASSERT_EQ(Batch->GetParameters()[0].Resource, Buffer.GetReference());
		EXPECT_EQ(Batch->GetParameters()[0].Size, 32u);
		Parameters[0].Resource = nullptr;
		Parameters[0].Offset = 48;
		Immediate.SwitchPipeline(ERHIPipeline::Graphics);
		Immediate.SetGraphicsPipelineState(*MakeRefCount<FRHIGraphicsPipelineState>());
		Immediate.SetPreparedShaderParameters(Batch);
		Executor.Submit(ERHISubmitFlags::None);
		ASSERT_EQ(Context.ObservedShaderParameters.size(), 1u);
		EXPECT_EQ(Context.ObservedShaderParameters[0].Resource, Buffer.GetReference());
		EXPECT_EQ(Context.ObservedShaderParameters[0].Offset, 16u);
		Immediate.SetPreparedShaderParameters(Batch);
		std::weak_ptr<const FRHIShaderParameterBatch> WeakBatch = Batch;
		Batch.reset();
		EXPECT_FALSE(WeakBatch.expired());
		Executor.Submit(ERHISubmitFlags::None);
		EXPECT_EQ(Context.ObservedShaderParameters[0].Resource, Buffer.GetReference());
		EXPECT_TRUE(WeakBatch.expired());
		RHIFlushDeferredResources();
		EXPECT_EQ(Buffer->GetRefCount(), 1u);
		EXPECT_EQ(Shader->GetRefCount(), 1u);
	}

	TEST(FRHICommandListTests, PreparedParametersRejectMissingResourcesAndInvalidRanges)
	{
		auto Buffer = MakeRefCount<FRHIBuffer>(FRHIBufferCreateDesc::Create(
			"InvalidPreparedBuffer", 64, 16, EBufferUsageFlags::UniformBuffer));
		auto Shader = MakeRefCount<FRHIShader>(FRHIShaderDesc(EShaderFrequency::Vertex, FXxHash128{}));
		std::vector<FRHIShaderParameterResource> Parameters{{
			.Resource = Buffer.GetReference(), .Type = ERHIBindingType::UniformBufferDynamic,
			.Offset = 48, .Size = 32}};
		EXPECT_FALSE(FRHIShaderParameterBatch::Create(Shader.GetReference(), Parameters));
		Parameters[0].Offset = 0;
		Parameters[0].Resource = nullptr;
		EXPECT_FALSE(FRHIShaderParameterBatch::Create(Shader.GetReference(), Parameters));
		EXPECT_FALSE(FRHIShaderParameterBatch::Create(nullptr, {}));
		Parameters[0].Resource = Buffer.GetReference();
		Parameters[0].Type = ERHIBindingType::Texture;
		EXPECT_FALSE(FRHIShaderParameterBatch::Create(Shader.GetReference(), Parameters));
	}

	TEST(FRHICommandListTests, GraphicsPayloadsAreOwnedUntilReplay)
	{
		FRecordingCommandContext Context;
		FRHICommandListExecutor Executor(Context);
		FRHICommandListImmediate& Immediate = Executor.GetImmediateCommandList();
		TRefCountPtr<FRHITexture> Texture = MakeRefCount<FRHITexture>(
			FRHITextureCreateDesc::Create2D("RecordedTexture", 1, 1, EPixelFormat::RGBA8_UNORM)
				.SetFlags(ETextureCreateFlags::RenderTargetable));
		TRefCountPtr<FRHIBuffer> Buffer = MakeRefCount<FRHIBuffer>(
			FRHIBufferCreateDesc::Create(
				"RecordedBuffer", 64, 16, EBufferUsageFlags::UniformBuffer));
		TRefCountPtr<FRHIShader> Shader = MakeRefCount<FRHIShader>(
			FRHIShaderDesc(EShaderFrequency::Vertex, FXxHash128{}));
		FGraphicsPipelineStateRHIRef PipelineState =
			MakeRefCount<FRHIGraphicsPipelineState>();

		FRHIRenderPassInfo PassInfo;
		PassInfo.ColorRenderTargets[0] = Texture.GetReference();
		PassInfo.ColorClearValues[0] = FClearValueBinding(1, 2, 3, 4);
		Durin::FByteBuffer PushBytes = MakeByteVector({1, 2, 3, 4});
		std::vector<FRHIShaderParameterResource> Parameters{
			{.Resource = Buffer.GetReference(), .SetIndex = 1, .BindingIndex = 2,
				.ArrayElement = 0, .Type = ERHIBindingType::UniformBuffer,
				.Offset = 16, .Size = 32},
			{.Resource = Buffer.GetReference(), .SetIndex = 1, .BindingIndex = 2,
				.ArrayElement = 1, .Type = ERHIBindingType::UniformBuffer,
				.Offset = 16, .Size = 32}};

		Immediate.SwitchPipeline(ERHIPipeline::Graphics);
		Immediate.SetGraphicsPipelineState(*PipelineState);
		Immediate.BeginRenderPass(PassInfo, "OwnedPayloadPass");
		Immediate.PushConstants(
			EShaderStageFlags::Vertex, 4, static_cast<uint32>(PushBytes.size()), PushBytes.data());
		Immediate.SetShaderParameters(Shader.GetReference(), Parameters);
		Immediate.EndRenderPass();

		PassInfo.ColorRenderTargets[0] = nullptr;
		PassInfo.ColorClearValues[0] = FClearValueBinding(9, 9, 9, 9);
		std::fill(PushBytes.begin(), PushBytes.end(), std::byte{9});
		Parameters[0].Resource = nullptr;
		Parameters[0].BindingIndex = 99;
		EXPECT_GT(Texture->GetRefCount(), 1u);
		EXPECT_GT(Buffer->GetRefCount(), 1u);
		EXPECT_GT(Shader->GetRefCount(), 1u);
		EXPECT_GT(PipelineState->GetRefCount(), 1u);

		Executor.Submit(ERHISubmitFlags::None);

		EXPECT_EQ(Context.ObservedColorTarget, Texture.GetReference());
		EXPECT_FALSE(Context.bHadExplicitColorView);
		EXPECT_EQ(Context.ObservedClearValue, (std::array<float, 4>{1, 2, 3, 4}));
		EXPECT_EQ(Context.ObservedPushConstants, MakeByteVector({1, 2, 3, 4}));
		ASSERT_EQ(Context.ObservedShaderParameters.size(), 2u);
		EXPECT_EQ(Context.ObservedShader, Shader.GetReference());
		EXPECT_EQ(Context.ObservedShaderParameters[0].Resource, Buffer.GetReference());
		EXPECT_EQ(Context.ObservedShaderParameters[0].BindingIndex, 2u);
		EXPECT_EQ(Context.ObservedShaderParameters[0].ArrayElement, 0u);
		EXPECT_EQ(Context.ObservedShaderParameters[1].ArrayElement, 1u);
		RHIFlushDeferredResources();
		EXPECT_EQ(Texture->GetRefCount(), 1u);
		EXPECT_EQ(Buffer->GetRefCount(), 1u);
		EXPECT_EQ(Shader->GetRefCount(), 1u);
		EXPECT_EQ(PipelineState->GetRefCount(), RHIValidation::IsEnabled() ? 2u : 1u);
	}

	static auto CommandListQueues(bool bIndependent) -> FRHIQueueCapabilities
	{
		return {.Compute = {bIndependent ? 1u : 0u}, .bIndependentCompute = bIndependent};
	}

	TEST(FRHICommandListTests, DeviceDecoratorPreservesNativeResultsAndScopedContextLifetime)
	{
#if !ENABLE_RHI_VALIDATION
		static_assert(!RHIValidation::IsEnabled());
		static_assert(std::is_empty_v<RHIValidation::FContextScope>);
#endif
		EXPECT_FALSE(RHIValidation::CreateDevice(nullptr));
		struct FDevice final : FIndirectTestRHI
		{
			FRecordingCommandContext Default;
			auto RHIGetDefaultContext() -> IRHICommandContext* override { return &Default; }
			auto RHIGetCommandContext(ERHIPipeline) noexcept -> FRecordingContext override { return {}; }
			void Shutdown() override
			{
				EXPECT_EQ(&Default.GetHighestLevelContext(), &Default);
				FIndirectTestRHI::Shutdown();
			}
		};
		for (int Cycle = 0; Cycle < 2; ++Cycle)
		{
			auto Device = RHIValidation::CreateDevice(std::make_unique<FDevice>());
			auto* Native = CastDynamicRHI<FDevice>(Device.get());
			ASSERT_TRUE(Native);
			EXPECT_EQ(Device.get() != Native, RHIValidation::IsEnabled());
			EXPECT_EQ(Device->RHIGetCapabilities(), Native->RHIGetCapabilities());
			EXPECT_FALSE(Device->RHICreateComputePipelineState({}, {}));
			EXPECT_FALSE(FRHISubmissionTestAccess::Acquire(*Device, ERHIPipeline::Graphics).Get());
			auto* Default = Device->RHIGetDefaultContext();
			ASSERT_TRUE(Default);
			{
				FRHICommandListExecutor FromNative(Native->Default);
				FRHICommandListExecutor FromOuter(*Default);
				RHIValidation::FContextScope Override;
				EXPECT_EQ(Override.Get(Default), Default);
				EXPECT_EQ(Override.Get(&Native->Default), Default);
			}
			EXPECT_EQ(&Native->Default.GetHighestLevelContext(), Default);
			Device->Shutdown();
			EXPECT_FALSE(Device->RHIGetCapabilities());
		}

		FRecordingCommandContext External;
		{
			FRHICommandListExecutor Executor(External);
			EXPECT_EQ(&External.GetHighestLevelContext() != &External, RHIValidation::IsEnabled());
		}
		EXPECT_EQ(&External.GetHighestLevelContext(), &External);
	}

	TEST(FRHICommandListTests, SerialListsUseDeviceContextsAcrossPipelineChanges)
	{
		struct FOwner final : FRecordingCommandContext, FIndirectTestRHI
		{
			using FIndirectTestRHI::FIndirectTestRHI;
			auto RHIGetDefaultContext() -> IRHICommandContext* override { return this; }
		};

		for (bool bIndependent : {false, true})
		{
			SCOPED_TRACE(bIndependent);
			FRecordingCommandContext Compute;
			auto Device = RHIValidation::CreateDevice(std::make_unique<FOwner>(CommandListQueues(bIndependent)));
			auto& Graphics = *CastDynamicRHI<FOwner>(Device.get());
			TGuardValue<FDynamicRHI*> Scope(GDynamicRHI, Device.get());
			Graphics.SecondaryQueue = &Compute;
			Compute.GraphicsQueue = &Graphics;
			EXPECT_EQ(&Graphics.GetHighestLevelContext(), &Graphics);
			EXPECT_EQ(&Compute.GetHighestLevelContext(), &Compute);
			auto* Default = Device->RHIGetDefaultContext();
			ASSERT_NE(Default, nullptr);
			EXPECT_EQ(Default, Device->RHIGetDefaultContext());
			EXPECT_EQ(&Graphics.GetHighestLevelContext(), Default);
			EXPECT_EQ(&Default->GetHighestLevelContext(), Default);
			EXPECT_EQ(&Compute.GetHighestLevelContext(), &Compute);
			EXPECT_EQ(&Default->GetLowestLevelContext(), &Graphics);
			EXPECT_EQ(Default != &Graphics, RHIValidation::IsEnabled());
			auto* Queue = Default->RHIGetQueueContext(Graphics.RHIGetQueueCapabilities().Compute);
			ASSERT_NE(Queue, nullptr);
			EXPECT_EQ(Queue, Default->RHIGetQueueContext(Graphics.RHIGetQueueCapabilities().Compute));
			EXPECT_EQ(Queue == Default, !bIndependent);
			EXPECT_EQ(&Queue->GetLowestLevelContext().GetHighestLevelContext(), Queue);
			EXPECT_EQ(&Queue->GetLowestLevelContext(), bIndependent ? &Compute : &Graphics);
			EXPECT_EQ(Queue != &Queue->GetLowestLevelContext(), RHIValidation::IsEnabled());
			FRHICommandListExecutor Executor;
			FRHICommandList List;
			auto Pipeline = MakeRefCount<FRHIComputePipelineState>();
			for (uint32 Index = 0; Index < 2; ++Index)
			{
				List.SwitchPipeline(ERHIPipeline::Graphics);
				List.SetViewport(Index, 0, 0, 16, 16, 1);
				if (bIndependent) List.SwitchPipeline(ERHIPipeline::AsyncCompute);
				List.SetComputePipelineState(*Pipeline);
				List.Dispatch(1, 1, 1);
			}
			List.FinishRecording();
			Executor.GetImmediateCommandList().QueueCommandList(std::move(List));
			Executor.Submit(ERHISubmitFlags::None);
			EXPECT_EQ(Queue->GetPipeline(), bIndependent ? ERHIPipeline::AsyncCompute : ERHIPipeline::Graphics);
			EXPECT_EQ(Queue->GetLowestLevelContext().GetPipeline(), Queue->GetPipeline());
			if (bIndependent)
			{
				EXPECT_EQ(Graphics.Operations, (std::vector<std::string>{"Viewport0", "Viewport1"}));
				EXPECT_EQ(std::ranges::count(Compute.Operations, "Dispatch"), 2);

#if ENABLE_RHI_VALIDATION
				if (RHIValidation::IsEnabled())
				{
					auto Buffer = MakeRefCount<FTestBuffer>(64);
					auto Image = MakeRefCount<FRHITexture>(FRHITextureCreateDesc::Create2D(
						"Use", 8, 8, EPixelFormat::RGBA8_UNORM).SetFlags(ETextureCreateFlags::ShaderResource));
					constexpr auto Read = ERHIAccess::ComputeShaderRead;
					const auto Bytes = FRHITransitionInfo::Whole(Buffer.GetReference(), ERHIAccess::Discard, Read);
					const auto Texture = FRHITransitionInfo::Whole(Image.GetReference(), ERHIAccess::Discard, Read);
					auto UseBuffer = [&] { Compute.ValidateAccess({Buffer}, Read); };
					auto UseImage = [&] {
						Compute.ValidateAccess({Image, Texture.Range}, Read, RHIValidation::EAccessCheck::Binding);
					};
					RHIValidation::SetAccess(Bytes, Read, ERHIPipeline::Graphics);
					RHIValidation::SetAccess(Texture, Read, ERHIPipeline::Graphics);
					EXPECT_DEATH({ UseBuffer(); Queue->RHISubmitCommands(); }, "RHI buffer use mismatch");
					EXPECT_DEATH({ UseImage(); Queue->RHISubmitCommands(); }, "RHI texture use mismatch");
					RHIValidation::SetAccess(Bytes, Read, ERHIPipeline::All);
					RHIValidation::SetAccess(Texture, Read, ERHIPipeline::All);
					UseBuffer();
					UseImage();
					Queue->RHISubmitCommands();
				}
#endif

				Compute.Operations.clear();
				FRHICommandList Async;
				Async.SwitchPipeline(ERHIPipeline::AsyncCompute);
				Async.SwitchPipeline(ERHIPipeline::None);
				Async.SwitchPipeline(ERHIPipeline::AsyncCompute);
				Async.SetComputePipelineState(*Pipeline);
				Async.Dispatch(1, 1, 1);
				Async.FinishRecording();
				Executor.GetImmediateCommandList().QueueCommandList(std::move(Async));
				Executor.Submit(ERHISubmitFlags::None);
				EXPECT_EQ(std::ranges::count(Compute.Operations, "Dispatch"), 1);
			}
			else
			{
				EXPECT_EQ(std::ranges::count(Graphics.Operations, "Dispatch"), 2);
				EXPECT_TRUE(Compute.Operations.empty());
			}
		}
	}

	TEST_F(FScheduledCommandListTests, SerialChildrenKeepTimingAndDiagnosticScopesAcrossQueueSwitch)
	{
		FScopedTranslateBudget Budget(0);
		Budget.Probe.bForceSerial = true;
		FIndirectTestRHI RHI(CommandListQueues(true));
		TGuardValue<FDynamicRHI*> Active(GDynamicRHI, &RHI);
		FRecordingCommandContext Graphics, Async;
		Graphics.SecondaryQueue = &Async;
		FRHICommandListExecutor Executor(Graphics);
		auto& Parent = Executor.GetImmediateCommandList();
		auto Query = MakeRefCount<FTestGPUTimingQuery>();
		Parent.SwitchPipeline(ERHIPipeline::AsyncCompute);
		Parent.SwitchPipeline(ERHIPipeline::Graphics);
		Parent.BeginDiagnosticRegion("Split");
		Parent.BeginGPUTimingQuery(Query);
		RecordTwoChildDraws(Parent);
		Parent.EndGPUTimingQuery(Query);
		Parent.EndDiagnosticRegion();
		Executor.SubmitFence(ERHISubmitFlags::None).Wait();
		EXPECT_EQ(Graphics.Operations, (std::vector<std::string>{
			"BeginRegion:Split", "BeginTiming", "BeginRenderPass", "PipelineState", "Draw1", "PipelineState", "Draw2",
			"EndRenderPass", "EndTiming", "EndRegion"}));
		EXPECT_TRUE(Async.Operations.empty());
	}

	TEST(FRHICommandListTests, PipelineActivationRoutesDispatchAndRestoresGraphics)
	{
		FIndirectTestRHI RHI(CommandListQueues(true));
		TGuardValue<FDynamicRHI*> Scope(GDynamicRHI, &RHI);
		FRecordingCommandContext Graphics, Async;
		Graphics.SecondaryQueue = &Async;
		Async.GraphicsQueue = &Graphics;
		Graphics.bRetainGPUStorage = Async.bRetainGPUStorage = true;
		FRHICommandListExecutor Executor(Graphics);
		auto& Commands = Executor.GetImmediateCommandList();
		auto Pipeline = MakeRefCount<FRHIComputePipelineState>();
		auto Dispatch = [&](FRHIComputeCommandList& List) {
			List.SetComputePipelineState(*Pipeline);
			List.Dispatch(1, 1, 1);
		};

		EXPECT_EQ(Commands.SwitchPipeline(ERHIPipeline::Graphics), ERHIPipeline::None);
		Dispatch(Commands);
		EXPECT_EQ(Commands.SwitchPipeline(ERHIPipeline::AsyncCompute), ERHIPipeline::Graphics);
		Dispatch(Commands);
		Commands.ImmediateFlush(EImmediateFlushType::FlushRHIThread);
		ASSERT_EQ(Async.Operations, (std::vector<std::string>{"ComputePipelineState", "Dispatch"}));
		Commands.Dispatch(2, 1, 1);
		EXPECT_EQ(Commands.SwitchPipeline(ERHIPipeline::None), ERHIPipeline::AsyncCompute);
		Commands.PollReadbacks();
		Commands.ImmediateFlush(EImmediateFlushType::FlushRHIThread);
		ASSERT_EQ(Graphics.GPUStorage.size(), 2u);
		EXPECT_EQ(Graphics.GPUStorage, Async.GPUStorage);
		EXPECT_EQ(Async.Operations.back(), "ReturnToGraphics");
		Commands.SwitchPipeline(ERHIPipeline::Graphics);
		Commands.BeginGPUSubmission({.Queue = RHI.RHIGetQueueCapabilities().Compute});
		EXPECT_EQ(Commands.GetPipeline(), ERHIPipeline::AsyncCompute);
		EXPECT_DEATH({
			FRHICommandList WrongQueue;
			WrongQueue.SwitchPipeline(ERHIPipeline::Graphics);
			WrongQueue.SetViewport(1, 0, 0, 16, 16, 1);
			WrongQueue.SwitchPipeline(ERHIPipeline::AsyncCompute);
			WrongQueue.FinishRecording();
			Commands.QueueCommandList(std::move(WrongQueue));
			Commands.EndGPUSubmission();
			Executor.Submit(ERHISubmitFlags::None);
		}, "submission queue");
		Dispatch(Commands);
		Commands.EndGPUSubmission();
		EXPECT_EQ(Commands.GetPipeline(), ERHIPipeline::Graphics);
		Commands.SetViewport(3, 0, 0, 16, 16, 1);
		Executor.Submit(ERHISubmitFlags::None);
		EXPECT_EQ(Graphics.Operations, (std::vector<std::string>{"ComputePipelineState", "Dispatch", "SubmitToGPU", "SubmitToGPU", "Viewport3"}));
		EXPECT_EQ(Async.Operations, (std::vector<std::string>{"ComputePipelineState", "Dispatch", "Dispatch",
			"ReturnToGraphics", "BeginSubmission", "ComputePipelineState", "Dispatch", "EndSubmission", "ReturnToGraphics"}));
		EXPECT_EQ(Graphics.GetPipeline(), ERHIPipeline::Graphics);
		EXPECT_FALSE(Async.bStorageAttached);
	}

	TEST(FRHICommandListTests, SingleQueueRequiresGraphicsForCompute)
	{
		FIndirectTestRHI RHI;
		EXPECT_TRUE(RHI.RHIGetQueueCapabilities().Queues.empty());
		EXPECT_FALSE(RHI.RHIGetQueueCapabilities().bSplitBarriers);
		TGuardValue<FDynamicRHI*> Scope(GDynamicRHI, &RHI);
		FRecordingCommandContext Context;
		FRHICommandListExecutor Executor(Context);
		auto& Commands = Executor.GetImmediateCommandList();
		EXPECT_DEATH(Commands.SwitchPipeline(ERHIPipeline::AsyncCompute), "independent compute queue");
		Commands.SwitchPipeline(ERHIPipeline::Graphics);
		auto Pipeline = MakeRefCount<FRHIComputePipelineState>();
		Commands.SetComputePipelineState(*Pipeline);
		Commands.Dispatch(1, 1, 1);
		EXPECT_EQ(Commands.SwitchPipeline(ERHIPipeline::None), ERHIPipeline::Graphics);
		EXPECT_EQ(Commands.GetPipeline(), ERHIPipeline::None);
		Executor.Submit(ERHISubmitFlags::None);
		EXPECT_EQ(Context.Operations, (std::vector<std::string>{"ComputePipelineState", "Dispatch"}));
	}

	TEST(FRHICommandListTests, ComputePayloadsReplayInOrderAndRetainOwners)
	{
		FRecordingCommandContext Context;
		FRHICommandListExecutor Executor(Context);
		FRHICommandListImmediate& Immediate = Executor.GetImmediateCommandList();
		FComputePipelineStateRHIRef Pipeline =
			MakeRefCount<FRHIComputePipelineState>();
		FShaderRHIRef Shader = MakeRefCount<FRHIShader>(FRHIShaderDesc(
			EShaderFrequency::Compute, FXxHash128{17, 0}));
		FBufferRHIRef Buffer = MakeRefCount<FRHIBuffer>(
			FRHIBufferCreateDesc::Create("ComputeBuffer", 64, 4,
				EBufferUsageFlags::StructuredBuffer
					| EBufferUsageFlags::UnorderedAccess));
		std::array<uint32, 1> Push{23};
		auto UAV = MakeRefCount<FRHIUnorderedAccessView>(Buffer, FRHIViewDesc::CreateBufferUAV());
		std::vector<FRHIShaderParameterResource> Parameters{{
			.Resource = UAV.GetReference(), .SetIndex = 0, .BindingIndex = 0,
			.Type = ERHIBindingType::BufferUAV}};

		Immediate.SwitchPipeline(ERHIPipeline::Graphics);
		Immediate.SetComputePipelineState(*Pipeline);
		Immediate.SetShaderParameters(Shader.GetReference(), Parameters);
		Immediate.PushConstants(EShaderStageFlags::Compute, 0, sizeof(Push), Push.data());
		Immediate.Dispatch(3, 2, 1);
		Parameters[0].Resource = nullptr;
		Push[0] = 99;
		EXPECT_GT(Pipeline->GetRefCount(), 1u);
		EXPECT_GT(Shader->GetRefCount(), 1u);
		EXPECT_GT(Buffer->GetRefCount(), 1u);

		Executor.Submit(ERHISubmitFlags::None);

		EXPECT_EQ(Context.Operations,
			(std::vector<std::string>{"ComputePipelineState", "ShaderParameters",
				"PushConstants", "Dispatch"}));
		EXPECT_EQ(Context.ObservedDispatch,
			(std::optional<std::array<uint32, 3>>{{3, 2, 1}}));
		EXPECT_EQ(Context.ObservedPushConstants, MakeByteVector({23, 0, 0, 0}));
		ASSERT_EQ(Context.ObservedShaderParameters.size(), 1u);
		EXPECT_EQ(Context.ObservedShaderParameters[0].Resource,
			UAV.GetReference());
	}

	TEST(FRHICommandListTests, DiagnosticRegionNamesAndDeepNestingDoNotRejectRecording)
	{
		FRecordingCommandContext Context;
		FRHICommandListExecutor Executor(Context);
		auto& Immediate = Executor.GetImmediateCommandList();
		FRHICommandListBase::ResetInvalidDiagnosticRegionCount();
		const std::string LongName(1024, 'x');
		Immediate.BeginDiagnosticRegion(LongName);
		Immediate.BeginDiagnosticRegion({});
		for (uint32 Index = 0; Index < 80; ++Index) Immediate.BeginDiagnosticRegion("Deep");
		EXPECT_EQ(Immediate.GetDiagnosticRegionDepth(), 82u);
		for (uint32 Index = 0; Index < 82; ++Index) Immediate.EndDiagnosticRegion();
		Executor.Submit(ERHISubmitFlags::None);
		ASSERT_EQ(Context.Operations.size(), 164u);
		EXPECT_EQ(Context.Operations[0], "BeginRegion:" + LongName);
		EXPECT_EQ(Context.Operations[1], "BeginRegion:Unnamed");
		EXPECT_EQ(FRHICommandListBase::GetInvalidDiagnosticRegionCount(), 0u);
	}

	TEST(FRHICommandListTests, DiagnosticRegionUnderflowAndUnclosedListsRecoverWithoutLeakingScopes)
	{
		FRecordingCommandContext Context;
		FRHICommandListExecutor Executor(Context);
		FRHICommandListBase::ResetInvalidDiagnosticRegionCount();
		auto& Immediate = Executor.GetImmediateCommandList();
		Immediate.EndDiagnosticRegion();
		EXPECT_EQ(Immediate.GetDiagnosticRegionDepth(), 0u);
		EXPECT_EQ(Immediate.WaitAndGetNumRecordedCommands(), 0u);
		Immediate.BeginDiagnosticRegion("Outer");
		FRHICommandList List;
		List.BeginDiagnosticRegion("Unclosed");
		List.FinishRecording();
		EXPECT_EQ(List.GetDiagnosticRegionDepth(), 0u);
		Immediate.QueueCommandList(std::move(List));
		Immediate.EndDiagnosticRegion();
		Executor.Submit(ERHISubmitFlags::None);
		EXPECT_EQ(Context.Operations, (std::vector<std::string>{
			"BeginRegion:Outer", "BeginRegion:Unclosed", "EndRegion", "EndRegion"}));
		EXPECT_EQ(FRHICommandListBase::GetInvalidDiagnosticRegionCount(), 2u);
		FRHICommandListBase::ResetInvalidDiagnosticRegionCount();
	}

	TEST(FRHICommandListTests, DiagnosticRegionsDoNotRelaxTimingSubmissionRules)
	{
		FRecordingCommandContext Context;
		FRHICommandListExecutor Executor(Context);
		auto& Immediate = Executor.GetImmediateCommandList();
		auto Query = MakeRefCount<FTestGPUTimingQuery>();
		Immediate.BeginDiagnosticRegion("Outer");
		Immediate.BeginGPUTimingQuery(Query);
		EXPECT_FALSE(Immediate.CanDispatchToRHIThread());
		Immediate.EndGPUTimingQuery(Query);
		EXPECT_TRUE(Immediate.CanDispatchToRHIThread());
		Immediate.EndDiagnosticRegion();
		Executor.Submit(ERHISubmitFlags::None);
	}

	TEST_F(FScheduledCommandListTests, DiagnosticRegionsOwnNamesAndNestAcrossDispatchAndRenderPassBoundaries)
	{
		ForEachReplayMode([](FRHICommandListExecutor& Executor, FRecordingCommandContext& Context, bool) {
			auto& Immediate = Executor.GetImmediateCommandList();
			Immediate.SwitchPipeline(ERHIPipeline::Graphics);
			std::string OuterName = "Outer";
			Immediate.BeginDiagnosticRegion(OuterName);
			OuterName = "Mutated";
			Immediate.BeginDiagnosticRegion("Nested");
			const auto Prefix = Immediate.DispatchToRHIThread();
			EXPECT_FALSE(Prefix.IsCompleted());
			EXPECT_EQ(Immediate.GetDiagnosticRegionDepth(), 2u);
			EXPECT_TRUE(Immediate.CanDispatchToRHIThread());
			Executor.Submit(ERHISubmitFlags::SubmitToGPU);
			Immediate.BeginRenderPass({}, "Pass");
			EXPECT_FALSE(Immediate.CanDispatchToRHIThread());
			Immediate.EndDiagnosticRegion();
			Immediate.BeginDiagnosticRegion("Inner");
			Immediate.EndRenderPass();
			EXPECT_TRUE(Immediate.CanDispatchToRHIThread());
			Executor.Submit(ERHISubmitFlags::SubmitToGPU);
			Immediate.EndDiagnosticRegion();
			Immediate.EndDiagnosticRegion();
			EXPECT_EQ(Immediate.GetDiagnosticRegionDepth(), 0u);
			Executor.SubmitFence(ERHISubmitFlags::None).Wait();
			EXPECT_TRUE(Prefix.IsCompleted());
			EXPECT_EQ(Context.Operations, (std::vector<std::string>{
				"BeginRegion:Outer", "BeginRegion:Nested", "SubmitToGPU", "BeginRenderPass", "EndRegion",
				"BeginRegion:Inner", "EndRenderPass", "SubmitToGPU", "EndRegion", "EndRegion"}));
		});
	}

	TEST(FRHICommandListTests, TransitionBatchesOwnDescriptorsAndResourcesUntilReplay)
	{
		FRecordingCommandContext Context;
		FRHICommandListExecutor Executor(Context);
		TRefCountPtr<FTestBuffer> Buffer = MakeRefCount<FTestBuffer>(64);
		FRHITextureCreateDesc TextureDesc = FRHITextureCreateDesc::Create2D(
			"TransitionTexture", 16, 16, EPixelFormat::RGBA8_UNORM)
			.SetFlags(ETextureCreateFlags::ShaderResource);
		TRefCountPtr<FRHITexture> Texture = MakeRefCount<FRHITexture>(TextureDesc);
		std::array Infos{
			FRHITransitionInfo::Whole(Buffer.GetReference(), ERHIAccess::Discard, ERHIAccess::VertexBufferRead),
			FRHITransitionInfo::Whole(Texture.GetReference(), ERHIAccess::Discard, ERHIAccess::GraphicsShaderRead)};
		const auto Expected = Infos;

		FRHICommandList Commands;
		Commands.SwitchPipeline(ERHIPipeline::Graphics);
		Commands.Transition(Infos);
		Commands.FinishRecording();
		Infos[0].RequiredAfter = ERHIAccess::TransferWrite;
		Infos[1].RequiredAfter = ERHIAccess::TransferWrite;
		EXPECT_EQ(Buffer->GetRefCount(), 2u);
		EXPECT_EQ(Texture->GetRefCount(), 2u);

		Executor.GetImmediateCommandList().QueueCommandList(std::move(Commands));
		Executor.Submit(ERHISubmitFlags::None);

		EXPECT_EQ(Context.Operations,
			(std::vector<std::string>{"Transition"}));
		EXPECT_EQ(Context.ObservedBufferTransitions,
			(std::vector<FRHITransitionInfo>{Expected[0]}));
		EXPECT_EQ(Context.ObservedTextureTransitions,
			(std::vector<FRHITransitionInfo>{Expected[1]}));
		ASSERT_EQ(Context.PublishedAccesses.size(), 2u);
		EXPECT_EQ(Context.PublishedAccesses[0].Resource, Buffer.GetReference());
		EXPECT_EQ(Context.PublishedAccesses[1].Resource, Texture.GetReference());
		EXPECT_EQ(Context.PublishedAccesses[0].Pipelines, ERHIPipeline::Graphics);
		EXPECT_EQ(Context.PublishedAccesses[0].Access, ERHIAccess::VertexBufferRead);
		EXPECT_EQ(Context.PublishedAccesses[1].Access, ERHIAccess::GraphicsShaderRead);
		EXPECT_GE(Executor.GetStats().RecordedPayloadBytes,
			2 * sizeof(FRHITransitionInfo)
				+ sizeof(TRefCountPtr<FRHIBuffer>) + sizeof(TRefCountPtr<FRHITexture>));
		Executor.Submit(ERHISubmitFlags::SubmitToGPU);
		EXPECT_EQ(Buffer->GetRefCount(), 1u);
		EXPECT_EQ(Texture->GetRefCount(), 1u);
	}

	namespace
	{
		struct FPublicationContext final : FRecordingCommandContext
		{
			RHIValidation::FContextScope Scope;
			void RHISetTrackedAccess(std::span<const FRHITrackedAccessInfo> Infos) override
			{
				IRHIComputeContext::RHISetTrackedAccess(Infos);
			}
			void Publish(std::span<const FRHITrackedAccessInfo> Infos)
			{
				auto* Context = Scope.Get(this);
				Context->RHISetTrackedAccess(Infos);
				Context->RHISubmitCommands();
			}
		};
	}

	TEST(FRHICommandListTests, PublicationIsVisibleBeforeOrderedValidation)
	{
		auto Buffer = MakeRefCount<FTestBuffer>(64, EBufferUsageFlags::VertexBuffer | EBufferUsageFlags::DestinationCopy);
		auto* Raw = Buffer.GetReference();
		constexpr auto Read = ERHIAccess::VertexBufferRead;
		constexpr auto Write = ERHIAccess::TransferWrite;
		const FRHITrackedAccessInfo Publication{Raw, Read, ERHIPipeline::Graphics};
		FPublicationContext Context;
		auto* Outer = Context.Scope.Get(&Context);
		Outer->RHITransition(std::array{FRHITransitionInfo::Whole(Raw, ERHIAccess::Discard, Write)});
#if ENABLE_RHI_VALIDATION
		if (RHIValidation::IsEnabled())
		{
			EXPECT_DEATH(Context.Publish(std::array{Publication}), "Invalid access publication");
			auto Invalid = Publication;
			Invalid.Pipelines = ERHIPipeline::None;
			EXPECT_DEATH(Outer->RHISetTrackedAccess(std::array{Invalid}), "Invalid access publication pipeline mask");
		}
#endif
		Outer->RHITransition(std::array{FRHITransitionInfo::Whole(Raw, Write, Read)});
		Outer->RHISetTrackedAccess(std::array{Publication});
		// A following Tracked barrier must see publication before submission drains validation.
		EXPECT_EQ(Raw->GetTrackedAccess().Access, Read);
#if ENABLE_RHI_VALIDATION
		const RHIValidation::FResourceIdentity Identity(Raw, 0, 64);
		if (RHIValidation::IsEnabled()) EXPECT_TRUE(Identity.Validate(ERHIAccess::None, ERHIPipeline::Graphics));
#endif
		Outer->RHISubmitCommands();
#if ENABLE_RHI_VALIDATION
		if (RHIValidation::IsEnabled()) EXPECT_TRUE(Identity.Validate(Read, ERHIPipeline::Graphics));
#endif
		EXPECT_EQ(Raw->GetTrackedAccess().Access, Read);
		EXPECT_EQ(Raw->GetTrackedAccess().Pipelines, ERHIPipeline::Graphics);
	}

	TEST(FRHICommandListTests, PublicationRequiresMatchingPipelinesOnEveryRange)
	{
#if ENABLE_RHI_VALIDATION
		if (!RHIValidation::IsEnabled()) return;
		auto Buffer = MakeRefCount<FTestBuffer>(64);
		auto* Raw = Buffer.GetReference();
		constexpr auto Read = ERHIAccess::VertexBufferRead;
		constexpr auto Graphics = ERHIPipeline::Graphics;
		constexpr auto Async = ERHIPipeline::AsyncCompute;
		const auto Whole = FRHITransitionInfo::Whole(Raw, ERHIAccess::Discard, Read);
		RHIValidation::SetAccess(Whole, Read, Graphics);
		RHIValidation::SetAccess({Raw}, Read, Async);
		EXPECT_TRUE(RHIValidation::FResourceIdentity(Raw, 48, 16).Validate(Read, Async));
		FPublicationContext Context;
		const std::array Publication{FRHITrackedAccessInfo{Raw, Read, Graphics}};
		EXPECT_DEATH(Context.Publish(Publication), "Invalid access publication");
		RHIValidation::SetAccess({Raw}, Read, Graphics);
		EXPECT_TRUE(RHIValidation::FResourceIdentity(Raw, 48, 16).Validate(Read, Graphics));
		Context.Publish(Publication);

		auto Image = MakeRefCount<FRHITexture>(FRHITextureCreateDesc::Create2D(
			"Layers", 8, 8, EPixelFormat::RGBA8_UNORM).SetNumMips(2).SetFlags(ETextureCreateFlags::ShaderResource));
		constexpr auto Sample = ERHIAccess::ComputeShaderRead;
		const auto Initial = FRHITransitionInfo::Whole(Image.GetReference(), ERHIAccess::Discard, Sample);
		RHIValidation::SetAccess(Initial, Sample, Async);
		RHIValidation::SetAccess({Image.GetReference(), {ERHITextureAspect::Color, 1, 1, 0, 1}}, Sample, Graphics);
		const std::array Final{FRHITrackedAccessInfo{Image.GetReference(), Sample, Async}};
		EXPECT_DEATH(Context.Publish(Final), "Invalid access publication");
		// Shared access permits async reads but cannot be published as async-only.
		RHIValidation::SetAccess(Initial, Sample, ERHIPipeline::All);
		EXPECT_DEATH(Context.Publish(Final), "Invalid access publication");
		RHIValidation::SetAccess(Initial, Sample, Async);
		Context.Publish(Final);
		EXPECT_EQ(Image->GetTrackedAccess().Pipelines, Async);
#endif
	}

	TEST(FRHICommandListTests, ManualTransitionsRequireWholeResourcesAndInternalBarriersDoNotPublish)
	{
		auto Buffer = MakeRefCount<FTestBuffer>(64);
		auto Texture = MakeRefCount<FRHITexture>(FRHITextureCreateDesc::Create2D(
			"Mips", 8, 8, EPixelFormat::RGBA8_UNORM).SetNumMips(2).SetFlags(ETextureCreateFlags::ShaderResource));
		const auto Whole = FRHITransitionInfo::Whole(Buffer.GetReference(), ERHIAccess::Discard, ERHIAccess::VertexBufferRead);
		const FRHITransitionInfo Mip{Texture.GetReference(), {ERHITextureAspect::Color, 1, 1, 0, 1},
			ERHIAccess::Discard, ERHIAccess::GraphicsShaderRead};
		const std::array Mixed{Whole, Mip};
		EXPECT_DEATH({ FRHICommandList List; List.SwitchPipeline(ERHIPipeline::Graphics);
			List.Transition(Mixed); }, "whole resources");

		FRecordingCommandContext Context;
		FRHICommandListExecutor Executor(Context);
		auto& List = Executor.GetImmediateCommandList();
		List.SwitchPipeline(ERHIPipeline::Graphics);
		List.TransitionInternal(Mixed);
		Executor.Submit(ERHISubmitFlags::None);
		EXPECT_TRUE(Context.PublishedAccesses.empty());
		ASSERT_EQ(Context.ObservedBufferTransitions.size(), 1u);
		EXPECT_EQ(Context.ObservedBufferTransitions.front(), Whole);
		ASSERT_EQ(Context.ObservedTextureTransitions.size(), 1u);
		EXPECT_EQ(Context.ObservedTextureTransitions.front(), Mip);
		List.Transition({Buffer, ERHIAccess::Discard, ERHIAccess::VertexBufferRead});
		Executor.Submit(ERHISubmitFlags::None);
		ASSERT_EQ(Context.ObservedBufferTransitions.size(), 1u);
		EXPECT_EQ(Context.ObservedBufferTransitions.front(), Whole);
		ASSERT_EQ(Context.PublishedAccesses.size(), 1u);
		EXPECT_EQ(Context.PublishedAccesses[0].Resource, Buffer.GetReference());
		List.Transition({Texture, ERHIAccess::Discard, ERHIAccess::GraphicsShaderRead});
		Executor.Submit(ERHISubmitFlags::None);
		ASSERT_EQ(Context.ObservedTextureTransitions.size(), 1u);
		EXPECT_TRUE(Context.ObservedTextureTransitions.front().IsWholeResource());
		ASSERT_EQ(Context.PublishedAccesses.size(), 1u);
		EXPECT_EQ(Context.PublishedAccesses[0].Resource, Texture.GetReference());
	}

	TEST(FRHICommandListTests, TransitionCreationRequiresExecutablePipelinesRegardlessOfSplitEvents)
	{
		auto Buffer = MakeRefCount<FTestBuffer>(64, EBufferUsageFlags::UnorderedAccess);
		const auto Info = FRHITransitionInfo::Whole(Buffer.GetReference(),
			ERHIAccess::Discard, ERHIAccess::ComputeShaderReadWrite);
		constexpr auto Graphics = ERHIPipeline::Graphics;
		constexpr auto Compute = ERHIPipeline::AsyncCompute;
		for (bool Independent : {false, true})
		for (bool Events : {false, true})
		{
			auto Queues = CommandListQueues(Independent);
			Queues.bSplitBarriers = Events;
			FIndirectTestRHI RHI(Queues);
			const auto Effective = ResolveRHIPipelines(Compute, Independent);
			EXPECT_EQ(Effective, Independent ? Compute : Graphics);
			EXPECT_EQ(ResolveRHIPipelines(ERHIPipeline::All, Independent), Independent ? ERHIPipeline::All : Graphics);
			EXPECT_TRUE(RHI.RHICreateTransition({Effective, Effective, {Info}}));
			EXPECT_TRUE(RHI.RHICreateTransition({Graphics, Graphics, {Info}}));
			EXPECT_EQ(bool(RHI.RHICreateTransition({Compute, Compute, {Info}})), Independent);
			for (auto Source : {Graphics, Compute, ERHIPipeline::All})
			for (auto Destination : {Graphics, Compute, ERHIPipeline::All})
			{
				EXPECT_FALSE(RHI.RHICreateTransition({Source, Destination, {}}));
				if (Source != Destination || Source == ERHIPipeline::All)
					EXPECT_FALSE(RHI.RHICreateTransition({Source, Destination, {Info}}));
			}
			EXPECT_FALSE(RHI.RHICreateTransition({Graphics, Graphics, {Info, Info}}));
			for (auto Invalid : {ERHIPipeline::None, static_cast<ERHIPipeline>(4)})
				EXPECT_FALSE(RHI.RHICreateTransition({Invalid, Invalid, {Info}}));

			Queues.bExecutionTransitions = true;
			FIndirectTestRHI ExecutionRHI(Queues);
			for (auto Source : {Graphics, Compute, ERHIPipeline::All})
			for (auto Destination : {Graphics, Compute, ERHIPipeline::All})
			{
				auto Edge = ExecutionRHI.RHICreateTransition({Source, Destination, {}});
				ASSERT_EQ(bool(Edge), Source != Destination);
				if (!Edge) continue;
				EXPECT_EQ(Edge->GetSrcPipelines(), Independent ? Source : Graphics);
				EXPECT_EQ(Edge->GetDstPipelines(), Independent ? Destination : Graphics);
				EXPECT_FALSE(ExecutionRHI.RHICreateTransition({Source, Destination, {Info}}));
			}
			auto Local = ExecutionRHI.RHICreateTransition({Graphics, Compute, {}, false});
			ASSERT_TRUE(Local);
			EXPECT_EQ(Local->GetSrcPipelines(), Graphics);
			EXPECT_EQ(Local->GetDstPipelines(), Graphics);
			EXPECT_EQ(Local->GetSignalPipeline(), ERHIPipeline::None);
			EXPECT_TRUE(ExecutionRHI.RHICreateTransition({Graphics, Graphics, {Info}, false}));
			EXPECT_FALSE(ExecutionRHI.RHICreateTransition({Compute, Compute, {Info}, false}));
			for (auto Invalid : {ERHIPipeline::None, static_cast<ERHIPipeline>(5)})
			{
				EXPECT_FALSE(ExecutionRHI.RHICreateTransition({Invalid, Compute, {}}));
				EXPECT_FALSE(ExecutionRHI.RHICreateTransition({Graphics, Invalid, {}}));
			}
		}
	}

	TEST(FRHICommandListTests, SplitTransitionChecksEachParticipantBeforeRecording)
	{
		FIndirectTestRHI RHI(CommandListQueues(true));
		TGuardValue<FDynamicRHI*> Scope(GDynamicRHI, &RHI);
		auto Buffer = MakeRefCount<FTestBuffer>(64, EBufferUsageFlags::UnorderedAccess);
		constexpr auto Compute = ERHIPipeline::AsyncCompute;
		auto Transition = RHI.RHICreateTransition({Compute, Compute, {FRHITransitionInfo::Whole(
			Buffer.GetReference(), ERHIAccess::Discard, ERHIAccess::ComputeShaderReadWrite)}});
		ASSERT_TRUE(Transition);
		FRecordingCommandContext Graphics, Async;
		Graphics.SecondaryQueue = &Async;
		Async.GraphicsQueue = &Graphics;
		FRHICommandListExecutor Executor(Graphics);
		auto& Commands = Executor.GetImmediateCommandList();
		Commands.SwitchPipeline(ERHIPipeline::Graphics);
		EXPECT_DEATH(Commands.BeginTransition(Transition), "source pipeline");
		Commands.SwitchPipeline(Compute);
		Commands.BeginTransition(Transition);
		Commands.SwitchPipeline(ERHIPipeline::Graphics);
		EXPECT_DEATH(Commands.EndTransition(Transition), "destination pipeline");
		Commands.SwitchPipeline(Compute);
		Commands.EndTransition(Transition);
		Commands.SwitchPipeline(ERHIPipeline::Graphics);
		Executor.Submit(ERHISubmitFlags::None);
		ASSERT_EQ(Async.ObservedBufferTransitions.size(), 1u);
		EXPECT_EQ(Async.ObservedBufferTransitions.front().Buffer, Buffer.GetReference());
		EXPECT_TRUE(Graphics.ObservedBufferTransitions.empty());
	}

	// Exercise replay without admitting unqualified combinations in a backend factory.
	class FParticipantTransition final : public FRHITransition
	{
	public:
		explicit FParticipantTransition(FRHITransitionDesc Desc, const FRHIQueueCapabilities& Queues = CommandListQueues(true))
			: FRHITransition(std::move(Desc), Queues) {}
	};

	TEST(FRHICommandListTests, DiscardedHandoffReleasesBothParticipantsAndTheirResources)
	{
		auto Queues = CommandListQueues(true);
		Queues.bResourceHandoffs = true;
		FIndirectTestRHI RHI(Queues);
		TGuardValue<FDynamicRHI*> Scope(GDynamicRHI, &RHI);
		auto Buffer = MakeRefCount<FTestBuffer>(64, EBufferUsageFlags::SourceCopy | EBufferUsageFlags::DestinationCopy);
		std::weak_ptr<FRHITransition> Observer;
		{
			FRHICommandList Commands;
			auto Edge = RHI.RHICreateTransition({ERHIPipeline::Graphics, ERHIPipeline::AsyncCompute,
				{FRHITransitionInfo::Whole(Buffer.GetReference(), ERHIAccess::TransferWrite, ERHIAccess::TransferRead)}});
			ASSERT_TRUE(Edge);
			Observer = Edge;
			Commands.SwitchPipeline(ERHIPipeline::Graphics);
			Commands.BeginTransition(Edge);
			Commands.SwitchPipeline(ERHIPipeline::AsyncCompute);
			Commands.EndTransition(Edge);
			Edge.reset();
			EXPECT_FALSE(Observer.expired());
			EXPECT_GT(Buffer->GetRefCount(), 1u);
		}
		EXPECT_TRUE(Observer.expired());
		EXPECT_EQ(Buffer->GetRefCount(), 1u);
	}

	TEST(FRHICommandListTests, TransitionParticipantsShareFirstResolutionAcrossDispatches)
	{
		constexpr auto G = ERHIPipeline::Graphics;
		constexpr auto C = ERHIPipeline::AsyncCompute;
		struct FContext final : FRecordingCommandContext
		{
			std::vector<ERHIAccess> Begins, Ends;
			void RHIBeginTransition(const std::shared_ptr<FRHITransition>& Split) override
			{
				const auto& Info = Split->GetResolvedInfos().front();
				Begins.push_back(Info.ExpectedBefore);
				// Make a second lookup distinguishable from the first resolution.
				PublishTrackedAccess({Info.Buffer, ERHIAccess::TransferRead, GetPipeline()});
			}
			void RHIEndTransition(const std::shared_ptr<FRHITransition>& Split) override
			{
				Ends.push_back(Split->GetResolvedInfos().front().ExpectedBefore);
			}
		};
		// Only inspect participant dispatch. The resource validation decorator
		// still accepts exactly one Begin and End for each range.
		struct FDevice final : FIndirectTestRHI
		{
			FContext Graphics, Async;
			FDevice() : FIndirectTestRHI(CommandListQueues(true))
			{
				Graphics.SecondaryQueue = &Async;
				Async.GraphicsQueue = &Graphics;
			}
			auto RHIGetDefaultContext() -> IRHICommandContext* override { return &Graphics; }
		};
		for (auto First : {G, C})
		for (auto Sources : {First, ERHIPipeline::All})
		for (auto Destinations : {First == G ? C : G, ERHIPipeline::All})
		{
			if (Sources == Destinations) continue;
			FDevice Device;
			TGuardValue<FDynamicRHI*> Scope(GDynamicRHI, &Device);
			FRHICommandListExecutor Executor;
			auto& Commands = Executor.GetImmediateCommandList();
			auto Buffer = MakeRefCount<FTestBuffer>(64);
			auto Split = std::make_shared<FParticipantTransition>(FRHITransitionDesc{Sources, Destinations,
				{FRHITransitionInfo::Whole(Buffer.GetReference(), ERHIAccess::Tracked, ERHIAccess::VertexBufferRead)}});
			const auto Other = First == G ? C : G;
			for (auto Pipeline : {First, Other})
			{
				if (Sources != ERHIPipeline::All && Sources != Pipeline) continue;
				Commands.SwitchPipeline(Pipeline);
				Commands.BeginTransition(Split);
				Commands.SwitchPipeline(G);
				Executor.SubmitFence(ERHISubmitFlags::None).Wait();
			}
			for (auto Pipeline : {Other, First})
			{
				if (Destinations != ERHIPipeline::All && Destinations != Pipeline) continue;
				Commands.SwitchPipeline(Pipeline);
				Commands.EndTransition(Split);
				Commands.SwitchPipeline(G);
				Executor.SubmitFence(ERHISubmitFlags::None).Wait();
			}
			for (auto Pipeline : {G, C})
			{
				const auto& Context = Pipeline == G ? Device.Graphics : Device.Async;
				const auto Expected = [Pipeline](ERHIPipeline Mask) {
					return std::vector<ERHIAccess>(Mask == Pipeline || Mask == ERHIPipeline::All ? 1 : 0, ERHIAccess::None);
				};
				EXPECT_EQ(Context.Begins, Expected(Sources));
				EXPECT_EQ(Context.Ends, Expected(Destinations));
			}
		}
	}

	TEST(FRHICommandListTests, PartialTransitionRequiresAllSourcesAndDestinationsOnOneExecutor)
	{
		constexpr auto G = ERHIPipeline::Graphics;
		constexpr auto C = ERHIPipeline::AsyncCompute;
		FIndirectTestRHI RHI(CommandListQueues(true));
		TGuardValue<FDynamicRHI*> Scope(GDynamicRHI, &RHI);
		FRecordingCommandContext Graphics, Async;
		Graphics.SecondaryQueue = &Async;
		Async.GraphicsQueue = &Graphics;
		FRHICommandListExecutor Executor(Graphics);
		auto& Commands = Executor.GetImmediateCommandList();
		auto Join = std::make_shared<FParticipantTransition>(FRHITransitionDesc{ERHIPipeline::All, G, {}});
		Commands.SwitchPipeline(G);
		Commands.BeginTransition(Join);
		Executor.SubmitFence(ERHISubmitFlags::None).Wait();
		EXPECT_DEATH(Executor.Submit(ERHISubmitFlags::EndFrame), "open split transition");
		EXPECT_DEATH({
			Commands.EndTransition(Join);
			Executor.Submit(ERHISubmitFlags::None);
		}, "matching begin");
		EXPECT_DEATH({
			Commands.BeginTransition(Join);
			Executor.Submit(ERHISubmitFlags::None);
		}, "begin already executed");
		EXPECT_DEATH({
			FRHICommandListExecutor Other(Graphics);
			Other.GetImmediateCommandList().SwitchPipeline(C);
			Other.GetImmediateCommandList().BeginTransition(Join);
			Other.Submit(ERHISubmitFlags::None);
		}, "same executor");
		Commands.SwitchPipeline(C);
		Commands.BeginTransition(Join);
		Commands.SwitchPipeline(G);
		Commands.EndTransition(Join);
		auto Fork = std::make_shared<FParticipantTransition>(FRHITransitionDesc{G, ERHIPipeline::All, {}});
		Commands.BeginTransition(Fork);
		Commands.EndTransition(Fork);
		Executor.SubmitFence(ERHISubmitFlags::None).Wait();
		{
			FRHICommandList Discarded;
			Discarded.SwitchPipeline(C);
			Discarded.EndTransition(Fork);
		}
		EXPECT_DEATH(Executor.Submit(ERHISubmitFlags::EndFrame), "open split transition");
		EXPECT_DEATH({
			Commands.EndTransition(Fork);
			Executor.Submit(ERHISubmitFlags::None);
		}, "can execute only once");
		Commands.SwitchPipeline(C);
		Commands.EndTransition(Fork);
		Commands.SwitchPipeline(G);
		Executor.Submit(ERHISubmitFlags::EndFrame);
	}

	static auto MakeSplitTransition() -> std::shared_ptr<FRHITransition>
	{
		auto Buffer = MakeRefCount<FTestBuffer>(64);
		return FIndirectTestRHI{}.RHICreateTransition({ERHIPipeline::Graphics, ERHIPipeline::Graphics,
			{FRHITransitionInfo::Whole(Buffer.GetReference(), ERHIAccess::Tracked, ERHIAccess::VertexBufferRead)}});
	}

	TEST(FRHICommandListTests, TransitionSidesAreConsumedOnlyOnReplay)
	{
		FRecordingCommandContext Context;
		FRHICommandListExecutor Executor(Context);
		auto& Commands = Executor.GetImmediateCommandList();
		const auto Split = MakeSplitTransition();
		{
			FRHICommandList Abandoned;
			Abandoned.SwitchPipeline(ERHIPipeline::Graphics);
			Abandoned.BeginTransition(Split);
			Abandoned.EndTransition(Split);
		}
		Commands.SwitchPipeline(ERHIPipeline::Graphics);
		Commands.BeginTransition(Split);
		Commands.EndTransition(Split);
		Executor.Submit(ERHISubmitFlags::None);
		EXPECT_EQ(Context.Operations, (std::vector<std::string>{"BeginTransition", "EndTransition", "Transition"}));
		Commands.BeginTransition(Split);
		EXPECT_DEATH(Executor.Submit(ERHISubmitFlags::None), "begin already executed");
	}

	TEST(FRHICommandListTests, ReplayRequiresMatchingBeginOnTheSameExecutor)
	{
		FRecordingCommandContext Context;
		FRHICommandListExecutor Executor(Context);
		auto& Immediate = Executor.GetImmediateCommandList();
		const auto Split = MakeSplitTransition();
		FRHICommandList Producer, Consumer;
		Producer.SwitchPipeline(ERHIPipeline::Graphics);
		Producer.BeginTransition(Split);
		Producer.FinishRecording();
		Consumer.SwitchPipeline(ERHIPipeline::Graphics);
		Consumer.EndTransition(Split);
		Consumer.FinishRecording();
		EXPECT_DEATH({
			FRHICommandListExecutor Other(Context);
			Other.GetImmediateCommandList().QueueCommandList(std::move(Producer));
			Other.Submit(ERHISubmitFlags::None);
		}, "Executor closed with an open split");
		EXPECT_DEATH({
			Immediate.QueueCommandList(std::move(Producer));
			Executor.Submit(ERHISubmitFlags::None);
			FRHICommandListExecutor Other(Context);
			Other.GetImmediateCommandList().QueueCommandList(std::move(Consumer));
			Other.Submit(ERHISubmitFlags::None);
		}, "matching begin on this executor");
		EXPECT_DEATH({
			Immediate.QueueCommandList(std::move(Consumer));
			Executor.Submit(ERHISubmitFlags::None);
		}, "matching begin");
		EXPECT_DEATH({
			Immediate.QueueCommandList(std::move(Consumer));
			Immediate.QueueCommandList(std::move(Producer));
			Executor.Submit(ERHISubmitFlags::None);
		}, "matching begin");
		Immediate.QueueCommandList(std::move(Producer));
		Executor.SubmitFence(ERHISubmitFlags::None).Wait();
		Immediate.QueueCommandList(std::move(Consumer));
		Executor.Submit(ERHISubmitFlags::None);
		Immediate.SwitchPipeline(ERHIPipeline::Graphics);
		Immediate.EndTransition(Split);
		EXPECT_DEATH(Executor.Submit(ERHISubmitFlags::None), "can execute only once");
	}

	TEST(FRHICommandListTests, UnfinishedConsumerCannotCloseAnExecutedBegin)
	{
		FRecordingCommandContext Context;
		FRHICommandListExecutor Executor(Context);
		auto& Immediate = Executor.GetImmediateCommandList();
		const auto Split = MakeSplitTransition();
		Immediate.SwitchPipeline(ERHIPipeline::Graphics);
		Immediate.BeginTransition(Split);
		Executor.SubmitFence(ERHISubmitFlags::None).Wait();
		{
			FRHICommandList Abandoned;
			Abandoned.SwitchPipeline(ERHIPipeline::Graphics);
			Abandoned.EndTransition(Split);
		}
		EXPECT_DEATH(Executor.Submit(ERHISubmitFlags::EndFrame), "open split transition");
		FRHICommandList Consumer;
		Consumer.SwitchPipeline(ERHIPipeline::Graphics);
		Consumer.EndTransition(Split);
		Consumer.FinishRecording();
		Immediate.QueueCommandList(std::move(Consumer));
		Executor.Submit(ERHISubmitFlags::None);
		EXPECT_EQ(Context.Operations, (std::vector<std::string>{"BeginTransition", "EndTransition", "Transition"}));
	}

	TEST_F(FScheduledCommandListTests, TransitionProducerReplaysBeforeLateConsumerPublication)
	{
		for (bool EndFirst : {true, false})
		{
			FRecordingCommandContext Context;
			FRHIThread Thread;
			ASSERT_TRUE(Thread.Start());
			FRHICommandListExecutor Executor(Context, Thread);
			auto& Immediate = Executor.GetImmediateCommandList();
			auto Split = MakeSplitTransition();
			std::weak_ptr<FRHITransition> Observer = Split;
			auto [Producer, Begin] = FRHICommandList::CreateRecording();
			auto [Consumer, End] = FRHICommandList::CreateRecording();
			Begin.Get().SwitchPipeline(ERHIPipeline::Graphics);
			End.Get().SwitchPipeline(ERHIPipeline::Graphics);
			FThreadEvent Prefix;
			Immediate.EnqueueLambda([&] { Prefix.Trigger(); });
			Immediate.QueueCommandList(std::move(Producer));
			Immediate.QueueCommandList(std::move(Consumer));
			auto RecordEnd = [&] {
				End.Get().EndTransition(Split);
				End.Get().FinishRecording();
			};
			if (EndFirst) RecordEnd();
			Begin.Get().BeginTransition(Split);
			FThreadEvent Begun;
			Begin.Get().EnqueueLambda([Observer, &Begun] {
				Begun.Trigger();
				const auto Active = Observer.lock();
				ASSERT_TRUE(Active);
				EXPECT_EQ(Active->GetResolvedInfos().front().ExpectedBefore, ERHIAccess::None);
			}, 0);
			if (!EndFirst) Begin.Get().FinishRecording();
			auto Fence = Executor.SubmitFence(ERHISubmitFlags::None);
			EXPECT_TRUE(Prefix.WaitFor(5));
			EXPECT_FALSE(Fence.IsComplete());
			if (EndFirst) Begin.Get().FinishRecording();
			else
			{
				EXPECT_TRUE(Begun.WaitFor(5));
				RecordEnd();
			}
			Split.reset();
			Fence.Wait();
			EXPECT_EQ(Context.Operations, (std::vector<std::string>{"BeginTransition", "EndTransition", "Transition"}));
			EXPECT_TRUE(Observer.expired());
			Executor.SetInlineMode();
			Thread.Stop();
		}
	}

	TEST(FRHICommandListTests, SplitTransitionPairsReplayAndFallbackToFullBarrier)
	{
		FIndirectTestRHI RHI;
		FRecordingCommandContext Context;
		FRHICommandListExecutor Executor(Context);
		auto Buffer = MakeRefCount<FTestBuffer>(64);
		auto Texture = MakeRefCount<FRHITexture>(FRHITextureCreateDesc::Create2D(
			"SplitTexture", 8, 8, EPixelFormat::RGBA8_UNORM)
			.SetFlags(ETextureCreateFlags::ShaderResource));
		auto Transition = RHI.RHICreateTransition({
			.SrcPipelines = ERHIPipeline::Graphics, .DstPipelines = ERHIPipeline::Graphics,
			.Infos = {FRHITransitionInfo::Whole(Buffer.GetReference(),
				ERHIAccess::Tracked, ERHIAccess::VertexBufferRead),
				{Texture.GetReference(), {ERHITextureAspect::Color, 0, 1, 0, 1},
				ERHIAccess::Discard, ERHIAccess::GraphicsShaderRead}}});
		ASSERT_TRUE(Transition);
		std::weak_ptr<FRHITransition> Observer = Transition;
		auto& Commands = Executor.GetImmediateCommandList();
		Commands.SwitchPipeline(ERHIPipeline::Graphics);
		Commands.BeginTransition(Transition);
		EXPECT_DEATH(Executor.Submit(ERHISubmitFlags::EndFrame), "open split transition");
		Executor.Submit(ERHISubmitFlags::None);
		Commands.EnqueueLambda([&Context, &Observer] {
			const auto Active = Observer.lock();
			ASSERT_TRUE(Active);
			EXPECT_EQ(Active->GetInfos().front().ExpectedBefore, ERHIAccess::Tracked);
			EXPECT_EQ(Active->GetResolvedInfos().front().ExpectedBefore, ERHIAccess::None);
			Context.Operations.emplace_back("IndependentWork");
		});
		Commands.EndTransition(Transition);
		Transition.reset();
		EXPECT_FALSE(Observer.expired());

		Executor.Submit(ERHISubmitFlags::None);

		EXPECT_EQ(Context.Operations, (std::vector<std::string>{"BeginTransition",
			"IndependentWork", "EndTransition", "Transition"}));
		EXPECT_TRUE(Observer.expired());
	}

	TEST(FRHICommandListTests, OpenSplitTransitionRejectsOverlappingFullTransition)
	{
		FIndirectTestRHI RHI;
		auto Buffer = MakeRefCount<FTestBuffer>(32);
		auto Split = [&] {
			return RHI.RHICreateTransition({ERHIPipeline::Graphics, ERHIPipeline::Graphics,
				{FRHITransitionInfo{Buffer, ERHIAccess::Discard, ERHIAccess::VertexBufferRead}}});
		};
		auto Transition = Split();
		const auto Other = Split();
		ASSERT_TRUE(Transition && Other);
		EXPECT_DEATH({
			FRecordingCommandContext Backend;
			FRHICommandListExecutor Executor(Backend);
			auto& Commands = Executor.GetImmediateCommandList();
			Commands.SwitchPipeline(ERHIPipeline::Graphics);
			Commands.EndTransition(Other);
			Executor.Submit(ERHISubmitFlags::None);
		}, "requires a matching begin");
#if ENABLE_RHI_VALIDATION
		if (!RHIValidation::IsEnabled()) return;
		FPublicationContext Context;
		auto* Outer = Context.Scope.Get(&Context);
		Outer->RHIBeginTransition(Transition);
		Outer->RHISubmitCommands();
		const auto Full = FRHITransitionInfo::Whole(Buffer.GetReference(), ERHIAccess::Discard, ERHIAccess::VertexBufferRead);
		EXPECT_DEATH({ Outer->RHIBeginTransition(Other); Outer->RHISubmitCommands(); }, "overlaps an open split");
		EXPECT_DEATH({ Outer->RHITransition(std::array{Full}); Outer->RHISubmitCommands(); }, "overlaps an open split");
		EXPECT_DEATH(Context.Publish(std::array{FRHITrackedAccessInfo{Buffer, Full.RequiredAfter, ERHIPipeline::Graphics}}),
			"Invalid access publication.*open split");
		Outer->RHIEndTransition(Transition);
		Outer->RHISubmitCommands();
		EXPECT_TRUE(RHIValidation::FResourceIdentity(Buffer, 16, 16).Validate(Full.RequiredAfter, ERHIPipeline::Graphics));
#endif
	}

	TEST(FRHICommandListTests, DestroyingRecorderReleasesTransitionResources)
	{
		TRefCountPtr<FTestBuffer> Buffer = MakeRefCount<FTestBuffer>(32);
		{
			FRHICommandList Commands;
			Commands.SwitchPipeline(ERHIPipeline::Graphics);
			Commands.Transition({Buffer.GetReference(), ERHIAccess::Discard, ERHIAccess::VertexBufferRead});
			EXPECT_EQ(Buffer->GetRefCount(), 2u);
		}
		EXPECT_EQ(Buffer->GetRefCount(), 1u);
	}

#if ENABLE_RHI_VALIDATION
	TEST(FRHICommandListTests, TransientAliasRequiresTheCurrentOwnerAndExplicitDiscard)
	{
		using namespace RHIValidation;
		if (!IsEnabled()) return;
		constexpr auto G = ERHIPipeline::Graphics;
		constexpr auto Read = ERHIAccess::TransferRead;
		auto Root = MakeRefCount<FTestBuffer>(64);
		auto Alias = MakeRefCount<FTestBuffer>(64);
		auto Other = MakeRefCount<FTestBuffer>(64);
		auto Ordinary = MakeRefCount<FTestBuffer>(64);
		auto& State = Root->GetValidationState();
		State.InitTransient();
		Alias->GetValidationState().InitTransient(&State);
		Other->GetValidationState().InitTransient();
		FResourceIdentity Original(Root, 0, 64), Replacement(Alias, 0, 64);
		const auto Change = [](FRHIResource* Before, FRHIResource* After) {
			return FTransientLifetime({Before, After}).TryReplay();
		};
		EXPECT_FALSE(Change(nullptr, Ordinary));
		EXPECT_FALSE(Change(nullptr, Alias));
		EXPECT_FALSE(Change(Root, Alias));
		EXPECT_FALSE(Original.Validate(ERHIAccess::Discard, G));
		ASSERT_TRUE(Change(nullptr, Root));
		State.Apply(Read);
		State.Whole.LastTransitionFences[0] = 9;
		EXPECT_FALSE(Change(nullptr, Root));
		EXPECT_FALSE(Change(Root, Other));
		EXPECT_FALSE(Change(Root, Root));
		EXPECT_TRUE(Original.Validate(Read, G));
		ASSERT_TRUE(Change(nullptr, Other));
		EXPECT_FALSE(Replacement.Validate(ERHIAccess::Discard, G));
		ASSERT_TRUE(Change(Root, Alias));
		EXPECT_FALSE(Original.Validate(Read, G));
		EXPECT_FALSE(Change(nullptr, Root));
		EXPECT_FALSE(Change(Root, Alias));
		EXPECT_FALSE(Change(Root, nullptr));
		ASSERT_TRUE(Change(Alias, nullptr));
		EXPECT_FALSE(Change(Alias, nullptr));
		ASSERT_TRUE(Change(nullptr, Root));
		EXPECT_FALSE(Original.Validate(Read, G));
		EXPECT_EQ(State.Whole.LastTransitionFences[0], 0u);
		EXPECT_TRUE(Change(Root, nullptr));
		EXPECT_TRUE(Change(Other, nullptr));
	}

	TEST(FRHICommandListTests, TransientPoolReturnInvalidatesReadsUntilReuseOrExport)
	{
		using namespace RHIValidation;
		if (!IsEnabled()) return;
		constexpr auto G = ERHIPipeline::Graphics;
		constexpr auto Read = ERHIAccess::TransferRead;
		auto Buffer = MakeRefCount<FTestBuffer>(64);
		const FTransientLifetime Acquire(Buffer, EPoolEvent::Acquire), Return(Buffer, EPoolEvent::Return);
		const FTransientLifetime Export(Buffer, EPoolEvent::Export);
		const FResourceIdentity Identity(Buffer, 0, 64);
		EXPECT_FALSE(Return.TryReplay());
		ASSERT_TRUE(Acquire.TryReplay());
		Buffer->GetValidationState().Apply(Read);
		EXPECT_FALSE(Acquire.TryReplay());
		EXPECT_FALSE(Export.TryReplay());
		EXPECT_FALSE(Return.TryReplay(ERHIPipeline::AsyncCompute));
		EXPECT_TRUE(Identity.Validate(Read, G));
		ASSERT_TRUE(Return.TryReplay());
		EXPECT_FALSE(Identity.Validate(Read, G));
		EXPECT_FALSE(Return.TryReplay());
		ASSERT_TRUE(Acquire.TryReplay());
		EXPECT_FALSE(Identity.Validate(Read, G));
		ASSERT_TRUE(Return.TryReplay());
		ASSERT_TRUE(Export.TryReplay());
		Buffer->GetValidationState().Apply(Read);
		EXPECT_TRUE(Identity.Validate(Read, G));
		EXPECT_FALSE(Return.TryReplay());
	}

	TEST(FRHICommandListTests, TransientImageHandoffChecksEveryRangeBeforeReset)
	{
		using namespace RHIValidation;
		if (!IsEnabled()) return;
		const auto Desc = FRHITextureCreateDesc::Create2D("Alias", 8, 8, EPixelFormat::RGBA8_UNORM).SetNumMips(2);
		auto Root = MakeRefCount<FRHITexture>(Desc);
		auto Alias = MakeRefCount<FRHITexture>(Desc);
		auto& State = Root->GetValidationState();
		State.InitTransient();
		Alias->GetValidationState().InitTransient(&State);
		constexpr auto G = ERHIPipeline::Graphics;
		constexpr auto Read = ERHIAccess::TransferRead;
		const FRHITextureSubresourceRange First{ERHITextureAspect::Color, 0, 1, 0, 1};
		const FRHITextureSubresourceRange Last{ERHITextureAspect::Color, 1, 1, 0, 1};
		const FTransientLifetime Acquire({nullptr, Root}), Transfer({Root, Alias}), Discard({Alias, nullptr});
		ASSERT_TRUE(Acquire.TryReplay());
		State.Apply(First, Read);
		const std::array Infos{FRHITransitionInfo{Root, Last, ERHIAccess::Discard, Read}};
		ASSERT_TRUE(FTransition::Capture(Infos, G, ETransitionPhase::Begin).TryReplay());
		EXPECT_FALSE(Transfer.TryReplay());
		EXPECT_TRUE(FResourceIdentity(Root, First).Validate(Read, G));
		ASSERT_TRUE(FTransition::Capture(Infos, G, ETransitionPhase::End).TryReplay());
		State.Apply(Last, Read, ERHIPipeline::All);
		EXPECT_FALSE(Transfer.TryReplay());
		State.Apply(Last, Read, G);
		ASSERT_TRUE(Transfer.TryReplay());
		EXPECT_FALSE(FResourceIdentity(Root, First).Validate(Read, G));
		EXPECT_FALSE(FResourceIdentity(Root, Last).Validate(Read, G));
		ASSERT_TRUE(Discard.TryReplay());
		ASSERT_TRUE(Acquire.TryReplay());
		EXPECT_EQ(State.GetExpandedStateCount(), 0u);
		EXPECT_FALSE(FResourceIdentity(Root, First).Validate(Read, G));
		ASSERT_TRUE(FTransientLifetime({Root, nullptr}).TryReplay());
	}

	TEST(FRHICommandListTests, TransientReplayOwnsCanceledAndDetachedGenerations)
	{
		using namespace RHIValidation;
		if (!IsEnabled()) return;
		auto Root = MakeRefCount<FTestBuffer>(64);
		auto Alias = MakeRefCount<FTestBuffer>(64);
		Root->GetValidationState().InitTransient();
		Alias->GetValidationState().InitTransient(&Root->GetValidationState());
		FTracker Tracker;
		FQueueReplay Replay;
		constexpr auto G = ERHIPipeline::Graphics;
		constexpr auto Read = ERHIAccess::TransferRead;
		const std::array Init{FRHITransitionInfo::Whole(Root.GetReference(), ERHIAccess::Discard, Read)};
		Tracker.AddOp(FTransientLifetime({nullptr, Root}));
		Tracker.Transition(Init, G);
		Replay.Submit(Tracker.Finalize());
		{
			Tracker.AddOp(FTransientLifetime({Root, Alias}));
			auto Canceled = Tracker.Finalize();
			EXPECT_FALSE(Canceled.empty());
		}
		EXPECT_TRUE(FResourceIdentity(Root, 0, 64).Validate(Read, G));
		EXPECT_DEATH({
			Tracker.AddOp(FTransientLifetime({Root, Alias}));
			Tracker.Transition(Init, G);
			Replay.Submit(Tracker.Finalize());
		}, "Transient use outside acquire/discard");
		Tracker.AddOp(FTransientLifetime({Root, Alias}));
		Tracker.AddOp(FTransientLifetime({Alias, nullptr}));
		auto Detached = Tracker.Finalize();
		EXPECT_GT(Root->GetRefCount(), 1u);
		Replay.Submit(std::move(Detached));
		EXPECT_EQ(Root->GetRefCount(), 1u);
		EXPECT_EQ(Alias->GetRefCount(), 1u);
		EXPECT_FALSE(FResourceIdentity(Root, 0, 64).Validate(Read, G));
		Replay.Drain();
	}

	TEST(FRHICommandListTests, ValidationReplayPinsBackingAcrossRenameAndCancellation)
	{
		using namespace RHIValidation;
		if (!IsEnabled()) return;
		static_assert(!std::is_copy_constructible_v<FOperationList>);
		struct FView final : FRHIBuffer
		{
			FView() : FRHIBuffer(FRHIBufferCreateDesc::Create("View", 64, 1, EBufferUsageFlags::VertexBuffer)) {}
			const FRHIBuffer* Backing = nullptr;
			auto GetValidationBacking() const -> const FRHIBuffer* override { return Backing; }
		};
		auto A = MakeRefCount<FTestBuffer>(64);
		auto B = MakeRefCount<FTestBuffer>(64);
		auto View = MakeRefCount<FView>();
		View->Backing = A.GetReference();
		constexpr auto Read = ERHIAccess::VertexBufferRead;
		constexpr auto Write = ERHIAccess::TransferWrite;
		constexpr auto Graphics = ERHIPipeline::Graphics;
		FTracker Tracker;
		{
			const std::array Infos{FRHITransitionInfo{View, ERHIAccess::Discard, Read}};
			const std::array Conflict{Infos.front(), FRHITransitionInfo{A, ERHIAccess::Discard, Write}};
			EXPECT_DEATH(Tracker.Transition(Conflict, Graphics), "Duplicate buffer backing");
			const std::array Alias{Infos.front(), FRHITransitionInfo{A, ERHIAccess::Discard, Read}};
			EXPECT_DEATH(Tracker.Transition(Alias, Graphics), "Duplicate buffer backing");
			Tracker.Transition(Infos, Graphics);
			auto Cancelled = Tracker.Finalize();
			Tracker.Transition(Infos, Graphics);
		}
		EXPECT_TRUE(FResourceIdentity(A, 0, 32).Validate(ERHIAccess::None, Graphics));
		Tracker.AddOp(FAssert{{View, 8, 8}, Read, Graphics});
		Tracker.AddOp(FSetTrackedAccess{{View, 16, 16}, {Read, Graphics}});
		auto List = Tracker.Finalize();
		EXPECT_TRUE(Tracker.Finalize().empty());
		View->Backing = B.GetReference();
		View = nullptr;
		FQueueReplay Replay;
		Replay.Submit(std::move(List));
		Replay.Drain();
		EXPECT_TRUE(List.empty());
		EXPECT_TRUE(FResourceIdentity(A, 0, 16).Validate(Read, Graphics));
		EXPECT_TRUE(FResourceIdentity(A, 8, 16).Validate(Read, Graphics));
		EXPECT_TRUE(FResourceIdentity(A, 32, 32).Validate(Read, Graphics));
		EXPECT_TRUE(FResourceIdentity(B, 0, 32).Validate(ERHIAccess::None, Graphics));
		constexpr auto UAV = ERHIAccess::ComputeShaderReadWrite;
		A->GetValidationState().Apply(UAV);
		B->GetValidationState().Apply(UAV);
		View = MakeRefCount<FView>();
		View->Backing = A.GetReference();
		FUAVWrites Writes{UAV, Graphics, {"Dispatch"}};
		Writes.Resources.Push({View, 0, 16});
		Tracker.AddOp(std::move(Writes));
		View->Backing = B.GetReference();
		Replay.Submit(Tracker.Finalize());
		EXPECT_FALSE(FResourceIdentity(A, 32, 16).Validate(UAV, Graphics, EAccessCheck::Binding));
		EXPECT_TRUE(FResourceIdentity(View, 0, 16).Validate(UAV, Graphics, EAccessCheck::Binding));
		EXPECT_EQ(A->GetRefCount(), 1u);
	}

	TEST(FRHICommandListTests, ValidationReplaySeparatesImageGenerationsAndSubresources)
	{
		using namespace RHIValidation;
		if (!IsEnabled()) return;
		struct FImage final : FRHITexture
		{
			using FRHITexture::FRHITexture;
			using FRHITexture::SwapAccess;
		};
		auto Desc = FRHITextureCreateDesc::Create2DArray("Image").SetExtent(8, 8).SetArraySize(2).SetNumMips(2).SetFormat(EPixelFormat::D24S8);
		auto A = MakeRefCount<FImage>(Desc);
		auto B = MakeRefCount<FImage>(Desc);
		constexpr auto Read = ERHIAccess::GraphicsShaderRead;
		constexpr auto Graphics = ERHIPipeline::Graphics;
		const FRHITextureSubresourceRange Range{ERHITextureAspect::Depth, 1, 1, 1, 1};
		FTracker Tracker;
		Tracker.Transition(std::array{FRHITransitionInfo{A, Range, ERHIAccess::Discard, Read}}, Graphics);
		Tracker.AddOp(FAssert{{A, Range}, Read, Graphics});
		A->SwapAccess(*B);
		A = nullptr;
		FQueueReplay Replay;
		Replay.Submit(Tracker.Finalize());
		Replay.Drain();
		const auto& State = B->GetValidationState();
		EXPECT_EQ(State.Get(ERHITextureAspect::Depth, 1, 1), Read);
		EXPECT_EQ(State.Get(ERHITextureAspect::Stencil, 1, 1), ERHIAccess::None);
		EXPECT_EQ(State.Get(ERHITextureAspect::Depth, 0, 1), ERHIAccess::None);
		EXPECT_EQ(State.Get(ERHITextureAspect::Depth, 1, 0), ERHIAccess::None);
	}

	TEST(FRHICommandListTests, SplitReplayRejectsTheEntireBatchWithoutChangingItsPrefix)
	{
		using namespace RHIValidation;
		if (!IsEnabled()) return;
		constexpr auto Graphics = ERHIPipeline::Graphics;
		constexpr auto Read = ERHIAccess::GraphicsShaderRead;
		auto Texture = MakeRefCount<FRHITexture>(FRHITextureCreateDesc::Create2D(
			"SplitMips", 8, 8, EPixelFormat::RGBA8_UNORM).SetNumMips(3)
			.SetFlags(ETextureCreateFlags::ShaderResource | ETextureCreateFlags::DestinationCopy));
		constexpr auto Write = ERHIAccess::TransferWrite;
		const std::array Init{FRHITransitionInfo::Whole(Texture, ERHIAccess::None, Write)};
		ASSERT_TRUE(FTransition::Capture(Init, Graphics).TryReplay());
		auto Mip = [&](uint32 Index) {
			return FRHITransitionInfo{Texture, {ERHITextureAspect::Color, Index, 1, 0, 1}, Write, Read};
		};
		const std::array Pair{Mip(0), Mip(1)};
		const FResourceIdentity First(Pair[0]), Second(Pair[1]);
		auto Wrong = Pair;
		Wrong.back().ExpectedBefore = Read;
		EXPECT_FALSE(FTransition::Capture(Wrong, Graphics, ETransitionPhase::Begin).TryReplay());
		EXPECT_TRUE(First.Validate(Write, Graphics));
		EXPECT_TRUE(Second.Validate(Write, Graphics));
		ASSERT_TRUE(FTransition::Capture(Pair, Graphics, ETransitionPhase::Begin).TryReplay());
		EXPECT_FALSE(First.Validate(Write, Graphics));
		EXPECT_FALSE(FTransition::Capture(std::array{Mip(0)}, Graphics, ETransitionPhase::Begin).TryReplay());
		ASSERT_TRUE(FTransition::Capture(std::array{Mip(2)}, Graphics).TryReplay());
		EXPECT_TRUE(FResourceIdentity(Mip(2)).Validate(Read, Graphics));
		EXPECT_FALSE(FTransition::Capture(Wrong, Graphics, ETransitionPhase::End).TryReplay());
		EXPECT_FALSE(First.Validate(ERHIAccess::Discard, Graphics));
		EXPECT_FALSE(Second.Validate(ERHIAccess::Discard, Graphics));
		ASSERT_TRUE(FTransition::Capture(Pair, Graphics, ETransitionPhase::End).TryReplay());
		EXPECT_TRUE(First.Validate(Read, Graphics));
		EXPECT_TRUE(Second.Validate(Read, Graphics));
		EXPECT_FALSE(FTransition::Capture(Pair, Graphics, ETransitionPhase::End).TryReplay());
	}

	TEST(FRHICommandListTests, ValidationReplayResumesSplitAtWaitWithoutRepeatingPrefix)
	{
		using namespace RHIValidation;
		if (!IsEnabled()) return;
		auto Buffer = MakeRefCount<FTestBuffer>(64);
		constexpr auto Read = ERHIAccess::VertexBufferRead;
		constexpr auto Graphics = ERHIPipeline::Graphics;
		const std::array Split{FRHITransitionInfo{Buffer, ERHIAccess::Discard, Read}};
		FParticipantTransition Fence({ERHIPipeline::AsyncCompute, Graphics, {}});
		FQueueReplay Replay;
		FTracker Tracker;
		Tracker.Transition(Split, Graphics, ETransitionPhase::Begin);
		Tracker.SplitTransition(Fence, Graphics, ETransitionPhase::End);
		Tracker.Transition(Split, Graphics, ETransitionPhase::End);
		Replay.Submit(Tracker.Finalize());
		Tracker.AddOp(FAssert{{Buffer, 8, 16}, Read, Graphics});
		Replay.Submit(Tracker.Finalize());
		EXPECT_FALSE(FResourceIdentity(Buffer, 16, 16).Validate(ERHIAccess::None, Graphics));
		EXPECT_FALSE(FResourceIdentity(Buffer, 24, 16).Validate(ERHIAccess::None, Graphics));
		auto Wrong = Split;
		Wrong.front().RequiredAfter = ERHIAccess::TransferWrite;
		const auto WrongEnd = FTransition::Capture(Wrong, Graphics, ETransitionPhase::End).TryReplay();
		ASSERT_FALSE(WrongEnd);
		EXPECT_NE(WrongEnd.error().find("Split end does not match"), std::string::npos);
		Tracker.SelectQueue({1});
		Tracker.SplitTransition(Fence, ERHIPipeline::AsyncCompute, ETransitionPhase::Begin);
		Replay.Submit(Tracker.Finalize());
		Replay.Drain();
		EXPECT_EQ(Replay.MaxAwaited({0}, {1}), 1u);
		EXPECT_TRUE(FResourceIdentity(Buffer, 8, 16).Validate(Read, Graphics));
		Tracker.Transition(std::array{FRHITransitionInfo{Buffer, Read, ERHIAccess::TransferWrite}}, Graphics);
		Replay.Submit(Tracker.Finalize());
		EXPECT_FALSE(FResourceIdentity(Buffer, 8, 16).Validate(Read, Graphics));
	}

	TEST(FRHICommandListTests, TransitionFencesFollowEffectiveParticipantsAndPreserveQueueHistory)
	{
		using namespace RHIValidation;
		if (!IsEnabled()) return;
		constexpr auto G = ERHIPipeline::Graphics;
		constexpr auto C = ERHIPipeline::AsyncCompute;
		constexpr auto All = ERHIPipeline::All;
		const FRHIQueueCapabilities Queues{.Graphics = {3}, .Compute = {7}, .bIndependentCompute = true};
		FQueueReplay Replay(Queues.Graphics, Queues.Compute);
		FTracker Tracker;
		for (auto Source : {G, C})
		{
			const auto Destination = Source == G ? C : G;
			const auto From = Source == G ? Queues.Graphics : Queues.Compute;
			const auto To = Source == G ? Queues.Compute : Queues.Graphics;
			EXPECT_EQ(Replay.MaxAwaited(To, From), 0u);
			FParticipantTransition Fork({Source, All, {}}, Queues);
			FParticipantTransition Join({All, Destination, {}}, Queues);
			Tracker.SelectQueue(From);
			Tracker.SplitTransition(Fork, Source, ETransitionPhase::Begin);
			Tracker.SplitTransition(Fork, Source, ETransitionPhase::End);
			Replay.Submit(Tracker.Finalize());
			Replay.CheckSubmission();
			Tracker.SelectQueue(To);
			Tracker.SplitTransition(Join, Destination, ETransitionPhase::Begin);
			EXPECT_TRUE(Tracker.Finalize().empty());
			Tracker.SelectQueue(From);
			Tracker.SplitTransition(Join, Source, ETransitionPhase::Begin);
			Replay.Submit(Tracker.Finalize());
			Tracker.SelectQueue(To);
			Tracker.SplitTransition(Join, Destination, ETransitionPhase::End);
			Replay.Submit(Tracker.Finalize());
			EXPECT_EQ(Replay.MaxAwaited(To, From), 2u);
			// A late wait must consume the older edge without regressing the maximum.
			Tracker.SelectQueue(To);
			Tracker.SplitTransition(Fork, Destination, ETransitionPhase::End);
			Replay.Submit(Tracker.Finalize());
			Replay.Drain();
			EXPECT_EQ(Replay.MaxAwaited(To, From), 2u);
		}
		FParticipantTransition Local({G, G, {}}, CommandListQueues(false));
		Tracker.SplitTransition(Local, G, ETransitionPhase::Begin);
		Tracker.SplitTransition(Local, G, ETransitionPhase::End);
		EXPECT_TRUE(Tracker.Finalize().empty());
	}

	TEST(FRHICommandListTests, DetachedTransitionWaitsIgnoreCoalescedSubmissionAndCompletion)
	{
		using namespace RHIValidation;
		if (!IsEnabled()) return;
		constexpr auto G = ERHIPipeline::Graphics;
		constexpr auto C = ERHIPipeline::AsyncCompute;
		FRHIGPUQueueTimeline Timeline({0});
		const auto A = Timeline.CreateSyncPoint();
		const auto B = Timeline.CreateSyncPoint();
		ASSERT_TRUE(Timeline.MarkSubmittedInOrder(A, 1, std::array{B}));
		ASSERT_EQ(FRHIGPUSyncPointBackend::GetPoint(A), FRHIGPUSyncPointBackend::GetPoint(B));
		auto Buffer = MakeRefCount<FTestBuffer>(64);
		constexpr auto Write = ERHIAccess::TransferWrite;
		constexpr auto Read = ERHIAccess::TransferRead;
		FOperationList First, Second, Consumer;
		{
			FParticipantTransition Left({G, C, {}});
			FParticipantTransition Right({G, C, {FRHITransitionInfo::Whole(Buffer.GetReference(), Write, Read)}});
			FTracker Tracker;
			Tracker.Transition(std::array{FRHITransitionInfo::Whole(Buffer.GetReference(), ERHIAccess::Discard, Write)}, G);
			Tracker.SplitTransition(Left, G, ETransitionPhase::Begin);
			Tracker.AddOp(FSubmissionStatus{A});
			First = Tracker.Finalize();
			Tracker.SplitTransition(Right, G, ETransitionPhase::Begin);
			Tracker.AddOp(FSubmissionStatus{B});
			Second = Tracker.Finalize();
			Tracker.SelectQueue({1});
			Tracker.SplitTransition(Left, C, ETransitionPhase::End);
			Tracker.SplitTransition(Right, C, ETransitionPhase::End);
			Tracker.AddOp(FAssert{{Buffer, 0, 64}, Read, C});
			Consumer = Tracker.Finalize();
		}
		FQueueReplay Replay;
		Replay.Submit(std::move(Consumer));
		EXPECT_EQ(Replay.MaxAwaited({1}, {0}), 0u);
		EXPECT_TRUE(FResourceIdentity(Buffer, 0, 64).Validate(ERHIAccess::None, G));
		Replay.Submit(std::move(First));
		EXPECT_EQ(Replay.MaxAwaited({1}, {0}), 1u);
		ASSERT_TRUE(Timeline.ObserveCompletedInOrder(A));
		ASSERT_TRUE(B->IsComplete());
		EXPECT_DEATH(Replay.CheckSubmission(), "Missing producer queue=1");
		EXPECT_TRUE(FResourceIdentity(Buffer, 0, 64).Validate(Write, G));
		Replay.Submit(std::move(Second));
		Replay.Drain();
		EXPECT_EQ(Replay.MaxAwaited({1}, {0}), 2u);
		EXPECT_TRUE(FResourceIdentity(Buffer, 0, 64).Validate(Read, C));
		EXPECT_EQ(Buffer->GetRefCount(), 1u);
	}

	TEST(FRHICommandListTests, ValidationOnlyTransitionBatchesSurviveUntilBothLateConsumers)
	{
		using namespace RHIValidation;
		if (!IsEnabled()) return;
		struct FComputeContext final : FRecordingCommandContext
		{
			FComputeContext() { ExecutingPipeline = ERHIPipeline::AsyncCompute; }
		} Compute;
		FRecordingCommandContext Graphics;
		Graphics.SecondaryQueue = &Compute;
		FContextScope Scope;
		auto* Source = Scope.Get(&Graphics);
		auto* Destination = Source->RHIGetQueueContext({1});
		const FRHITransitionDesc Desc{ERHIPipeline::Graphics, ERHIPipeline::AsyncCompute, {}};
		auto First = std::make_shared<FParticipantTransition>(Desc);
		auto Second = std::make_shared<FParticipantTransition>(Desc);
		FRHIGPUQueueTimeline Timeline({0});
		const auto Done = Timeline.CreateSyncPoint();
		Graphics.bStorageAttached = true;
		Source->RHIBeginGPUSubmission({});
		Source->RHIBeginTransition(First);
		Source->RHIBeginTransition(Second);
		auto Signals = FRHISubmissionTestAccess::Local(*Source);
		ASSERT_TRUE(Signals);
		FRHISubmissionTestAccess::Submit(*Source, std::move(Signals));
		EXPECT_EQ(Graphics.Operations, (std::vector<std::string>{"BeginSubmission", "BeginTransition", "BeginTransition"}));
		Source->RHIEndGPUSubmission(Done);
		Source->RHISubmitCommands();
		ASSERT_TRUE(Timeline.MarkSubmittedInOrder(Done, 1));
		ASSERT_TRUE(Timeline.ObserveCompletedInOrder(Done));
		Destination->RHIEndTransition(Second);
		Second.reset();
		FRHISubmissionTestAccess::Submit(*Destination, FRHISubmissionTestAccess::Local(*Destination));
		EXPECT_DEATH(Source->RHIBlockUntilGPUIdle(), "Missing transition wait");
		Destination->RHIEndTransition(First);
		First.reset();
		FRHISubmissionTestAccess::Submit(*Destination, FRHISubmissionTestAccess::Local(*Destination));
		Source->RHIBlockUntilGPUIdle();
		EXPECT_TRUE(Done->IsComplete());
	}

	TEST(FRHICommandListTests, TransitionFenceRejectsForeignDuplicateAndMissingParticipants)
	{
		using namespace RHIValidation;
		if (!IsEnabled()) return;
		constexpr auto G = ERHIPipeline::Graphics;
		constexpr auto C = ERHIPipeline::AsyncCompute;
		FParticipantTransition Edge({G, C, {}});
		auto Record = [&](FRHIQueueId Queue, ETransitionPhase Phase) {
			FTracker Tracker;
			Tracker.SelectQueue(Queue);
			Tracker.SplitTransition(Edge, Phase == ETransitionPhase::Begin ? G : C, Phase);
			return Tracker.Finalize();
		};
		FQueueReplay Replay;
		EXPECT_DEATH(Replay.Submit(Record({7}, ETransitionPhase::Begin)), "Unknown validation queue=7");
		EXPECT_DEATH(Replay.Submit(Record({1}, ETransitionPhase::Begin)), "Wrong transition producer");
		EXPECT_DEATH(Replay.Submit(Record({0}, ETransitionPhase::End)), "Wrong transition consumer");
		Replay.Submit(Record({0}, ETransitionPhase::Begin));
		EXPECT_DEATH(Replay.Submit(Record({0}, ETransitionPhase::Begin)), "Repeated transition signal");
		EXPECT_DEATH(Replay.Drain(), "Missing transition wait");
		EXPECT_DEATH(FQueueReplay{}.Submit(Record({1}, ETransitionPhase::End)), "foreign transition wait");
		Replay.Submit(Record({1}, ETransitionPhase::End));
		EXPECT_DEATH(Replay.Submit(Record({1}, ETransitionPhase::End)), "Repeated or foreign transition wait");
		Replay.Drain();
	}

	TEST(FRHICommandListTests, TransitionCycleAndAbandonmentNeverManufactureProgress)
	{
		using namespace RHIValidation;
		if (!IsEnabled()) return;
		constexpr auto G = ERHIPipeline::Graphics;
		constexpr auto C = ERHIPipeline::AsyncCompute;
		FParticipantTransition A({G, C, {}}), B({C, G, {}});
		FTracker Tracker;
		FQueueReplay Replay;
		Tracker.SplitTransition(B, G, ETransitionPhase::End);
		Tracker.SplitTransition(A, G, ETransitionPhase::Begin);
		Tracker.SelectQueue({1});
		Tracker.SplitTransition(A, C, ETransitionPhase::End);
		Tracker.SplitTransition(B, C, ETransitionPhase::Begin);
		Replay.Submit(Tracker.Finalize());
		EXPECT_DEATH(Replay.CheckSubmission(), "Dependency cycle");
		Replay.Abandon();
		Replay.Drain();
		EXPECT_DEATH(Replay.Submit({}), "abandoned validation queue");

		for (auto State : {ERHIGPUSubmissionState::Canceled, ERHIGPUSubmissionState::Failed, ERHIGPUSubmissionState::DeviceLost})
		{
			FQueueReplay Device;
			FRHIGPUQueueTimeline Timeline({1});
			const auto Observer = Timeline.CreateSyncPoint();
			auto Buffer = MakeRefCount<FTestBuffer>(64);
			FParticipantTransition Edge({G, C, {}});
			Tracker.SelectQueue({1});
			Tracker.SplitTransition(Edge, C, ETransitionPhase::End);
			Tracker.AddOp(FAssert{{Buffer, 0, 64}, ERHIAccess::TransferRead, C});
			Tracker.AddOp(FSubmissionStatus{Observer});
			Device.Submit(Tracker.Finalize());
			EXPECT_EQ(Buffer->GetRefCount(), 2u);
			if (State == ERHIGPUSubmissionState::Canceled)
			{
				ASSERT_TRUE(Timeline.Cancel(Observer));
				EXPECT_DEATH(Device.Drain(), "Missing producer");
				Device.Abandon();
			}
			else Timeline.Fail(State == ERHIGPUSubmissionState::DeviceLost);
			Device.Drain();
			EXPECT_DEATH(Device.Submit({}), "abandoned validation queue");
			EXPECT_EQ(Observer.GetState(), State);
			EXPECT_EQ(Buffer->GetRefCount(), 1u);
			EXPECT_EQ(Device.MaxAwaited({1}, {0}), 0u);
		}
	}

	TEST(FRHICommandListTests, QueueHistoryRequiresExplicitHandoffEvenAfterAnEmptyWait)
	{
		using namespace RHIValidation;
		if (!IsEnabled()) return;
		constexpr auto G = ERHIPipeline::Graphics;
		constexpr auto C = ERHIPipeline::AsyncCompute;
		constexpr auto Read = ERHIAccess::TransferRead;
		const FRHIQueueCapabilities Queues{.Graphics = {3}, .Compute = {7}, .bIndependentCompute = true};
		auto Buffer = MakeRefCount<FTestBuffer>(64);
		FParticipantTransition First({G, C, {}}, Queues);
		FQueueReplay Replay(Queues.Graphics, Queues.Compute);
		FTracker Tracker;
		Tracker.SelectQueue({3});
		Tracker.Transition(std::array{FRHITransitionInfo{Buffer, ERHIAccess::Discard, Read}}, G);
		Tracker.SplitTransition(First, G, ETransitionPhase::Begin);
		Tracker.AddOp(FAssert{{Buffer, 0, 16}, Read, G});
		Tracker.SelectQueue({7});
		Tracker.SplitTransition(First, C, ETransitionPhase::End);
		Replay.Submit(Tracker.Finalize());
		const auto Overwrite = [&] {
			Tracker.SelectQueue({7});
			Tracker.Transition(std::array{FRHITransitionInfo{Buffer, ERHIAccess::Discard, ERHIAccess::TransferWrite}}, C);
			Replay.Submit(Tracker.Finalize());
		};
		EXPECT_DEATH(Overwrite(), "source pipelines mismatch");
		EXPECT_EQ(Buffer->GetValidationState().Whole.LastTransitionFences[0], 0u);
		Replay.Drain();
		{
			FParticipantTransition Second({G, C, {FRHITransitionInfo::Whole(Buffer.GetReference(), Read, ERHIAccess::TransferWrite)}}, Queues);
			Tracker.SelectQueue({3});
			Tracker.SplitTransition(Second, G, ETransitionPhase::Begin);
			Tracker.SelectQueue({7});
			Tracker.SplitTransition(Second, C, ETransitionPhase::End);
		}
		Overwrite();
		Replay.Drain();
		EXPECT_EQ(Replay.MaxAwaited({7}, {3}), 2u);
		EXPECT_EQ(Buffer->GetRefCount(), 1u);
	}

	TEST(FRHICommandListTests, QueueHistoryRejectsAnAcquireAtTheLastTransitionFence)
	{
		using namespace RHIValidation;
		if (!IsEnabled()) return;
		constexpr auto G = ERHIPipeline::Graphics;
		constexpr auto C = ERHIPipeline::AsyncCompute;
		constexpr auto Read = ERHIAccess::TransferRead;
		auto Buffer = MakeRefCount<FTestBuffer>(64);
		FQueueReplay Replay;
		FTracker Tracker;
		FParticipantTransition Early({G, C, {}});
		Tracker.SplitTransition(Early, G, ETransitionPhase::Begin);
		Tracker.SelectQueue({1});
		Tracker.SplitTransition(Early, C, ETransitionPhase::End);
		Replay.Submit(Tracker.Finalize());
		Replay.Drain();

		Tracker.Transition(std::array{FRHITransitionInfo::Whole(Buffer.GetReference(), ERHIAccess::Discard, Read)}, G);
		const std::array Infos{FRHITransitionInfo::Whole(Buffer.GetReference(), Read, ERHIAccess::TransferWrite)};
		FParticipantTransition Handoff({G, C, {Infos.front()}});
		Tracker.SplitTransition(Handoff, G, ETransitionPhase::Begin);
		Replay.Submit(Tracker.Finalize());
		EXPECT_EQ(Buffer->GetValidationState().Whole.LastTransitionFences[0], 1u);
		EXPECT_EQ(Replay.MaxAwaited({1}, {0}), 1u);

		// Inject the acquire operation without its wait. The old wait equals
		// the last transition value and cannot discharge this release.
		auto Unfenced = FTransition::Capture(Infos, C, ETransitionPhase::End);
		Unfenced.Sources = G;
		EXPECT_DEATH({
			Tracker.SelectQueue({1});
			Tracker.AddOp(Unfenced);
			Replay.Submit(Tracker.Finalize());
		}, "Missing transition fence source=0 destination=1 last=1 awaited=1");
		Tracker.SelectQueue({1});
		Tracker.SplitTransition(Handoff, C, ETransitionPhase::End);
		Replay.Submit(Tracker.Finalize());
		Replay.Drain();
		EXPECT_EQ(Replay.MaxAwaited({1}, {0}), 2u);
		EXPECT_TRUE(FResourceIdentity(Buffer, 0, 64).Validate(ERHIAccess::TransferWrite, C));
	}

	TEST(FRHICommandListTests, QueueHistoryFollowsOnlyTheTouchedImageGenerationAndSubresources)
	{
		using namespace RHIValidation;
		if (!IsEnabled()) return;
		struct FImage final : FRHITexture
		{
			using FRHITexture::FRHITexture;
			using FRHITexture::SwapAccess;
		};
		auto Desc = FRHITextureCreateDesc::Create2DArray("History").SetExtent(8, 8).SetArraySize(2).SetNumMips(2).SetFormat(EPixelFormat::D24S8);
		auto A = MakeRefCount<FImage>(Desc);
		auto B = MakeRefCount<FImage>(Desc);
		FQueueReplay Replay;
		FTracker Tracker;
		const auto Write = [&](FImage* Image, uint32 Queue, uint32 Mip, uint32 Layer, ERHITextureAspect Aspect) {
			Tracker.SelectQueue({Queue});
			Tracker.Transition(std::array{FRHITransitionInfo{Image, {Aspect, Mip, 1, Layer, 1},
				ERHIAccess::Discard, ERHIAccess::TransferWrite}}, Queue ? ERHIPipeline::AsyncCompute : ERHIPipeline::Graphics);
			Replay.Submit(Tracker.Finalize());
		};
		constexpr auto Depth = ERHITextureAspect::Depth;
		Write(A, 1, 1, 1, Depth);
		A->SwapAccess(*B);
		Write(A, 0, 1, 1, Depth);
		Write(B, 0, 0, 1, Depth);
		Write(B, 0, 1, 0, Depth);
		Write(B, 0, 1, 1, ERHITextureAspect::Stencil);
		EXPECT_DEATH(Write(B, 0, 1, 1, Depth), "source pipelines mismatch.*mip=1 layer=1");
		Write(B, 1, 1, 1, Depth);
		Replay.Drain();
	}

	TEST(FRHICommandListTests, UAVDecayPreservesBarrierSourceAndOnlyRearmsTransitionedMips)
	{
		using namespace RHIValidation;
		if (!IsEnabled()) return;
		constexpr auto G = ERHIPipeline::Graphics;
		constexpr auto Write = ERHIAccess::GraphicsShaderReadWrite;
		auto Image = MakeRefCount<FRHITexture>(FRHITextureCreateDesc::Create2D(
			"Decay", 8, 8, EPixelFormat::RGBA8_UNORM).SetNumMips(2).SetFlags(ETextureCreateFlags::Storage));
		const FRHITextureSubresourceRange All{ERHITextureAspect::Color, 0, 2, 0, 1};
		const FRHITextureSubresourceRange First{ERHITextureAspect::Color, 0, 1, 0, 1};
		const FRHITextureSubresourceRange Second{ERHITextureAspect::Color, 1, 1, 0, 1};
		FQueueReplay Replay;
		FTracker Tracker;
		auto Draw = [&](FRHITextureSubresourceRange Range) {
			FUAVWrites Writes{Write, G, {"Draw", "Storage"}};
			Writes.Resources.Push({Image, Range});
			Tracker.AddOp(std::move(Writes));
			Replay.Submit(Tracker.Finalize());
		};
		Tracker.Transition(std::array{FRHITransitionInfo{Image, All, ERHIAccess::Discard, Write}}, G);
		Draw(All);
		Tracker.AddOp(FSetTrackedAccess{{Image, All}, {Write, G}});
		Tracker.Transition(std::array{FRHITransitionInfo{Image, First, Write, Write}}, G);
		Draw(First);
		EXPECT_DEATH(Draw(Second), "Draw pass=Storage.*Missing UAV barrier.*mip=1");
		Tracker.Transition(std::array{FRHITransitionInfo{Image, All, Write, Write}}, G);
		Draw(Second);
		Draw(First);
		EXPECT_DEATH(Draw(First), "Missing UAV barrier.*mip=0");
	}

	TEST(FRHICommandListTests, PartialUseAfterSignalLeavesTextureCompactUntilTransition)
	{
		using namespace RHIValidation;
		if (!IsEnabled()) return;
		constexpr auto G = ERHIPipeline::Graphics;
		constexpr auto C = ERHIPipeline::AsyncCompute;
		constexpr auto Read = ERHIAccess::TransferRead;
		auto Image = MakeRefCount<FRHITexture>(FRHITextureCreateDesc::Create2D(
			"PartialRead", 8, 8, EPixelFormat::RGBA8_UNORM).SetNumMips(3));
		auto& State = Image->GetValidationState();
		const FRHITextureSubresourceRange Part{ERHITextureAspect::Color, 1, 1, 0, 1};
		const auto Whole = FRHITransitionInfo::Whole(Image.GetReference(), ERHIAccess::Discard, Read);
		FQueueReplay Replay;
		FTracker Tracker;
		FParticipantTransition Early({G, C, {}});
		Tracker.Transition(std::array{Whole}, G);
		Tracker.AddOp(FAssert{{Image, Part}, Read, G});
		Tracker.SplitTransition(Early, G, ETransitionPhase::Begin);
		Tracker.SelectQueue({1});
		Tracker.SplitTransition(Early, C, ETransitionPhase::End);
		Replay.Submit(Tracker.Finalize());
		EXPECT_EQ(State.GetExpandedStateCount(), 0u);

		Tracker.AddOp(FAssert{{Image, Part}, Read, G});
		Replay.Submit(Tracker.Finalize());
		EXPECT_EQ(State.GetExpandedStateCount(), 0u);
		EXPECT_EQ(State.Whole.LastTransitionFences[0], 0u);
		Tracker.Transition(std::array{FRHITransitionInfo{Image, Part, Read, Read}}, G);
		Replay.Submit(Tracker.Finalize());
		EXPECT_EQ(State.GetExpandedStateCount(), 3u);
		const auto Overwrite = [&](uint32 Mip) {
			Tracker.SelectQueue({1});
			Tracker.Transition(std::array{FRHITransitionInfo{Image, {ERHITextureAspect::Color, Mip, 1, 0, 1},
				ERHIAccess::Discard, ERHIAccess::TransferWrite}}, C);
			Replay.Submit(Tracker.Finalize());
		};
		EXPECT_DEATH(Overwrite(1), "source pipelines mismatch.*mip=1");
		State.Apply(Whole.Range, Read);
		EXPECT_EQ(State.GetExpandedStateCount(), 0u);
		EXPECT_EQ(State.Whole.LastTransitionFences[0], 1u);
		EXPECT_DEATH(Overwrite(1), "source pipelines mismatch");
		Replay.Drain();
	}

	TEST(FRHICommandListTests, ValidationQueuesResumeConsumerFirstAcrossPhysicalQueues)
	{
		using namespace RHIValidation;
		if (!IsEnabled()) return;
		constexpr auto G = ERHIPipeline::Graphics;
		constexpr auto C = ERHIPipeline::AsyncCompute;
		auto Buffer = MakeRefCount<FTestBuffer>(64);
		constexpr auto Read = ERHIAccess::TransferRead;
		constexpr auto Write = ERHIAccess::TransferWrite;
		FParticipantTransition Ready({G, C, {FRHITransitionInfo::Whole(Buffer.GetReference(), Write, Read)}});
		FParticipantTransition Done({C, G, {FRHITransitionInfo::Whole(Buffer.GetReference(), Read, Write)}});
		FQueueReplay Replay;
		FTracker Tracker;
		Tracker.Transition(std::array{FRHITransitionInfo{Buffer, ERHIAccess::Discard, Write}}, G);
		Tracker.SplitTransition(Ready, G, ETransitionPhase::Begin);
		auto Producer = Tracker.Finalize();
		Tracker.SelectQueue({1});
		Tracker.SplitTransition(Ready, C, ETransitionPhase::End);
		Tracker.AddOp(FAssert{{Buffer, 0, 64}, Read, C});
		Replay.Submit(Tracker.Finalize());
		Tracker.SelectQueue({1});
		Tracker.SplitTransition(Done, C, ETransitionPhase::Begin);
		Replay.Submit(Tracker.Finalize());
		EXPECT_TRUE(FResourceIdentity(Buffer, 0, 64).Validate(ERHIAccess::None, G));
		Replay.Submit(std::move(Producer));
		Tracker.SplitTransition(Done, G, ETransitionPhase::End);
		Replay.Submit(Tracker.Finalize());
		Replay.Drain();
		EXPECT_TRUE(FResourceIdentity(Buffer, 0, 64).Validate(Write, ERHIPipeline::Graphics));
		EXPECT_EQ(Replay.MaxAwaited({0}, {1}), 1u);
		EXPECT_EQ(Replay.MaxAwaited({1}, {0}), 1u);
	}

	TEST(FRHICommandListTests, ValidationQueueSwitchResumesOnlyTheReadyPrefix)
	{
		using namespace RHIValidation;
		if (!IsEnabled()) return;
		FTracker Tracker;
		constexpr auto G = ERHIPipeline::Graphics;
		constexpr auto C = ERHIPipeline::AsyncCompute;
		const FRHIQueueCapabilities Queues{.Graphics = {3}, .Compute = {7}, .bIndependentCompute = true};
		FQueueReplay Replay(Queues.Graphics, Queues.Compute);
		FParticipantTransition First({G, C, {}}, Queues), Second({G, C, {}}, Queues);
		auto Buffer = MakeRefCount<FTestBuffer>(64);
		constexpr auto Read = ERHIAccess::TransferRead;
		constexpr auto Write = ERHIAccess::TransferWrite;
		Tracker.SelectQueue({7});
		Tracker.SplitTransition(First, C, ETransitionPhase::End);
		Tracker.Transition(std::array{FRHITransitionInfo{Buffer, ERHIAccess::Discard, Write}}, ERHIPipeline::AsyncCompute);
		Tracker.SplitTransition(Second, C, ETransitionPhase::End);
		Tracker.SelectQueue({3});
		Tracker.SplitTransition(First, G, ETransitionPhase::Begin);
		Tracker.SelectQueue({7});
		Tracker.Transition(std::array{FRHITransitionInfo{Buffer, Write, Read}}, ERHIPipeline::AsyncCompute);
		Replay.Submit(Tracker.Finalize());
		EXPECT_TRUE(FResourceIdentity(Buffer, 0, 64).Validate(Write, ERHIPipeline::AsyncCompute));
		EXPECT_EQ(Buffer->GetRefCount(), 2u);
		Tracker.SelectQueue({3});
		Tracker.SplitTransition(Second, G, ETransitionPhase::Begin);
		Replay.Submit(Tracker.Finalize());
		Replay.Drain();
		EXPECT_TRUE(FResourceIdentity(Buffer, 0, 64).Validate(Read, ERHIPipeline::AsyncCompute));
		EXPECT_EQ(Buffer->GetRefCount(), 1u);
	}

	TEST(FRHICommandListTests, ValidationPartialFlushWaitsForProducerInsideNativeEnd)
	{
		using namespace RHIValidation;
		if (!IsEnabled()) return;
		struct FContext final : FRecordingCommandContext
		{
			void RHITransition(std::span<const FRHITransitionInfo>) override {}
			void RHIEndGPUSubmission(const FRHIGPUSyncPointRef&) override { FlushValidation(); }
			void SetCompute() { ExecutingPipeline = ERHIPipeline::AsyncCompute; }
		};
		FContext Graphics, Compute;
		Graphics.SecondaryQueue = &Compute;
		Compute.SetCompute();
		Graphics.bStorageAttached = Compute.bStorageAttached = true;
		FContextScope Scope;
		auto* Source = Scope.Get(&Graphics);
		auto* Destination = Source->RHIGetQueueContext({1});
		auto Buffer = MakeRefCount<FTestBuffer>(64);
		const auto Ready = FRHIGPUSyncPoint::Create();
		const auto Done = FRHIGPUSyncPoint::Create();
		constexpr auto Read = ERHIAccess::TransferRead;
		constexpr auto Write = ERHIAccess::TransferWrite;
		constexpr auto G = ERHIPipeline::Graphics;
		constexpr auto C = ERHIPipeline::AsyncCompute;
		auto Edge = std::make_shared<FParticipantTransition>(FRHITransitionDesc{G, C, {}});
		Destination->RHIBeginGPUSubmission({{1}});
		Destination->RHIEndTransition(Edge);
		Destination->RHITransition(std::array{FRHITransitionInfo{Buffer, ERHIAccess::Discard, Write}});
		Destination->RHITransition(std::array{FRHITransitionInfo{Buffer, Write, Read}});
		Destination->RHIEndGPUSubmission(Done);
		EXPECT_TRUE(FResourceIdentity(Buffer, 0, 64).Validate(ERHIAccess::None, ERHIPipeline::Graphics));
		Source->RHIBeginGPUSubmission({});
		Source->RHIBeginTransition(Edge);
		Source->RHIEndGPUSubmission(Ready);
		EXPECT_TRUE(FResourceIdentity(Buffer, 0, 64).Validate(Read, C));
		Source->RHIBlockUntilGPUIdle();
		EXPECT_EQ(Done.GetState(), ERHIGPUSubmissionState::Pending);
	}

	TEST(FRHICommandListTests, SharedReadEligibilityMatchesForkAndJoinCreation)
	{
		constexpr auto G = ERHIPipeline::Graphics;
		constexpr auto All = ERHIPipeline::All;
		auto Queues = CommandListQueues(true);
		Queues.Graphics = {7};
		Queues.Compute = {13};
		Queues.bResourceHandoffs = true;
		EXPECT_FALSE(Queues.SupportsSharedResourceReads());
		Queues.Queues.push_back({.Id = Queues.Compute, .OwnershipDomain = 3});
		EXPECT_FALSE(Queues.SupportsSharedResourceReads());
		Queues.Queues.push_back({.Id = Queues.Graphics, .OwnershipDomain = 3});
		ASSERT_TRUE(Queues.SupportsSharedResourceReads());

		constexpr auto Shader = ERHIAccess::GraphicsShaderRead | ERHIAccess::ComputeShaderRead;
		constexpr auto Uniform = ERHIAccess::GraphicsUniformRead | ERHIAccess::ComputeUniformRead;
		constexpr auto Write = ERHIAccess::TransferWrite;
		auto Buffer = MakeRefCount<FTestBuffer>(64, EBufferUsageFlags::SourceCopy | EBufferUsageFlags::DestinationCopy
			| EBufferUsageFlags::ShaderResource | EBufferUsageFlags::UniformBuffer | EBufferUsageFlags::VertexBuffer);
		const auto Check = [&](ERHIAccess Access, bool bExpected) {
			SCOPED_TRACE(uint32(Access));
			EXPECT_EQ(IsRHISharedReadAccess(Access), bExpected);
			FRHITransitionDesc Fork{G, All, {FRHITransitionInfo::Whole(Buffer.GetReference(), Write, Access)}};
			FRHITransitionDesc Join{All, G, {FRHITransitionInfo::Whole(Buffer.GetReference(), Access, Write)}};
			EXPECT_EQ(Fork.IsSupported(Queues), bExpected);
			EXPECT_EQ(Join.IsSupported(Queues), bExpected);
			Fork.bAllowAsyncCompute = false;
			EXPECT_FALSE(Fork.IsSupported(Queues));
		};
		for (auto Access : {Shader, Uniform, ERHIAccess::TransferRead}) Check(Access, true);
		for (auto Access : {ERHIAccess::ComputeShaderRead, Shader | Uniform, Shader | ERHIAccess::VertexBufferRead, Write})
			Check(Access, false);

		Queues.bResourceHandoffs = false;
		EXPECT_FALSE(Queues.SupportsSharedResourceReads());
		Queues.bResourceHandoffs = true;
		Queues.bIndependentCompute = false;
		EXPECT_FALSE(Queues.SupportsSharedResourceReads());
		Queues.bIndependentCompute = true;
		Queues.Compute = Queues.Graphics;
		EXPECT_FALSE(Queues.SupportsSharedResourceReads());
	}

	TEST(FRHICommandListTests, ResourceHandoffMasksRequireSharedReadOwnership)
	{
		constexpr auto G = ERHIPipeline::Graphics;
		constexpr auto C = ERHIPipeline::AsyncCompute;
		constexpr auto All = ERHIPipeline::All;
		auto Queues = CommandListQueues(true);
		Queues.Queues = {{.Id = Queues.Graphics}, {.Id = Queues.Compute}};
		Queues.bResourceHandoffs = true;
		auto Buffer = MakeRefCount<FTestBuffer>(64, EBufferUsageFlags::SourceCopy | EBufferUsageFlags::DestinationCopy);
		const auto Enter = FRHITransitionInfo::Whole(Buffer.GetReference(), ERHIAccess::TransferWrite, ERHIAccess::TransferRead);
		const auto Leave = FRHITransitionInfo::Whole(Buffer.GetReference(), ERHIAccess::TransferRead, ERHIAccess::TransferWrite);
		for (uint32 Family : {0u, 1u})
		{
			Queues.Queues.back().OwnershipDomain = Family;
			EXPECT_EQ(Queues.SupportsSharedResourceReads(), Family == 0);
			FIndirectTestRHI Device(Queues);
			for (auto Source : {G, C})
			{
				const auto Destination = Source == G ? C : G;
				EXPECT_TRUE(Device.RHICreateTransition({Source, Destination, {Enter}}));
				EXPECT_FALSE(Device.RHICreateTransition({Source, Destination, {Enter, Enter}}));
				EXPECT_EQ(bool(Device.RHICreateTransition({Source, All, {Enter}})), Family == 0);
				EXPECT_EQ(bool(Device.RHICreateTransition({All, Destination, {Leave}})), Family == 0);
				EXPECT_FALSE(Device.RHICreateTransition({Source, All, {Leave}}));
				EXPECT_FALSE(Device.RHICreateTransition({All, Destination, {Enter}}));
			}
			EXPECT_FALSE(Device.RHICreateTransition({All, All, {Enter}}));
		}
	}

	TEST(FRHICommandListTests, ResourceReadersCloseIndependentlyAcrossReversedValidationArrival)
	{
		using namespace RHIValidation;
		if (!IsEnabled()) return;
		constexpr auto G = ERHIPipeline::Graphics;
		constexpr auto C = ERHIPipeline::AsyncCompute;
		constexpr auto All = ERHIPipeline::All;
		constexpr auto Read = ERHIAccess::TransferRead;
		constexpr auto Write = ERHIAccess::TransferWrite;
		for (auto First : {G, C})
		{
			auto Buffer = MakeRefCount<FTestBuffer>(64);
			FResourceIdentity Identity(Buffer, 0, 64);
			Buffer->GetValidationState().Apply(Write);
			FParticipantTransition Fork({G, All, {FRHITransitionInfo::Whole(Buffer.GetReference(), Write, Read)}});
			FParticipantTransition Join({All, G, {FRHITransitionInfo::Whole(Buffer.GetReference(), Read, Write)}});
			FQueueReplay Replay;
			FTracker Tracker;
			Tracker.SplitTransition(Fork, G, ETransitionPhase::Begin);
			auto Release = Tracker.Finalize();
			const auto Second = First == G ? C : G;
			Tracker.SelectQueue({First == G ? 0u : 1u});
			Tracker.SplitTransition(Fork, First, ETransitionPhase::End);
			auto Acquire = Tracker.Finalize();
			if (First == C) Replay.Submit(std::move(Acquire));
			Replay.Submit(std::move(Release));
			if (First == G) Replay.Submit(std::move(Acquire));
			EXPECT_TRUE(Identity.Validate(Read, First));
			EXPECT_FALSE(Identity.Validate(Read, Second));
			ERHIAccess Tracked{};
			const auto& State = Buffer->GetValidationState();
			EXPECT_TRUE(State.Validate(Read, Tracked, EAccessCheck::Exact, First));
			EXPECT_FALSE(State.Validate(Write, Tracked, EAccessCheck::Exact, Second));
			EXPECT_FALSE(State.Validate(Read, Tracked, EAccessCheck::Publication, All));
			Tracker.SelectQueue({First == G ? 0u : 1u});
			Tracker.SplitTransition(Join, First, ETransitionPhase::Begin);
			Replay.Submit(Tracker.Finalize());
			Tracker.SelectQueue({Second == G ? 0u : 1u});
			Tracker.SplitTransition(Fork, Second, ETransitionPhase::End);
			Tracker.AddOp(FAssert{Identity, Read, Second});
			Tracker.SplitTransition(Join, Second, ETransitionPhase::Begin);
			Tracker.SelectQueue({0});
			Tracker.SplitTransition(Join, G, ETransitionPhase::End);
			Replay.Submit(Tracker.Finalize());
			Replay.Drain();
			EXPECT_TRUE(Identity.Validate(Write, G));
			EXPECT_FALSE(Identity.Validate(Write, C));
		}
	}

	TEST(FRHICommandListTests, WholeForkAndPartialJoinKeepIndependentPipelineRanges)
	{
		using namespace RHIValidation;
		if (!IsEnabled()) return;
		constexpr auto G = ERHIPipeline::Graphics;
		constexpr auto C = ERHIPipeline::AsyncCompute;
		constexpr auto All = ERHIPipeline::All;
		constexpr auto Read = ERHIAccess::TransferRead;
		constexpr auto Write = ERHIAccess::TransferWrite;
		auto Image = MakeRefCount<FRHITexture>(FRHITextureCreateDesc::Create2D(
			"SplitRanges", 8, 8, EPixelFormat::RGBA8_UNORM).SetNumMips(2));
		const FRHITextureSubresourceRange Whole{ERHITextureAspect::Color, 0, 2, 0, 1};
		const FRHITextureSubresourceRange Head{ERHITextureAspect::Color, 0, 1, 0, 1};
		const FRHITextureSubresourceRange Tail{ERHITextureAspect::Color, 1, 1, 0, 1};
		const FResourceIdentity First(Image, Head), Second(Image, Tail);
		Image->GetValidationState().Apply(Whole, Write, C);
		auto Fork = FTransition::Capture(std::array{FRHITransitionInfo{Image, Whole, Write, Read}}, C, ETransitionPhase::Begin);
		Fork.Destinations = All;
		ASSERT_TRUE(Fork.TryReplay());
		auto PartialEnd = FTransition::Capture(std::array{FRHITransitionInfo{Image, Head, Write, Read}}, G, ETransitionPhase::End);
		PartialEnd.Sources = C;
		PartialEnd.Destinations = All;
		EXPECT_FALSE(PartialEnd.TryReplay());

		Fork.Phase = ETransitionPhase::End;
		Fork.Pipeline = G;
		ASSERT_TRUE(Fork.TryReplay());
		auto Join = FTransition::Capture(std::array{FRHITransitionInfo{Image, Head, Read, Write}}, G, ETransitionPhase::Begin);
		Join.Sources = All;
		Join.Destinations = C;
		ASSERT_TRUE(Join.TryReplay());
		Join.Pipeline = C;
		Join.Phase = ETransitionPhase::End;
		EXPECT_FALSE(Join.TryReplay());
		EXPECT_FALSE(First.Validate(Read, G));
		EXPECT_TRUE(Second.Validate(Read, G));
		Fork.Pipeline = C;
		ASSERT_TRUE(Fork.TryReplay());
		EXPECT_TRUE(First.Validate(Read, C));
		EXPECT_FALSE(First.Validate(Read, All, EAccessCheck::Publication));
		Join.Phase = ETransitionPhase::Begin;
		ASSERT_TRUE(Join.TryReplay());
		Join.Phase = ETransitionPhase::End;
		ASSERT_TRUE(Join.TryReplay());
		EXPECT_TRUE(First.Validate(Write, C));
		EXPECT_FALSE(First.Validate(Write, G));
		EXPECT_TRUE(Second.Validate(Read, All, EAccessCheck::Publication));
	}

	TEST(FRHICommandListTests, ForkAcquireRejectsAChangedReaderWithoutConsumingTheBatch)
	{
		using namespace RHIValidation;
		if (!IsEnabled()) return;
		constexpr auto G = ERHIPipeline::Graphics;
		constexpr auto C = ERHIPipeline::AsyncCompute;
		constexpr auto All = ERHIPipeline::All;
		constexpr auto Read = ERHIAccess::TransferRead;
		constexpr auto Write = ERHIAccess::TransferWrite;
		auto A = MakeRefCount<FTestBuffer>(64, EBufferUsageFlags::SourceCopy | EBufferUsageFlags::DestinationCopy);
		auto B = MakeRefCount<FTestBuffer>(64, EBufferUsageFlags::SourceCopy | EBufferUsageFlags::DestinationCopy);
		A->GetValidationState().Apply(Write);
		B->GetValidationState().Apply(Write);
		const std::array Infos{FRHITransitionInfo::Whole(A.GetReference(), Write, Read),
			FRHITransitionInfo::Whole(B.GetReference(), Write, Read)};
		auto Split = FTransition::Capture(Infos, G, ETransitionPhase::Begin);
		Split.Sources = G;
		Split.Destinations = All;
		ASSERT_TRUE(Split.TryReplay());
		Split.Phase = ETransitionPhase::End;
		Split.Pipeline = C;
		ASSERT_TRUE(Split.TryReplay());
		Split.Pipeline = G;
		auto& Source = B->GetValidationState().Whole.States[0].Previous.Access;
		Source = ERHIAccess::None;
		EXPECT_FALSE(Split.TryReplay());
		EXPECT_FALSE(FResourceIdentity(Infos.front()).Validate(Read, G));
		EXPECT_TRUE(FResourceIdentity(Infos.back()).Validate(Read, C));
		Source = Write;
		ASSERT_TRUE(Split.TryReplay());
		EXPECT_TRUE(FResourceIdentity(Infos.back()).Validate(Read, All, EAccessCheck::Publication));
	}

	TEST(FRHICommandListTests, SharedReaderAfterWaitStillRequiresAJoin)
	{
		using namespace RHIValidation;
		if (!IsEnabled()) return;
		constexpr auto G = ERHIPipeline::Graphics;
		constexpr auto C = ERHIPipeline::AsyncCompute;
		constexpr auto All = ERHIPipeline::All;
		constexpr auto Read = ERHIAccess::TransferRead;
		auto Buffer = MakeRefCount<FTestBuffer>(64);
		FParticipantTransition Fork({G, All, {FRHITransitionInfo::Whole(Buffer.GetReference(), ERHIAccess::Discard, Read)}});
		FParticipantTransition Early({C, G, {}});
		const auto Write = FRHITransitionInfo::Whole(Buffer.GetReference(), Read, ERHIAccess::TransferWrite);
		FParticipantTransition Join({All, G, {Write}});
		FQueueReplay Replay;
		FTracker Tracker;
		Tracker.SplitTransition(Fork, G, ETransitionPhase::Begin);
		Tracker.SplitTransition(Fork, G, ETransitionPhase::End);
		Tracker.SelectQueue({1});
		Tracker.SplitTransition(Fork, C, ETransitionPhase::End);
		Tracker.SplitTransition(Early, C, ETransitionPhase::Begin);
		Tracker.SelectQueue({0});
		Tracker.SplitTransition(Early, G, ETransitionPhase::End);
		Tracker.SelectQueue({1});
		Tracker.AddOp(FAssert{{Buffer, 0, 64}, Read, C});
		Replay.Submit(Tracker.Finalize());

		EXPECT_DEATH({
			Tracker.Transition(std::array{Write}, G);
			Replay.Submit(Tracker.Finalize());
		}, "source pipelines mismatch");

		Tracker.SplitTransition(Join, G, ETransitionPhase::Begin);
		Tracker.SelectQueue({1});
		Tracker.SplitTransition(Join, C, ETransitionPhase::Begin);
		Tracker.SelectQueue({0});
		Tracker.SplitTransition(Join, G, ETransitionPhase::End);
		Replay.Submit(Tracker.Finalize());
		Replay.Drain();
		EXPECT_EQ(Replay.MaxAwaited({0}, {1}), 2u);
		EXPECT_TRUE(FResourceIdentity(Buffer, 0, 64).Validate(Write.RequiredAfter, G));
	}

	TEST(FRHICommandListTests, ValidationHandoffRequiresExactReleaseAndIdleAcquire)
	{
		using namespace RHIValidation;
		if (!IsEnabled()) return;
		constexpr auto G = ERHIPipeline::Graphics;
		constexpr auto C = ERHIPipeline::AsyncCompute;
		auto Buffer = MakeRefCount<FTestBuffer>(64);
		constexpr auto Read = ERHIAccess::TransferRead;
		const FRHITransitionDesc Desc{G, C, {FRHITransitionInfo::Whole(Buffer.GetReference(), ERHIAccess::Discard, Read)}};
		FParticipantTransition Pair(Desc), Wrong(Desc);
		FQueueReplay Replay;
		FTracker Tracker;
		Tracker.SplitTransition(Pair, G, ETransitionPhase::Begin);
		Replay.Submit(Tracker.Finalize());
		Replay.CheckSubmission();
		EXPECT_DEATH(Replay.Drain(), "Missing acquire source=0 destination=1.*offset=0 size=64");
		EXPECT_DEATH({
			Tracker.SplitTransition(Wrong, G, ETransitionPhase::Begin);
			auto Detached = Tracker.Finalize();
			Tracker.SelectQueue({1});
			Tracker.SplitTransition(Wrong, C, ETransitionPhase::End);
			Replay.Submit(Tracker.Finalize());
			Replay.Drain();
		}, "Missing producer queue=1");
		Tracker.SelectQueue({1});
		Tracker.SplitTransition(Pair, C, ETransitionPhase::End);
		Replay.Submit(Tracker.Finalize());
		Replay.Drain();
		EXPECT_TRUE(FResourceIdentity(Buffer, 0, 64).Validate(Read, C));
	}

	TEST(FRHICommandListTests, ValidationSubmissionConsumesDetachedSegmentsOnlyOnce)
	{
		using namespace RHIValidation;
		if (!IsEnabled()) return;
		struct FContext final : FRecordingCommandContext
		{
			void RHITransition(std::span<const FRHITransitionInfo>) override {}
			void Record(FRHIBuffer* Buffer, ERHIAccess Before, ERHIAccess After)
			{
				GetHighestLevelContext().RHITransition(std::array{FRHITransitionInfo{Buffer, Before, After}});
			}
			auto RHIBeginParallelRenderPass(const FRHIRenderPassInfo&, FName)
				-> std::unique_ptr<FRHIParallelRenderPassState> override
			{
				return std::make_unique<FRHIParallelRenderPassState>();
			}
			void RHIEndParallelRenderPass(FRHIParallelRenderPassState&,
				std::span<std::unique_ptr<IRHIPlatformRenderPassChild>>) override
			{
				throw std::runtime_error("Rejected pass");
			}
			void Submit(FBatches Batches) override
			{
				EXPECT_EQ(Batches.size(), 1u);
				Operations.emplace_back("SubmitToGPU");
			}
		};
		struct FDevice final : FIndirectTestRHI
		{
			FContext Default;
			bool bNative = false;
			auto RHIGetDefaultContext() -> IRHICommandContext* override { return &Default; }
			auto RHIGetCommandContext(ERHIPipeline) noexcept -> FRecordingContext override
			{
				return FRecordingContext(std::make_unique<FContext>());
			}
			auto RHIGetParallelCommandContext(const FRHIParallelRenderPassState&) noexcept -> FRecordingContext override
			{
				return RHIGetCommandContext(ERHIPipeline::Graphics);
			}
			auto RHIFinalizeContexts(FRHIFinalizeContextsArgs&& Args) noexcept -> FRHIFinalizeContextsResult override
			{
				Args.Graphics.Native.reset();
				if (Args.bRenderPassChild) return {.RenderPassChild = std::make_unique<IRHIPlatformRenderPassChild>()};
				if (!bNative) return {};
				return {.Graphics = std::make_unique<IRHIPlatformCommandBatch>()};
			}
		};
		auto Device = CreateDevice(std::make_unique<FDevice>());
		auto& Native = *CastDynamicRHI<FDevice>(Device.get());
		auto& Parent = *Device->RHIGetDefaultContext();
		auto& Submission = FRHISubmissionTestAccess::Submission(Parent);
		constexpr auto Graphics = ERHIPipeline::Graphics;
		constexpr auto Read = ERHIAccess::TransferRead;
		constexpr auto Write = ERHIAccess::TransferWrite;
		auto Buffer = MakeRefCount<FTestBuffer>(64);
		auto Is = [&](ERHIAccess Access) { return bool(FResourceIdentity(Buffer, 0, 16).Validate(Access, Graphics)); };
		auto Close = [&](ERHIAccess Before, ERHIAccess After) {
			FDynamicRHI::FRHIFinalizeContextsArgs Args;
			Args.Graphics = FRHISubmissionTestAccess::Acquire(*Device, Graphics);
			static_cast<FContext&>(*Args.Graphics.Native).Record(Buffer, Before, After);
			return FRHISubmissionTestAccess::Finalize(*Device, std::move(Args)).Graphics;
		};
		EXPECT_FALSE(FRHISubmissionTestAccess::Local(Parent));
		Close(ERHIAccess::Discard, Write).reset();
		EXPECT_TRUE(Is(ERHIAccess::None));
		EXPECT_EQ(Buffer->GetRefCount(), 1u);

		{
			auto Pass = Parent.RHIBeginParallelRenderPass({}, "Rejected");
			ASSERT_TRUE(Pass);
			FDynamicRHI::FRHIFinalizeContextsArgs Args;
			Args.bRenderPassChild = true;
			Args.Graphics = FRHISubmissionTestAccess::AcquireChild(*Device, *Pass);
			static_cast<FContext&>(*Args.Graphics.Native).Record(Buffer, ERHIAccess::Discard, Write);
			std::array Children{FRHISubmissionTestAccess::Finalize(*Device, std::move(Args)).RenderPassChild};
			EXPECT_THROW(Parent.RHIEndParallelRenderPass(*Pass, Children), std::runtime_error);
		}
		EXPECT_FALSE(FRHISubmissionTestAccess::Local(Parent));
		EXPECT_EQ(Buffer->GetRefCount(), 1u);

		// Finish the second worker before the first. The prefix has no native work.
		auto Second = Close(Write, Read);
		Native.bNative = true;
		auto First = Close(Read, Write);
		Native.Default.Record(Buffer, ERHIAccess::Discard, Read);
		auto Prefix = FRHISubmissionTestAccess::Local(Parent);
		ASSERT_TRUE(Prefix && First && Second);
		EXPECT_TRUE(Is(ERHIAccess::None));
		std::array Ready{std::move(Prefix), std::move(First), std::move(Second)};
		EXPECT_DEATH({
			Parent.ValidateAccess({Buffer}, Read);
			Parent.ValidateAccess({Buffer}, Write);
			auto Invalid = FRHISubmissionTestAccess::Local(Parent);
			std::swap(Ready.back(), Invalid);
			Submission.Submit(Ready);
		}, "RHI buffer use mismatch.*offset=0, size=64");
		EXPECT_DEATH({
			Native.Default.Record(Buffer, ERHIAccess::Discard, Read);
			Native.Default.Record(Buffer, Read, Write);
			Parent.ValidateAccess({Buffer}, Read);
			Parent.ValidateAccess({Buffer}, Write);
			Parent.RHISubmitCommands();
		}, "RHI buffer use mismatch.*offset=0, size=64");
		Submission.Submit(Ready);
		EXPECT_TRUE(Is(Read));
		Native.Default.Record(Buffer, Read, Write);
		EXPECT_TRUE(Is(Read));
		Parent.RHISubmitCommands();
		EXPECT_TRUE(Is(Write));
		Native.Default.Record(Buffer, Write, Read);
		EXPECT_TRUE(Is(Write));
		FRHISubmissionTestAccess::SubmitFrame(Parent);
		EXPECT_TRUE(Is(Read));
		Parent.RHISubmitCommands();
		EXPECT_EQ(Native.Default.Operations, (std::vector<std::string>{"SubmitToGPU", "SubmitToGPU", "SubmitToGPU", "SubmitToGPU"}));
		EXPECT_EQ(Buffer->GetRefCount(), 1u);
	}
#endif

	TEST(FRHICommandListTests, CopyValidationTracksExactUsesUntilOrderedReplay)
	{
		struct FDevice final : FIndirectTestRHI
		{
			FRecordingCommandContext Default;
			auto RHIGetDefaultContext() -> IRHICommandContext* override { return &Default; }
			auto RHIGetCommandContext(ERHIPipeline) noexcept -> FRecordingContext override
			{
				return FRecordingContext(std::make_unique<FRecordingCommandContext>());
			}
			auto RHIFinalizeContexts(FRHIFinalizeContextsArgs&& Args) noexcept -> FRHIFinalizeContextsResult override
			{
				Args.Graphics.Native.reset();
				return {.Graphics = std::make_unique<IRHIPlatformCommandBatch>()};
			}
		};
		auto Device = RHIValidation::CreateDevice(std::make_unique<FDevice>());
		FDynamicRHI::FRHIFinalizeContextsArgs Args;
		Args.Graphics = FRHISubmissionTestAccess::Acquire(*Device, ERHIPipeline::Graphics);
		auto* Context = Args.Graphics.Get();
		auto& Native = static_cast<FRecordingCommandContext&>(*Args.Graphics.Native);
		auto Source = MakeRefCount<FRHIBuffer>(FRHIBufferCreateDesc::Create(
			"CopySource", 256, 4, EBufferUsageFlags::SourceCopy));
		auto Destination = MakeRefCount<FRHIBuffer>(FRHIBufferCreateDesc::Create(
			"CopyDestination", 256, 4, EBufferUsageFlags::DestinationCopy));
		auto Desc = FRHITextureCreateDesc::Create2DArray("Copy").SetExtent(8, 8).SetArraySize(3)
			.SetNumMips(2).SetFormat(EPixelFormat::RGBA8_UNORM)
			.SetFlags(ETextureCreateFlags::SourceCopy | ETextureCreateFlags::DestinationCopy);
		auto Image = MakeRefCount<FRHITexture>(Desc);
		auto Target = MakeRefCount<FRHITexture>(Desc);
		const std::array Bytes{FRHIBufferCopyRegion{16, 32, 16}, FRHIBufferCopyRegion{48, 64, 16}};
		const std::array Mixed{FRHIBufferTextureCopyRegion{.BufferOffset = 16, .BufferRowLength = 8,
			.BufferImageHeight = 5, .TextureMip = 1, .TextureFirstArrayLayer = 1, .TextureExtent = {4, 4, 1}}};
		const std::array Pixels{
			FRHITextureCopyRegion{.SourceMip = 1, .SourceFirstArrayLayer = 1, .DestinationFirstArrayLayer = 2, .Extent = {4, 4, 1}},
			FRHITextureCopyRegion{.SourceMip = 1, .SourceFirstArrayLayer = 0, .DestinationFirstArrayLayer = 0, .Extent = {4, 4, 1}}};

#if ENABLE_RHI_VALIDATION
		if (RHIValidation::IsEnabled())
		{
			// Abandoning a recording must release the use without replay.
			auto Cancelled = FRHISubmissionTestAccess::Acquire(*Device, ERHIPipeline::Graphics);
			Cancelled.Get()->RHICopyBuffer(Source, Destination, std::span(Bytes).first(1));
			EXPECT_EQ(Source->GetRefCount(), 2u);
		}
		EXPECT_EQ(Source->GetRefCount(), 1u);
#endif

		// Record before the preceding transitions have executed.
		Context->RHICopyBuffer(Source, Destination, Bytes);
		Context->RHICopyBufferToTexture(Source, Target, Mixed);
		Context->RHICopyTextureToBuffer(Image, Destination, Mixed);
		Context->RHICopyTexture(Image, Target, Pixels);
		EXPECT_EQ(Native.Operations, (std::vector<std::string>{
			"CopyBuffer", "CopyBufferToTexture", "CopyTextureToBuffer", "CopyTexture"}));
		auto Result = FRHISubmissionTestAccess::Finalize(*Device, std::move(Args));
		ASSERT_TRUE(Result.Graphics);
#if ENABLE_RHI_VALIDATION
		if (!RHIValidation::IsEnabled()) return;
		auto Submit = [&] { FRHISubmissionTestAccess::Submit(*Device->RHIGetDefaultContext(), std::move(Result.Graphics)); };
		EXPECT_EQ(Source->GetRefCount(), 4u);
		EXPECT_FALSE(Args.Graphics.Get());
		EXPECT_DEATH(Submit(), "Copy source region 0");
		const FRHITextureSubresourceRange Subresource{ERHITextureAspect::Color, 1, 1, 1, 1};
		Source->GetValidationState().Apply(ERHIAccess::TransferRead);
		EXPECT_DEATH(Submit(), "Copy destination region 0");
		Destination->GetValidationState().Apply(ERHIAccess::TransferWrite);
		Image->GetValidationState().Apply(Subresource, ERHIAccess::TransferRead);
		Target->GetValidationState().Apply(Subresource, ERHIAccess::TransferWrite);
		EXPECT_DEATH(Submit(), "Copy destination region 0");
		Target->GetValidationState().Apply({ERHITextureAspect::Color, 0, 1, 2, 1}, ERHIAccess::TransferWrite);
		EXPECT_DEATH(Submit(), "Copy source region 1");
		Image->GetValidationState().Apply({ERHITextureAspect::Color, 1, 1, 0, 1}, ERHIAccess::TransferRead);
		EXPECT_DEATH(Submit(), "Copy destination region 1");
		Target->GetValidationState().Apply({ERHITextureAspect::Color, 0, 1, 0, 1}, ERHIAccess::TransferWrite);
		const std::array Split{FRHITransitionInfo{Source.GetReference(), ERHIAccess::TransferRead, ERHIAccess::TransferWrite}};
		EXPECT_DEATH({
			RHIValidation::FTracker Tracker;
			Tracker.Transition(Split, ERHIPipeline::Graphics, RHIValidation::ETransitionPhase::Begin);
			RHIValidation::FQueueReplay Replay;
			Replay.Submit(Tracker.Finalize());
			Submit();
		}, "Copy source region 0: Buffer use overlaps an open split");
		Submit();
		EXPECT_FALSE(Result.Graphics);
		EXPECT_EQ(Source->GetRefCount(), 1u);
		EXPECT_EQ(Source->GetTrackedAccess().Access, ERHIAccess::None);
#endif
		EXPECT_EQ(Destination->GetTrackedAccess().Access, ERHIAccess::None);
	}

	TEST(FRHICommandListTests, CopyValidationPreflightsTheBatchBeforeCheckingAccess)
	{
		FRecordingCommandContext Native;
		RHIValidation::FContextScope Scope;
		auto* Context = Scope.Get(&Native);
		auto Source = MakeRefCount<FRHIBuffer>(FRHIBufferCreateDesc::Create(
			"Source", 64, 4, EBufferUsageFlags::SourceCopy));
		auto Destination = MakeRefCount<FRHIBuffer>(FRHIBufferCreateDesc::Create(
			"Destination", 64, 4, EBufferUsageFlags::DestinationCopy));
		std::array Regions{FRHIBufferCopyRegion{0, 0, 16}, FRHIBufferCopyRegion{32, 60, 16}};
#if DO_CHECK
		FRHICommandList List;
		List.SwitchPipeline(ERHIPipeline::Graphics);
		EXPECT_DEATH(List.CopyBuffer(Source, Destination, Regions), "Invalid RHI buffer copy batch: .*index=1");
#endif
#if ENABLE_RHI_VALIDATION
		if (!RHIValidation::IsEnabled()) return;
		EXPECT_DEATH(Context->RHICopyBuffer(Source, Destination, Regions), "Invalid CopyBuffer batch: .*index=1");
		Regions[1].DestinationOffset = 32;
		Context->RHICopyBuffer(Source, Destination, Regions);
		EXPECT_DEATH(Context->RHISubmitCommands(), "Copy source region 0");
		Source->GetValidationState().Apply(ERHIAccess::TransferRead);
		EXPECT_DEATH(Context->RHISubmitCommands(), "Copy destination region 0");
		Destination->GetValidationState().Apply(ERHIAccess::TransferWrite);
		Context->RHISubmitCommands();
		EXPECT_EQ(Native.ObservedBufferCopyRegions.size(), 2u);
#endif
	}

	TEST(FRHICommandListTests, CopyCommandsOwnBatchesAndReplayAllDirections)
	{
		FRecordingCommandContext Context;
		FRHICommandListExecutor Executor(Context);
		FBufferRHIRef SourceBuffer = MakeRefCount<FRHIBuffer>(FRHIBufferCreateDesc::Create(
			"CopySource", 256, 4, EBufferUsageFlags::SourceCopy));
		FBufferRHIRef DestinationBuffer = MakeRefCount<FRHIBuffer>(FRHIBufferCreateDesc::Create(
			"CopyDestination", 256, 4, EBufferUsageFlags::DestinationCopy));
		PrepareRecordedCopy(SourceBuffer, DestinationBuffer);
		FTextureRHIRef SourceTexture = MakeRefCount<FRHITexture>(
			FRHITextureCreateDesc::Create2D("TextureSource", 4, 4, EPixelFormat::RGBA8_UNORM)
				.SetFlags(ETextureCreateFlags::SourceCopy));
		FTextureRHIRef DestinationTexture = MakeRefCount<FRHITexture>(
			FRHITextureCreateDesc::Create2D("TextureDestination", 4, 4, EPixelFormat::RGBA8_UNORM)
				.SetFlags(ETextureCreateFlags::DestinationCopy));
#if ENABLE_RHI_VALIDATION
		if (RHIValidation::IsEnabled())
		{
			const FRHITextureSubresourceRange Range{ERHITextureAspect::Color, 0, 1, 0, 1};
			SourceTexture->GetValidationState().Apply(Range, ERHIAccess::TransferRead);
			DestinationTexture->GetValidationState().Apply(Range, ERHIAccess::TransferWrite);
		}
#endif
		std::array BufferRegions{FRHIBufferCopyRegion{0, 32, 32}};
		std::array BufferTextureRegions{FRHIBufferTextureCopyRegion{
			.BufferOffset = 0,
			.TextureExtent = {4, 4, 1}}};
		std::array TextureRegions{FRHITextureCopyRegion{.Extent = {4, 4, 1}}};

		FRHICommandList Commands;
#if DO_CHECK
		EXPECT_DEATH(Commands.CopyBuffer(SourceBuffer, DestinationBuffer, BufferRegions), "active graphics pipeline");
#endif
		Commands.SwitchPipeline(ERHIPipeline::Graphics);
		Commands.CopyBuffer(SourceBuffer, DestinationBuffer, BufferRegions);
		Commands.CopyBufferToTexture(SourceBuffer, DestinationTexture, BufferTextureRegions);
		Commands.CopyTextureToBuffer(SourceTexture, DestinationBuffer, BufferTextureRegions);
		Commands.CopyTexture(SourceTexture, DestinationTexture, TextureRegions);
		Commands.FinishRecording();
		BufferRegions[0].Size = 1;
		BufferTextureRegions[0].TextureExtent.Width = 1;
		TextureRegions[0].Extent.Width = 1;
		EXPECT_GT(SourceBuffer->GetRefCount(), 1u);
		EXPECT_GT(DestinationTexture->GetRefCount(), 1u);

		Executor.GetImmediateCommandList().QueueCommandList(std::move(Commands));
		Executor.Submit(ERHISubmitFlags::None);
		EXPECT_EQ(Context.Operations, (std::vector<std::string>{
			"CopyBuffer", "CopyBufferToTexture", "CopyTextureToBuffer", "CopyTexture"}));
		EXPECT_EQ(Context.ObservedBufferCopyRegions,
			(std::vector<FRHIBufferCopyRegion>{{0, 32, 32}}));
		ASSERT_EQ(Context.ObservedBufferTextureCopyRegions.size(), 1u);
		EXPECT_EQ(Context.ObservedBufferTextureCopyRegions[0].TextureExtent.Width, 4u);
		ASSERT_EQ(Context.ObservedTextureCopyRegions.size(), 1u);
		EXPECT_EQ(Context.ObservedTextureCopyRegions[0].Extent.Width, 4u);
		EXPECT_GE(Executor.GetStats().RecordedPayloadBytes,
			sizeof(FRHIBufferCopyRegion) + 2 * sizeof(FRHIBufferTextureCopyRegion)
				+ sizeof(FRHITextureCopyRegion));
	}

	TEST(FRHICommandListTests, SerialListLeavesParentPipelineActiveWithoutAnExtraBatch)
	{
		FRecordingCommandContext Context;
		FRHICommandListExecutor Executor(Context);
		auto& Parent = Executor.GetImmediateCommandList();
		Parent.SwitchPipeline(ERHIPipeline::Graphics);
		FRHICommandList Inserted;
		Inserted.SwitchPipeline(ERHIPipeline::Graphics);
		Inserted.SwitchPipeline(ERHIPipeline::None);
		Inserted.FinishRecording();
		Parent.QueueCommandList(std::move(Inserted));
		EXPECT_EQ(Parent.WaitAndGetNumRecordedCommands(), 0u);
		Parent.SetViewport(3, 0, 0, 16, 16, 1);
		Executor.Submit(ERHISubmitFlags::None);
		EXPECT_EQ(Context.Operations, (std::vector<std::string>{"Viewport3"}));
		EXPECT_EQ(Executor.GetStats().RecordedCommandCount, 4u);
	}

	TEST_F(FScheduledCommandListTests, OrdinaryPrimaryJobsCloseBeforeSerialBoundaries)
	{
		struct FResult final : IRHIPlatformCommandBatch
		{
			std::vector<uint64> Offsets;
		};
		struct FOwner final : FRecordingCommandContext, FIndirectTestRHI
		{
			FOwner() : FIndirectTestRHI({.Compute = {1}, .bIndependentCompute = true, .bExecutionTransitions = true}) {}
			FRHIGPUQueueTimeline Timeline{FRHIQueueId{0}};
			void RHIEndGPUSubmission(const FRHIGPUSyncPointRef& Signal) override
			{
				ASSERT_TRUE(Timeline.RegisterSyncPoint(Signal));
				FRecordingCommandContext::RHIEndGPUSubmission(Signal);
			}

			struct FPrimary final : FRecordingCommandContext
			{
				const std::thread::id AcquiredOn = std::this_thread::get_id();
				uint32 Attachments = 0;
				auto RHISetReplayStorageOwner(std::shared_ptr<void> Owner) -> void override
				{
					if (Owner) ++Attachments;
					FRecordingCommandContext::RHISetReplayStorageOwner(std::move(Owner));
				}
				std::unique_ptr<FResult> Result = std::make_unique<FResult>();
				auto RHICopyBuffer(FRHIBuffer*, FRHIBuffer*, std::span<const FRHIBufferCopyRegion> Regions) -> void override
				{
					if (Result->Offsets.empty()) EXPECT_EQ(AcquiredOn, std::this_thread::get_id());
					Result->Offsets.push_back(Regions.front().DestinationOffset);
				}
			};
			std::atomic<uint32> Acquired = 0;
			FThreadEvent FirstEntered, SecondFinished;
			FThreadEvent PrefixEnqueued, ReleaseMiddle, LastFinalized;
			FThreadEvent InTransition, ReleaseTransition;
			auto RHITransition(std::span<const FRHITransitionInfo> Transitions) -> void override
			{
				InTransition.Trigger();
				EXPECT_TRUE(ReleaseTransition.WaitFor(5));
				FRecordingCommandContext::RHITransition(Transitions);
			}
			mutable std::atomic<uint32> Dispatched = 0;
			mutable FThreadEvent AllDispatched;
			uint32 LocalSeals = 0;
			auto RHIFinalizeLocalCommands() -> std::unique_ptr<IRHIPlatformCommandBatch> override
			{
				++LocalSeals;
				return {};
			}
			bool bCheckPrefix = false;
			bool bEmptyFirst = false;
			bool bExpectOverlap = false;
			bool bSupported = true;
			auto RHISupportsParallelTranslate() const -> bool override
			{
				if (bCheckPrefix && ++Dispatched == 3) AllDispatched.Trigger();
				return bSupported;
			}
			auto RHIGetCommandContext(ERHIPipeline Pipeline) noexcept -> FRecordingContext override
			{
				EXPECT_EQ(Pipeline, ERHIPipeline::Graphics);
				EXPECT_TRUE(IsExecutingRHICommands());
				++Acquired;
				return FRecordingContext(std::make_unique<FPrimary>());
			}
			auto RHIFinalizeContexts(FRHIFinalizeContextsArgs&& Args) noexcept -> FRHIFinalizeContextsResult override
			{
				auto& Primary = static_cast<FPrimary&>(*Args.Graphics.Native);
				EXPECT_FALSE(Primary.bStorageAttached);
				EXPECT_EQ(Primary.Attachments, 1u);
				auto Result = std::move(Primary.Result);
				Args.Graphics.Native.reset();
				if (bEmptyFirst && Result->Offsets.front() == 0) return {};
				if (bCheckPrefix)
				{
					if (Result->Offsets.front() == 16) EXPECT_TRUE(ReleaseMiddle.WaitFor(5));
					if (Result->Offsets.front() == 32) LastFinalized.Trigger();
				}
				else if (bExpectOverlap && Result->Offsets.front() < 32)
				{
					if (Result->Offsets.front())
					{
						EXPECT_TRUE(FirstEntered.WaitFor(5));
						SecondFinished.Trigger();
					}
					else
					{
						FirstEntered.Trigger();
						EXPECT_TRUE(SecondFinished.WaitFor(5));
					}
				}
				return {.Graphics = std::move(Result)};
			}
			void Submit(FBatches Batches) override
			{
				for (auto& Batch : Batches)
				{
					auto* Primary = dynamic_cast<FResult*>(Batch.get());
					if (!Primary)
					{
						Operations.emplace_back("SubmitToGPU");
						continue;
					}
					const auto& Offsets = Primary->Offsets;
					EXPECT_EQ(Offsets.size(), bExpectOverlap || bEmptyFirst ? 1u : 2u);
					for (auto Offset : Offsets) Operations.push_back(std::to_string(Offset));
					if (bCheckPrefix && Offsets.front() == 0) PrefixEnqueued.Trigger();
					if (bCheckPrefix && Offsets.front() != 0) EXPECT_TRUE(ReleaseMiddle.IsTriggered());
				}
			}
		};
		FBufferRHIRef Source = MakeRefCount<FRHIBuffer>(FRHIBufferCreateDesc::Create(
			"Source", 64, 4, EBufferUsageFlags::SourceCopy));
		FBufferRHIRef Destination = MakeRefCount<FRHIBuffer>(FRHIBufferCreateDesc::Create(
			"Destination", 64, 4, EBufferUsageFlags::DestinationCopy));
		PrepareRecordedCopy(Source, Destination);
		struct FCase { int32 Budget; bool bSupported = true; };
		for (const auto& Case : {FCase{-1}, FCase{1}, FCase{3}, FCase{4}, FCase{0}, FCase{-1, false}})
		{
			SCOPED_TRACE(Case.Budget);
			auto Device = RHIValidation::CreateDevice(std::make_unique<FOwner>());
			auto& Owner = *CastDynamicRHI<FOwner>(Device.get());
			Owner.bExpectOverlap = Case.Budget == -1 || Case.Budget == 1 || Case.Budget == 3;
			FScopedTranslateBudget Budget(Case.Budget);
			std::thread::id Threads[3];
			Budget.Probe.OnPrimary = [&](size_t Index) {
				ASSERT_LT(Index, std::size(Threads));
				if (Threads[Index] == std::thread::id{}) Threads[Index] = std::this_thread::get_id();
			};
			Owner.bSupported = Case.bSupported;
			TGuardValue<FDynamicRHI*> Active(GDynamicRHI, Device.get());
			FRecordingCommandContext Compute;
			Owner.SecondaryQueue = &Compute;
			Compute.GraphicsQueue = &Owner;
			FRHICommandListExecutor Executor(Owner);
			auto& Parent = Executor.GetImmediateCommandList();
			auto RecordInto = [&](FRHICommandList& List, uint64 Offset) {
				List.SwitchPipeline(ERHIPipeline::Graphics);
				List.CopyBuffer(Source, Destination, std::array{FRHIBufferCopyRegion{0, Offset, 16}});
				EXPECT_EQ(List.WaitAndGetNumRecordedCommands(), 2u);
				List.FinishRecording();
			};
			auto Record = [&](uint64 Offset) {
				FRHICommandList List;
				RecordInto(List, Offset);
				return List;
			};
			auto Edge = Device->RHICreateTransition({ERHIPipeline::Graphics, ERHIPipeline::AsyncCompute, {}});
			ASSERT_TRUE(Edge);
			Parent.SwitchPipeline(ERHIPipeline::Graphics);
			Parent.BeginGPUSubmission({});
			Parent.BeginTransition(Edge);
			Parent.EndGPUSubmission();
			Parent.QueueCommandList(Record(0));
			Parent.QueueCommandList(Record(16));
			FRHICommandList Serial;
			Serial.EnqueueLambda(FRHICommandListBase::EThreadFence::Enabled, [&] {
				EXPECT_EQ(Owner.Acquired.load(), !Owner.bSupported ? 0u : Owner.bExpectOverlap ? 2u : 1u);
				Owner.Operations.emplace_back("Serial");
			}, 0);
			Serial.BeginGPUSubmission({.Queue = {1}});
			Serial.EndTransition(Edge);
			Serial.EndGPUSubmission();
			Serial.FinishRecording();
			Parent.QueueCommandList(std::move(Serial));
			Parent.QueueCommandList(Record(32));
			Parent.QueueCommandList(Record(48));
			Parent.EnqueueLambda([&] { Owner.Operations.emplace_back("Tail"); });
			Executor.Submit(ERHISubmitFlags::SubmitToGPU);
			if (Owner.bSupported && Owner.bExpectOverlap) EXPECT_NE(Threads[0], Threads[1]);
			if (Owner.bSupported && !Owner.bExpectOverlap)
			{
				EXPECT_NE(Threads[0], std::thread::id{});
				EXPECT_EQ(Threads[0], Threads[1]);
			}
			EXPECT_EQ(Owner.Operations, (std::vector<std::string>{
				"BeginSubmission", "BeginTransition", "EndSubmission",
				Owner.bSupported ? "0" : "CopyBuffer", Owner.bSupported ? "16" : "CopyBuffer", "Serial",
				Owner.bSupported ? "32" : "CopyBuffer", Owner.bSupported ? "48" : "CopyBuffer", "Tail", "SubmitToGPU"}));
			EXPECT_EQ(Compute.Operations, (std::vector<std::string>{
				"BeginSubmission", "EndTransition", "EndSubmission", "ReturnToGraphics"}));
			EXPECT_EQ(Owner.Acquired.load(), !Owner.bSupported ? 0u : Owner.bExpectOverlap ? 4u : 2u);

			if (Case.Budget == 4)
			{
				Owner.Operations.clear();
				FRHIThread Thread;
				ASSERT_TRUE(Thread.Start());
				Executor.SetThreadedMode(Thread);
				FThreadEvent Retired;
				Budget.Probe.OnListRetired = [&](ERetiredList Role) {
					if (Role == ERetiredList::Root) Retired.Trigger();
				};
				Parent.QueueCommandList(Record(0));
				const auto First = Parent.DispatchToRHIThread();
				EXPECT_TRUE(Retired.WaitFor(5));
				EXPECT_FALSE(First.IsCompleted());
				Parent.QueueCommandList(Record(16));
				EXPECT_EQ(Executor.Submit(ERHISubmitFlags::None).GetTaskId(), First.GetTaskId());
				EXPECT_EQ(Thread.GetStats().LastSubmittedSerial, 0u);
				auto Fence = Executor.SubmitFence(ERHISubmitFlags::SubmitToGPU);
				Fence.Wait();
				EXPECT_TRUE(First.IsCompleted());
				EXPECT_EQ(Thread.GetStats().LastSubmittedSerial, 1u);
				EXPECT_EQ(Owner.Acquired.load(), 3u);
				EXPECT_EQ(Owner.Operations, (std::vector<std::string>{"0", "16", "SubmitToGPU"}));
				Executor.SetInlineMode();
				Budget.Probe.OnListRetired = {};
			}

			if (Owner.bSupported && Case.Budget == -1)
			{
				// Hold B open. A must reach the owner without B, and C must not pass B.
				Owner.Operations.clear();
				FRHIThread Thread;
				ASSERT_TRUE(Thread.Start());
				Executor.SetThreadedMode(Thread);
				// The last mutation publishes the resource while the list still has
				// owner-only work. An earlier fence must not release this primary.
				using EThreadFence = FRHICommandListBase::EThreadFence;
				FThreadEvent InMutation, ReleaseMutation, WorkerEntered;
				std::atomic<int> Version = 0;
				auto PreviousProbe = std::move(Budget.Probe.OnPrimary);
				Budget.Probe.OnPrimary = [&](size_t) {
					EXPECT_EQ(Version.load(), 2);
					WorkerEntered.Trigger();
				};
				Parent.EnqueueLambda(EThreadFence::Enabled, [&] { Version = 1; }, 0);
				Parent.EnqueueLambda(EThreadFence::Enabled, [&] {
					InMutation.Trigger();
					EXPECT_TRUE(ReleaseMutation.WaitFor(5));
					Version = 2;
				}, 0);
				Parent.EnqueueLambda([&] { EXPECT_TRUE(WorkerEntered.WaitFor(5)); });
				Parent.QueueCommandList(Record(32));
				auto MutationSubmission = Executor.SubmitFence(ERHISubmitFlags::None);
				EXPECT_TRUE(InMutation.WaitFor(5));
				EXPECT_FALSE(WorkerEntered.IsTriggered());
				ReleaseMutation.Trigger();
				MutationSubmission.Wait();
				EXPECT_EQ(Owner.Acquired.load(), 5u);
				// An unrelated buffer still gates the copy. The serial suffix must
				// be able to observe worker entry before its own run completes.
#if !DURIN_BUILD_SHIPPING
				RenderTracing::FCapture Held;
				ASSERT_TRUE(Held.Start(1));
#endif
				FThreadEvent CopyEntered;
				Budget.Probe.OnPrimary = [&](size_t) { CopyEntered.Trigger(); };
				auto Other = MakeRefCount<FRHIBuffer>(FRHIBufferCreateDesc::Create(
					"Unrelated", 64, 4, EBufferUsageFlags::SourceCopy));
				Parent.SwitchPipeline(ERHIPipeline::Graphics);
				Parent.Transition({Other.GetReference(), ERHIAccess::Discard, ERHIAccess::TransferRead});
				Parent.EnqueueLambda([&] { EXPECT_TRUE(CopyEntered.WaitFor(5)); });
				Parent.QueueCommandList(Record(32));
				auto TransitionSubmission = Executor.SubmitFence(ERHISubmitFlags::None);
				EXPECT_TRUE(Owner.InTransition.WaitFor(5));
				EXPECT_FALSE(CopyEntered.IsTriggered());
				Owner.ReleaseTransition.Trigger();
				TransitionSubmission.Wait();
#if !DURIN_BUILD_SHIPPING
				Held.Stop();
				EXPECT_EQ(Held.Dropped(), 0u);
				if (const auto* Root = std::getenv("DURIN_RENDER_TRACE_DIR"))
				{
					std::ofstream File(std::filesystem::path(Root) / "held.drt", std::ios::binary);
					EXPECT_TRUE(Held.Write(File));
				}
#endif
				EXPECT_TRUE(CopyEntered.IsTriggered());
				EXPECT_EQ(Owner.Acquired.load(), 6u);
				Budget.Probe.OnPrimary = std::move(PreviousProbe);
				Owner.Operations.clear();

				Owner.LocalSeals = 0;
				Owner.bCheckPrefix = true;
				// Occupy the named thread without introducing a resource mutation.
				// Both translation and native close must progress before owner replay.
				FThreadEvent InPrefix, ReleasePrefix;
				auto BlockOwner = Tasks::Launch("Test.HoldOwner", [&] {
					InPrefix.Trigger();
					EXPECT_TRUE(ReleasePrefix.WaitFor(5));
				}, Tasks::ETaskPriority::Default, Tasks::EExtendedTaskPriority::RHIThreadNormalPri);
				EXPECT_TRUE(InPrefix.WaitFor(5));
				Parent.EnqueueLambda([&] { Owner.Operations.emplace_back("Prefix"); });
				Tasks::FTaskEvent Publish("Test.PublishPrimary");
				auto [FirstOwner, Writer] = FRHICommandList::CreateRecording();
				Tasks::Launch("Test.RecordPrimary", [&, Writer = std::move(Writer)] {
					RecordInto(Writer.Get(), 0);
				}, Tasks::Prerequisites(Publish));
				Parent.QueueCommandList(std::move(FirstOwner));
				Parent.QueueCommandList(Record(16));
				Parent.QueueCommandList(Record(32));
				Parent.EnqueueLambda([&] { Owner.Operations.emplace_back("Tail"); });
				auto Fence = Executor.SubmitFence(ERHISubmitFlags::SubmitToGPU);
				EXPECT_EQ(Owner.Dispatched.load(), 0u);
				Publish.Trigger();
				EXPECT_TRUE(Owner.AllDispatched.WaitFor(5));
				EXPECT_TRUE(Owner.LastFinalized.WaitFor(5));
				EXPECT_FALSE(Owner.PrefixEnqueued.IsTriggered());
				ReleasePrefix.Trigger();
				EXPECT_TRUE(BlockOwner.Wait());
				EXPECT_TRUE(Owner.PrefixEnqueued.WaitFor(5));
				FThreadEvent Progress;
				Tasks::Launch("Test.PrimaryGap", [&] {
					EXPECT_EQ(Owner.Operations, (std::vector<std::string>{"Prefix", "0"}));
					Progress.Trigger();
				}, Tasks::ETaskPriority::Default, Tasks::EExtendedTaskPriority::RHIThreadNormalPri);
				EXPECT_TRUE(Progress.WaitFor(5));
				EXPECT_FALSE(Fence.IsComplete());
				Owner.ReleaseMiddle.Trigger();
				Fence.Wait();
				EXPECT_NE(Threads[2], std::thread::id{});
				EXPECT_EQ(Owner.Acquired.load(), 9u);
				EXPECT_EQ(Owner.Operations, (std::vector<std::string>{"Prefix", "0", "16", "32", "Tail", "SubmitToGPU"}));
				Executor.SetInlineMode();
				EXPECT_EQ(Owner.LocalSeals, 1u);
				Owner.bCheckPrefix = Owner.bExpectOverlap = false;
				Owner.bEmptyFirst = true;
				Owner.Operations.clear();
				Parent.QueueCommandList(Record(0));
				Executor.SubmitFence(ERHISubmitFlags::None).Wait();
				EXPECT_TRUE(Owner.Operations.empty());
				// A validation-only chain still seals the serial prefix.
				EXPECT_EQ(Owner.LocalSeals, RHIValidation::IsEnabled() ? 2u : 1u);
				Parent.QueueCommandList(Record(0));
				Parent.QueueCommandList(Record(32));
				Executor.SubmitFence(ERHISubmitFlags::None).Wait();
				EXPECT_EQ(Owner.Operations, (std::vector<std::string>{"32"}));
				EXPECT_EQ(Owner.LocalSeals, RHIValidation::IsEnabled() ? 3u : 2u);
			}
		}
	}

	TEST(FRHICommandListTests, EmptyCopiesAndTransitionsDoNotRecordCommands)
	{
		FRHICommandList Commands;
		Commands.CopyBuffer(nullptr, nullptr, {});
		EXPECT_EQ(Commands.WaitAndGetNumRecordedCommands(), 0u);
		Commands.SwitchPipeline(ERHIPipeline::Graphics);
		Commands.BeginRenderPass({}, "EmptyBatches");
		const auto Count = Commands.WaitAndGetNumRecordedCommands();
		Commands.CopyBuffer(nullptr, nullptr, {});
		Commands.Transition(std::span<const FRHITransitionInfo>{});
		EXPECT_EQ(Commands.WaitAndGetNumRecordedCommands(), Count);
		Commands.EndRenderPass();
	}

	TEST_F(FScheduledCommandListTests, RetainedUniformBindingsObserveOrderedConstantsAndResourcesDespiteReverseCompletion)
	{
		for (const bool bThreaded : {false, true})
		{
			SCOPED_TRACE(bThreaded);
			struct FContext final : FRecordingCommandContext
			{
				std::vector<std::pair<std::byte, FRHIResource*>> Observed;
				void RHISetShaderParameters(FRHIShader*, const std::span<const FRHIShaderParameterResource>& Parameters) override
				{
					ASSERT_EQ(Parameters.size(), 2u);
					auto* Buffer = static_cast<FRHIUniformBuffer*>(Parameters[0].Resource);
					Observed.emplace_back(Buffer->GetPendingData()->GetData()[0], Parameters[1].Resource);
				}
			} Context;
			FRHIThread Thread;
			if (bThreaded) ASSERT_TRUE(Thread.Start());
			auto Executor = bThreaded
				? std::make_unique<FRHICommandListExecutor>(Context, Thread)
				: std::make_unique<FRHICommandListExecutor>(Context);
			const auto Shader = MakeRefCount<FTestShader>(EShaderFrequency::Fragment, 1);
			const auto A = MakeRefCount<FRHISampler>();
			const auto B = MakeRefCount<FRHISampler>();
			std::array<FRHIResource*, 1> References{A.GetReference()};
			const auto Uniform = Executor->GetImmediateCommandList().CreateUniformBuffer(
				{16, {{ERHIBindingType::Sampler}}}, ERHIBufferLifetimeUsage::MultiFrame, FByteBuffer(16, std::byte{1}), References);
			// Prepare both bindings under A. Resolve members only when each list records its use.
			const std::array<FRHIShaderParameterResource, 2> Bindings{{
				{.Resource = Uniform.GetReference(), .Type = ERHIBindingType::UniformBuffer, .Size = 16},
				{.Resource = Uniform.GetReference(), .BindingIndex = 1, .Type = ERHIBindingType::Sampler, .ResourceIndex = 0}}};
			auto Record = [&](FRHICommandList& List) {
				List.SwitchPipeline(ERHIPipeline::Graphics);
				List.SetGraphicsPipelineState(*MakeRefCount<FRHIGraphicsPipelineState>());
				List.SetShaderParameters(Shader, Bindings);
			};
			FRHICommandList First, Update, Second;
			std::promise<void> Recorded, Finish;
			std::jthread Worker([&] {
				Record(First);
				Recorded.set_value();
				Finish.get_future().wait();
				First.FinishRecording();
			});
			Recorded.get_future().wait();
			References[0] = B.GetReference();
			Update.UpdateUniformBuffer(Uniform, FByteBuffer(16, std::byte{2}), References);
			Update.FinishRecording();
			std::jthread Later([&] {
				Record(Second);
				Second.FinishRecording();
			});
			Later.join();
			Finish.set_value();
			Worker.join();
			auto& Immediate = Executor->GetImmediateCommandList();
			Immediate.QueueCommandList(std::move(First));
			Immediate.QueueCommandList(std::move(Update));
			Immediate.QueueCommandList(std::move(Second));
			Executor->SubmitFence(ERHISubmitFlags::None).Wait();
			EXPECT_EQ(Context.Observed, (decltype(Context.Observed){{std::byte{1}, A.GetReference()}, {std::byte{2}, B.GetReference()}}));
		}
	}

	TEST(FRHICommandListTests, UniformResourceMembersResolveCurrentValuesAndRecordedBindingsRemainOwned)
	{
		FRecordingCommandContext Context;
		FRHICommandListExecutor Executor(Context);
		auto& Commands = Executor.GetImmediateCommandList();
		Commands.SwitchPipeline(ERHIPipeline::Graphics);
		const auto Shader = MakeRefCount<FTestShader>(EShaderFrequency::Fragment, 1);
		const auto A = MakeRefCount<FRHISampler>();
		const auto B = MakeRefCount<FRHISampler>();
		std::array<FRHIResource*, 1> References{A.GetReference()};
		const FRHIUniformBufferLayout Layout{16, {{ERHIBindingType::Sampler}}};
		const auto Uniform = Commands.CreateUniformBuffer(Layout, ERHIBufferLifetimeUsage::MultiFrame, FByteBuffer(16), References);
		const FRHIShaderParameterResource Parameter{.Resource = Uniform.GetReference(), .Type = ERHIBindingType::Sampler, .ResourceIndex = 0};
		Commands.SetGraphicsPipelineState(*MakeRefCount<FRHIGraphicsPipelineState>());
		Commands.SetShaderParameters(Shader, std::span(&Parameter, 1));
		References[0] = B.GetReference();
		Commands.UpdateUniformBuffer(Uniform, FByteBuffer(16), References);
		ASSERT_EQ(Uniform->GetResourceTable()[0].GetReference(), B.GetReference());
		Executor.Submit(ERHISubmitFlags::None);
		ASSERT_EQ(Context.ObservedShaderParameters.size(), 1u);
		EXPECT_EQ(Context.ObservedShaderParameters[0].Resource, A.GetReference());
		Commands.SwitchPipeline(ERHIPipeline::Graphics);
		Commands.SetShaderParameters(Shader, std::span(&Parameter, 1));
		Executor.Submit(ERHISubmitFlags::None);
		EXPECT_EQ(Context.ObservedShaderParameters[0].Resource, B.GetReference());
		EXPECT_EQ(Uniform->GetLayout(), Layout);
	}
	TEST(FRHICommandListTests, GraphicsDrawsResolveMultipleStaticUniformsAcrossSlotAndPipelineChanges)
	{
		struct FContext final : FRecordingCommandContext
		{
			std::array<FRHIResource*, 2> Bound{};
			std::vector<std::array<FRHIResource*, 2>> Draws;
			void RHISetShaderParameters(FRHIShader*, const std::span<const FRHIShaderParameterResource>& Parameters) override
			{
				for (const auto& P : Parameters)
				{
					ASSERT_EQ(P.SetIndex, 2u);
					ASSERT_TRUE(P.BindingIndex == 3 || P.BindingIndex == 11);
					Bound[P.BindingIndex == 3 ? 0 : 1] = P.Resource;
				}
			}
			void RHIDraw(const FRHIDrawArguments&) override { Draws.push_back(Bound); }
		} Context;
		FRHICommandListExecutor Executor(Context);
		auto& Commands = Executor.GetImmediateCommandList();
		using ESlot = ERHIUniformBufferStaticSlot;
		const auto MakePipeline = [](ESlot First, ESlot Second) {
			auto Code = std::make_shared<FShaderCode>();
			Code->Reflection.ResourceBindings = {
				{.SetIndex = 2, .BindingIndex = 3, .StaticUniform = {First}},
				{.SetIndex = 2, .BindingIndex = 11, .StaticUniform = {Second}}};
			auto Desc = FRHIShaderCreateDesc::Create("StaticUniforms", EShaderFrequency::Vertex, {}, {});
			Desc.CodeOwner = Code;
			return MakeRefCount<FRHIGraphicsPipelineState>(MakeRefCount<FRHIShader>(Desc), nullptr);
		};
		const auto A = MakePipeline(ESlot::View, ESlot::BasePass);
		const auto B = MakePipeline(ESlot::BasePass, ESlot::View);
		const auto Uniform = [&](ESlot Slot) {
			return Commands.CreateUniformBuffer({.ConstantBufferSize = 16, .StaticSlot = Slot},
				ERHIBufferLifetimeUsage::SingleFrame, FByteBuffer(16));
		};
		const auto View = Uniform(ESlot::View), Pass = Uniform(ESlot::BasePass), Next = Uniform(ESlot::BasePass);
		Commands.SwitchPipeline(ERHIPipeline::Graphics);
		Commands.BeginRenderPass({}, "StaticUniforms");
		Commands.SetStaticUniformBuffer(ESlot::View, View);
		Commands.SetStaticUniformBuffer(ESlot::BasePass, Pass);
		Commands.SetGraphicsPipelineState(*A);
		Commands.Draw({.VertexCount = 3});
		Commands.SetStaticUniformBuffer(ESlot::BasePass, Next);
		Commands.Draw({.VertexCount = 3});
		Commands.SetGraphicsPipelineState(*B);
		Commands.Draw({.VertexCount = 3});
		Commands.EndRenderPass();
		Executor.Submit(ERHISubmitFlags::None);
		const std::vector<std::array<FRHIResource*, 2>> Expected{{View, Pass}, {View, Next}, {Next, View}};
		EXPECT_EQ(Context.Draws, Expected);
	}

	TEST(FRHICommandListTests, GraphicsDrawsApplyShaderOwnedStaticSlotsForEachRecordingList)
	{
		struct FObservation
		{
			FRHIShader* Shader;
			FRHIResource* Buffer;
			uint32 Set, Storage, OffsetBinding, Start, End, UseStatic;
			bool operator==(const FObservation&) const = default;
		};
		struct FContext final : FRecordingCommandContext
		{
			std::vector<FObservation> Observations;
			void RHISetShaderParameters(FRHIShader* Shader, const std::span<const FRHIShaderParameterResource>& P) override
			{
				ASSERT_EQ(P.size(), 2u);
				ASSERT_EQ(P[0].Type, ERHIBindingType::BufferSRV);
				ASSERT_EQ(P[1].Type, ERHIBindingType::UniformBuffer);
				ASSERT_EQ(P[0].SetIndex, P[1].SetIndex);
				auto* Uniform = static_cast<FRHIUniformBuffer*>(P[1].Resource);
				std::array<uint32, 4> Payload;
				std::memcpy(Payload.data(), Uniform->GetPendingData()->GetData().data(), sizeof(Payload));
				const auto* View = static_cast<FRHIShaderResourceView*>(P[0].Resource);
				const auto& Range = View->GetDesc().Buffer;
				Observations.push_back({Shader, View->GetBuffer(), P[0].SetIndex, P[0].BindingIndex, P[1].BindingIndex,
					uint32(Range.Offset) + Payload[0], uint32(Range.Offset + Range.Size), Payload[1]});
			}
		} Context;
		FRHICommandListExecutor Executor(Context);
		auto& Commands = Executor.GetImmediateCommandList();
		const auto MakeShader = [](EShaderFrequency Stage, uint32 Set, uint32 Id, uint32 Offset) {
			auto Code = std::make_shared<FShaderCode>();
			Code->Reflection.ResourceBindings = {{.Name = "GPUSceneInstanceIds", .SetIndex = Set, .BindingIndex = Id, .Type = ERHIBindingType::BufferSRV, .StaticUniform = {ERHIUniformBufferStaticSlot::InstanceCulling, 0}},
				{.Name = "InstanceCullingDrawOffset", .SetIndex = Set, .BindingIndex = Offset, .Type = ERHIBindingType::UniformBuffer, .StaticUniform = {ERHIUniformBufferStaticSlot::InstanceCulling}}};
			Code->Reflection.StaticSlotLayoutId = FRHIShaderStaticSlotLayout::ExpectedIdForReflection(Code->Reflection);
			auto Desc = FRHIShaderCreateDesc::Create("StaticSlot", Stage, {}, {});
			Desc.CodeOwner = Code;
			return MakeRefCount<FRHIShader>(Desc);
		};
		const auto A = MakeShader(EShaderFrequency::Vertex, 1, 3, 5);
		const auto B = MakeShader(EShaderFrequency::Fragment, 2, 7, 9);
		auto Plain = MakeRefCount<FTestShader>(EShaderFrequency::Fragment, 1);
		auto PipelineA = MakeRefCount<FRHIGraphicsPipelineState>(A, Plain);
		auto PipelineB = MakeRefCount<FRHIGraphicsPipelineState>(nullptr, B);
		auto Buffer = MakeRefCount<FTestBuffer>(FRHIBufferDesc{96, 4, EBufferUsageFlags::StructuredBuffer});
		const auto Uniform = [&](uint32 Start) {
			auto View = MakeRefCount<FRHIShaderResourceView>(Buffer, FRHIViewDesc::CreateBufferSRV().SetOffsetInBytes(Start).SetNumElements(4));
			std::array<FRHIResource*, 1> Refs{View.GetReference()};
			return Commands.CreateUniformBuffer(FRHIUniformBufferLayout::InstanceCulling(), ERHIBufferLifetimeUsage::SingleFrame, {}, Refs);
		};
		auto First = Uniform(8), Second = Uniform(32);
		constexpr auto Slot = ERHIUniformBufferStaticSlot::InstanceCulling;
		const auto Draw = [](FRHICommandList& List, uint32 Offset) {
			List.SetUniformBufferDynamicOffset(ERHIUniformBufferStaticSlot::InstanceCulling, Offset);
			List.Draw({.VertexCount = 3});
		};
		Commands.SwitchPipeline(ERHIPipeline::Graphics);
		Commands.BeginRenderPass({}, "StaticSlots");
		Commands.SetStaticUniformBuffer(Slot, First);
		Commands.SetGraphicsPipelineState(*PipelineA);
		ASSERT_EQ(A->GetStaticSlotLayout().ExpectedLayoutId, First->GetStaticLayoutId());
		ASSERT_EQ(B->GetStaticSlotLayout().ExpectedLayoutId, First->GetStaticLayoutId());
		auto WrongLayout = First->GetLayout();
		WrongLayout.Resources.push_back({ERHIBindingType::BufferSRV, "ExtraIds"});
		std::array<FRHIResource*, 2> WrongRefs{First->GetResourceTable()[0], Second->GetResourceTable()[0]};
		auto Wrong = Commands.CreateUniformBuffer(WrongLayout, ERHIBufferLifetimeUsage::SingleFrame, {}, WrongRefs);
		ASSERT_NE(Wrong->GetStaticLayoutId(), First->GetStaticLayoutId());
		Commands.SetStaticUniformBuffer(Slot, Wrong);
		const auto Diagnostic = std::format("InstanceCulling static slot layout mismatch: expected {:#018x}, actual {:#018x}",
			First->GetStaticLayoutId(), Wrong->GetStaticLayoutId());
		EXPECT_DEATH(Draw(Commands, 0), Diagnostic);
		Commands.SetStaticUniformBuffer(Slot, First);
		Draw(Commands, 0); Draw(Commands, 4); Draw(Commands, 0);
		Commands.SetGraphicsPipelineState(*PipelineB);
		Draw(Commands, 4);
		Commands.SetStaticUniformBuffer(Slot, Second);
		Commands.Draw({.VertexCount = 3});
		Commands.SetGraphicsPipelineState(*PipelineA);
		Draw(Commands, 4);
		FRHICommandList::FChildren Children;
		auto& Left = *Children.emplace_back(std::make_unique<FRHISubCommandList>(Commands.GetActiveRenderPass()));
		auto& Right = *Children.emplace_back(std::make_unique<FRHISubCommandList>(Commands.GetActiveRenderPass()));
		auto Worker = std::async(std::launch::async, [&] {
			Left.SetGraphicsPipelineState(*PipelineB);
			Left.SetStaticUniformBuffer(Slot, First);
			Draw(Left, 8);
			Left.FinishRecording();
		});
		Right.SetGraphicsPipelineState(*PipelineA);
		Right.SetStaticUniformBuffer(Slot, Second);
		Draw(Right, 12);
		Right.FinishRecording();
		Worker.get();
		Commands.ExecuteRenderPassChildren(std::move(Children));
		Commands.SetGraphicsPipelineState(*PipelineB);
		Commands.Draw({.VertexCount = 3});
		EXPECT_FALSE(CreateShaderBufferView(Commands, Buffer, ERHIBindingType::BufferSRV, 2, 4));
		EXPECT_FALSE(CreateShaderBufferView(Commands, Buffer, ERHIBindingType::BufferSRV, 92, 8));
		ASSERT_TRUE(Commands.SetStaticUniformBufferNativeView(Slot, MakeRefCount<FRHIShaderResourceView>(Buffer,
			FRHIViewDesc::CreateBufferSRV().SetOffsetInBytes(16).SetNumElements(8))));
		Commands.Draw({.VertexCount = 3});
		Commands.EndRenderPass();
		Executor.Submit(ERHISubmitFlags::None);
		Commands.BeginRenderPass({}, "ContinuedStaticSlots");
		Commands.Draw({.VertexCount = 3});
		Commands.EndRenderPass();
		Executor.Submit(ERHISubmitFlags::None);
		Commands.SwitchPipeline(ERHIPipeline::None);
		EXPECT_FALSE(Commands.GetStaticUniformBuffer(Slot).NativeView);
		EXPECT_FALSE(Commands.GetStaticUniformBuffer(Slot).Uniform);
		const std::vector<FObservation> Expected{
			{A,Buffer,1,3,5,8,24,1}, {A,Buffer,1,3,5,12,24,1}, {A,Buffer,1,3,5,8,24,1},
			{B,Buffer,2,7,9,12,24,1}, {B,Buffer,2,7,9,32,48,1}, {A,Buffer,1,3,5,36,48,1},
			{B,Buffer,2,7,9,16,24,1}, {A,Buffer,1,3,5,44,48,1}, {B,Buffer,2,7,9,36,48,1},
			{B,Buffer,2,7,9,16,48,0}, {B,Buffer,2,7,9,16,48,0}};
		EXPECT_EQ(Context.Observations, Expected);
	}

	TEST(FRHICommandListTests, ResourceOnlyUniformUpdatesPreservePreparedViews)
	{
		FRecordingCommandContext Context;
		FRHICommandListExecutor Executor(Context);
		auto& Commands = Executor.GetImmediateCommandList();
		auto Storage = MakeRefCount<FTestBuffer>(FRHIBufferDesc{64, 4, EBufferUsageFlags::StructuredBuffer});
		auto First = MakeRefCount<FRHIShaderResourceView>(Storage, FRHIViewDesc::CreateBufferSRV().SetOffsetInBytes(4).SetNumElements(4));
		auto Second = MakeRefCount<FRHIShaderResourceView>(Storage, FRHIViewDesc::CreateBufferSRV().SetOffsetInBytes(32).SetNumElements(5));
		std::array<FRHIResource*, 1> References{First.GetReference()};
		auto Uniform = Commands.CreateUniformBuffer({0, {{ERHIBindingType::BufferSRV}}},
			ERHIBufferLifetimeUsage::SingleFrame, {}, References);
		ASSERT_TRUE(Uniform);
		EXPECT_FALSE(Uniform->GetPendingData());
		auto Shader = MakeRefCount<FTestShader>(EShaderFrequency::Vertex, 1);
		FRHIShaderUniformBufferBinding Binding{{{0, 1, 3, ERHIBindingType::BufferSRV}}};
		auto Before = Binding.Prepare(Shader, Uniform);
		ASSERT_TRUE(Before);
		References[0] = Second.GetReference();
		Commands.UpdateUniformBuffer(Uniform, {}, References);
		auto After = Binding.Prepare(Shader, Uniform);
		ASSERT_TRUE(After);
		Executor.Submit(ERHISubmitFlags::None);
		EXPECT_FALSE(Uniform->GetPendingData());
		EXPECT_EQ(Before->GetParameters().front().Resource, First.GetReference());
		EXPECT_EQ(After->GetParameters().front().Resource, Second.GetReference());
	}

	TEST(FRHICommandListTests, TypedUniformMembersAllowAcyclicUniformReferences)
	{
		FRHICommandList Commands;
		const auto Leaf = Commands.CreateUniformBuffer({16}, ERHIBufferLifetimeUsage::MultiFrame, FByteBuffer(16));
		std::array<FRHIResource*, 1> References{Leaf.GetReference()};
		const FRHIUniformBufferLayout Layout{16, {{ERHIBindingType::UniformBufferDynamic}}};
		const auto Parent = Commands.CreateUniformBuffer(Layout, ERHIBufferLifetimeUsage::MultiFrame, FByteBuffer(16), References);
		ASSERT_EQ(Parent->GetResourceTable()[0].GetReference(), Leaf.GetReference());
		References[0] = Parent.GetReference();
		EXPECT_DEATH_IF_SUPPORTED(Commands.UpdateUniformBuffer(Parent, FByteBuffer(16), References), "");
	}
	TEST(FRHICommandListTests, ReflectedUniformMinimumUsesTheBoundRange)
	{
		auto Code = std::make_shared<FShaderCode>();
		Code->Reflection.ResourceBindings.push_back({.Name = "View", .SetIndex = 1, .BindingIndex = 2,
			.Type = ERHIBindingType::UniformBuffer, .ArraySize = 2, .ConstantBufferSize = 64});
		auto Desc = FRHIShaderCreateDesc::CreateFragment("Preview", {}, {});
		Desc.CodeOwner = Code;
		auto Shader = MakeRefCount<FRHIShader>(Desc);
		auto Buffer = MakeRefCount<FRHIBuffer>(FRHIBufferCreateDesc::Create(
			"Uniform", 256, 16, EBufferUsageFlags::UniformBuffer));
		struct FContext final : FRecordingCommandContext
		{
			int Calls = 0;
			void RHISetShaderParameters(FRHIShader*, const std::span<const FRHIShaderParameterResource>&) override
			{
				++Calls;
			}
		} Native;
		RHIValidation::FContextScope Scope;
		auto* Context = Scope.Get(&Native);
		std::array Parameters{
			FRHIShaderParameterResource{Buffer, 1, 2, 0, ERHIBindingType::UniformBuffer, 0, 80},
			FRHIShaderParameterResource{Buffer, 1, 2, 1, ERHIBindingType::UniformBufferDynamic, 192, 0}};
		Context->RHISetGraphicsPipelineState(*MakeRefCount<FRHIGraphicsPipelineState>());
		auto Bind = [&] { Context->RHISetShaderParameters(Shader, Parameters); };
		Bind();
		auto& Last = Parameters.back();
		Last.Size = 48;
		if (RHIValidation::IsEnabled())
		{
			EXPECT_DEATH(Bind(), "uniform=View set=1 binding=2 element=1 offset=192 required=64 provided=48");
			Last.Size = 80;
			EXPECT_DEATH(Bind(), "provided=80 capacity=256");
			Last.Size = 64;
			Last.ArrayElement = 2;
			EXPECT_DEATH(Bind(), "element=2");
			Last.ArrayElement = 1;
		}
		else Bind();

		auto View = MakeRefCount<FRHIUniformBufferView>(Buffer, FRHIBufferViewDesc{16, 48, ERHIBufferViewType::Uniform});
		Last = {View, 1, 2, 1, ERHIBindingType::UniformBufferDynamic, 16, 64};
		if (RHIValidation::IsEnabled()) EXPECT_DEATH(Bind(), "offset=32 required=64 provided=48");

		FRHICommandList Commands;
		auto Logical = Commands.CreateUniformBuffer(FRHIUniformBufferLayout{64},
			ERHIBufferLifetimeUsage::SingleDraw, FByteBuffer(64));
		Last = {Logical, 1, 2, 1, ERHIBindingType::UniformBuffer, 0, 48};
		if (RHIValidation::IsEnabled()) EXPECT_DEATH(Bind(), "required=64 provided=48");
		Last.Size = 64;
		Bind();
		EXPECT_EQ(Native.Calls, RHIValidation::IsEnabled() ? 2 : 3);
	}

	TEST(FRHICommandListTests, UniformCreationAndNativeViewsDoNotRecordCommands)
	{
		FRHICommandList Commands;
		const FByteBuffer Data(16);
		const FRHIUniformBufferLayout Layout{16};
		auto Buffer = Commands.CreateUniformBuffer(Layout,
			ERHIBufferLifetimeUsage::SingleDraw, Data);
		ASSERT_TRUE(Buffer);
		EXPECT_EQ(Buffer->GetResourceType(), ERHIResourceType::UniformBuffer);
		EXPECT_EQ(Buffer->GetLayout().ConstantBufferSize, 16u);
		auto Storage = MakeRefCount<FTestBuffer>(FRHIBufferDesc{16, 4, EBufferUsageFlags::StructuredBuffer});
		EXPECT_FALSE(ValidateBufferViewDesc(Storage, {UINT64_MAX, 16, ERHIBufferViewType::StructuredStorage}).has_value());
		auto View = MakeRefCount<FRHIShaderResourceView>(Storage, FRHIViewDesc::CreateBufferSRV().SetOffsetInBytes(0).SetNumElements(4));
		ASSERT_TRUE(View);
		Storage = nullptr;
		EXPECT_EQ(View->GetBuffer()->GetSize(), 16u);
		EXPECT_EQ(Commands.WaitAndGetNumRecordedCommands(), 0u);
	}

	TEST(FRHICommandListTests, PreparedShaderViewsMatchReflectedDimensionRoleAndElement)
	{
		auto Code = std::make_shared<FShaderCode>();
		Code->Reflection.ResourceBindings = {
			{.Name = "Input", .Type = ERHIBindingType::Texture, .ArraySize = 2,
				.ResourceShape = EShaderResourceShape::Texture2D},
			{.Name = "Samples", .BindingIndex = 1, .Type = ERHIBindingType::Texture, .ArraySize = 1,
				.ResourceShape = EShaderResourceShape::Texture2DMS}};
		auto Desc = FRHIShaderCreateDesc::CreateFragment("Sample", {}, {});
		Desc.CodeOwner = Code;
		auto Shader = MakeRefCount<FRHIShader>(Desc);
		auto Texture = MakeRefCount<FRHITexture>(FRHITextureCreateDesc::Create2D("Input", 8, 8, EPixelFormat::RGBA8_UNORM)
			.SetFlags(ETextureCreateFlags::ShaderResource | ETextureCreateFlags::Storage));
		auto Write = MakeRefCount<FRHIUnorderedAccessView>(Texture, FRHIViewDesc::CreateTextureUAV());
		FRHIShaderParameterResource Input{.Resource = Texture, .ArrayElement = 1, .Type = ERHIBindingType::Texture};
		auto Prepare = [&] { return FRHIShaderParameterBatch::Create(Shader, std::span{&Input, 1}); };
		EXPECT_TRUE(Prepare());
		Input.ArrayElement = 2;
		EXPECT_FALSE(Prepare());
		Input.ArrayElement = 0;
		Input.BindingIndex = 1;
		EXPECT_FALSE(Prepare());
		Input.BindingIndex = 0;
		Input.Resource = Write;
		Input.Type = ERHIBindingType::StorageImage;
		EXPECT_FALSE(Prepare());
	}

	TEST(FRHICommandListTests, TexelBindingsRequireMatchingRoleAndNumericClass)
	{
		auto Code = std::make_shared<FShaderCode>();
		Code->Reflection.ResourceBindings = {
			{.Name = "Input", .Type = ERHIBindingType::TexelBufferSRV, .ResourceShape = EShaderResourceShape::TexelFloat}};
		auto Desc = FRHIShaderCreateDesc::CreateFragment("Texels", {}, {});
		Desc.CodeOwner = Code;
		auto Shader = MakeRefCount<FRHIShader>(Desc);
		auto Buffer = MakeRefCount<FRHIBuffer>(FRHIBufferCreateDesc::Create("Texels", 1024, 4,
			EBufferUsageFlags::FormattedBuffer | EBufferUsageFlags::StructuredBuffer | EBufferUsageFlags::UnorderedAccess));
		auto Request = FRHIViewDesc::CreateBufferSRV().SetType(FRHIViewDesc::EBufferType::Typed)
			.SetFormat(EPixelFormat::RGBA8_UNORM).SetOffsetInBytes(256).SetNumElements(2);
		auto Color = MakeRefCount<FRHIShaderResourceView>(Buffer, Request);
		auto Integer = MakeRefCount<FRHIShaderResourceView>(Buffer, Request.SetFormat(EPixelFormat::R32_UINT));
		auto Structured = MakeRefCount<FRHIShaderResourceView>(Buffer, FRHIViewDesc::CreateBufferSRV());
		FRHIShaderParameterResource Input{.Resource = Color, .Type = ERHIBindingType::TexelBufferSRV};
		auto Prepare = [&] { return FRHIShaderParameterBatch::Create(Shader, std::span{&Input, 1}); };
		EXPECT_TRUE(Prepare());
		EXPECT_FALSE(MatchesShaderView(Color, ERHIBindingType::BufferSRV));
		EXPECT_FALSE(MatchesShaderView(Color, ERHIBindingType::TexelBufferUAV));
		Input.Resource = Integer;
		EXPECT_FALSE(Prepare());
		Input.Resource = Structured;
		EXPECT_FALSE(Prepare());
	}

	TEST(FRHICommandListTests, PreparedShaderViewsRejectOppositeRolesEvenOnWritableParents)
	{
		auto Shader = MakeRefCount<FTestShader>(EShaderFrequency::Compute, 1);
		auto Buffer = MakeRefCount<FRHIBuffer>(FRHIBufferCreateDesc::Create("Shared", 64, 4,
			EBufferUsageFlags::StructuredBuffer | EBufferUsageFlags::UnorderedAccess));
		auto Texture = MakeRefCount<FRHITexture>(FRHITextureCreateDesc::Create2D("Shared", 8, 8, EPixelFormat::RGBA8_UNORM)
			.SetFlags(ETextureCreateFlags::ShaderResource | ETextureCreateFlags::Storage));
		auto Read = MakeRefCount<FRHIShaderResourceView>(Buffer, FRHIViewDesc::CreateBufferSRV());
		auto Write = MakeRefCount<FRHIUnorderedAccessView>(Buffer, FRHIViewDesc::CreateBufferUAV());
		auto Sample = MakeRefCount<FRHIShaderResourceView>(Texture, FRHIViewDesc::CreateTextureSRV());
		auto Store = MakeRefCount<FRHIUnorderedAccessView>(Texture, FRHIViewDesc::CreateTextureUAV());
		auto Prepare = [&](FRHIResource* Resource, ERHIBindingType Type) {
			return FRHIShaderParameterBatch::Create(Shader, std::array{FRHIShaderParameterResource{
				.Resource = Resource, .Type = Type}});
		};
		EXPECT_TRUE(Prepare(Read, ERHIBindingType::BufferSRV));
		EXPECT_TRUE(Prepare(Write, ERHIBindingType::BufferUAV));
		EXPECT_FALSE(Prepare(Write, ERHIBindingType::BufferSRV));
		EXPECT_FALSE(Prepare(Read, ERHIBindingType::BufferUAV));
		EXPECT_FALSE(Prepare(Buffer, ERHIBindingType::BufferSRV));
		EXPECT_FALSE(Prepare(Texture, ERHIBindingType::StorageImage));
		EXPECT_FALSE(Prepare(Sample, ERHIBindingType::StorageImage));
		EXPECT_FALSE(Prepare(Store, ERHIBindingType::Texture));
		EXPECT_FALSE(Prepare(Store, ERHIBindingType::BufferUAV));
		EXPECT_FALSE(Prepare(Read, ERHIBindingType::Texture));
	}

	TEST(FRHICommandListTests, PreparedDeferredViewsValidateBindingKindsAndDynamicRanges)
	{
		FRHICommandList Commands;
		auto Uniform = Commands.CreateUniformBuffer({32},
			ERHIBufferLifetimeUsage::MultiFrame, FByteBuffer(32));
		ASSERT_TRUE(Uniform);
		const auto Shader = MakeRefCount<FTestShader>(EShaderFrequency::Vertex, 1);
		FRHIShaderParameterResource Parameter{.Resource = Uniform.GetReference(),
			.Type = ERHIBindingType::UniformBufferDynamic, .Offset = 16, .Size = 16};
		auto Batch = FRHIShaderParameterBatch::Create(Shader, std::span{&Parameter, 1});
		ASSERT_TRUE(Batch);
		EXPECT_EQ(Batch->GetParameters()[0].Resource->GetResourceType(), ERHIResourceType::UniformBuffer);
		Parameter.Offset = 4;
		EXPECT_FALSE(FRHIShaderParameterBatch::Create(Shader, std::span{&Parameter, 1}));
		Parameter.Offset = 32;
		EXPECT_FALSE(FRHIShaderParameterBatch::Create(Shader, std::span{&Parameter, 1}));
		Parameter = Batch->GetParameters()[0];
		Parameter.Type = ERHIBindingType::BufferSRV;
		EXPECT_FALSE(FRHIShaderParameterBatch::Create(Shader, std::span{&Parameter, 1}));
		Parameter = {.Resource = Uniform.GetReference(), .Type = ERHIBindingType::BufferSRV, .Size = 16};
		EXPECT_FALSE(FRHIShaderParameterBatch::Create(Shader, std::span{&Parameter, 1}));
		EXPECT_EQ(Commands.WaitAndGetNumRecordedCommands(), 0u);
	}

	TEST(FRHICommandListTests, ParameterValidationFollowsTheBoundPipelineLayout)
	{
		struct FPipeline final : FRHIGraphicsPipelineState
		{
#if ENABLE_RHI_VALIDATION
			std::shared_ptr<const FPipelineLayoutDesc> Layout;
			auto GetValidationLayout() const -> std::shared_ptr<const FPipelineLayoutDesc> override { return Layout; }
#endif
		};
		FRecordingCommandContext Native;
		RHIValidation::FContextScope Scope;
		auto* Context = Scope.Get(&Native);
		auto Shader = MakeRefCount<FRHIShader>(FRHIShaderDesc(EShaderFrequency::Fragment, FXxHash128{}));
		auto Buffer = MakeRefCount<FRHIBuffer>(FRHIBufferCreateDesc::Create(
			"Parameters", 64, 16, EBufferUsageFlags::UniformBuffer));
		const std::array Update{FRHIShaderParameterResource{Buffer, 0, 3, 1, ERHIBindingType::UniformBuffer, 0, 64}};
		auto First = MakeRefCount<FPipeline>();
		auto Second = MakeRefCount<FPipeline>();
#if ENABLE_RHI_VALIDATION
		auto Layout = std::make_shared<FPipelineLayoutDesc>();
		Layout->BindingLayouts.emplace_back().BindingLayouts.emplace_back(
			EShaderStageFlags::Fragment, 3, ERHIBindingType::UniformBuffer, 2);
		First->Layout = std::move(Layout);
		Second->Layout = std::make_shared<FPipelineLayoutDesc>();
#endif
		Context->RHIBeginRenderPass({}, "LayoutSwitch");
		Context->RHISetGraphicsPipelineState(*First);
		Context->RHISetShaderParameters(Shader, Update);
#if ENABLE_RHI_VALIDATION
		if (RHIValidation::IsEnabled())
		{
			auto Unsupported = MakeRefCount<FRHIShader>(FRHIShaderDesc(EShaderFrequency::RayGen, FXxHash128{}));
			EXPECT_DEATH(Context->RHISetShaderParameters(Unsupported, Update), "stage is invalid.*pass=LayoutSwitch");
		}
#endif
		Context->RHISetGraphicsPipelineState(*Second);
		if (RHIValidation::IsEnabled())
		{
			EXPECT_DEATH(Context->RHISetShaderParameters(Shader, Update), "Invalid shader parameter update: .*pass=LayoutSwitch");
		}
		else Context->RHISetShaderParameters(Shader, Update);
		Context->RHISetGraphicsPipelineState(*First);
		Context->RHISetShaderParameters(Shader, Update);
		Context->RHIEndRenderPass();
		EXPECT_EQ(std::ranges::count(Native.Operations, "ShaderParameters"), RHIValidation::IsEnabled() ? 2u : 3u);
	}

	TEST(FRHICommandListTests, DrawChecksEffectiveBindingsAcrossPassesAndPipelineChanges)
	{
#if ENABLE_RHI_VALIDATION
		if (!RHIValidation::IsEnabled()) return;
		struct FPipeline final : FRHIGraphicsPipelineState
		{
			std::shared_ptr<FPipelineLayoutDesc> Layout = std::make_shared<FPipelineLayoutDesc>();
			auto GetValidationLayout() const -> std::shared_ptr<const FPipelineLayoutDesc> override { return Layout; }
		};
		FRecordingCommandContext Native;
		RHIValidation::FContextScope Scope;
		auto* Context = Scope.Get(&Native);
		auto Shader = MakeRefCount<FRHIShader>(FRHIShaderDesc(EShaderFrequency::Fragment, FXxHash128{}));
		auto PSO = MakeRefCount<FPipeline>();
		PSO->Layout->BindingLayouts.emplace_back().BindingLayouts.emplace_back(
			EShaderStageFlags::Fragment, 2, ERHIBindingType::UniformBufferDynamic, 2);
		const auto Desc = FRHIBufferCreateDesc::Create("Constants", 128, 16, EBufferUsageFlags::UniformBuffer);
		auto Buffer = MakeRefCount<FRHIBuffer>(Desc);
		Buffer->GetValidationState().Apply(ERHIAccess::GraphicsUniformRead);
		auto View = MakeRefCount<FRHIUniformBufferView>(Buffer, FRHIBufferViewDesc{16, 32, ERHIBufferViewType::Uniform});
		std::array Slot{FRHIShaderParameterResource{View, 0, 2, 1, ERHIBindingType::UniformBufferDynamic, 32, 32}};
		auto Draw = [&] { Context->RHIDraw({.VertexCount = 3}); };
		Context->RHIBeginRenderPass({}, "First");
		EXPECT_DEATH(Draw(), "graphics PSO");
		EXPECT_DEATH(Context->RHISetShaderParameters(Shader, Slot), "require a bound PSO");
		Context->RHISetGraphicsPipelineState(*PSO);
		Context->RHISetShaderParameters(Shader, Slot);
		EXPECT_DEATH(Draw(), "Invalid shader binding snapshot.*pass=First");
		Slot[0].ArrayElement = 0;
		Slot[0].Offset = 96;
		EXPECT_DEATH(Context->RHISetShaderParameters(Shader, Slot), "offset=112 size=32");
		Slot[0].Offset = 48;
		Context->RHISetShaderParameters(Shader, Slot);
		EXPECT_EQ(View->GetRefCount(), 3u);
		auto Replacement = MakeRefCount<FRHIUniformBufferView>(Buffer, View->GetDesc());
		Slot[0].Resource = Replacement;
		Context->RHISetShaderParameters(Shader, Slot);
		EXPECT_EQ(View->GetRefCount(), 2u);
		EXPECT_EQ(Replacement->GetRefCount(), 2u);
		Draw();
		Context->RHIEndRenderPass();
		Context->RHIBeginRenderPass({}, "Reuse");
		Draw();
		Context->RHISubmitCommands();
		Buffer->GetValidationState().Apply(ERHIAccess::TransferWrite);
		EXPECT_DEATH({ Draw(); Context->RHISubmitCommands(); }, "Draw pass=Reuse.*offset=64, size=32");
		Context->RHISetGraphicsPipelineState(*MakeRefCount<FPipeline>());
		EXPECT_EQ(View->GetRefCount(), 1u);
		EXPECT_EQ(Replacement->GetRefCount(), 1u);
		Context->RHISetGraphicsPipelineState(*PSO);
		EXPECT_DEATH(Draw(), "Invalid shader binding snapshot.*pass=Reuse");
		Context->RHIEndRenderPass();
		EXPECT_EQ(std::ranges::count(Native.Operations, "Draw3"), 2);
#endif
	}

	TEST(FRHICommandListTests, DispatchChecksPartialPushWritesAndResetsAtFrameEnd)
	{
#if ENABLE_RHI_VALIDATION
		if (!RHIValidation::IsEnabled()) return;
		struct FPipeline final : FRHIComputePipelineState
		{
			std::shared_ptr<FPipelineLayoutDesc> Layout = std::make_shared<FPipelineLayoutDesc>();
			auto GetValidationLayout() const -> std::shared_ptr<const FPipelineLayoutDesc> override { return Layout; }
		};
		FRecordingCommandContext Native;
		RHIValidation::FContextScope Scope;
		auto* Context = Scope.Get(&Native);
		auto PSO = MakeRefCount<FPipeline>();
		PSO->Layout->PushConstantRanges.push_back({EShaderStageFlags::Compute, 4, 8});
		PSO->Layout->BindingLayouts.emplace_back().BindingLayouts.emplace_back(
			EShaderStageFlags::Compute, 0, ERHIBindingType::BufferUAV);
		auto Shader = MakeRefCount<FRHIShader>(FRHIShaderDesc(EShaderFrequency::Compute, FXxHash128{}));
		auto Buffer = MakeRefCount<FRHIBuffer>(FRHIBufferCreateDesc::Create("Output", 64, 4,
			EBufferUsageFlags::StructuredBuffer | EBufferUsageFlags::UnorderedAccess));
		FRHICommandList Commands;
		const auto UAV = CreateShaderBufferView(Commands, Buffer, ERHIBindingType::BufferUAV, 16, 32);
		const std::array Output{FRHIShaderParameterResource{UAV, 0, 0, 0, ERHIBindingType::BufferUAV}};
		uint32 Value = 7;
		auto Push = [&](uint32 Offset) { Context->RHIPushConstants(EShaderStageFlags::Compute, Offset, 4, &Value); };
		auto Dispatch = [&] { Context->RHIDispatch(1, 1, 1); };
		Context->RHISetComputePipelineState(*PSO);
		EXPECT_DEATH(Dispatch(), "Invalid shader binding snapshot");
		Context->RHISetShaderParameters(Shader, Output);
		EXPECT_DEATH(Push(0), "outside pipeline layout");
		Push(8);
		EXPECT_DEATH(Dispatch(), "Missing push constants at offset=4");
		Push(4);
		EXPECT_DEATH({ Dispatch(); Context->RHISubmitCommands(); }, "Dispatch.*offset=16, size=32");
		Buffer->GetValidationState().Apply(ERHIAccess::ComputeShaderReadWrite);
		Dispatch();
		Context->RHISubmitCommands();
		Context->RHIEndFrame();
		EXPECT_DEATH(Dispatch(), "compute PSO");
		Context->RHISetComputePipelineState(*PSO);
		EXPECT_DEATH(Dispatch(), "Invalid shader binding snapshot");
#endif
	}

	TEST(FRHICommandListTests, DispatchConsumesUAVPermissionOncePerBackingAcrossSubmissions)
	{
#if ENABLE_RHI_VALIDATION
		if (!RHIValidation::IsEnabled()) return;
		struct FPipeline final : FRHIComputePipelineState
		{
			std::shared_ptr<FPipelineLayoutDesc> Layout = std::make_shared<FPipelineLayoutDesc>();
			auto GetValidationLayout() const -> std::shared_ptr<const FPipelineLayoutDesc> override { return Layout; }
		};
		FRecordingCommandContext Native;
		RHIValidation::FContextScope Scope;
		auto* Context = Scope.Get(&Native);
		auto PSO = MakeRefCount<FPipeline>();
		PSO->Layout->BindingLayouts.emplace_back().BindingLayouts.emplace_back(
			EShaderStageFlags::Compute, 0, ERHIBindingType::BufferUAV, 2);
		auto Shader = MakeRefCount<FRHIShader>(FRHIShaderDesc(EShaderFrequency::Compute, FXxHash128{}));
		auto Buffer = MakeRefCount<FRHIBuffer>(FRHIBufferCreateDesc::Create("Output", 64, 4,
			EBufferUsageFlags::StructuredBuffer | EBufferUsageFlags::UnorderedAccess));
		FRHICommandList Commands;
		auto A = CreateShaderBufferView(Commands, Buffer, ERHIBindingType::BufferUAV, 0, 16);
		auto B = CreateShaderBufferView(Commands, Buffer, ERHIBindingType::BufferUAV, 32, 16);
		constexpr auto Write = ERHIAccess::ComputeShaderReadWrite;
		Buffer->GetValidationState().Apply(Write);
		Context->RHISetComputePipelineState(*PSO);
		Context->RHISetShaderParameters(Shader, std::array{
			FRHIShaderParameterResource{A, 0, 0, 0, ERHIBindingType::BufferUAV},
			FRHIShaderParameterResource{B, 0, 0, 1, ERHIBindingType::BufferUAV}});
		auto Dispatch = [&] { Context->RHIDispatch(1, 1, 1); Context->RHISubmitCommands(); };
		Context->RHIDispatch(0, 1, 1);
		Dispatch();
		EXPECT_DEATH(Dispatch(), "Dispatch.*Missing UAV barrier.*offset=0, size=16");
		Context->RHITransition(std::array{FRHITransitionInfo::Whole(Buffer, Write, Write)});
		Dispatch();
#endif
	}

	TEST(FRHICommandListTests, IndexedDrawValidatesStreamBoundsAndUnbinds)
	{
#if ENABLE_RHI_VALIDATION
		if (!RHIValidation::IsEnabled()) return;
		struct FPipeline final : FRHIGraphicsPipelineState
		{
			auto GetValidationVertexElements() const -> FVertexDeclarationElementList override
			{ return {FVertexElement{2, 0, EVertexElementType::Float2, 0, 8}}; }
		};
		FRecordingCommandContext Native;
		RHIValidation::FContextScope Scope;
		auto* Context = Scope.Get(&Native);
		auto Vertices = MakeRefCount<FRHIBuffer>(FRHIBufferCreateDesc::Create("Stream", 32, 8, EBufferUsageFlags::VertexBuffer));
		auto Indices = MakeRefCount<FRHIBuffer>(FRHIBufferCreateDesc::Create("Indices", 16, 2, EBufferUsageFlags::IndexBuffer));
		Vertices->GetValidationState().Apply(ERHIAccess::VertexBufferRead);
		Indices->GetValidationState().Apply(ERHIAccess::IndexBufferRead);
		Context->RHIBeginRenderPass({}, "Geometry");
		Context->RHISetGraphicsPipelineState(*MakeRefCount<FPipeline>());
		auto Draw = [&] { Context->RHIDrawIndexed({.IndexCount = 3, .FirstIndex = 4}); };
		EXPECT_DEATH(Draw(), "requires an index buffer");
		Context->RHIBindIndexBuffer(Indices, 4);
		EXPECT_DEATH(Draw(), "Invalid draw stream range");
		Context->RHIBindIndexBuffer(Indices, 2);
		EXPECT_DEATH(Draw(), "Missing vertex stream 2");
		Context->RHIBindVertexBuffer(2, Vertices, 8);
		Draw();
		EXPECT_DEATH(Context->RHIDraw({.VertexCount = 4}), "Invalid draw stream range");
		Context->RHIBindVertexBuffer(2, nullptr, 0);
		EXPECT_DEATH(Draw(), "Missing vertex stream 2");
		Context->RHIEndRenderPass();
		Context->RHISubmitCommands();
#endif
	}

	TEST(FRHICommandListTests, WritableBufferTransitionsFromComputeUAVToComputeAndGraphicsSRVs)
	{
#if ENABLE_RHI_VALIDATION
		if (!RHIValidation::IsEnabled()) return;
		struct FPipeline final : FRHIGraphicsPipelineState
		{
			std::shared_ptr<FPipelineLayoutDesc> Layout = std::make_shared<FPipelineLayoutDesc>();
			auto GetValidationLayout() const -> std::shared_ptr<const FPipelineLayoutDesc> override { return Layout; }
		};
		FRecordingCommandContext Native;
		RHIValidation::FContextScope Scope;
		auto* Context = Scope.Get(&Native);
		auto PSO = MakeRefCount<FPipeline>();
		PSO->Layout->BindingLayouts.emplace_back().BindingLayouts.emplace_back(
			EShaderStageFlags::Fragment, 0, ERHIBindingType::BufferSRV);
		auto Shader = MakeRefCount<FRHIShader>(FRHIShaderDesc(EShaderFrequency::Fragment, FXxHash128{}));
		auto Buffer = MakeRefCount<FRHIBuffer>(FRHIBufferCreateDesc::Create("Storage", 64, 4,
			EBufferUsageFlags::StructuredBuffer | EBufferUsageFlags::UnorderedAccess));
		FRHICommandList Commands;
		const auto SRV = CreateShaderBufferView(Commands, Buffer, ERHIBindingType::BufferSRV, 4, 16);
		const std::array Slot{FRHIShaderParameterResource{SRV, 0, 0, 0, ERHIBindingType::BufferSRV}};
		struct FComputePipeline final : FRHIComputePipelineState
		{
			std::shared_ptr<FPipelineLayoutDesc> Layout = std::make_shared<FPipelineLayoutDesc>();
			auto GetValidationLayout() const -> std::shared_ptr<const FPipelineLayoutDesc> override { return Layout; }
		};
		const auto ComputeShader = MakeRefCount<FRHIShader>(FRHIShaderDesc(EShaderFrequency::Compute, FXxHash128{}));
		const auto Write = MakeRefCount<FComputePipeline>();
		const auto Read = MakeRefCount<FComputePipeline>();
		Write->Layout->BindingLayouts.emplace_back().BindingLayouts.emplace_back(
			EShaderStageFlags::Compute, 0, ERHIBindingType::BufferUAV);
		Read->Layout->BindingLayouts.emplace_back().BindingLayouts.emplace_back(
			EShaderStageFlags::Compute, 0, ERHIBindingType::BufferSRV);
		const auto UAV = CreateShaderBufferView(Commands, Buffer, ERHIBindingType::BufferUAV, 4, 16);
		Buffer->GetValidationState().Apply(ERHIAccess::ComputeShaderReadWrite);
		Context->RHISetComputePipelineState(*Write);
		Context->RHISetShaderParameters(ComputeShader, std::array{FRHIShaderParameterResource{
			.Resource = UAV, .Type = ERHIBindingType::BufferUAV}});
		Context->RHIDispatch(1, 1, 1);
		Context->RHISetComputePipelineState(*Read);
		Context->RHISetShaderParameters(ComputeShader, Slot);
		EXPECT_DEATH({ Context->RHIDispatch(1, 1, 1); Context->RHISubmitCommands(); }, "Dispatch.*offset=4, size=16");
		Context->RHITransition(std::array{FRHITransitionInfo::Whole(Buffer,
			ERHIAccess::ComputeShaderReadWrite, ERHIAccess::ComputeShaderRead)});
		Context->RHIDispatch(1, 1, 1);
		Context->RHITransition(std::array{FRHITransitionInfo::Whole(Buffer,
			ERHIAccess::ComputeShaderRead, ERHIAccess::GraphicsShaderRead)});
		Context->RHISetGraphicsPipelineState(*PSO);
		Context->RHISetShaderParameters(Shader, Slot);
		Context->RHIBeginRenderPass({}, "Consumer");
		Context->RHIDraw({.VertexCount = 3});
		Context->RHIEndRenderPass();
		Context->RHISubmitCommands();
		auto Use = [&](ERHIAccess Access) {
			Buffer->GetValidationState().Apply(Access);
			Context->RHIBeginRenderPass({}, "Storage");
			Context->RHIDraw({.VertexCount = 3});
			Context->RHIEndRenderPass();
			Context->RHISubmitCommands();
		};
		Use(ERHIAccess::GraphicsShaderRead | ERHIAccess::TransferRead);
		EXPECT_DEATH(Use(ERHIAccess::GraphicsShaderReadWrite), "Draw pass=Storage.*offset=4, size=16");
		EXPECT_DEATH(Use(ERHIAccess::TransferWrite), "Draw pass=Storage.*offset=4, size=16");

		auto Writer = MakeRefCount<FPipeline>();
		Writer->Layout->BindingLayouts.emplace_back().BindingLayouts.emplace_back(
			EShaderStageFlags::Fragment, 0, ERHIBindingType::BufferUAV);
		Context->RHISetGraphicsPipelineState(*Writer);
		Context->RHISetShaderParameters(Shader, std::array{FRHIShaderParameterResource{
			.Resource = UAV, .Type = ERHIBindingType::BufferUAV}});
		Buffer->GetValidationState().Apply(ERHIAccess::GraphicsShaderReadWrite);
		Context->RHIBeginRenderPass({}, "Writer");
		Context->RHIDraw({.VertexCount = 3});
		EXPECT_DEATH({ Context->RHIDraw({.VertexCount = 3}); Context->RHISubmitCommands(); },
			"Draw pass=Writer.*Missing UAV barrier");
		Context->RHIEndRenderPass();
		Context->RHISubmitCommands();
#endif
	}

	TEST(FRHICommandListTests, UploadChecksSourceFootprintBeforeForwarding)
	{
		FRecordingCommandContext Native;
		RHIValidation::FContextScope Scope;
		auto* Context = Scope.Get(&Native);
		auto Image = MakeRefCount<FRHITexture>(FRHITextureCreateDesc::Create2D("Upload", 2, 2,
			EPixelFormat::RGBA8_UNORM).SetFlags(ETextureCreateFlags::DestinationCopy));
		auto Upload = [&](uint32 Size) {
			Context->RHIUpdateTexture2D(Image, 0, 0, {0, 0, 0, 0, 2, 2}, 8, FByteBuffer(Size));
		};
		if (RHIValidation::IsEnabled()) EXPECT_DEATH(Upload(15), "ComputeTextureUploadLayout");
		Upload(16);
		EXPECT_EQ(Native.ObservedTextureData.size(), 16u);
	}

	TEST(FRHICommandListTests, AttachmentValidationRejectsOverlapsAndIncompatibleInheritedPipeline)
	{
#if ENABLE_RHI_VALIDATION
		if (!RHIValidation::IsEnabled()) return;
		struct FPipeline final : FRHIGraphicsPipelineState
		{
			bool IsCompatibleWithPass(const FRHIRenderTargetLayout& Layout) const override { return Layout.NumColorRenderTargets == 2; }
		};
		FRecordingCommandContext Native;
		RHIValidation::FContextScope Scope;
		auto* Context = Scope.Get(&Native);
		auto Target = MakeRefCount<FRHITexture>(FRHITextureCreateDesc::Create2D("Color", 4, 4,
			EPixelFormat::RGBA8_UNORM).SetFlags(ETextureCreateFlags::RenderTargetable));
		FRHIRenderPassInfo Info;
		Info.RenderTargetLayout.NumColorRenderTargets = 2;
		for (uint32 Index = 0; Index < 2; ++Index)
		{
			Info.RenderTargetLayout.ColorAttachments[Index].RenderTarget.Format = Target->GetFormat();
			Info.ColorRenderTargets[Index] = Target;
		}
		EXPECT_DEATH(Context->RHIBeginRenderPass(Info, "Conflict"), "Overlapping attachments pass=Conflict");
		Info.RenderTargetLayout.NumColorRenderTargets = 1;
		Info.ColorRenderTargets[1] = nullptr;
		Context->RHISetGraphicsPipelineState(*MakeRefCount<FPipeline>());
		Context->RHIBeginRenderPass(Info, "Replacement");
		EXPECT_DEATH(Context->RHIDraw({.VertexCount = 3}), "inherited incompatible render targets pass=Replacement");
		EXPECT_DEATH(Context->RHISubmitCommands(), "BeginRenderPass pass=Replacement.*texture use mismatch");
		Context->RHIEndRenderPass();
#endif
	}

	TEST(FRHICommandListTests, ReflectedBindingArraysValidateUpdateAndCompleteness)
	{
		FPipelineLayoutDesc Layout;
		Layout.BindingLayouts.emplace_back().BindingLayouts.emplace_back(
			EShaderStageFlags::Fragment, 3, ERHIBindingType::Sampler, 2);
		std::array<FRHIShaderParameterResource, 2> Resources{
			FRHIShaderParameterResource{
				.Resource = reinterpret_cast<FRHIResource*>(uintptr_t{1}),
				.SetIndex = 0, .BindingIndex = 3, .ArrayElement = 0,
				.Type = ERHIBindingType::Sampler},
			FRHIShaderParameterResource{
				.Resource = reinterpret_cast<FRHIResource*>(uintptr_t{2}),
				.SetIndex = 0, .BindingIndex = 3, .ArrayElement = 1,
				.Type = ERHIBindingType::Sampler}};
		const auto ShaderParameterUpdateResult = ValidateShaderParameterUpdate(Layout,
			EShaderStageFlags::Fragment, Resources);
		EXPECT_TRUE(ShaderParameterUpdateResult) << ToString(ShaderParameterUpdateResult.error());
		const auto ShaderBindingCompletenessResult = ValidateShaderBindingCompleteness(Layout, Resources);
		EXPECT_TRUE(ShaderBindingCompletenessResult)
			<< ToString(ShaderBindingCompletenessResult.error());

		Resources[1].ArrayElement = 2;
		const auto ShaderParameterUpdateResult2 = ValidateShaderParameterUpdate(Layout,
			EShaderStageFlags::Fragment, Resources);
		ASSERT_FALSE(ShaderParameterUpdateResult2);
		EXPECT_EQ(ShaderParameterUpdateResult2.error().Code, ERHIShaderBindingError::ArrayElementOutOfRange);
		EXPECT_EQ(ShaderParameterUpdateResult2.error().Index, 1u);
		EXPECT_EQ(ShaderParameterUpdateResult2.error().SetIndex, 0u);
		EXPECT_EQ(ShaderParameterUpdateResult2.error().BindingIndex, 3u);
		EXPECT_EQ(ShaderParameterUpdateResult2.error().ArrayElement, 2u);
		Resources[1].ArrayElement = 0;
		const auto ShaderBindingCompletenessResult2 = ValidateShaderBindingCompleteness(Layout, Resources);
		ASSERT_FALSE(ShaderBindingCompletenessResult2);
		Resources[1].ArrayElement = 1;
		Resources[1].Type = ERHIBindingType::Texture;
		const auto ShaderParameterUpdateResult3 = ValidateShaderParameterUpdate(Layout,
			EShaderStageFlags::Fragment, Resources);
		ASSERT_FALSE(ShaderParameterUpdateResult3);
		EXPECT_EQ(ShaderParameterUpdateResult3.error().Code, ERHIShaderBindingError::TypeMismatch);
		EXPECT_EQ(ShaderParameterUpdateResult3.error().ExpectedBindingType, ERHIBindingType::Sampler);
		EXPECT_EQ(ShaderParameterUpdateResult3.error().ActualBindingType, ERHIBindingType::Texture);
	}

	TEST(FRHICommandListTests, BindingCompletenessUsesOneOrderedLinearWalk)
	{
		FPipelineLayoutDesc Layout;
		Layout.BindingLayouts.emplace_back().BindingLayouts.emplace_back(
			EShaderStageFlags::Fragment, 2, ERHIBindingType::Sampler, 64);
		std::vector<FRHIShaderParameterResource> Resources;
		Resources.reserve(64);
		for (uint32 ArrayElement = 0; ArrayElement < 64; ++ArrayElement)
		{
			Resources.push_back({
				.Resource = reinterpret_cast<FRHIResource*>(
					static_cast<uintptr_t>(ArrayElement + 1)),
				.SetIndex = 0, .BindingIndex = 2, .ArrayElement = ArrayElement,
				.Type = ERHIBindingType::Sampler});
		}

		uint64 Visits = 0;
		std::vector<uint32> VisitedElements;
		RHIShaderParameterValidationInternal::VisitOrderedBindingsChecked(
			Layout, Resources,
			[&](const RHIShaderParameterValidationInternal::FBindingElement& Element,
				const FRHIShaderParameterResource&) {
					VisitedElements.push_back(Element.ArrayElement);
				}, &Visits);
		EXPECT_EQ(Visits, 64u);
		EXPECT_EQ(VisitedElements.size(), 64u);
		EXPECT_EQ(VisitedElements.front(), 0u);
		EXPECT_EQ(VisitedElements.back(), 63u);

		Resources[31].Resource = nullptr;
		Visits = 0;
		const auto VisitOrderedBindingsResult2 = RHIShaderParameterValidationInternal::ValidateOrderedBindings(
			Layout, Resources, &Visits);
		ASSERT_FALSE(VisitOrderedBindingsResult2);
		EXPECT_EQ(Visits, 32u);
		EXPECT_EQ(VisitOrderedBindingsResult2.error().Code, ERHIShaderBindingError::NullResource);

		Resources[31].Resource = reinterpret_cast<FRHIResource*>(uintptr_t{32});
		Resources.push_back(Resources.back());
		Resources.back().ArrayElement = 64;
		Visits = 0;
		const auto VisitOrderedBindingsResult3 = RHIShaderParameterValidationInternal::ValidateOrderedBindings(
			Layout, Resources, &Visits);
		ASSERT_FALSE(VisitOrderedBindingsResult3);
		EXPECT_EQ(Visits, 65u);
		EXPECT_EQ(VisitOrderedBindingsResult3.error().Code, ERHIShaderBindingError::UnexpectedBinding);
	}

	TEST(FRHICommandListTests, IndirectArgumentABIAndValidationAreExact)
	{
		EXPECT_EQ(sizeof(FRHIDrawIndirectArguments), 16u);
		EXPECT_EQ(sizeof(FRHIDrawIndexedIndirectArguments), 20u);
		EXPECT_EQ(sizeof(FRHIDispatchIndirectArguments), 12u);
		FTestBuffer Arguments(64, EBufferUsageFlags::DrawIndirect
			| EBufferUsageFlags::UnorderedAccess);
		EXPECT_TRUE(ValidateIndirectArgumentBuffer(&Arguments, 4,
			sizeof(FRHIDrawIndexedIndirectArguments), true));
		EXPECT_EQ(ValidateIndirectArgumentBuffer(nullptr, 0, 12, true).error(),
			ERHIIndirectCommandError::NullBuffer);
		FTestBuffer WrongUsage(64, EBufferUsageFlags::VertexBuffer);
		EXPECT_EQ(ValidateIndirectArgumentBuffer(&WrongUsage, 0, 12, true).error(),
			ERHIIndirectCommandError::MissingIndirectUsage);
		EXPECT_EQ(ValidateIndirectArgumentBuffer(&Arguments, 2, 12, true).error(),
			ERHIIndirectCommandError::MisalignedOffset);
		EXPECT_EQ(ValidateIndirectArgumentBuffer(&Arguments, 48, 20, true).error(),
			ERHIIndirectCommandError::RangeOutOfBounds);
		EXPECT_EQ(ValidateIndirectArgumentBuffer(&Arguments, 0, 12, false).error(),
			ERHIIndirectCommandError::Unsupported);
		EXPECT_TRUE(ValidateBufferTransition({&Arguments, ERHIAccess::ComputeShaderReadWrite,
			ERHIAccess::IndirectArgumentRead}));
	}

	TEST(FRHICommandListTests, ValidationReportsThePassAtExecution)
	{
#if ENABLE_RHI_VALIDATION
		if (!RHIValidation::IsEnabled()) return;
		struct FPipeline final : FRHIGraphicsPipelineState
		{
			auto IsCompatibleWithPass(const FRHIRenderTargetLayout& Layout) const -> bool override
			{
				return Layout.bHasDepthStencil;
			}
		};
		FRecordingCommandContext Native;
		RHIValidation::FContextScope Scope;
		auto* Context = Scope.Get(&Native);
		auto Pipeline = MakeRefCount<FPipeline>();
		auto Arguments = MakeRefCount<FTestBuffer>(64, EBufferUsageFlags::DrawIndirect);
		Context->RHIBeginRenderPass({}, "InvalidPass");
		EXPECT_DEATH(Context->RHISetGraphicsPipelineState(*Pipeline), "incompatible render targets pass=InvalidPass");
		Context->RHISetGraphicsPipelineState(*MakeRefCount<FRHIGraphicsPipelineState>());
		Context->RHIDrawIndirect(Arguments, 4);
		Context->RHIEndRenderPass();
		EXPECT_DEATH(Context->RHISubmitCommands(), "DrawIndirect pass=InvalidPass.*offset=4, size=16");
#endif
	}

	TEST(FRHICommandListTests, IndirectCommandsReplayExactBufferAndOffset)
	{
		FIndirectTestRHI RHI;
		TGuardValue<FDynamicRHI*> ScopedRHI(GDynamicRHI, &RHI);
		FRecordingCommandContext Context;
		FRHICommandListExecutor Executor(Context);
		auto& Commands = Executor.GetImmediateCommandList();
		auto Arguments = MakeRefCount<FTestBuffer>(64,
			EBufferUsageFlags::DrawIndirect | EBufferUsageFlags::UnorderedAccess);
		auto ComputePipeline = MakeRefCount<FRHIComputePipelineState>();

		Commands.SwitchPipeline(ERHIPipeline::Graphics);
#if ENABLE_RHI_VALIDATION
		Arguments->GetValidationState().Apply(ERHIAccess::IndirectArgumentRead);
#endif
		BeginIndexedDraw(Commands);
		Commands.DrawIndirect(Arguments, 4);
		Commands.DrawIndexedIndirect(Arguments, 24);
		Commands.EndRenderPass();
		Commands.SetComputePipelineState(*ComputePipeline);
		Commands.DispatchIndirect(Arguments, 8);
		EXPECT_GT(Arguments->GetRefCount(), 1u);

		Executor.Submit(ERHISubmitFlags::None);

		EXPECT_EQ(Context.Operations, (std::vector<std::string>{
			"BeginRenderPass", "PipelineState", "IndexBuffer", "DrawIndirect",
			"DrawIndexedIndirect", "EndRenderPass", "ComputePipelineState",
			"DispatchIndirect"}));
		EXPECT_EQ(Context.ObservedIndirectBuffer, Arguments.GetReference());
		EXPECT_EQ(Context.ObservedIndirectOffset, 8u);
		if (RHIValidation::IsEnabled()) EXPECT_EQ(Arguments->GetRefCount(), 4u);
		Executor.Submit(ERHISubmitFlags::SubmitToGPU);
		EXPECT_EQ(Arguments->GetRefCount(), 1u);
	}

	TEST(FRenderTracingTests, DisabledCaptureDoesNotEvaluateArguments)
	{
		int Evaluations = 0;
		DURIN_RENDER_TRACE(RDGPasses, ++Evaluations);
		EXPECT_EQ(Evaluations, 0);
	}

#if !DURIN_BUILD_SHIPPING
	TEST(FRenderTracingTests, AbandonedRecorderCancelsAndRetiresWithoutReplay)
	{
		RenderTracing::FCapture Capture(1, 128);
		ASSERT_TRUE(Capture.Start(17, RenderTracing::EChannel::RHICmdLists));
		{
			auto Pair = FRHICommandList::CreateRecording();
		}
		Capture.Stop();
		ASSERT_EQ(Capture.Dropped(), 0u);
		std::ostringstream Output;
		ASSERT_TRUE(Capture.Write(Output));
		// DRT1 header and stream size followed by Cancel and Retire with the same list ID.
		const auto Bytes = Output.str();
		constexpr size_t Cancel = 25 + 4, Retire = Cancel + 11 + 3 * 8;
		ASSERT_EQ(Bytes.size(), Retire + 11 + 8);
		EXPECT_EQ(Bytes[Cancel + 8], 11);
		EXPECT_EQ(Bytes[Retire + 8], 13);
		EXPECT_EQ(Bytes.substr(Cancel + 11, 8), Bytes.substr(Retire + 11, 8));
	}

	TEST(FRenderTracingTests, ChannelsSlotsAndGenerations)
	{
		using namespace RenderTracing;
		FCapture Capture(2, 128), Nested(1, 128);
		for (auto Mask : {EChannel::RDGPasses, EChannel::RHICmdLists, EChannel::RHITranslation, EChannel::RHISubmission})
		{
			ASSERT_TRUE(Capture.Start(42, Mask));
			EXPECT_FALSE(Nested.Start(43));
			for (auto Test : {EChannel::RDGPasses, EChannel::RHICmdLists, EChannel::RHITranslation, EChannel::RHISubmission})
				EXPECT_EQ(Enabled(Test), Test == Mask);
			std::ostringstream Output;
			EXPECT_FALSE(Capture.Write(Output));
			std::thread Worker([] { DURIN_RENDER_TRACE(RDGPasses, BeginGraph(NewId())); });
			DURIN_RENDER_TRACE(RDGPasses, BeginGraph(NewId()));
			Worker.join();
			Capture.Stop();
			EXPECT_FALSE(Enabled(EChannel::All));
			EXPECT_EQ(Capture.Dropped(), 0u);
			ASSERT_TRUE(Capture.Write(Output));
			EXPECT_EQ(Output.str().substr(0, 4), "DRT1");
			EXPECT_EQ(Output.str().size(), Mask == EChannel::RDGPasses ? 71u : 25u);
			if (Mask == EChannel::RDGPasses)
			{
				if (const auto* Root = std::getenv("DURIN_RENDER_TRACE_DIR"))
				{
					std::ofstream File(std::filesystem::path(Root) / "channels.drt", std::ios::binary);
					ASSERT_TRUE(Capture.Write(File));
				}
			}
		}
	}

	TEST(FRenderTracingTests, LossAndEarlyExitAreExplicit)
	{
		using namespace RenderTracing;
		{
			FCapture Capture(1, 19);
			ASSERT_TRUE(Capture.Start(1));
			BeginGraph(1);
			BeginGraph(2);
			std::thread Worker([] { BeginGraph(3); });
			Worker.join();
			Capture.Stop();
			EXPECT_EQ(Capture.Dropped(), 2u);
			ASSERT_TRUE(Capture.Start(2));
			BeginGraph(4);
		}
		EXPECT_FALSE(Enabled(EChannel::All));
	}
#endif
} // namespace Durin::RHICommandListTest
