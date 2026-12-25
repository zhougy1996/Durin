#include "TestComputePipeline.h"
#include "NativeTaskEnvironment.h"
#include "Async/AsyncFileHandle.h"
#include "Threading/QueuedThreadPool.h"
#include <gtest/gtest.h>
#include "Backend/RHICreation.h"

#include "RHIPipelineCreation.h"
#include "PipelineStateCache.h"
#include "Backend/RHIPipelineStateCacheBackend.h"
#include "RHICapabilities.h"
#include "RHICommandList.h"
#include "CoreGlobals.h"
#include "HAL/PlatformLTS.h"
#include "Tasks/Task.h"
#include "Tasks/TaskScheduler.h"

namespace Durin
{
	// Keep workers available for concurrent admissions while a compile is blocked.
	class FRHIPipelineCreationTests : public Testing::TTaskTest<4>
	{
	protected:
		auto TearDown() -> void override { RHIFlushDeferredResources(); }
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
		FRHIPipelineStateCache Owner(Capabilities(), Backend([&](const auto&, const auto&) -> FComputePipelineStateRHIRef {
			Released.wait();
			return MakeRefCount<FRHIComputePipelineState>();
		}));
		FTestComputePipeline Compute;
		auto Request = Owner.GetCompute(Compute.Initializer, "shared outcome");
		auto Peer = Owner.GetCompute(Compute.Initializer, "same compilation");
		EXPECT_EQ(Request, Peer);
		EXPECT_EQ(Request->GetStateObservation(), Peer->GetStateObservation());
		const auto Gate = FRHIPipelineStateCacheBackend::GetDispatchPrerequisite(*Request);
		EXPECT_FALSE(Gate.IsCompleted());
		EXPECT_EQ(Gate.GetTaskId(), FRHIPipelineStateCacheBackend::GetDispatchPrerequisite(*Peer).GetTaskId());
		auto Waiting = std::async(std::launch::async, [&] {
			return Peer->Wait();
		});
		Release.set_value();
		EXPECT_EQ(Waiting.get(), ERHIPipelineState::Ready);
		EXPECT_TRUE(Gate.Wait(5.0));
		EXPECT_FALSE(FRHIPipelineStateCacheBackend::GetDispatchPrerequisite(*Peer).IsValid());
		EXPECT_TRUE(Peer->GetRHIPipeline());
		// Joining after publication must return the same result immediately.
		EXPECT_EQ(Request->Wait(), ERHIPipelineState::Ready);
		Owner.Shutdown();
	}

