#include "../../TestShaderCode.h"
#include "RHIPipelineCreation.h"
#include "TestComputePipeline.h"
#include "Templates/GuardValue.h"
#include "RHICommandListTestSupport.h"

#include "Backend/RHICreation.h"
#include "Backend/RHIValidation.h"
#include "CoreGlobals.h"
#include "HAL/PlatformLTS.h"
#include "RHI.h"
#include "PipelineStateCache.h"
#include "Tasks/Task.h"
#include "Tasks/TaskScheduler.h"
#include "Threading/ThreadEvent.h"

namespace Durin::RHICommandListTest
{
	class FRHIPipelineCacheTests : public Testing::FTaskTest
	{
		auto TearDown() -> void override { RHIFlushDeferredResources(); }
	};

	namespace
	{
		class FPipelineCacheTestRHI : public FIndirectTestRHI
		{
		public:
			FPipelineCacheTestRHI() { InitializePipelineStateCache(*RHIGetCapabilities(), CreatePipelineCompileBackend()); }
			std::atomic<uint32> GraphicsCreations = 0, ComputeCreations = 0;
			std::function<void()> BeforeCreate;
			bool FailFirstGraphics = false;
			std::function<FGraphicsPipelineStateRHIRef()> FindGraphics;
			auto RHICreateGraphicsPipelineState(FName, const FGraphicsPipelineStateInitializer&) noexcept -> FGraphicsPipelineStateRHIRef override
			{
				if (++GraphicsCreations == 1 && FailFirstGraphics) return {};
				return MakeRefCount<FRHIGraphicsPipelineState>();
			}
			auto RHICreateComputePipelineState(FName, const FComputePipelineStateInitializer&) noexcept -> FComputePipelineStateRHIRef override
			{ ++ComputeCreations; return MakeRefCount<FRHIComputePipelineState>(); }
		protected:
			auto CreatePipelineCompileBackend() -> FRHIPipelineCompileBackend
			{
				return {
					.FindGraphics = [this](const auto&) -> FGraphicsPipelineStateRHIRef {
						return FindGraphics ? FindGraphics() : FGraphicsPipelineStateRHIRef{};
					},
					.FindCompute = [](const auto&) -> FComputePipelineStateRHIRef { return {}; },
					.CreateGraphics = [this](const auto&, const auto&) {
						if (BeforeCreate) BeforeCreate();
						return RHICreateGraphicsPipelineState({}, {}); },
					.CreateCompute = [this](const auto&, const auto&) {
						if (BeforeCreate) BeforeCreate();
						return RHICreateComputePipelineState({}, {}); },
				};
			}
		};

		class FTestVertexDeclaration final : public FRHIVertexDeclaration
		{
		public:
			FTestVertexDeclaration()
			{
				Elements[0] = FVertexElement(0, 0, EVertexElementType::Float3, 0, 12);
			}
			explicit FTestVertexDeclaration(FVertexDeclarationElementList InElements)
				: Elements(std::move(InElements))
			{
			}

			auto GetElements() const -> const FVertexDeclarationElementList& override
			{
				return Elements;
			}

		private:
			FVertexDeclarationElementList Elements{};
		};

		class FScopedPipelineCacheRHI final : public FPipelineCacheTestRHI
		{
			TGuardValue<FDynamicRHI*> Active{GDynamicRHI, this};
		};

		// Initializers borrow the shaders and declaration. Keep them alive for the entire request.
		struct FTestGraphicsPipeline
		{
			TRefCountPtr<FTestShader> Vertex, Fragment;
			TRefCountPtr<FTestVertexDeclaration> Declaration = MakeRefCount<FTestVertexDeclaration>();
			FGraphicsPipelineStateInitializer Initializer;

			explicit FTestGraphicsPipeline(uint64 VertexHash = 1, uint64 FragmentHash = 2)
				: Vertex(MakeRefCount<FTestShader>(EShaderFrequency::Vertex, VertexHash))
				, Fragment(MakeRefCount<FTestShader>(EShaderFrequency::Fragment, FragmentHash))
			{
				Initializer.BoundShaders = {Vertex, Fragment};
				Initializer.VertexDeclaration = Declaration;
				Initializer.RenderTargetLayout.NumColorRenderTargets = 1;
				Initializer.RenderTargetLayout.ColorAttachments[0].RenderTarget.Format = EPixelFormat::RGBA8_UNORM;
			}

			FTextureRHIRef Target;
			auto MakePass() -> FRHIRenderPassInfo
			{
				Target = MakeRefCount<FRHITexture>(FRHITextureCreateDesc::Create2D(
					"PipelineTest", 1, 1, EPixelFormat::RGBA8_UNORM).SetFlags(ETextureCreateFlags::RenderTargetable));
#if ENABLE_RHI_VALIDATION
				if (RHIValidation::IsEnabled())
					Target->GetValidationState().Apply({ERHITextureAspect::Color, 0, 1, 0, 1}, ERHIAccess::ColorAttachmentReadWrite);
#endif
				FRHIRenderPassInfo Pass;
				Pass.ColorRenderTargets[0] = Target;
				Pass.RenderTargetLayout = Initializer.RenderTargetLayout;
				return Pass;
			}
		};
	}

	TEST_F(FRHIPipelineCacheTests, MalformedPrecacheDescriptionsAreRejectedBeforeNativeCreation)
	{
		FScopedPipelineCacheRHI RHI;
		FTestGraphicsPipeline Draw;
		auto Missing = Draw.Initializer;
		Missing.VertexDeclaration = nullptr;
		EXPECT_FALSE(PipelineStateCache::PrecacheGraphicsPipelineState(Missing));
		Missing = Draw.Initializer;
		Missing.BoundShaders.FragmentShader = nullptr;
		EXPECT_FALSE(PipelineStateCache::PrecacheGraphicsPipelineState(Missing));
		EXPECT_FALSE(PipelineStateCache::PrecacheComputePipelineState({}));
		EXPECT_EQ(GDynamicRHI->RHIGetPipelineStateCache()->GetStatistics().NativeRequests, 0u);
	}

	TEST_F(FRHIPipelineCacheTests, GraphicsStagesMustAgreeOnSharedArraySize)
	{
		FTestGraphicsPipeline Draw;
		const auto Stage = [](EShaderFrequency Frequency, uint32 Count) {
			auto Code = std::make_shared<FShaderCode>();
			Code->Frequency = Frequency;
			const auto Visibility = Frequency == EShaderFrequency::Vertex ? EShaderStageFlags::Vertex : EShaderStageFlags::Fragment;
			Code->Reflection.ResourceBindings.push_back({.Name = "Textures", .StageFlags = Visibility,
				.SetIndex = 2, .BindingIndex = 7, .Type = ERHIBindingType::Texture, .ArraySize = Count});
			return MakeRefCount<FTestShader>(FRHIShaderCreateDesc{Code});
		};
		Draw.Vertex = Stage(EShaderFrequency::Vertex, 3);
		Draw.Fragment = Stage(EShaderFrequency::Fragment, 3);
		Draw.Initializer.BoundShaders = {Draw.Vertex, Draw.Fragment};
		EXPECT_TRUE(Draw.Initializer.BoundShaders.HasCompatibleBindings());
		Draw.Fragment = Stage(EShaderFrequency::Fragment, 5);
		Draw.Initializer.BoundShaders.FragmentShader = Draw.Fragment;
		EXPECT_FALSE(Draw.Initializer.BoundShaders.HasCompatibleBindings());
	}

