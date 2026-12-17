#include "NativeTaskEnvironment.h"
#include "Async/AsyncFileHandle.h"
#include "Threading/QueuedThreadPool.h"
#include <gtest/gtest.h>
#include "Backend/RHICreation.h"

#include "RHIPipelineCreation.h"
#include "PipelineStateCache.h"
#include "Backend/RHIPipelineStateCacheBackend.h"
#include "PipelineCompileQueue.h"
#include "RHICapabilities.h"
#include "RHICommandList.h"
#include "CoreGlobals.h"
#include "HAL/PlatformLTS.h"
#include "Tasks/Task.h"
#include "Tasks/TaskScheduler.h"

namespace Durin
{
	class FRHIPipelineCreationTests : public testing::Test
	{
	protected:
		auto SetUp() -> void override
		{
			Workers.emplace(Testing::FTaskEnvironmentOptions{.Workers = 1});
		}
		std::optional<Testing::FScopedTaskEnvironment> Workers;
		auto TearDown() -> void override
		{
			Workers.reset();
			RHIFlushDeferredResources();
		}
		static auto Capabilities() -> FRHICapabilities
		{
			FRHICapabilities Result;
			Result.MaxComputeWorkGroupCount = {65535, 65535, 65535};
			return Result;
		}
		static auto Backend(std::function<FComputePipelineStateRHIRef(
			const FRHIComputePipelineCreationInputs&, const FComputePipelineStateKey&)> Create)
			-> FRHIPipelineCompileBackend
		{
			return {
				.FindGraphics = [](const auto&) -> FGraphicsPipelineStateRHIRef { return {}; },
				.FindCompute = [](const auto&) -> FComputePipelineStateRHIRef { return {}; },
				.CreateGraphics = [](const auto&, const auto&) -> FGraphicsPipelineStateRHIRef { return {}; },
				.CreateCompute = std::move(Create),
			};
		}
	};

	TEST_F(FRHIPipelineCreationTests, CompilationWaitSharesReadyResult)
	{
		std::promise<void> Release;
		auto Released = Release.get_future().share();
		FPipelineCompileQueue Owner(Capabilities(), Backend([&](const auto&, const auto&) -> FComputePipelineStateRHIRef {
			Released.wait();
			return MakeRefCount<FRHIComputePipelineState>();
		}));
		auto Shader = MakeRefCount<FRHIShader>(FRHIShaderDesc(EShaderFrequency::Compute, {}));
		FComputePipelineStateInitializer Initializer;
		Initializer.ComputeShader = Shader;
		auto Request = Owner.RequestCompute(Initializer, "shared outcome");
		auto Peer = Owner.RequestCompute(Initializer, "same compilation");
		EXPECT_EQ(Request, Peer);
		EXPECT_EQ(Request.GetStateObservation(), Peer.GetStateObservation());
		const auto Gate = FRHIPipelineStateCacheBackend::GetDispatchPrerequisite(Request);
		EXPECT_FALSE(Gate.IsCompleted());
		EXPECT_EQ(Gate.GetTaskId(), FRHIPipelineStateCacheBackend::GetDispatchPrerequisite(Peer).GetTaskId());
		auto Waiting = std::async(std::launch::async, [&] {
			return Peer.Wait();
		});
		Release.set_value();
		EXPECT_EQ(Waiting.get(), ERHIPipelineState::Ready);
		EXPECT_TRUE(Gate.Wait(5.0));
		EXPECT_FALSE(FRHIPipelineStateCacheBackend::GetDispatchPrerequisite(Peer).IsValid());
		EXPECT_TRUE(FRHIPipelineStateCacheBackend::GetComputePipeline(Peer));
		// Joining after publication must return the same result immediately.
		EXPECT_EQ(Request.Wait(), ERHIPipelineState::Ready);
		Owner.Shutdown();
	}