	TEST_F(FRHIPipelineCreationTests, ConcurrentCompilationWaitAndPublicationCannotLoseCompletion)
	{
		for (int Iteration = 0; Iteration < 32; ++Iteration)
		{
			std::promise<void> Start;
			auto Gate = Start.get_future().share();
			FRHIPipelineStateCache Owner(Capabilities(), Backend([&](const auto&, const auto&) {
				Gate.wait();
				return MakeRefCount<FRHIComputePipelineState>();
			}));
			FTestComputePipeline Compute;
			auto Request = Owner.GetCompute(Compute.Initializer, "wake race");
			auto Waiter = std::async(std::launch::async, [&] {
				Gate.wait();
				return Request->Wait();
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
		FRHIPipelineStateCache Owner(Capabilities(), Backend([&](const auto&, const auto&) {
			struct FRetire { std::atomic<bool>& Flag; ~FRetire() { Flag = true; } } Capture{Retired};
			Entered.set_value(); Released.wait();
			return MakeRefCount<FRHIComputePipelineState>();
		}));
		FTestComputePipeline Compute;
		auto Request = Owner.GetCompute(Compute.Initializer, "dropped observer");
		ASSERT_TRUE(Request);
		Entered.get_future().wait();
		auto Signal = Request->GetStateObservation();
		Request = {};
		EXPECT_EQ(Signal.GetState(), ERHIPipelineState::Pending);
		auto Replacement = Owner.GetCompute(Compute.Initializer, "reattach to shared compilation", EPSOPrecachePriority::Highest);
		EXPECT_EQ(Owner.GetStatistics().SharedPendingHits, 1u);
		EXPECT_EQ(Replacement->GetPriority(), EPSOPrecachePriority::Highest);
		EXPECT_EQ(Replacement->GetStateObservation(), Signal);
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
		FRHIPipelineStateCache Queue(Capabilities(), Backend([&](const auto& Input, const auto&) {
			Order.push_back(Input.DebugName);
			if (Input.DebugName == "active") { Started.set_value(); Released.wait(); }
			return MakeRefCount<FRHIComputePipelineState>();
		}));
		auto Shader = MakeRefCount<FRHIShader>(FRHIShaderDesc(EShaderFrequency::Compute, {}));
		auto Request = [&](uint32 Size, std::string_view Name) {
			FComputePipelineStateInitializer Input; Input.ComputeShader = Shader;
			Input.PipelineLayout.PushConstantRanges.push_back({EShaderStageFlags::Compute, 0, Size});
			return Queue.GetCompute(Input, Name);
		};
		auto Active = Request(4, "active");
		EXPECT_EQ(Running.wait_for(std::chrono::seconds(5)), std::future_status::ready);
		auto Medium = Request(8, "medium");
		auto First = Request(12, "first urgent");
		auto Peer = Request(12, "shared observer");
		auto Second = Request(16, "second urgent");
		Second->BoostPriority(EPSOPrecachePriority::Highest);
		Peer->BoostPriority(EPSOPrecachePriority::Highest);
		Peer->BoostPriority(EPSOPrecachePriority::Low);
		// A later admission must not bypass earlier, promoted work at the same priority.
		FComputePipelineStateInitializer Later;
		Later.ComputeShader = Shader;
		Later.PipelineLayout.PushConstantRanges.push_back({EShaderStageFlags::Compute, 0, 20});
		auto Last = Queue.GetCompute(Later, "later urgent", EPSOPrecachePriority::Highest);
		EXPECT_EQ(First->GetPriority(), EPSOPrecachePriority::Highest);
		EXPECT_EQ(First, Peer);
		Peer = {};
		Release.set_value();
		EXPECT_EQ(Active->Wait(), ERHIPipelineState::Ready); EXPECT_EQ(First->Wait(), ERHIPipelineState::Ready); EXPECT_EQ(Second->Wait(), ERHIPipelineState::Ready); EXPECT_EQ(Medium->Wait(), ERHIPipelineState::Ready);
		EXPECT_EQ(Last->Wait(), ERHIPipelineState::Ready);
		Queue.Shutdown();
		EXPECT_EQ(Order, (std::vector<std::string>{"active", "first urgent", "second urgent", "later urgent", "medium"}));
		EXPECT_EQ(Queue.GetStatistics().NativeRequests, 5u);
	}

	TEST_F(FRHIPipelineCreationTests, CacheSharesPendingCompilationAcrossPrecacheAndDraw)
	{
		FTestComputePipeline Compute;
		Compute.Initializer.PipelineLayout.PushConstantRanges.push_back({EShaderStageFlags::Compute, 0, 4});
		std::promise<void> Release;
		auto Released = Release.get_future().share();
		std::atomic<uint32> Calls = 0;
		FRHIPipelineStateCache Owner(Capabilities(), Backend([&](const auto&, const auto&) {
			++Calls;
			Released.wait();
			return MakeRefCount<FRHIComputePipelineState>();
		}));
		auto First = Owner.GetCompute(Compute.Initializer, "precache", EPSOPrecachePriority::Low);
		if (First) EXPECT_EQ(First->GetPriority(), EPSOPrecachePriority::Low);
		auto Second = Owner.GetCompute(Compute.Initializer, "draw");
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
		FTestComputePipeline Compute;
		Compute.Initializer.PipelineLayout.BindingLayouts.emplace_back().BindingLayouts.emplace_back(
			EShaderStageFlags::Compute, 0, ERHIBindingType::UniformBuffer);
		std::atomic<uint32> Calls = 0;
		FRHIPipelineStateCache Cache(Capabilities(), Backend([&](const auto&, const auto&) -> FComputePipelineStateRHIRef {
			++Calls;
			return MakeRefCount<FRHIComputePipelineState>();
		}));
		auto First = Cache.GetCompute(Compute.Initializer, "first");
		ASSERT_TRUE(First);
		ASSERT_EQ(First->Wait(), ERHIPipelineState::Ready);
		EXPECT_TRUE(First->GetRHIPipeline());

		auto& Slot = Compute.Initializer.PipelineLayout.BindingLayouts[0].BindingLayouts[0].Slot;
		Slot = 1;
		auto Other = Cache.GetCompute(Compute.Initializer, "different binding");
		ASSERT_TRUE(Other);
		EXPECT_NE(First, Other);
		EXPECT_EQ(Other->Wait(), ERHIPipelineState::Ready);
		Slot = 0;
		EXPECT_EQ(Cache.GetCompute(Compute.Initializer, "same binding"), First);
		EXPECT_EQ(Calls, 2u);

		const auto Outcome = First->GetStateObservation();
		Cache.Shutdown();
		EXPECT_EQ(First->GetState(), ERHIPipelineState::Ready);
		EXPECT_FALSE(Cache.GetCompute(Compute.Initializer, "closed"));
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
		FTestComputePipeline Compute;
		FComputePipelineStateRef Result;
		Parent.Launch("cold worker admission", [&] {
			Result = Owner.GetCompute(Compute.Initializer, "cold PSO");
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

	TEST_F(FRHIPipelineCreationTests, CacheAdmitsTaskAndFileWorkers)
	{
		FRHIPipelineStateCache Owner(Capabilities(), Backend([](const auto&, const auto&) {
			return MakeRefCount<FRHIComputePipelineState>();
		}));
		FTestComputePipeline Compute;
		auto RequestCompute = [&] { return Owner.GetCompute(Compute.Initializer, "task PSO"); };
		auto Worker = Tasks::Launch("cache admission", RequestCompute);
		ASSERT_TRUE(Worker.Wait(5));
		EXPECT_EQ(Worker.GetResult()->Wait(), ERHIPipelineState::Ready);
		std::packaged_task<decltype(RequestCompute())()> FileWork(RequestCompute);
		auto FileResult = FileWork.get_future();
		ASSERT_TRUE(GetAsyncFileIOThreadPool().Enqueue("direct file worker admission",
			[Work = std::move(FileWork)]() mutable { Work(); }));
		ASSERT_EQ(FileResult.wait_for(std::chrono::seconds(5)), std::future_status::ready);
		EXPECT_EQ(FileResult.get()->Wait(), ERHIPipelineState::Ready);
	}

	TEST_F(FRHIPipelineCreationTests, ConcurrentWorkerAdmissionsShareCompilationAndCacheClose)
	{
		std::promise<void> Release;
		auto Released = Release.get_future().share();
		std::atomic<uint32> Calls = 0;
		FRHIPipelineStateCache Owner(Capabilities(), Backend([&](const auto&, const auto&) {
			++Calls;
			Released.wait();
			return MakeRefCount<FRHIComputePipelineState>();
		}));
		FTestComputePipeline Compute;
		using TResult = FComputePipelineStateRef;
		std::vector<Tasks::TTask<TResult>> Admissions;
		for (uint32 Index = 0; Index < 8; ++Index)
			Admissions.push_back(Tasks::Launch("concurrent PSO admission", [&] { return Owner.GetCompute(Compute.Initializer, "shared PSO"); }));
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
		EXPECT_FALSE(Owner.GetCompute(Compute.Initializer, "closed"));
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
		FTestComputePipeline Compute;
		auto Required = Owner.GetCompute(Compute.Initializer, "required before recording");
		auto Recording = Tasks::Launch("pending identity lookup", [&] {
			return Owner.GetCompute(Compute.Initializer, "recording lookup");
		});
		EXPECT_EQ(Recording.GetResult(), Required);
		if (Required) EXPECT_EQ(Required->GetState(), ERHIPipelineState::Pending);
		Release.set_value();
		ASSERT_TRUE(Required);
		EXPECT_EQ(Required->Wait(), ERHIPipelineState::Ready);
		EXPECT_EQ(Calls, 1u);
	}

	TEST_F(FRHIPipelineCreationTests, CacheEntryPreservesAdmissionGates)
	{
		std::atomic<uint32> Calls = 0;
		auto Caps = Capabilities();
		FRHIPipelineStateCache Owner(Caps, Backend([&](const auto&, const auto&) {
			++Calls;
			return MakeRefCount<FRHIComputePipelineState>();
		}));
		FTestComputePipeline Compute;
		auto LargeName = Owner.GetCompute(Compute.Initializer,
			std::string(1024 * 1024, 'x'));
		ASSERT_TRUE(LargeName);
		EXPECT_EQ(LargeName->Wait(), ERHIPipelineState::Ready);
		auto Task = Tasks::Launch("cache identity lookup", [&] {
			return Owner.GetCompute(Compute.Initializer, "cpu leaf");
		});
		EXPECT_EQ(Task.GetResult(), LargeName);
		Owner.Shutdown();
		EXPECT_FALSE(Owner.GetCompute(Compute.Initializer,
			"closed"));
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
		FRHIPipelineStateCache Owner(Capabilities(), Backend([&](const auto& Inputs, const auto& Key) {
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
		auto First = Owner.GetCompute(Initializer, Name);
		EXPECT_EQ(EnteredFuture.wait_for(std::chrono::seconds(5)), std::future_status::ready);
		const auto Pending = Owner.GetStatistics();
		EXPECT_GT(Pending.UnfinishedDescriptionBytes, 0u);
		auto Second = Owner.GetCompute(Initializer, "different diagnostic name");
		EXPECT_EQ(Owner.GetStatistics().UnfinishedRequests, 1u);
		EXPECT_EQ(Owner.GetStatistics().UnfinishedDescriptionBytes, Pending.UnfinishedDescriptionBytes);
		Initializer.PipelineLayout.BindingLayouts.clear();
		Initializer.ComputeShader = nullptr;
		Shader = nullptr;
		Name.assign("modified");
		EXPECT_EQ(First, Second);
		First = {};
		EXPECT_EQ(Second->GetState(), ERHIPipelineState::Pending);
		Release.set_value();
		EXPECT_EQ(Second->Wait(), ERHIPipelineState::Ready);
		EXPECT_TRUE(Second->GetRHIPipeline());
		EXPECT_EQ(Calls, 1u);
		EXPECT_EQ(Owner.GetStatistics().NativeRequests, 1u);
		Owner.Shutdown();
		EXPECT_EQ(Owner.GetStatistics().UnfinishedRequests, 0u);
		EXPECT_EQ(Owner.GetStatistics().UnfinishedDescriptionBytes, 0u);
		EXPECT_EQ(Second->GetState(), ERHIPipelineState::Ready);
	}

	TEST_F(FRHIPipelineCreationTests, CompiledInputsReleaseAccountingWhileSharedHandlesRetainLayout)
	{
		FTestComputePipeline Compute;
		FRHIPipelineMetadataTracker Budget;
		std::promise<void> Release;
		auto Released = Release.get_future().share();
		auto Callbacks = Backend([&](const auto&, const auto&) {
			Released.wait();
			return MakeRefCount<FRHIComputePipelineState>();
		});
		Callbacks.ReserveMetadata = [&](uint64 Bytes) { return Budget.Reserve(Bytes); };
		FRHIPipelineStateCache Owner(Capabilities(), std::move(Callbacks));
		auto Request = Owner.GetCompute(Compute.Initializer, "tracked inputs");
		EXPECT_TRUE(Request);
		const auto PendingBytes = Budget.GetUsedBytes();
		auto Layout = Request->GetPipelineLayout();
		Release.set_value();
		EXPECT_EQ(Request->Wait(), ERHIPipelineState::Ready);
		Owner.Shutdown();
		EXPECT_LT(Budget.GetUsedBytes(), PendingBytes);
		EXPECT_GT(Budget.GetUsedBytes(), 0u);
		Request = {};
		EXPECT_EQ(Budget.GetUsedBytes(), 0u);
		ASSERT_TRUE(Layout);
		EXPECT_TRUE(Layout->BindingLayouts.empty());
	}

	TEST_F(FRHIPipelineCreationTests, ColdRequestsPruneExpiredEntriesAndPreserveSharedPendingWork)
	{
		FRHIPipelineMetadataTracker Budget;
		std::promise<void> Release;
		auto Gate = Release.get_future().share();
		auto Callbacks = Backend([&](const auto&, const auto&) {
			Gate.wait();
			return MakeRefCount<FRHIComputePipelineState>();
		});
		Callbacks.ReserveMetadata = [&](uint64 Bytes) { return Budget.Reserve(Bytes); };
		Callbacks.FindCompute = [](const FComputePipelineStateKey& Key) -> FComputePipelineStateRHIRef {
			if (!Key.ComputeShaderHash.HashLow) return {};
			return MakeRefCount<FRHIComputePipelineState>();
		};
		FRHIPipelineStateCache Cache(Capabilities(), std::move(Callbacks));
		FTestComputePipeline Compute;
		auto Pending = Cache.GetCompute(Compute.Initializer, "precache", EPSOPrecachePriority::Low);
		auto Outcome = Pending->GetStateObservation();
		Pending.reset();
		uint64 Peak = 0;
		bool Reclaimed = false;
		for (uint32 Index = 1; Index <= 512; ++Index)
		{
			FXxHash128 Hash{};
			Hash.HashLow = Index;
			auto Shader = MakeRefCount<FRHIShader>(FRHIShaderDesc(EShaderFrequency::Compute, Hash));
			auto Ready = Cache.GetCompute({.ComputeShader = Shader}, "cold");
			EXPECT_TRUE(Ready && Ready->GetState() == ERHIPipelineState::Ready);
			const auto Bytes = Budget.GetUsedBytes();
			Reclaimed |= Bytes < Peak;
			Peak = std::max(Peak, Bytes);
		}
		auto Draw = Cache.GetCompute(Compute.Initializer, "draw", EPSOPrecachePriority::Highest);
		Release.set_value();
		ASSERT_TRUE(Draw);
		EXPECT_TRUE(Reclaimed);
		EXPECT_EQ(Draw->GetStateObservation(), Outcome);
		EXPECT_EQ(Draw->GetPriority(), EPSOPrecachePriority::Highest);
		EXPECT_EQ(Draw->Wait(), ERHIPipelineState::Ready);
		EXPECT_EQ(Cache.GetStatistics().NativeRequests, 1u);
		EXPECT_FALSE(Cache.GetCompute({}, "invalid"));
		Cache.Shutdown();
		Draw.reset();
		EXPECT_EQ(Budget.GetUsedBytes(), 0u);
	}

	TEST_F(FRHIPipelineCreationTests, CloseSettlesQueuedWorkAndJoinsActiveCompilationBeforeRetirement)
	{
		FTestComputePipeline Compute;
		std::promise<void> Entered, Release;
		auto EnteredFuture = Entered.get_future();
		auto Released = Release.get_future().share();
		std::atomic<bool> Exited = false;
		FComputePipelineStateRef Request;
		{
			FRHIPipelineStateCache Owner(Capabilities(), Backend([&](const auto&, const auto&) {
				Entered.set_value();
				Released.wait();
				Exited = true;
				return MakeRefCount<FRHIComputePipelineState>();
			}));
			Request = Owner.GetCompute(Compute.Initializer, "close in flight");
			EXPECT_EQ(EnteredFuture.wait_for(std::chrono::seconds(5)), std::future_status::ready);
			Compute.Initializer.PipelineLayout.PushConstantRanges.push_back({EShaderStageFlags::Compute, 0, 4});
			auto Queued = Owner.GetCompute(Compute.Initializer, "never started");
			const auto QueuedGate = FRHIPipelineStateCacheBackend::GetDispatchPrerequisite(*Queued);
			const auto ActiveGate = FRHIPipelineStateCacheBackend::GetDispatchPrerequisite(*Request);
			auto QueuedWait = std::async(std::launch::async, [&] {
				return Queued->Wait();
			});
			auto ConcurrentStop = std::async(std::launch::async, [&] { Owner.Shutdown(); });
			const auto Deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
			while (Queued->GetState() == ERHIPipelineState::Pending
				&& std::chrono::steady_clock::now() < Deadline) std::this_thread::yield();
			EXPECT_FALSE(Owner.GetCompute(Compute.Initializer, "closing"));
			EXPECT_EQ(Request->GetState(), ERHIPipelineState::Pending);
			EXPECT_FALSE(Exited.load());
			// Queued work can settle immediately; the active compile must retire first.
			EXPECT_EQ(Queued->GetState(), ERHIPipelineState::Canceled);
			EXPECT_EQ(Queued->Wait(), ERHIPipelineState::Canceled);
			EXPECT_TRUE(QueuedGate.Wait(5.0));
			EXPECT_FALSE(ActiveGate.IsCompleted());
			Release.set_value();
			Owner.Shutdown();
			EXPECT_TRUE(ActiveGate.IsCompleted());
			ConcurrentStop.get();
			EXPECT_EQ(QueuedWait.get(), ERHIPipelineState::Canceled);
			EXPECT_TRUE(Exited.load());
			EXPECT_FALSE(Owner.GetCompute(Compute.Initializer, "closed"));
		}
		EXPECT_EQ(Request->GetState(), ERHIPipelineState::Canceled);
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
            FRHIPipelineStateCache Owner(Capabilities(), Backend([&](const auto&, const auto&) -> FComputePipelineStateRHIRef {
                return MakeRefCount<FObservedPipeline>(Destroyed);
            }));
            FTestComputePipeline Compute;
            auto Request = Owner.GetCompute(Compute.Initializer, "outcome lifetime");
            ASSERT_TRUE(Request); Outcome = Request->GetStateObservation();
            ASSERT_EQ(Request->Wait(), ERHIPipelineState::Ready);
            EXPECT_EQ(Outcome.GetState(), ERHIPipelineState::Ready);
            Request = {};
            Owner.Shutdown();
        }
        RHIFlushDeferredResources();
        EXPECT_EQ(Destroyed.load(), 1u);
        EXPECT_EQ(Outcome.GetState(), ERHIPipelineState::Ready);
    }
}