	TEST_F(FRHIPipelineCacheTests, DistinctRasterStatesSeparatePipelinesWhileEquivalentDeclarationsShareCompilation)
	{
		FThreadEvent Entered, Release;
		FScopedPipelineCacheRHI RHI;
		RHI.BeforeCreate = [&] {
			if (RHI.GraphicsCreations == 0) { Entered.Trigger(); Release.Wait(); }
		};
		FTestGraphicsPipeline Draw;
		auto First = PipelineStateCache::TryGetOrCreateGraphicsPipelineState(Draw.Initializer, "original");
		EXPECT_TRUE(Entered.WaitFor(5.0));
		auto Variant = Draw.Initializer;
		Variant.RasterizerState = Durin::RHICreateRasterizerState({.bEnableDepthBias = true});
		auto Other = PipelineStateCache::TryGetOrCreateGraphicsPipelineState(Variant, "depth bias");
		auto Declaration = MakeRefCount<FTestVertexDeclaration>();
		Variant.VertexDeclaration = Declaration;
		auto Equivalent = PipelineStateCache::TryGetOrCreateGraphicsPipelineState(Variant, "equal elements");
		auto Hit = PipelineStateCache::TryGetOrCreateGraphicsPipelineState(Draw.Initializer, "renamed");
		Release.Trigger();
		ASSERT_TRUE(First);
		ASSERT_TRUE(Other);
		ASSERT_TRUE(Equivalent);
		EXPECT_EQ(First, Hit);
		EXPECT_NE(Other, Equivalent);
		EXPECT_NE(First->GetStateObservation(), Other->GetStateObservation());
		EXPECT_EQ(Other->GetStateObservation(), Equivalent->GetStateObservation());
		ASSERT_EQ(First->Wait(), ERHIPipelineState::Ready);
		ASSERT_EQ(Other->Wait(), ERHIPipelineState::Ready);
		EXPECT_NE(First->GetRHIPipeline(), Other->GetRHIPipeline());
		EXPECT_EQ(Other->GetRHIPipeline(), Equivalent->GetRHIPipeline());
		EXPECT_EQ(RHI.GraphicsCreations, 2u);
	}

	TEST_F(FRHIPipelineCacheTests, EquivalentDrawSubscribesDuringLookupAndRechecksBackendAfterPublication)
	{
		FThreadEvent Entered, Release;
		FScopedPipelineCacheRHI RHI;
		FTestGraphicsPipeline Draw;
		const FGraphicsPipelineStateRHIRef Resident = MakeRefCount<FRHIGraphicsPipelineState>();
		std::atomic<uint32> Lookups = 0;
		RHI.FindGraphics = [&] {
			if (++Lookups == 1)
			{
				Entered.Trigger();
				EXPECT_TRUE(Release.WaitFor(5.0));
			}
			return Resident;
		};
		auto Producer = std::async(std::launch::async, [&] {
			return PipelineStateCache::PrecacheGraphicsPipelineState(Draw.Initializer, "precache", EPSOPrecachePriority::Low);
		});
		EXPECT_TRUE(Entered.WaitFor(5.0));
		FRecordingCommandContext Context;
		FRHICommandListExecutor Executor(Context);
		auto& Commands = Executor.GetImmediateCommandList();
		Commands.SwitchPipeline(ERHIPipeline::Graphics);
		auto Variant = Draw.Initializer;
		auto Declaration = MakeRefCount<FTestVertexDeclaration>();
		Variant.VertexDeclaration = Declaration;
		auto Peer = PipelineStateCache::GetAndOrCreateGraphicsPipelineState(Commands, Variant, "draw");
		EXPECT_EQ(Peer->GetState(), ERHIPipelineState::Pending);
		EXPECT_EQ(Peer->GetPriority(), EPSOPrecachePriority::Highest);
		EXPECT_EQ(Lookups, 1u);
		Release.Trigger();
		auto First = Producer.get();
		ASSERT_TRUE(First);
		EXPECT_EQ(Peer->GetStateObservation(), First.Observation);
		EXPECT_EQ(Peer->GetRHIPipeline(), Resident);
		Executor.Submit(ERHISubmitFlags::None);

		// A distinct runtime wrapper probes the backend again after publication.
		auto ThirdDeclaration = MakeRefCount<FTestVertexDeclaration>();
		Variant.VertexDeclaration = ThirdDeclaration;
		auto Third = PipelineStateCache::TryGetOrCreateGraphicsPipelineState(Variant, "after publication");
		ASSERT_TRUE(Third);
		EXPECT_NE(Third->GetStateObservation(), First.Observation);
		EXPECT_EQ(Third->GetRHIPipeline(), Resident);
		EXPECT_EQ(Lookups, 2u);
		EXPECT_EQ(RHI.GraphicsCreations, 0u);
	}

	TEST_F(FRHIPipelineCacheTests, DrawAcquiresFreshGraphicsStateAfterFailedRetainedPrecache)
	{
		FScopedPipelineCacheRHI RHI;
		RHI.FailFirstGraphics = true;
		FTestGraphicsPipeline Draw;
		const auto Warm = PipelineStateCache::PrecacheGraphicsPipelineState(Draw.Initializer, "warm",
			EPSOPrecachePriority::Medium, EPSOPrecacheInMemoryMode::Cached);
		ASSERT_TRUE(Warm);
		EXPECT_EQ(Warm.Wait(), ERHIPipelineState::Failed);
		EXPECT_TRUE(Warm.AsyncCompileEvent.Wait(5.0));
		auto Runtime = PipelineStateCache::TryGetOrCreateGraphicsPipelineState(Draw.Initializer, "draw");
		ASSERT_TRUE(Runtime);
		EXPECT_EQ(Runtime->Wait(), ERHIPipelineState::Ready);
		EXPECT_EQ(Warm.GetState(), ERHIPipelineState::Failed);
		EXPECT_EQ(RHI.GraphicsCreations, 2u);
		if (Warm.RequiresRelease()) EXPECT_TRUE(PipelineStateCache::ReleasePrecachedPSO(Warm.RequestID));
	}

	TEST_F(FRHIPipelineCacheTests, RecordedDrawJoinsPrecacheWorkAndResolvesBeforeReplay)
	{
		FScopedPipelineCacheRHI RHI;
		FThreadEvent Entered, Release;
		RHI.BeforeCreate = [&] { Entered.Trigger(); Release.Wait(); };
		FTestGraphicsPipeline DrawPipeline;
		FTestComputePipeline Compute(3);
		auto Precached = PipelineStateCache::PrecacheGraphicsPipelineState(DrawPipeline.Initializer, "prewarm");
		EXPECT_TRUE(Precached);
		EXPECT_TRUE(Entered.WaitFor(5.0));
		auto EquivalentDeclaration = MakeRefCount<FTestVertexDeclaration>();
		auto Variant = DrawPipeline.Initializer;
		Variant.VertexDeclaration = EquivalentDeclaration;
		auto Equivalent = PipelineStateCache::PrecacheGraphicsPipelineState(Variant, "same native declaration");
		EXPECT_TRUE(Equivalent);
		EXPECT_EQ(Equivalent.RequestID, Precached.RequestID);
		const auto Completion = Precached.AsyncCompileEvent;
		EXPECT_FALSE(Completion.IsCompleted());
		EXPECT_EQ(Completion.GetTaskId(), Equivalent.AsyncCompileEvent.GetTaskId());
		Variant = DrawPipeline.Initializer;
		{
			auto StateDesc = Variant.RasterizerState->GetInitializer();
			StateDesc.LineWidth = 0.0f;
			Variant.RasterizerState = Durin::RHICreateRasterizerState(StateDesc);
		}
		EXPECT_FALSE(PipelineStateCache::PrecacheGraphicsPipelineState(Variant, "invalid fixed state"));
		FRecordingCommandContext Context;
		FRHICommandListExecutor Executor(Context);
		auto& Commands = Executor.GetImmediateCommandList();
		Commands.SwitchPipeline(ERHIPipeline::Graphics);
		const auto Pass = DrawPipeline.MakePass();
		auto ParallelPass = std::make_shared<FRHIParallelRenderPassInfo>(Pass, "PendingChildPipeline");
		{
			FRHICommandList::FChildren Children;
			auto& Child = *Children.emplace_back(std::make_unique<FRHISubCommandList>(ParallelPass));
			SetGraphicsPipelineState(Child, DrawPipeline.Initializer, "draw");
			Child.Draw(FRHIDrawArguments{.VertexCount = 3});
			Child.FinishRecording();
			Commands.InsertParallelRenderPass(ParallelPass, std::move(Children));
		}
		auto Hit = PipelineStateCache::GetAndOrCreateGraphicsPipelineState(Commands, DrawPipeline.Initializer, "different name");
		EXPECT_TRUE(Hit);
		if (Hit) EXPECT_EQ(Hit->GetStateObservation(), Precached.Observation);
		Precached = {};
		Equivalent = {};
		Commands.SwitchPipeline(ERHIPipeline::Graphics);
		SetComputePipelineState(Commands, Compute.Initializer, "cold dispatch");
		Commands.Dispatch(1, 1, 1);
		EXPECT_TRUE(Context.Operations.empty());
		Release.Trigger();
		EXPECT_TRUE(Completion.Wait(5.0));
		Executor.Submit(ERHISubmitFlags::None);
		EXPECT_EQ(Context.Operations, (std::vector<std::string>{"BeginRenderPass", "PipelineState", "Draw3", "EndRenderPass", "ComputePipelineState", "Dispatch"}));
		EXPECT_EQ(RHI.GraphicsCreations, 1u);
		EXPECT_EQ(RHI.ComputeCreations, 1u);
	}