	TEST_F(FRHIPipelineCreationTests, ConcurrentCompilationWaitAndPublicationCannotLoseCompletion)
	{
		for (int Iteration = 0; Iteration < 32; ++Iteration)
		{
			std::promise<void> Start;
			auto Gate = Start.get_future().share();
			FPipelineCompileQueue Owner(Capabilities(), Backend([&](const auto&, const auto&) {
				Gate.wait();
				return MakeRefCount<FRHIComputePipelineState>();
			}));
			auto Shader = MakeRefCount<FRHIShader>(FRHIShaderDesc(EShaderFrequency::Compute, {}));
			FComputePipelineStateInitializer Initializer;
			Initializer.ComputeShader = Shader;
			auto Request = Owner.RequestCompute(Initializer, "wake race");
			auto Waiter = std::async(std::launch::async, [&] {
				Gate.wait();
				return Request.Wait();
			});
			Start.set_value();
			EXPECT_EQ(Waiter.get(), ERHIPipelineState::Ready);
			Owner.Shutdown();
		}
	}

	TEST_F(FRHIPipelineCreationTests, DroppedHandlesKeepSharedCompletionPendingUntilCompilationFinishes)
	{
		std::promise<void> Entered, Release;
		auto Released = Release.get_future().share();
		std::atomic<bool> Retired = false;
		FPipelineCompileQueue Owner(Capabilities(), Backend([&](const auto&, const auto&) {
			struct FRetire { std::atomic<bool>& Flag; ~FRetire() { Flag = true; } } Capture{Retired};
			Entered.set_value(); Released.wait();
			return MakeRefCount<FRHIComputePipelineState>();
		}));
		auto Shader = MakeRefCount<FRHIShader>(FRHIShaderDesc(EShaderFrequency::Compute, {}));
		FComputePipelineStateInitializer Initializer; Initializer.ComputeShader = Shader;
		auto Request = Owner.RequestCompute(Initializer, "dropped observer");
		ASSERT_TRUE(Request.IsValid());
		Entered.get_future().wait();
		auto Signal = Request.GetStateObservation();
		Request = {};
		EXPECT_EQ(Signal.GetState(), ERHIPipelineState::Pending);
		auto Replacement = Owner.RequestCompute(Initializer, "reattach to shared compilation");
		EXPECT_EQ(Replacement.GetStateObservation(), Signal);
		Replacement = {};
		EXPECT_FALSE(Retired.load());
		Release.set_value(); Owner.Shutdown();
		EXPECT_NE(Signal.GetState(), ERHIPipelineState::Pending);
		EXPECT_TRUE(Retired.load());
	}

	TEST_F(FRHIPipelineCreationTests, PriorityBoostReordersQueuedSharedWorkWithoutPreemptingActiveCompile)
	{
		std::promise<void> Release, Started;
		auto Released = Release.get_future().share();
		auto Running = Started.get_future();
		std::vector<std::string> Order;
		FPipelineCompileQueue Queue(Capabilities(), Backend([&](const auto& Input, const auto&) {
			Order.push_back(Input.DebugName);
			if (Input.DebugName == "active") { Started.set_value(); Released.wait(); }
			return MakeRefCount<FRHIComputePipelineState>();
		}));
		auto Shader = MakeRefCount<FRHIShader>(FRHIShaderDesc(EShaderFrequency::Compute, {}));
		auto Request = [&](uint32 Size, std::string_view Name) {
			FComputePipelineStateInitializer Input; Input.ComputeShader = Shader;
			Input.PipelineLayout.PushConstantRanges.push_back({EShaderStageFlags::Compute, 0, Size});
			return Queue.RequestCompute(Input, Name);
		};
		auto Active = Request(4, "active");
		EXPECT_EQ(Running.wait_for(std::chrono::seconds(5)), std::future_status::ready);
		auto Medium = Request(8, "medium");
		auto First = Request(12, "first urgent");
		auto Peer = Request(12, "shared observer");
		auto Second = Request(16, "second urgent");
		Peer.BoostPriority(EPSOPrecachePriority::Highest);
		Peer.BoostPriority(EPSOPrecachePriority::Low);
		Second.BoostPriority(EPSOPrecachePriority::Highest);
		EXPECT_EQ(First.GetPriority(), EPSOPrecachePriority::Highest);
		EXPECT_EQ(First, Peer);
		Peer = {};
		Release.set_value();
		EXPECT_EQ(Active.Wait(), ERHIPipelineState::Ready); EXPECT_EQ(First.Wait(), ERHIPipelineState::Ready); EXPECT_EQ(Second.Wait(), ERHIPipelineState::Ready); EXPECT_EQ(Medium.Wait(), ERHIPipelineState::Ready);
		Queue.Shutdown();
		EXPECT_EQ(Order, (std::vector<std::string>{"active", "first urgent", "second urgent", "medium"}));
		EXPECT_EQ(Queue.GetStatistics().NativeRequests, 4u);
	}