	TEST(FRHICommandListTests, InitializerBindingRejectsIncompatiblePassBeforeAcquisition)
	{
		FRHICommandList Commands;
		Commands.SwitchPipeline(ERHIPipeline::Graphics);
		FGraphicsPipelineStateInitializer Graphics;
		FRHIRenderPassInfo Pass;
		Pass.RenderTargetLayout.NumColorRenderTargets = 1;
		Pass.RenderTargetLayout.ColorAttachments[0].RenderTarget.Format = EPixelFormat::RGBA8_UNORM;
		Graphics.RenderTargetLayout = Pass.RenderTargetLayout;
		Commands.BeginRenderPass(Pass, "Compatibility");
		Graphics.RenderTargetLayout.ColorAttachments[0].RenderTarget = {.Format = EPixelFormat::RGBA16_FLOAT};
		EXPECT_DEATH(SetGraphicsPipelineState(Commands, Graphics), "color attachment mismatch");
		Commands.EndRenderPass();
	}

	TEST(FRHICommandListTests, AbsentSchedulerAllowsEmptyPrecacheButRequiredAcquisitionIsFatal)
	{
		ASSERT_FALSE(IsTaskSchedulerRunning());
		struct FResourceGuard { ~FResourceGuard() { RHIFlushDeferredResources(); } } ResourceGuard;
		FScopedPipelineCacheRHI RHI;
		FRecordingCommandContext Context;
		FRHICommandListExecutor Executor(Context);
		auto& Commands = Executor.GetImmediateCommandList();
		Commands.SwitchPipeline(ERHIPipeline::Graphics);
		EXPECT_FALSE(PipelineStateCache::PrecacheGraphicsPipelineState({}, "unsupported"));
		EXPECT_EQ(RHI.GraphicsCreations, 0u);
		EXPECT_DEATH(PipelineStateCache::GetAndOrCreateGraphicsPipelineState(Commands, {}, "unsupported"), "Required pipeline could not be acquired");
		auto Graphics = GDynamicRHI->RHICreateGraphicsPipelineState("startup graphics", {});
		ASSERT_TRUE(Graphics);
		Commands.SetGraphicsPipelineState(*Graphics);
		EXPECT_EQ(RHI.ComputeCreations, 0u);
		auto Compute = GDynamicRHI->RHICreateComputePipelineState("startup compute", {});
		ASSERT_TRUE(Compute);
		Commands.SetComputePipelineState(*Compute);
		Executor.Submit(ERHISubmitFlags::None);
		EXPECT_EQ(Context.Operations, (std::vector<std::string>{"PipelineState", "ComputePipelineState"}));
		EXPECT_EQ(RHI.GraphicsCreations, 1u);
		EXPECT_EQ(RHI.ComputeCreations, 1u);
		EXPECT_FALSE(PipelineStateCache::PrecacheComputePipelineState({}, "unsupported"));
	}

	TEST_F(FRHIPipelineCacheTests, PipelineDependenciesHaveNoPerListOrSubmissionCountLimit)
	{
		for (const bool Threaded : {false, true})
			for (const bool Pending : {false, true})
				for (const bool Split : {false, true})
				{
					SCOPED_TRACE(Threaded);
					SCOPED_TRACE(Pending);
					SCOPED_TRACE(Split);
					FScopedPipelineCacheRHI RHI;
					FThreadEvent Release;
					if (Pending) RHI.BeforeCreate = [&] { Release.Wait(); };
					FRecordingCommandContext Context;
					FRHIThread Thread;
					if (Threaded) ASSERT_TRUE(Thread.Start());
					auto Executor = Threaded ? std::make_unique<FRHICommandListExecutor>(Context, Thread)
						: std::make_unique<FRHICommandListExecutor>(Context);
					auto& Commands = Executor->GetImmediateCommandList();
					const uint32 ListCount = Split ? 2 : 1;
					for (uint32 ListIndex = 0; ListIndex < ListCount; ++ListIndex)
					{
						FRHICommandList List;
						List.SwitchPipeline(ERHIPipeline::Graphics);
						for (uint32 Index = 0; Index < 320 / ListCount; ++Index)
						{
							FTestComputePipeline Compute(1 + ListIndex * 320 + Index);
							auto Pipeline = PipelineStateCache::TryGetOrCreateComputePipelineState(Compute.Initializer);
							if (!Pending) EXPECT_EQ(Pipeline->Wait(), ERHIPipelineState::Ready);
							List.SetComputePipelineState(PipelineStateCache::GetAndOrCreateComputePipelineState(List, Compute.Initializer));
						}
						List.FinishRecording();
						Commands.QueueCommandList(std::move(List));
					}
					if (!Threaded) Release.Trigger();
					const auto Submission = Executor->Submit(ERHISubmitFlags::None);
					EXPECT_TRUE(Submission.IsValid());
					auto Fence = Executor->CreateFence();
					if (Threaded && Pending) EXPECT_FALSE(Fence.IsComplete());
					Release.Trigger();
					Fence.Wait();
					EXPECT_TRUE(Fence.IsComplete());
					EXPECT_EQ(Context.Operations.size(), 320u);
					EXPECT_EQ(RHI.ComputeCreations, 320u);
					Executor.reset();
					if (Threaded) Thread.Stop();
				}
	}