	TEST_F(FRHIPipelineCreationTests, CacheSharesPendingCompilationAcrossPrecacheAndDraw)
	{
		auto Shader = MakeRefCount<FRHIShader>(FRHIShaderDesc(EShaderFrequency::Compute, {}));
		FComputePipelineStateInitializer Initializer;
		Initializer.ComputeShader = Shader;
		Initializer.PipelineLayout.PushConstantRanges.push_back({EShaderStageFlags::Compute, 0, 4});
		std::promise<void> Release;
		auto Released = Release.get_future().share();
		std::atomic<uint32> Calls = 0;
		FRHIPipelineStateCache Owner(Capabilities(), Backend([&](const auto&, const auto&) {
			++Calls;
			Released.wait();
			return MakeRefCount<FRHIComputePipelineState>();
		}));
		auto& Cache = Owner;
		auto Caps = Capabilities();
		auto Key = BuildComputePipelineStateKey(Initializer, &Caps);
		ASSERT_TRUE(Key);
		auto First = Cache.GetCompute(Initializer, "precache", EPSOPrecachePriority::Low);
		if (First) EXPECT_EQ(First->GetPriority(), EPSOPrecachePriority::Low);
		auto Second = FRHIPipelineStateCacheBackend::GetComputeValidated(Cache, Initializer, "draw", *Key);
		EXPECT_TRUE(First);
		EXPECT_TRUE(Second);
		if (First && Second)
		{
			EXPECT_EQ(First, Second);
			EXPECT_EQ(Second->GetPriority(), EPSOPrecachePriority::Medium);
			EXPECT_EQ(First->GetState(), ERHIPipelineState::Pending);
			EXPECT_EQ(First->GetPipelineLayout()->PushConstantRanges.size(), 1u);
			EXPECT_FALSE(First->GetRHIPipeline());
			EXPECT_EQ(Owner.GetStatistics().UnfinishedRequests, 1u);
			First = {};
			EXPECT_EQ(Second->GetState(), ERHIPipelineState::Pending);
		}
		Release.set_value();
		if (Second) EXPECT_EQ(Second->Wait(), ERHIPipelineState::Ready);
		EXPECT_EQ(Calls, 1u);
	}


	TEST_F(FRHIPipelineCreationTests, CacheSharesReadyIdentityAndPreservesCompilationOutcomeOnClose)
	{
		auto Shader = MakeRefCount<FRHIShader>(FRHIShaderDesc(EShaderFrequency::Compute, {}));
		FComputePipelineStateInitializer Initializer;
		Initializer.ComputeShader = Shader;
		Initializer.PipelineLayout.BindingLayouts.emplace_back().BindingLayouts.emplace_back(
			EShaderStageFlags::Compute, 0, ERHIBindingType::UniformBuffer);
		std::atomic<uint32> Calls = 0;
		FRHIPipelineStateCache Cache(Capabilities(), Backend([&](const auto&, const auto&) -> FComputePipelineStateRHIRef {
			++Calls;
			return MakeRefCount<FRHIComputePipelineState>();
		}));
		auto First = Cache.GetCompute(Initializer, "first");
		ASSERT_TRUE(First);
		ASSERT_EQ(First->Wait(), ERHIPipelineState::Ready);
		EXPECT_TRUE(First->GetRHIPipeline());

		auto& Slot = Initializer.PipelineLayout.BindingLayouts[0].BindingLayouts[0].Slot;
		Slot = 1;
		auto Other = Cache.GetCompute(Initializer, "different binding");
		ASSERT_TRUE(Other);
		EXPECT_NE(First, Other);
		EXPECT_EQ(Other->Wait(), ERHIPipelineState::Ready);
		Slot = 0;
		EXPECT_EQ(Cache.GetCompute(Initializer, "same binding"), First);
		EXPECT_EQ(Calls, 2u);

		const auto Outcome = First->GetStateObservation();
		Cache.Shutdown();
		EXPECT_EQ(First->GetState(), ERHIPipelineState::Ready);
		EXPECT_FALSE(Cache.GetCompute(Initializer, "closed"));
		First.reset();
		EXPECT_EQ(Outcome.GetState(), ERHIPipelineState::Ready);
	}

	TEST_F(FRHIPipelineCreationTests, MetadataLeasesTrackLiveBytesAndOutliveTracker)
	{
		std::shared_ptr<void> Lease;
		{
			FRHIPipelineMetadataTracker Metadata;
			Lease = Metadata.Reserve(128);
			auto Second = Metadata.Reserve(32);
			EXPECT_EQ(Metadata.GetUsedBytes(), 160u);
			Second.reset();
			EXPECT_EQ(Metadata.GetUsedBytes(), 128u);
		}
		Lease.reset();
	}

	TEST_F(FRHIPipelineCreationTests, ColdWorkerAdmissionStaysOnCallerAndDoesNotNestCompilation)
	{
		std::promise<void> Release;
		auto Released = Release.get_future().share();
		Tasks::FTask Parent;
		std::atomic<bool> AdmissionOnParent = false;
		auto Callbacks = Backend([&](const auto&, const auto&) {
			Released.wait();
			return MakeRefCount<FRHIComputePipelineState>();
		});
		Callbacks.FindCompute = [&](const auto&) -> FComputePipelineStateRHIRef {
			AdmissionOnParent = !Parent.IsAwaitable();
			return {};
		};
		FRHIPipelineStateCache Owner(Capabilities(), std::move(Callbacks));
		auto Shader = MakeRefCount<FRHIShader>(FRHIShaderDesc(EShaderFrequency::Compute, {}));
		FComputePipelineStateInitializer Initializer;
		Initializer.ComputeShader = Shader;
		FComputePipelineStateRef Result;
		Parent.Launch("cold worker admission", [&] {
			Result = Owner.GetCompute(Initializer, "cold PSO");
			if (Result)
			{
				EXPECT_EQ(Result->GetState(), ERHIPipelineState::Pending);
				EXPECT_EQ(Result->Wait(), ERHIPipelineState::Pending);
			}
		});
		// Poll without retracting the parent onto the calling thread.
		const auto Deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
		while (!Parent.IsCompleted() && std::chrono::steady_clock::now() < Deadline) std::this_thread::yield();
		EXPECT_TRUE(Parent.IsCompleted());
		EXPECT_TRUE(AdmissionOnParent.load());
		Release.set_value();
		ASSERT_TRUE(Parent.Wait(5));
		ASSERT_TRUE(Result);
		EXPECT_EQ(Result->Wait(), ERHIPipelineState::Ready);
	}

	TEST_F(FRHIPipelineCreationTests, QueueAdmitsTaskAndFileWorkers)
	{
		FPipelineCompileQueue Owner(Capabilities(), Backend([](const auto&, const auto&) {
			return MakeRefCount<FRHIComputePipelineState>();
		}));
		auto Shader = MakeRefCount<FRHIShader>(FRHIShaderDesc(EShaderFrequency::Compute, {}));
		FComputePipelineStateInitializer Initializer;
		Initializer.ComputeShader = Shader;
		auto RequestCompute = [&] { return Owner.RequestCompute(Initializer, "task PSO"); };
		auto Worker = Tasks::Launch("direct queue admission", RequestCompute);
		ASSERT_TRUE(Worker.Wait(5));
		EXPECT_EQ(Worker.GetResult().Wait(), ERHIPipelineState::Ready);
		std::packaged_task<decltype(RequestCompute())()> FileWork(RequestCompute);
		auto FileResult = FileWork.get_future();
		ASSERT_TRUE(GetAsyncFileIOThreadPool().Enqueue("direct file worker admission",
			[Work = std::move(FileWork)]() mutable { Work(); }));
		ASSERT_EQ(FileResult.wait_for(std::chrono::seconds(5)), std::future_status::ready);
		EXPECT_EQ(FileResult.get().Wait(), ERHIPipelineState::Ready);
	}