	TEST_F(FRHIPipelineCacheTests, PendingPipelineDefersSuffixInsideSubmissionAndPreservesFifo)
	{
		for (const bool bOrderedEvent : {false, true})
		{
			SCOPED_TRACE(bOrderedEvent);
			FThreadEvent Entered, Release, PrefixReplayed, LaterReplayed;
			FScopedPipelineCacheRHI RHI;
			RHI.BeforeCreate = [&] { Entered.Trigger(); Release.Wait(); };
			FTestComputePipeline Compute(1);
			auto Cached = RHI.RHIGetPipelineStateCache()->GetCompute(Compute.Initializer, "prefix-dependency");
			ASSERT_TRUE(Cached);
			EXPECT_TRUE(Entered.WaitFor(5.0));
			FRHIThread Thread;
			ASSERT_TRUE(Thread.Start());
			FRecordingCommandContext Context;
			FRHICommandListExecutor Executor(Context, Thread);
			auto& Commands = Executor.GetImmediateCommandList();
			std::vector<int> Order;
			auto Owner = std::make_shared<int>(1);
			std::weak_ptr<int> Lifetime = Owner;
			Commands.BeginGPUSubmission({});
			Commands.EnqueueLambda([&, Owner] {
				EXPECT_EQ(Cached->Wait(), ERHIPipelineState::Pending);
				Order.push_back(*Owner);
				PrefixReplayed.Trigger();
			}, sizeof(int));
			Owner.reset();
			Commands.SwitchPipeline(ERHIPipeline::Graphics);
			auto Required = PipelineStateCache::GetAndOrCreateComputePipelineState(Commands, Compute.Initializer);
			EXPECT_EQ(Cached->GetPriority(), EPSOPrecachePriority::Highest);
			Commands.EnqueueLambda([&] {
				EXPECT_EQ(Required->GetState(), ERHIPipelineState::Ready);
				Order.push_back(2);
			});
			Commands.SetComputePipelineState(Required);
			Commands.Dispatch(1, 1, 1);
			Commands.EndGPUSubmission();
			const auto Completion = Executor.Submit(bOrderedEvent ? ERHISubmitFlags::SubmitToGPU : ERHISubmitFlags::None);
			auto Fence = Executor.CreateFence();
			Commands.EnqueueLambda([&] { Order.push_back(3); LaterReplayed.Trigger(); });
			Executor.Submit(ERHISubmitFlags::None);
			auto Last = Executor.CreateFence();
			EXPECT_TRUE(PrefixReplayed.WaitFor(5.0));
			FThreadEvent IndependentRan;
			auto Independent = Tasks::Launch("Test.RHIThreadAvailableDuringCompilation", [&] {
				EXPECT_FALSE(IsExecutingRHICommands());
				IndependentRan.Trigger();
			}, Tasks::ETaskPriority::Default, Tasks::EExtendedTaskPriority::RHIThreadNormalPri);
			EXPECT_TRUE(IndependentRan.WaitFor(5.0));
			EXPECT_FALSE(Fence.IsComplete());
			EXPECT_FALSE(LaterReplayed.IsTriggered());
			EXPECT_TRUE(Lifetime.expired());
			EXPECT_FALSE(Completion.IsCompleted());
			Release.Trigger();
			Last.Wait();
			EXPECT_TRUE(Fence.IsComplete());
			EXPECT_EQ(Order, std::vector<int>({1, 2, 3}));
			EXPECT_EQ(std::ranges::count(Context.Operations, "Dispatch"), 1);
			EXPECT_EQ(std::ranges::count(Context.Operations, "SubmitToGPU"), bOrderedEvent ? 1 : 0);
			EXPECT_TRUE(Lifetime.expired());
			Thread.Stop();
		}
	}

	TEST_F(FRHIPipelineCacheTests, LateRecordingsPublishDirectPipelineDependenciesBeforeReplay)
	{
		for (const bool Child : {false, true})
		{
			SCOPED_TRACE(Child);
			FThreadEvent Entered, Release, Prefix, Independent;
			FScopedPipelineCacheRHI RHI;
			RHI.BeforeCreate = [&] { Entered.Trigger(); Release.Wait(); };
			FTestGraphicsPipeline DrawPipeline;
			auto Pipeline = PipelineStateCache::TryGetOrCreateGraphicsPipelineState(DrawPipeline.Initializer);
			ASSERT_TRUE(Pipeline);
			EXPECT_TRUE(Entered.WaitFor(5));
			FRecordingCommandContext Context;
			FRHIThread Thread;
			ASSERT_TRUE(Thread.Start());
			FRHICommandListExecutor Executor(Context, Thread);
			auto& Parent = Executor.GetImmediateCommandList();
			Parent.SwitchPipeline(ERHIPipeline::Graphics);
			Parent.EnqueueLambda([&] { Prefix.Trigger(); });
			const auto Info = DrawPipeline.MakePass();
			auto Pass = std::make_shared<FRHIParallelRenderPassInfo>(Info, "LatePSO");
			Tasks::FTaskEvent Publish("Test.PublishAfterSubmit");
			bool Waited = false;
			FRHIRenderPassTranslationProbe WaitProbe;
			WaitProbe.OnRecordingWait = [&] { Waited = true; Release.Trigger(); };
			SetRenderPassTranslationProbe(&WaitProbe);
			std::optional<FRHICommandList::TWriter<FRHISubCommandList>> LateChild;
			if (Child)
			{
				FRHICommandList::FChildren Children;
				LateChild.emplace(Children.emplace_back(std::make_unique<FRHISubCommandList>(Pass))->AcquireWriter());
				Parent.InsertParallelRenderPass(Pass, std::move(Children));
			}
			else
			{
				auto [Owner, Writer] = FRHICommandList::CreateRecording();
				Tasks::Launch("Test.LateFinite", [&, Writer = std::move(Writer)] {
					auto& List = Writer.Get();
					List.SwitchPipeline(ERHIPipeline::Graphics);
					List.BeginRenderPass(Info, "LatePSO");
					List.SetGraphicsPipelineState(Pipeline);
					List.EndRenderPass();
					List.FinishRecording();
				}, Tasks::Prerequisites(Publish), Tasks::ETaskPriority::Default, Tasks::EExtendedTaskPriority::Inline);
				Parent.QueueCommandList(std::move(Owner));
			}
			auto Fence = Executor.SubmitFence(ERHISubmitFlags::None);
			EXPECT_TRUE(Prefix.WaitFor(5));
			if (LateChild)
			{
				LateChild->Get().SetGraphicsPipelineState(Pipeline);
				LateChild->Get().FinishRecording();
				EXPECT_EQ(Parent.TryGetNumRecordedDrawCommands(), 0u);
			}
			Publish.Trigger();
			EXPECT_EQ(Pipeline->GetPriority(), EPSOPrecachePriority::Highest);
			auto Probe = Tasks::Launch("Test.LatePSOIndependent", [&] { Independent.Trigger(); },
				Tasks::ETaskPriority::Default, Tasks::EExtendedTaskPriority::RHIThreadNormalPri);
			EXPECT_TRUE(Independent.WaitFor(5));
			EXPECT_FALSE(Fence.IsComplete());
			Parent.ImmediateFlush(EImmediateFlushType::WaitForOutstandingTasksOnly);
			EXPECT_TRUE(Waited);
			if (!Waited) Release.Trigger();
			Fence.Wait();
			SetRenderPassTranslationProbe(nullptr);
			EXPECT_EQ(Context.Operations, (std::vector<std::string>{"BeginRenderPass", "PipelineState", "EndRenderPass"}));
			Thread.Stop();
		}
	}