	TEST_F(FRHIPipelineCreationTests, ConcurrentWorkerAdmissionsShareCompilationAndCacheClose)
	{
		Workers.emplace(Testing::FTaskEnvironmentOptions{.Workers = 4});
		std::promise<void> Release;
		auto Released = Release.get_future().share();
		std::atomic<uint32> Calls = 0;
		FRHIPipelineStateCache Owner(Capabilities(), Backend([&](const auto&, const auto&) {
			++Calls;
			Released.wait();
			return MakeRefCount<FRHIComputePipelineState>();
		}));
		auto Shader = MakeRefCount<FRHIShader>(FRHIShaderDesc(EShaderFrequency::Compute, {}));
		FComputePipelineStateInitializer Initializer;
		Initializer.ComputeShader = Shader;
		using TResult = FComputePipelineStateRef;
		std::vector<Tasks::TTask<TResult>> Admissions;
		for (uint32 Index = 0; Index < 8; ++Index)
			Admissions.push_back(Tasks::Launch("concurrent PSO admission", [&] { return Owner.GetCompute(Initializer, "shared PSO"); }));
		std::vector<FComputePipelineStateRef> Pipelines;
		for (const auto& Task : Admissions)
		{
			const bool Completed = Task.Wait(5);
			EXPECT_TRUE(Completed);
			if (Completed && Task.GetResult()) Pipelines.push_back(Task.GetResult());
		}
		Release.set_value();
		ASSERT_EQ(Pipelines.size(), Admissions.size());
		for (const auto& Pipeline : Pipelines)
		{
			EXPECT_EQ(Pipeline, Pipelines.front());
			EXPECT_EQ(Pipeline->Wait(), ERHIPipelineState::Ready);
		}
		EXPECT_EQ(Calls.load(), 1u);
		auto ConcurrentStop = std::async(std::launch::async, [&] { Owner.Shutdown(); });
		Owner.Shutdown();
		ConcurrentStop.get();
		EXPECT_FALSE(Owner.GetCompute(Initializer, "closed"));
		EXPECT_EQ(Pipelines.front()->GetState(), ERHIPipelineState::Ready);
		Pipelines.clear();
	}

	TEST_F(FRHIPipelineCreationTests, CacheRejectsInvalidDescriptions)
	{
		std::atomic<uint32> Calls = 0;
		FRHIPipelineStateCache Owner(Capabilities(), Backend([&](const auto&, const auto&) {
			++Calls;
			return MakeRefCount<FRHIComputePipelineState>();
		}));
		FComputePipelineStateInitializer Initializer;
		EXPECT_FALSE(Owner.GetCompute(Initializer, "invalid"));
		FGraphicsPipelineStateInitializer GraphicsInitializer;
		EXPECT_FALSE(Owner.GetGraphics(GraphicsInitializer, "invalid graphics"));
		EXPECT_EQ(Calls, 0u);
		EXPECT_EQ(Owner.GetStatistics().UnfinishedRequests, 0u);
	}

	TEST_F(FRHIPipelineCreationTests, IndependentRecordingCanLookUpPendingIdentityWithoutJoiningCompilation)
	{
		std::promise<void> Release;
		auto Released = Release.get_future().share();
		std::atomic<uint32> Calls = 0;
		FRHIPipelineStateCache Owner(Capabilities(), Backend([&](const auto&, const auto&) {
			++Calls;
			Released.wait();
			return MakeRefCount<FRHIComputePipelineState>();
		}));
		auto Shader = MakeRefCount<FRHIShader>(FRHIShaderDesc(EShaderFrequency::Compute, {}));
		FComputePipelineStateInitializer Initializer;
		Initializer.ComputeShader = Shader;
		auto Required = Owner.GetCompute(Initializer, "required before recording");
		auto Recording = Tasks::Launch("pending identity lookup", [&] {
			return Owner.GetCompute(Initializer, "recording lookup");
		});
		EXPECT_EQ(Recording.GetResult(), Required);
		if (Required) EXPECT_EQ(Required->GetState(), ERHIPipelineState::Pending);
		Release.set_value();
		ASSERT_TRUE(Required);
		EXPECT_EQ(Required->Wait(), ERHIPipelineState::Ready);
		EXPECT_EQ(Calls, 1u);
	}