	TEST_F(FScheduledCommandListTests, CachedAndLateColdPrimariesProgressWithoutBlockingTheRHIThread)
	{
		struct FResult final : IRHIPlatformCommandBatch {};
		struct FOwner final : FRecordingCommandContext, FPipelineCacheTestRHI
		{
			FThreadEvent Closing, Release;
			auto RHISupportsParallelTranslate() const -> bool override { return true; }
			auto RHIGetCommandContext(ERHIPipeline Pipeline) noexcept -> FRecordingContext override
			{
				EXPECT_TRUE(IsInWorkerThread());
				EXPECT_TRUE(IsExecutingRHICommands());
				EXPECT_EQ(Pipeline, ERHIPipeline::Graphics);
				return FRecordingContext(std::make_unique<FRecordingCommandContext>());
			}
			auto RHIFinalizeContexts(FRHIFinalizeContextsArgs&& Args) noexcept -> FRHIFinalizeContextsResult override
			{
				EXPECT_TRUE(IsInWorkerThread());
				auto& Primary = static_cast<FRecordingCommandContext&>(*Args.Graphics.Native);
				EXPECT_FALSE(Primary.bStorageAttached);
				EXPECT_EQ(Primary.Operations, (std::vector<std::string>{"BeginRenderPass", "PipelineState", "EndRenderPass"}));
				Args.Graphics.Native.reset();
				Closing.Trigger();
				EXPECT_TRUE(Release.WaitFor(5));
				return {.Graphics = std::make_unique<FResult>()};
			}
			void Submit(FBatches Batches) override
			{
				EXPECT_TRUE(IsInRHIThread());
				for (auto& Batch : Batches)
					Operations.emplace_back(dynamic_cast<FResult*>(Batch.get()) ? "Primary" : "SubmitToGPU");
			}
		};
		struct FResourceGuard { ~FResourceGuard() { RHIFlushDeferredResources(); } } ResourceGuard;
		auto Device = RHIValidation::CreateDevice(std::make_unique<FOwner>());
		auto& Owner = *CastDynamicRHI<FOwner>(Device.get());
		TGuardValue<FDynamicRHI*> Active(GDynamicRHI, Device.get());
		FTestGraphicsPipeline DrawPipeline;
		auto Pipeline = PipelineStateCache::TryGetOrCreateGraphicsPipelineState(DrawPipeline.Initializer);
		ASSERT_TRUE(Pipeline);
		ASSERT_EQ(Pipeline->Wait(), ERHIPipelineState::Ready);
		FRHIThread Thread;
		ASSERT_TRUE(Thread.Start());
		FRHICommandListExecutor Executor(Owner, Thread);
		auto& Parent = Executor.GetImmediateCommandList();
		Parent.SwitchPipeline(ERHIPipeline::Graphics);
		Parent.BeginGPUSubmission({});
		const auto Pass = DrawPipeline.MakePass();
		auto Record = [&](FRHICommandList& Target, const auto& Request) {
			Target.SwitchPipeline(ERHIPipeline::Graphics);
			Target.BeginRenderPass(Pass, "Pair");
			Target.SetGraphicsPipelineState(Request);
			Target.EndRenderPass();
			Target.FinishRecording();
		};
		FRHICommandList List;
		Record(List, Pipeline);
		Parent.QueueCommandList(std::move(List));
		Parent.EndGPUSubmission();
		auto Fence = Executor.SubmitFence(ERHISubmitFlags::None);
		EXPECT_TRUE(Owner.Closing.WaitFor(5));
		FThreadEvent Independent;
		auto Probe = Tasks::Launch("Test.RHIIndependent", [&] { Independent.Trigger(); },
			Tasks::ETaskPriority::Default, Tasks::EExtendedTaskPriority::RHIThreadNormalPri);
		EXPECT_TRUE(Independent.WaitFor(5));
		EXPECT_FALSE(Fence.IsComplete());
		Owner.Release.Trigger();
		Fence.Wait();
		EXPECT_EQ(Owner.Operations, (std::vector<std::string>{"BeginSubmission", "Primary", "EndSubmission"}));

		// A can translate while B is unpublished. Finishing B discovers a second
		// dispatch prerequisite, which must not occupy the named RHI thread.
		FThreadEvent Compiling, FinishCompile, FirstReplayed, Progress;
		Owner.BeforeCreate = [&] { Compiling.Trigger(); EXPECT_TRUE(FinishCompile.WaitFor(10)); };
		FTestGraphicsPipeline Cold(3, 4);
		auto Pending = PipelineStateCache::TryGetOrCreateGraphicsPipelineState(Cold.Initializer);
		EXPECT_TRUE(Compiling.WaitFor(5));
		Owner.Operations.clear();
		std::atomic<int> Started = 0;
		FRHIRenderPassTranslationProbe Pair{.MaxCommandsPerTranslate = -1};
		Pair.OnPrimary = [&](size_t Index) {
			++Started;
			if (Index == 1) EXPECT_TRUE(FinishCompile.IsTriggered());
		};
		Pair.OnListRetired = [&](auto Role) {
			if (Role == FRHIRenderPassTranslationProbe::ERetiredList::Root) FirstReplayed.Trigger();
		};
		SetRenderPassTranslationProbe(&Pair);
		FRHICommandList A;
		Record(A, Pipeline);
		auto [B, Writer] = FRHICommandList::CreateRecording();
		Parent.QueueCommandList(std::move(A));
		Parent.QueueCommandList(std::move(B));
		auto Both = Executor.SubmitFence(ERHISubmitFlags::None);
		EXPECT_TRUE(FirstReplayed.WaitFor(5));
		EXPECT_EQ(Started.load(), 1);
		Record(Writer.Get(), Pending);
		Tasks::Launch("Test.PendingPrimaryPSO", [&] { Progress.Trigger(); },
			Tasks::ETaskPriority::Default, Tasks::EExtendedTaskPriority::RHIThreadNormalPri);
		EXPECT_TRUE(Progress.WaitFor(5));
		EXPECT_EQ(Started.load(), 1);
		EXPECT_FALSE(Both.IsComplete());
		FinishCompile.Trigger();
		Both.Wait();
		SetRenderPassTranslationProbe(nullptr);
		EXPECT_EQ(Owner.GraphicsCreations.load(), 2u);
		EXPECT_EQ(Started.load(), 2);
		EXPECT_EQ(Owner.Operations, (std::vector<std::string>{"Primary", "Primary"}));
		Thread.Stop();
	}

	TEST_F(FRHIPipelineCacheTests, RecordedReadyPipelineReplaysAfterCacheShutdown)
	{
		FScopedPipelineCacheRHI RHI;
		FTestComputePipeline Compute(1);
		auto Ready = PipelineStateCache::TryGetOrCreateComputePipelineState(Compute.Initializer);
		ASSERT_TRUE(Ready);
		ASSERT_EQ(Ready->Wait(), ERHIPipelineState::Ready);
		const auto Outcome = Ready->GetStateObservation();
		FRecordingCommandContext Context;
		FRHICommandListExecutor Executor(Context);
		auto& Commands = Executor.GetImmediateCommandList();
		Commands.SwitchPipeline(ERHIPipeline::Graphics);
		SetComputePipelineState(Commands, Compute.Initializer);
		Commands.Dispatch(1, 1, 1);
		std::weak_ptr<FComputePipelineState> Recorded = Ready;
		Ready.reset();
		auto* Cache = RHI.RHIGetPipelineStateCache();
		Cache->BeginFrame();
		Cache->BeginFrame();
		EXPECT_FALSE(Recorded.expired());
		Cache->Shutdown();
		Executor.Submit(ERHISubmitFlags::None);
		EXPECT_EQ(Context.Operations, (std::vector<std::string>{"ComputePipelineState", "Dispatch"}));
		EXPECT_EQ(Outcome.GetState(), ERHIPipelineState::Ready);
	}

	TEST_F(FRHIPipelineCacheTests, ExitCompletesSubmittedDrawBeforeDeviceShutdown)
	{
		struct FExitTestRHI final : FPipelineCacheTestRHI
		{
			FRecordingCommandContext Context;
			std::function<void()> ObserveShutdown;
			auto RHIGetDefaultContext() -> IRHICommandContext* override { return &Context; }
			auto Shutdown() -> void override
			{
				ObserveShutdown();
				FPipelineCacheTestRHI::Shutdown();
			}
		};

		FThreadEvent Entered, Release;
		auto* Backend = new FExitTestRHI;
		Backend->BeforeCreate = [&] {
			Entered.Trigger();
			EXPECT_TRUE(Release.WaitFor(5.0));
		};
		RHIInitWithBackendForTests(Backend, true, ERHIInitializationMode::Headless);
		auto& Commands = FRHICommandListImmediate::Get();
		{
			FTestGraphicsPipeline DrawPipeline;
			const auto Pass = DrawPipeline.MakePass();
			Commands.BeginRenderPass(Pass, "ExitDraw");
			SetGraphicsPipelineState(Commands, DrawPipeline.Initializer);
			Commands.Draw(FRHIDrawArguments{.VertexCount = 3});
			Commands.EndRenderPass();
		}
		auto Fence = GCommandListExecutor.SubmitFence(ERHISubmitFlags::None);
		EXPECT_TRUE(Entered.WaitFor(5.0));
		EXPECT_FALSE(Fence.IsComplete());
		auto Handle = GetRHIReleaseResourcesDelegate().AddLambda([&] { Release.Trigger(); });
		bool ShutdownObserved = false;
		Backend->ObserveShutdown = [&] {
			EXPECT_TRUE(Fence.IsComplete());
			EXPECT_EQ(std::ranges::count(Backend->Context.Operations, "Draw3"), 1);
			ShutdownObserved = true;
		};
		RHIExit();
		GetRHIReleaseResourcesDelegate().Remove(Handle);
		EXPECT_TRUE(ShutdownObserved);
	}