	TEST_F(FRHIPipelineCreationTests, ValidatedCacheEntryPreservesAdmissionGates)
	{
		std::atomic<uint32> Calls = 0;
		auto Caps = Capabilities();
		FRHIPipelineStateCache Owner(Caps, Backend([&](const auto&, const auto&) {
			++Calls;
			return MakeRefCount<FRHIComputePipelineState>();
		}));
		auto Shader = MakeRefCount<FRHIShader>(FRHIShaderDesc(EShaderFrequency::Compute, {}));
		FComputePipelineStateInitializer Initializer;
		Initializer.ComputeShader = Shader;
		auto Key = BuildComputePipelineStateKey(Initializer, &Caps);
		ASSERT_TRUE(Key);
		auto LargeName = FRHIPipelineStateCacheBackend::GetComputeValidated(Owner, Initializer,
			std::string(1024 * 1024, 'x'), *Key);
		ASSERT_TRUE(LargeName);
		EXPECT_EQ(LargeName->Wait(), ERHIPipelineState::Ready);
		auto Task = Tasks::Launch("validated cache identity lookup", [&] {
			return FRHIPipelineStateCacheBackend::GetComputeValidated(Owner, Initializer, "cpu leaf", *Key);
		});
		EXPECT_EQ(Task.GetResult(), LargeName);
		Owner.Shutdown();
		EXPECT_FALSE(FRHIPipelineStateCacheBackend::GetComputeValidated(Owner, Initializer,
			"closed", *Key));
		EXPECT_EQ(Calls, 1u);
		EXPECT_EQ(Owner.GetStatistics().UnfinishedRequests, 0u);
	}

	TEST_F(FRHIPipelineCreationTests, SharesStateAndOwnsInputsAfterCallerDropsItsHandle)
	{
		auto Shader = MakeRefCount<FRHIShader>(FRHIShaderDesc(EShaderFrequency::Compute, {}));
		const auto* ShaderAddress = Shader.GetReference();
		FComputePipelineStateInitializer Initializer;
		Initializer.ComputeShader = Shader;
		Initializer.PipelineLayout.BindingLayouts.emplace_back().BindingLayouts.emplace_back(
			EShaderStageFlags::Compute, 3, ERHIBindingType::UniformBuffer);
		std::string Name = "owned name";
		std::promise<void> Entered, Release;
		auto EnteredFuture = Entered.get_future();
		auto Released = Release.get_future().share();
		std::atomic<uint32> Calls = 0;
		FPipelineCompileQueue Owner(Capabilities(), Backend([&](const auto& Inputs, const auto& Key) {
			++Calls;
			Entered.set_value();
			Released.wait();
			EXPECT_EQ(Inputs.DebugName, "owned name");
			EXPECT_EQ(Inputs.Initializer.ComputeShader, ShaderAddress);
			EXPECT_GT(ShaderAddress->GetRefCount(), 0u);
			EXPECT_EQ(Inputs.Initializer.PipelineLayout.BindingLayouts[0].BindingLayouts[0].Slot, 3u);
			EXPECT_EQ(Key.PipelineLayout->BindingLayouts[0].BindingLayouts[0].Slot, 3u);
			return MakeRefCount<FRHIComputePipelineState>();
		}));
		auto First = Owner.RequestCompute(Initializer, Name);
		EXPECT_EQ(EnteredFuture.wait_for(std::chrono::seconds(5)), std::future_status::ready);
		const auto Pending = Owner.GetStatistics();
		EXPECT_GT(Pending.UnfinishedDescriptionBytes, 0u);
		auto Second = Owner.RequestCompute(Initializer, "different diagnostic name");
		EXPECT_EQ(Owner.GetStatistics().UnfinishedRequests, 1u);
		EXPECT_EQ(Owner.GetStatistics().UnfinishedDescriptionBytes, Pending.UnfinishedDescriptionBytes);
		Initializer.PipelineLayout.BindingLayouts.clear();
		Initializer.ComputeShader = nullptr;
		Shader = nullptr;
		Name.assign("modified");
		EXPECT_EQ(First, Second);
		First = {};
		EXPECT_EQ(Second.GetState(), ERHIPipelineState::Pending);
		Release.set_value();
		EXPECT_EQ(Second.Wait(), ERHIPipelineState::Ready);
		EXPECT_TRUE(FRHIPipelineStateCacheBackend::GetComputePipeline(Second));
		EXPECT_EQ(Calls, 1u);
		EXPECT_EQ(Owner.GetStatistics().SharedPendingHits, 1u);
		Owner.Shutdown();
		EXPECT_EQ(Owner.GetStatistics().UnfinishedRequests, 0u);
		EXPECT_EQ(Owner.GetStatistics().UnfinishedDescriptionBytes, 0u);
		EXPECT_EQ(Second.GetState(), ERHIPipelineState::Ready);
	}