	TEST_F(FRHIPipelineCacheTests, LoadAndClearReusePipelineButFormatChangesDoNot)
	{
		FScopedPipelineCacheRHI RHI;
		FTestGraphicsPipeline Draw;
		auto& Color = Draw.Initializer.RenderTargetLayout.ColorAttachments[0].RenderTarget;
		Color.Format = EPixelFormat::RGBA8_UNORM;
		Color.LoadAction = ERHIRenderTargetLoadAction::Clear;
		auto Clear = PipelineStateCache::TryGetOrCreateGraphicsPipelineState(Draw.Initializer);
		Color.LoadAction = ERHIRenderTargetLoadAction::Load;
		auto Load = PipelineStateCache::TryGetOrCreateGraphicsPipelineState(Draw.Initializer);
		Color.Format = EPixelFormat::BGRA8_UNORM;
		auto Changed = PipelineStateCache::TryGetOrCreateGraphicsPipelineState(Draw.Initializer);
		ASSERT_TRUE(Clear && Load && Changed);
		ASSERT_EQ(Clear->Wait(), ERHIPipelineState::Ready);
		ASSERT_EQ(Load->Wait(), ERHIPipelineState::Ready);
		ASSERT_EQ(Changed->Wait(), ERHIPipelineState::Ready);
		EXPECT_EQ(Clear->GetRHIPipeline(), Load->GetRHIPipeline());
		EXPECT_NE(Clear->GetRHIPipeline(), Changed->GetRHIPipeline());
		EXPECT_EQ(RHI.GraphicsCreations, 2u);
	}

	TEST(FRHICommandListTests, PassCompatibilitySeparatesPipelineIdentityFromAttachmentActions)
	{
		FRHIRenderTargetLayout Layout;
		Layout.NumColorRenderTargets = 1;
		auto& Color = Layout.ColorAttachments[0];
		Color.RenderTarget.Format = Color.ResolveTarget.Format = EPixelFormat::RGBA8_UNORM;
		Color.RenderTarget.NumSamples = 4;
		Color.bHasResolveTarget = true;
		Layout.bHasDepthStencil = true;
		Layout.DepthStencilAttachment.Format = EPixelFormat::D32S8;
		Layout.DepthStencilAttachment.NumSamples = 4;
		FGraphicsPipelineStateKey Key;
		Key.RenderTargets = FGraphicsPipelineRenderTargets(Layout);
		Key.MultisampleState.RasterSamples = 4;
		EXPECT_TRUE(IsGraphicsPipelineCompatibleWithPass(Key, Layout));
		Color.RenderTarget.LoadAction = Layout.DepthStencilAttachment.LoadAction = ERHIRenderTargetLoadAction::Load;
		Color.RenderTarget.StoreAction = ERHIRenderTargetStoreAction::DontCare;
		EXPECT_TRUE(IsGraphicsPipelineCompatibleWithPass(Key, Layout));
		auto Changed = Layout;
		Changed.DepthStencilAccess = ERHIAccess::DepthStencilRead;
		EXPECT_FALSE(IsGraphicsPipelineCompatibleWithPass(Key, Changed));
		Changed = Layout;
		Changed.ColorAttachments[0].bHasResolveTarget = false;
		EXPECT_FALSE(IsGraphicsPipelineCompatibleWithPass(Key, Changed));
		Changed = Layout;
		Changed.DepthStencilAttachment.Format = EPixelFormat::D32;
		EXPECT_FALSE(IsGraphicsPipelineCompatibleWithPass(Key, Changed));
		Changed = Layout;
		Changed.ColorAttachments[0].ResolveTarget.Format = EPixelFormat::RGBA16_FLOAT;
		EXPECT_FALSE(IsGraphicsPipelineCompatibleWithPass(Key, Changed));
		Color.RenderTarget.NumSamples = Layout.DepthStencilAttachment.NumSamples = 2;
		EXPECT_FALSE(IsGraphicsPipelineCompatibleWithPass(Key, Layout));
	}

	TEST(FRHICommandListTests, GraphicsInitializersCompareImmutableFixedStateIdentities)
	{
		FGraphicsPipelineStateInitializer First;
		FGraphicsPipelineStateInitializer Second;

		EXPECT_EQ(First.RasterizerState, Second.RasterizerState);
		EXPECT_EQ(First.MultisampleState, Second.MultisampleState);
		EXPECT_EQ(First.DepthStencilState, Second.DepthStencilState);
		EXPECT_EQ(First.BlendState, Second.BlendState);
		EXPECT_EQ(First, Second);
		EXPECT_EQ(First.RasterizerState->GetInitializer().PolygonMode, ERHIPolygonMode::Fill);
		EXPECT_EQ(First.RasterizerState->GetInitializer().CullMode, ERHICullMode::Back);
		EXPECT_EQ(First.RasterizerState->GetInitializer().FrontFace, ERHIFrontFace::Clockwise);
		EXPECT_FALSE(First.DepthStencilState->GetInitializer().bEnableTest);
		EXPECT_FALSE(First.DepthStencilState->GetInitializer().bEnableWrite);
		EXPECT_EQ(First.DepthStencilState->GetInitializer().CompareOp, ERHIDepthCompareOp::Less);
		EXPECT_FALSE(First.BlendState->GetInitializer()[0].bEnable);
		EXPECT_EQ(First.BlendState->GetInitializer()[0].ColorWriteMask,
			ERHIColorWriteMask::All);

		const FBlendStateInitializerRHI AlphaBlend{FRHIColorBlendState::StraightAlpha()};
		Second.BlendState = RHICreateBlendState(AlphaBlend);
		EXPECT_EQ(Second.BlendState, RHICreateBlendState(AlphaBlend));
		EXPECT_NE(First, Second);
		EXPECT_NE(First.BlendState->GetInitializer(), Second.BlendState->GetInitializer());
		EXPECT_TRUE(Second.BlendState->GetInitializer()[0].bEnable);
		EXPECT_EQ(Second.BlendState->GetInitializer()[0].SrcColorFactor,
			ERHIBlendFactor::SrcAlpha);
		EXPECT_EQ(Second.BlendState->GetInitializer()[0].DstColorFactor,
			ERHIBlendFactor::OneMinusSrcAlpha);
		EXPECT_EQ(Second.BlendState->GetInitializer()[0].SrcAlphaFactor,
			ERHIBlendFactor::One);
		EXPECT_EQ(Second.BlendState->GetInitializer()[0].DstAlphaFactor,
			ERHIBlendFactor::OneMinusSrcAlpha);
	}

	TEST(FRHICommandListTests, GraphicsPipelineInitializerRejectsUnsupportedState)
	{
		FTestGraphicsPipeline Pipeline;
		auto& Initializer = Pipeline.Initializer;
		auto& Attachment = Initializer.RenderTargetLayout.ColorAttachments[0].RenderTarget;
		Attachment.LoadAction = ERHIRenderTargetLoadAction::Clear;
		Attachment.StoreAction = ERHIRenderTargetStoreAction::Store;
		ASSERT_TRUE(Initializer.IsValid());

		{
			auto StateDesc = Initializer.RasterizerState->GetInitializer();
			StateDesc.CullMode = ERHICullMode::Count;
			Initializer.RasterizerState = Durin::RHICreateRasterizerState(StateDesc);
		}
		EXPECT_FALSE(Initializer.IsValid());
		Initializer.RasterizerState = Durin::RHICreateRasterizerState({.CullMode = ERHICullMode::None});
		{
			auto StateDesc = Initializer.BlendState->GetInitializer();
			StateDesc[0].SrcColorFactor = ERHIBlendFactor::Count;
			Initializer.BlendState = Durin::RHICreateBlendState(StateDesc);
		}
		EXPECT_FALSE(Initializer.IsValid());
		{
			auto StateDesc = Initializer.BlendState->GetInitializer();
			StateDesc[0].SrcColorFactor = ERHIBlendFactor::One;
			Initializer.BlendState = Durin::RHICreateBlendState(StateDesc);
		}
		Initializer.PrimitiveTopology =
			FGraphicsPipelineStateInitializer::EPrimitiveTopology::Count;
		EXPECT_FALSE(Initializer.IsValid());
	}