	TEST_F(FRHIPipelineCreationTests, CompiledInputsReleaseAccountingWhileSharedHandlesRetainLayout)
	{
		auto Shader = MakeRefCount<FRHIShader>(FRHIShaderDesc(EShaderFrequency::Compute, {}));
		FComputePipelineStateInitializer Initializer;
		Initializer.ComputeShader = Shader;
		FRHIPipelineMetadataTracker Budget;
		std::promise<void> Release;
		auto Released = Release.get_future().share();
		auto Callbacks = Backend([&](const auto&, const auto&) {
			Released.wait();
			return MakeRefCount<FRHIComputePipelineState>();
		});
		Callbacks.ReserveMetadata = [&](uint64 Bytes) { return Budget.Reserve(Bytes); };
		FPipelineCompileQueue Owner(Capabilities(), std::move(Callbacks));
		auto Request = Owner.RequestCompute(Initializer, "tracked inputs");
		EXPECT_TRUE(Request.IsValid());
		const auto PendingBytes = Budget.GetUsedBytes();
		auto Layout = Request.GetPipelineLayout();
		Release.set_value();
		EXPECT_EQ(Request.Wait(), ERHIPipelineState::Ready);
		Owner.Shutdown();
		EXPECT_LT(Budget.GetUsedBytes(), PendingBytes);
		EXPECT_GT(Budget.GetUsedBytes(), 0u);
		Request = {};
		EXPECT_EQ(Budget.GetUsedBytes(), 0u);
		ASSERT_TRUE(Layout);
		EXPECT_TRUE(Layout->BindingLayouts.empty());
	}

	TEST_F(FRHIPipelineCreationTests, MixedBatchPreservesReadyResultsAndRejectsInvalidDescriptions)
	{
		auto Shader = MakeRefCount<FRHIShader>(FRHIShaderDesc(EShaderFrequency::Compute, {}));
		FPipelineCompileQueue Owner(Capabilities(), Backend([&](const auto& Inputs, const auto&) -> FComputePipelineStateRHIRef {
										(void)Inputs;
										return MakeRefCount<FRHIComputePipelineState>();
									}));
		std::vector<FRHIComputePipelineBatchItem> Items(3);
		for (uint32 Index = 0; Index < Items.size(); ++Index)
		{
			Items[Index].Initializer.ComputeShader = Shader;
			Items[Index].Initializer.PipelineLayout.BindingLayouts.emplace_back().BindingLayouts.emplace_back(
				EShaderStageFlags::Compute, Index, ERHIBindingType::UniformBuffer);
		}
		Items[2].Initializer.ComputeShader = nullptr;
		auto Batch = Owner.RequestComputeBatch(Items);
		ASSERT_EQ(Batch.Items.size(), 3u);
		EXPECT_EQ(Batch.Items[0].Wait(), ERHIPipelineState::Ready);
		EXPECT_EQ(Batch.Items[1].Wait(), ERHIPipelineState::Ready);
		EXPECT_FALSE(Batch.Items[2]);
		EXPECT_EQ(Owner.RequestCompute(Items[1].Initializer, "retry").Wait(), ERHIPipelineState::Ready);
		Items.resize(257);
		EXPECT_EQ(Owner.RequestComputeBatch(Items).Items.size(), 257u);
		EXPECT_EQ(Owner.RequestCompute(Items[0].Initializer, std::string(1024 * 1024, 'x')).Wait(), ERHIPipelineState::Ready);
	}