	TEST(FRHICommandListTests, PipelineKeysShareImmutableDescriptionsAcrossStatesAndThreads)
	{
		FTestGraphicsPipeline Pipeline(11, 12);
		auto& Initializer = Pipeline.Initializer;
		auto First = BuildGraphicsPipelineStateKey(Initializer, nullptr);
		ASSERT_TRUE(First);
		std::array<std::optional<FGraphicsPipelineStateKey>, 8> Copies;
		std::vector<std::thread> Threads;
		for (size_t Index = 0; Index < Copies.size(); ++Index)
			Threads.emplace_back([&, Index] {
				auto Key = BuildGraphicsPipelineStateKey(Initializer, nullptr);
				if (Key) Copies[Index] = std::move(*Key);
			});
		for (auto& Thread : Threads) Thread.join();
		for (const auto& Key : Copies)
		{
			ASSERT_TRUE(Key);
			EXPECT_EQ(*Key, *First);
			EXPECT_EQ(Key->VertexElements, First->VertexElements);
			EXPECT_EQ(Key->ColorBlendStates, First->ColorBlendStates);
		}
		Initializer.RasterizerState = Durin::RHICreateRasterizerState({.CullMode = ERHICullMode::None});
		auto DifferentState = BuildGraphicsPipelineStateKey(Initializer, nullptr);
		ASSERT_TRUE(DifferentState);
		EXPECT_NE(*DifferentState, *First);
		EXPECT_EQ(DifferentState->VertexElements, First->VertexElements);
		EXPECT_EQ(DifferentState->ColorBlendStates, First->ColorBlendStates);
		{
			auto StateDesc = Initializer.BlendState->GetInitializer();
			StateDesc[0].ColorWriteMask = ERHIColorWriteMask::Red;
			Initializer.BlendState = Durin::RHICreateBlendState(StateDesc);
		}
		auto DifferentBlend = BuildGraphicsPipelineStateKey(Initializer, nullptr);
		ASSERT_TRUE(DifferentBlend);
		EXPECT_NE(DifferentBlend->ColorBlendStates, First->ColorBlendStates);
		EXPECT_EQ(First->ColorBlendStates->front().ColorWriteMask, ERHIColorWriteMask::All);
	}

	TEST(FRHICommandListTests, GraphicsPipelineKeyCanonicalizesInactiveState)
	{
		FTestGraphicsPipeline Pipeline(11, 12);
		auto& First = Pipeline.Initializer;
		FGraphicsPipelineStateInitializer Second = First;
		auto& OtherAttachment = Second.RenderTargetLayout.ColorAttachments[0].RenderTarget;
		OtherAttachment.LoadAction = ERHIRenderTargetLoadAction::Load;
		OtherAttachment.StoreAction = ERHIRenderTargetStoreAction::DontCare;
		{
			auto StateDesc = Second.RasterizerState->GetInitializer();
			StateDesc.DepthBiasConstantFactor = 9.0f;
			Second.RasterizerState = Durin::RHICreateRasterizerState(StateDesc);
		}
		{
			auto StateDesc = Second.BlendState->GetInitializer();
			StateDesc[0].SrcColorFactor = ERHIBlendFactor::DstColor;
			StateDesc[1] = FRHIColorBlendState::StraightAlpha();
			Second.BlendState = Durin::RHICreateBlendState(StateDesc);
		}
		Second.RenderTargetLayout.ColorAttachments[1].RenderTarget.Format =
			EPixelFormat::BGRA8_UNORM;

		std::expected<FGraphicsPipelineStateKey, ERHIGraphicsPipelineError> FirstKey;
		std::expected<FGraphicsPipelineStateKey, ERHIGraphicsPipelineError> SecondKey;
		ASSERT_TRUE((FirstKey = BuildGraphicsPipelineStateKey(First, nullptr))) << ToString(FirstKey.error());
		ASSERT_TRUE((SecondKey = BuildGraphicsPipelineStateKey(Second, nullptr))) << ToString(SecondKey.error());
		EXPECT_EQ(*FirstKey, *SecondKey);
		EXPECT_EQ(FGraphicsPipelineStateKeyHasher{}(*FirstKey),
			FGraphicsPipelineStateKeyHasher{}(*SecondKey));

		{
			auto Different = First;
			Different.RenderTargetLayout.ColorAttachments[0].RenderTarget.Format = EPixelFormat::BGRA8_UNORM;
			const auto FormatKey = BuildGraphicsPipelineStateKey(Different, nullptr);
			ASSERT_TRUE(FormatKey);
			EXPECT_NE(*FirstKey, *FormatKey);
			Different = First;
			Different.MultisampleState.RasterSamples = 4;
			Different.RenderTargetLayout.ColorAttachments[0].RenderTarget.NumSamples = 4;
			const auto SampleKey = BuildGraphicsPipelineStateKey(Different, nullptr);
			ASSERT_TRUE(SampleKey);
			EXPECT_NE(*FirstKey, *SampleKey);
		}
		{
			auto StateDesc = Second.BlendState->GetInitializer();
			StateDesc[0].ColorWriteMask = ERHIColorWriteMask::Red;
			Second.BlendState = Durin::RHICreateBlendState(StateDesc);
		}
		ASSERT_TRUE((SecondKey = BuildGraphicsPipelineStateKey(Second, nullptr))) << ToString(SecondKey.error());
		EXPECT_NE(*FirstKey, *SecondKey);
	}

	TEST(FRHICommandListTests, PipelineKeysSeparateTargetsWithIdenticalCodeHashes)
	{
		FTestGraphicsPipeline Pipeline(91, 92);
		FTestShader MetalVertex(EShaderFrequency::Vertex, 91, MetalShaderTarget);
		FTestShader MetalFragment(EShaderFrequency::Fragment, 92, MetalShaderTarget);
		auto& Graphics = Pipeline.Initializer;
		auto VulkanKey = BuildGraphicsPipelineStateKey(Graphics, nullptr);
		ASSERT_TRUE(VulkanKey);
		Graphics.BoundShaders = {&MetalVertex, &MetalFragment};
		auto MetalKey = BuildGraphicsPipelineStateKey(Graphics, nullptr);
		ASSERT_TRUE(MetalKey);
		EXPECT_NE(*VulkanKey, *MetalKey);
		EXPECT_NE(FGraphicsPipelineStateKeyHasher{}(*VulkanKey),
			FGraphicsPipelineStateKeyHasher{}(*MetalKey));
		Graphics.BoundShaders = {Pipeline.Vertex.GetReference(), &MetalFragment};
		auto Mixed = BuildGraphicsPipelineStateKey(Graphics, nullptr);
		ASSERT_FALSE(Mixed);
		EXPECT_EQ(Mixed.error(), ERHIGraphicsPipelineError::ShaderTargetMismatch);

		auto VulkanCompute = MakeRefCount<FTestShader>(EShaderFrequency::Compute, 93);
		auto MetalCompute = MakeRefCount<FTestShader>(EShaderFrequency::Compute, 93,
			MetalShaderTarget);
		FComputePipelineStateInitializer Compute;
		Compute.ComputeShader = VulkanCompute;
		auto VulkanComputeKey = BuildComputePipelineStateKey(Compute, nullptr);
		ASSERT_TRUE(VulkanComputeKey);
		Compute.ComputeShader = MetalCompute;
		auto MetalComputeKey = BuildComputePipelineStateKey(Compute, nullptr);
		ASSERT_TRUE(MetalComputeKey);
		EXPECT_NE(*VulkanComputeKey, *MetalComputeKey);
		EXPECT_NE(FComputePipelineStateKeyHasher{}(*VulkanComputeKey),
			FComputePipelineStateKeyHasher{}(*MetalComputeKey));
	}

	TEST(FRHICommandListTests, PipelineShaderMembershipIncludesArtifactEntryAndTargetIdentity)
	{
		for (const auto Frequency : {EShaderFrequency::Vertex, EShaderFrequency::Fragment})
		{
			auto Code = std::make_shared<FShaderCode>();
			Code->Frequency = Frequency;
			Code->CodeHash = {50, 1};
			Code->ShaderIdentity = {10, 20};
			Code->BinaryEntryPoint = "mainA";
			FTestShader Shader(FRHIShaderCreateDesc{Code});
			FGraphicsPipelineStateKey Key;
			Key.VertexShaderHash = Key.FragmentShaderHash = Code->CodeHash;
			Key.VertexShaderIdentity = Key.FragmentShaderIdentity = Code->ShaderIdentity;
			Key.VertexEntryPoint = Key.FragmentEntryPoint = "mainA";
			ASSERT_TRUE(MatchesPipelineShaderIdentity(Shader, Key));
			auto Changed = Key;
			Changed.VertexShaderIdentity = Changed.FragmentShaderIdentity = {30, 40};
			EXPECT_FALSE(MatchesPipelineShaderIdentity(Shader, Changed));
			Changed = Key; Changed.VertexEntryPoint = Changed.FragmentEntryPoint = "mainB";
			EXPECT_FALSE(MatchesPipelineShaderIdentity(Shader, Changed));
			Changed = Key; Changed.Target.SettingsDigest.HashLow ^= 1;
			EXPECT_FALSE(MatchesPipelineShaderIdentity(Shader, Changed));
			Changed = Key; Changed.CodeFormat = EShaderCodeFormat::MslSource;
			EXPECT_FALSE(MatchesPipelineShaderIdentity(Shader, Changed));
		}
		auto Code = std::make_shared<FShaderCode>();
		Code->Frequency = EShaderFrequency::Compute;
		Code->CodeHash = {50, 1};
		Code->ShaderIdentity = {10, 20};
		Code->BinaryEntryPoint = "mainA";
		Code->ComputeThreadGroupSize = {8, 1, 1};
		FTestShader Shader(FRHIShaderCreateDesc{Code});
		FComputePipelineStateKey Key;
		Key.ComputeShaderHash = Code->CodeHash; Key.ShaderIdentity = Code->ShaderIdentity;
		Key.EntryPoint = "mainA"; Key.ComputeThreadGroupSize = Code->ComputeThreadGroupSize;
		ASSERT_TRUE(MatchesPipelineShaderIdentity(Shader, Key));
		auto Changed = Key; Changed.ShaderIdentity.HashHigh ^= 1;
		EXPECT_FALSE(MatchesPipelineShaderIdentity(Shader, Changed));
		Changed = Key; Changed.EntryPoint = "mainB";
		EXPECT_FALSE(MatchesPipelineShaderIdentity(Shader, Changed));
		Changed = Key; Changed.ComputeThreadGroupSize = {16, 1, 1};
		EXPECT_FALSE(MatchesPipelineShaderIdentity(Shader, Changed));
		Changed = Key; Changed.Target.SettingsDigest.HashLow ^= 1;
		EXPECT_FALSE(MatchesPipelineShaderIdentity(Shader, Changed));
	}

	TEST(FRHICommandListTests, GraphicsPipelineKeyCanonicalizesDynamicDepthBias)
	{
		FTestGraphicsPipeline Pipeline(13, 14);
		auto& Positive = Pipeline.Initializer;
		auto& Attachment = Positive.RenderTargetLayout.ColorAttachments[0].RenderTarget;
		{
			auto StateDesc = Positive.RasterizerState->GetInitializer();
			StateDesc.bEnableDepthBias = true;
			StateDesc.DepthBiasConstantFactor = 0.0f;
			StateDesc.DepthBiasClamp = 0.0f;
			StateDesc.DepthBiasSlopeFactor = 0.0f;
			Positive.RasterizerState = Durin::RHICreateRasterizerState(StateDesc);
		}
		FGraphicsPipelineStateInitializer Negative = Positive;
		{
			auto StateDesc = Negative.RasterizerState->GetInitializer();
			StateDesc.DepthBiasConstantFactor = -0.0f;
			StateDesc.DepthBiasClamp = -0.0f;
			StateDesc.DepthBiasSlopeFactor = -0.0f;
			Negative.RasterizerState = Durin::RHICreateRasterizerState(StateDesc);
		}

		std::expected<FGraphicsPipelineStateKey, ERHIGraphicsPipelineError> PositiveKey;
		std::expected<FGraphicsPipelineStateKey, ERHIGraphicsPipelineError> NegativeKey;
		ASSERT_TRUE((PositiveKey = BuildGraphicsPipelineStateKey(Positive, nullptr))) << ToString(PositiveKey.error());
		ASSERT_TRUE((NegativeKey = BuildGraphicsPipelineStateKey(Negative, nullptr))) << ToString(NegativeKey.error());
		EXPECT_TRUE(Positive.IsValid());
		EXPECT_TRUE(Negative.IsValid());
		EXPECT_EQ(*PositiveKey, *NegativeKey);
		EXPECT_EQ(FGraphicsPipelineStateKeyHasher{}(*PositiveKey),
			FGraphicsPipelineStateKeyHasher{}(*NegativeKey));

		{
			auto StateDesc = Negative.RasterizerState->GetInitializer();
			StateDesc.DepthBiasSlopeFactor = -1.0f;
			Negative.RasterizerState = Durin::RHICreateRasterizerState(StateDesc);
		}
		ASSERT_TRUE((NegativeKey = BuildGraphicsPipelineStateKey(Negative, nullptr))) << ToString(NegativeKey.error());
		EXPECT_EQ(*PositiveKey, *NegativeKey);
		EXPECT_EQ(FGraphicsPipelineStateKeyHasher{}(*PositiveKey),
			FGraphicsPipelineStateKeyHasher{}(*NegativeKey));
	}

	TEST(FRHICommandListTests, GraphicsPipelineKeyValidatesVertexStreamRates)
	{
		FTestShader VertexShader(EShaderFrequency::Vertex, 21);
		FTestShader FragmentShader(EShaderFrequency::Fragment, 22);
		FVertexDeclarationElementList Elements{};
		Elements[0] = FVertexElement(0, 0, EVertexElementType::Float3, 0, 24,
			FRHIVertexElementIdentity::EInputRate::Vertex);
		Elements[1] = FVertexElement(0, 12, EVertexElementType::Float3, 1, 24,
			FRHIVertexElementIdentity::EInputRate::Instance);
		FTestVertexDeclaration VertexDeclaration(std::move(Elements));
		FGraphicsPipelineStateInitializer Initializer;
		Initializer.BoundShaders = {&VertexShader, &FragmentShader};
		Initializer.VertexDeclaration = &VertexDeclaration;
		Initializer.RenderTargetLayout.NumColorRenderTargets = 1;
		auto& Attachment = Initializer.RenderTargetLayout.ColorAttachments[0].RenderTarget;
		Attachment.Format = EPixelFormat::RGBA8_UNORM;
		std::expected<FGraphicsPipelineStateKey, ERHIGraphicsPipelineError> Key;
		ASSERT_FALSE((Key = BuildGraphicsPipelineStateKey(Initializer, nullptr)));
		EXPECT_FALSE(Initializer.IsValid());
		EXPECT_EQ(Key.error(), ERHIGraphicsPipelineError::InconsistentVertexStream);
	}
} // namespace Durin::RHICommandListTest