	TEST_F(FRHIPipelineCreationTests, CloseSettlesQueuedWorkAndJoinsActiveCompilationBeforeRetirement)
	{
		auto Shader = MakeRefCount<FRHIShader>(FRHIShaderDesc(EShaderFrequency::Compute, {}));
		FComputePipelineStateInitializer Initializer;
		Initializer.ComputeShader = Shader;
		std::promise<void> Entered, Release;
		auto EnteredFuture = Entered.get_future();
		auto Released = Release.get_future().share();
		std::atomic<bool> Exited = false;
		FPipelineCompilation Request;
		{
			FPipelineCompileQueue Owner(Capabilities(), Backend([&](const auto&, const auto&) {
				Entered.set_value();
				Released.wait();
				Exited = true;
				return MakeRefCount<FRHIComputePipelineState>();
			}));
			Request = Owner.RequestCompute(Initializer, "close in flight");
			EXPECT_EQ(EnteredFuture.wait_for(std::chrono::seconds(5)), std::future_status::ready);
			Initializer.PipelineLayout.PushConstantRanges.push_back({EShaderStageFlags::Compute, 0, 4});
			auto Queued = Owner.RequestCompute(Initializer, "never started");
			const auto QueuedGate = FRHIPipelineStateCacheBackend::GetDispatchPrerequisite(Queued);
			const auto ActiveGate = FRHIPipelineStateCacheBackend::GetDispatchPrerequisite(Request);
			auto QueuedWait = std::async(std::launch::async, [&] {
				return Queued.Wait();
			});
			auto ConcurrentStop = std::async(std::launch::async, [&] { Owner.Shutdown(); });
			const auto Deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
			while ((!Owner.IsClosed() || Queued.GetState() == ERHIPipelineState::Pending)
				&& std::chrono::steady_clock::now() < Deadline) std::this_thread::yield();
			EXPECT_TRUE(Owner.IsClosed());
			EXPECT_EQ(Request.GetState(), ERHIPipelineState::Pending);
			EXPECT_FALSE(Exited.load());
			// Queued work can settle immediately; the active compile must retire first.
			EXPECT_EQ(Queued.GetState(), ERHIPipelineState::Canceled);
			EXPECT_EQ(Queued.Wait(), ERHIPipelineState::Canceled);
			EXPECT_TRUE(QueuedGate.Wait(5.0));
			EXPECT_FALSE(ActiveGate.IsCompleted());
			Release.set_value();
			Owner.Shutdown();
			EXPECT_TRUE(ActiveGate.IsCompleted());
			ConcurrentStop.get();
			EXPECT_EQ(QueuedWait.get(), ERHIPipelineState::Canceled);
			EXPECT_TRUE(Exited.load());
			EXPECT_FALSE(Owner.RequestCompute(Initializer, "closed"));
		}
		EXPECT_EQ(Request.GetState(), ERHIPipelineState::Canceled);
	}
}

TEST(RHICreationTerminalTests, ExitsWithoutCoreOrTeardown)
{
	EXPECT_EXIT(Durin::RHITerminateOnOutOfMemory("startup texture", -2), testing::ExitedWithCode(EXIT_FAILURE), "startup texture: out of memory.*native=-2");
}

TEST(RHICreationTerminalTests, ReturnedFatalFailureUsesProcessTerminatePolicy)
{
	EXPECT_EXIT(([] {
					std::set_terminate([] { std::_Exit(42); });
					Durin::RHITerminateOnFailure("pipeline creation", "device lost", -4);
				})(),
				testing::ExitedWithCode(42), "pipeline creation: device lost.*native=-4");
}

namespace Durin
{
    TEST_F(FRHIPipelineCreationTests, OutcomeMetadataSurvivesSharedStateAndNativeResourceRetirement)
    {
        std::atomic<uint32> Destroyed = 0;
        class FObservedPipeline final : public FRHIComputePipelineState
        {
            std::atomic<uint32>& Destroyed;
        public:
            explicit FObservedPipeline(std::atomic<uint32>& InDestroyed) : Destroyed(InDestroyed) {}
            ~FObservedPipeline() override { ++Destroyed; }
        };
        FRHIPipelineStateObservation Outcome;
        {
            FPipelineCompileQueue Owner(Capabilities(), Backend([&](const auto&, const auto&) -> FComputePipelineStateRHIRef {
                return MakeRefCount<FObservedPipeline>(Destroyed);
            }));
            auto Shader = MakeRefCount<FRHIShader>(FRHIShaderDesc(EShaderFrequency::Compute, {}));
            FComputePipelineStateInitializer Initializer; Initializer.ComputeShader = Shader;
            auto Request = Owner.RequestCompute(Initializer, "outcome lifetime");
            ASSERT_TRUE(Request.IsValid()); Outcome = Request.GetStateObservation();
            ASSERT_EQ(Request.Wait(), ERHIPipelineState::Ready);
            EXPECT_EQ(Outcome.GetState(), ERHIPipelineState::Ready);
            Request = {};
            Owner.Shutdown();
        }
        RHIFlushDeferredResources();
        EXPECT_EQ(Destroyed.load(), 1u);
        EXPECT_EQ(Outcome.GetState(), ERHIPipelineState::Ready);
    }
}
