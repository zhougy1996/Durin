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
		auto Request = Owner.PrecacheCompute(Compute.Initializer, "dropped observer");
		ASSERT_TRUE(Request);
		Entered.get_future().wait();
		auto Signal = Request.Observation;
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

	TEST_F(FRHIPipelineCreationTests, InvalidPriorityCannotEnterAQueueOrSeedHistory)
	{
		FTestComputePipeline Compute;
		FRHIPipelineStateCache Owner(Capabilities(), Backend([](const auto&, const auto&) {
			return MakeRefCount<FRHIComputePipelineState>();
		}));
		EXPECT_FALSE(Owner.PrecacheCompute(Compute.Initializer, "invalid", EPSOPrecachePriority::NotSet));
		EXPECT_FALSE(Owner.GetCompute(Compute.Initializer, "invalid", static_cast<EPSOPrecachePriority>(255)));
		const auto Stats = Owner.GetStatistics();
		EXPECT_EQ(Stats.ComputePrecacheRecords, 0u);
		EXPECT_EQ(Stats.ComputeRuntimeEntries, 0u);
		EXPECT_EQ(Stats.NativeRequests, 0u);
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
		const auto SecondOutcome = Second->GetStateObservation();
		Second = {};
		Peer->BoostPriority(EPSOPrecachePriority::Highest);
		Peer->BoostPriority(EPSOPrecachePriority::Low);
		// A later admission must not bypass earlier, promoted work at the same priority.
		FComputePipelineStateInitializer Later;
		Later.ComputeShader = Shader;
		Later.PipelineLayout.PushConstantRanges.push_back({EShaderStageFlags::Compute, 0, 20});
		auto Last = Queue.GetCompute(Later, "later urgent", EPSOPrecachePriority::Highest);
		// Reattaching at medium priority must retain the queued promotion and FIFO position.
		Second = Request(16, "reattached observer");
		EXPECT_EQ(Second->GetStateObservation(), SecondOutcome);
		EXPECT_EQ(Second->GetPriority(), EPSOPrecachePriority::Highest);
		EXPECT_EQ(Queue.GetStatistics().NativeRequests, 1u);
		EXPECT_EQ(First->GetPriority(), EPSOPrecachePriority::Highest);
		EXPECT_EQ(First, Peer);
		Peer = {};
		Release.set_value();
		EXPECT_EQ(Active->Wait(), ERHIPipelineState::Ready); EXPECT_EQ(First->Wait(), ERHIPipelineState::Ready); EXPECT_EQ(Second->Wait(), ERHIPipelineState::Ready); EXPECT_EQ(Medium->Wait(), ERHIPipelineState::Ready);
		EXPECT_EQ(Last->Wait(), ERHIPipelineState::Ready);
		Queue.Shutdown();
		EXPECT_EQ(Order, (std::vector<std::string>{"active", "second urgent", "first urgent", "later urgent", "medium"}));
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
		auto First = Owner.PrecacheCompute(Compute.Initializer, "precache", EPSOPrecachePriority::Low);
		auto Second = Owner.GetCompute(Compute.Initializer, "draw");
		EXPECT_TRUE(First);
		EXPECT_TRUE(Second);
		if (First && Second)
		{
			EXPECT_EQ(First.Observation, Second->GetStateObservation());
			EXPECT_EQ(Owner.GetPrecacheStatus(First.RequestID)->FirstUse, EPSOPrecacheFirstUse::TooLate);
			EXPECT_EQ(Second->GetPriority(), EPSOPrecachePriority::Medium);
			EXPECT_EQ(First.GetState(), ERHIPipelineState::Pending);
			EXPECT_EQ(Second->GetPipelineLayout()->PushConstantRanges.size(), 1u);
			EXPECT_FALSE(Second->GetRHIPipeline());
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

	TEST_F(FRHIPipelineCreationTests, RuntimePromotesPreviousHitsAndRetiresColdStatesWithoutCreatingPrecacheHistory)
	{
		FTestComputePipeline Compute;
		FRHIPipelineStateCache Cache(Capabilities(), Backend([](const auto&, const auto&) {
			return MakeRefCount<FRHIComputePipelineState>();
		}));
		auto Draw = Cache.GetCompute(Compute.Initializer, "runtime only");
		ASSERT_TRUE(Draw);
		ASSERT_EQ(Draw->Wait(), ERHIPipelineState::Ready);
		std::weak_ptr<FComputePipelineState> First = Draw;
		Draw.reset();
		Cache.BeginFrame();
		ASSERT_FALSE(First.expired());
		EXPECT_EQ(Cache.GetCompute(Compute.Initializer, "promote"), First.lock());
		Cache.BeginFrame();
		EXPECT_FALSE(First.expired());
		Cache.BeginFrame();
		EXPECT_TRUE(First.expired());
		EXPECT_EQ(Cache.GetStatistics().NativeRequests, 1u);
		auto Request = Cache.PrecacheCompute(Compute.Initializer, "first warmup");
		ASSERT_TRUE(Request);
		EXPECT_EQ(Request.Wait(), ERHIPipelineState::Ready);
		EXPECT_EQ(Cache.GetPrecacheStatus(Request.RequestID)->FirstUse, EPSOPrecacheFirstUse::Unused);
		EXPECT_EQ(Cache.GetStatistics().NativeRequests, 2u);
	}

	TEST_F(FRHIPipelineCreationTests, RetainedRequestsReleaseIndependentlyAndRejectStaleDeviceAndKind)
	{
		FTestComputePipeline Compute;
		const auto Create = [](const auto&, const auto&) { return MakeRefCount<FRHIComputePipelineState>(); };
		FRHIPipelineStateCache Cache(Capabilities(), Backend(Create));
		const auto Retain = [&] {
			return Cache.PrecacheCompute(Compute.Initializer, "retain", EPSOPrecachePriority::Medium, EPSOPrecacheRetention::Retained);
		};
		const auto First = Retain();
		ASSERT_TRUE(First);
		ASSERT_EQ(First.Wait(), ERHIPipelineState::Ready);
		const auto Other = Retain();
		EXPECT_EQ(First.RequestID, Other.RequestID);
		EXPECT_EQ(Cache.GetPrecacheStatus(First.RequestID)->RetainCount, 2u);
		EXPECT_TRUE(Cache.ReleasePrecachedPSO(First.RequestID));
		EXPECT_EQ(Cache.GetPrecacheStatus(Other.RequestID)->RetainCount, 1u);
		auto WrongKind = First.RequestID;
		WrongKind.Type = FPSOPrecacheRequestID::EType::Graphics;
		EXPECT_FALSE(Cache.GetPrecacheStatus(WrongKind));
		EXPECT_FALSE(Cache.ReleasePrecachedPSO(WrongKind));
		EXPECT_FALSE(Cache.BoostPrecachePriority(WrongKind, EPSOPrecachePriority::Highest));
		EXPECT_TRUE(Cache.ReleasePrecachedPSO(Other.RequestID));
		const auto Reacquired = Retain();
		Cache.BeginFrame();
		auto Runtime = Cache.GetCompute(Compute.Initializer, "first use");
		ASSERT_TRUE(Runtime);
		EXPECT_EQ(Runtime->GetStateObservation(), First.Observation);
		EXPECT_EQ(Cache.GetPrecacheStatus(First.RequestID)->FirstUse, EPSOPrecacheFirstUse::Ready);
		EXPECT_TRUE(Cache.ReleasePrecachedPSO(Reacquired.RequestID));
		Cache.BeginFrame();
		Cache.BeginFrame();
		EXPECT_TRUE(Runtime->GetRHIPipeline());
		auto Again = Cache.GetCompute(Compute.Initializer, "after cleanup");
		ASSERT_TRUE(Again);
		EXPECT_EQ(Again->Wait(), ERHIPipelineState::Ready);
		EXPECT_NE(Again->GetRHIPipeline(), Runtime->GetRHIPipeline());
		EXPECT_EQ(Cache.GetStatistics().NativeRequests, 2u);
		EXPECT_EQ(Cache.PrecacheCompute(Compute.Initializer, "history").Observation, First.Observation);
		EXPECT_EQ(Cache.GetPrecacheStatus(First.RequestID)->RetainCount, 0u);
		Cache.Shutdown();
		EXPECT_FALSE(Cache.GetPrecacheStatus(First.RequestID));
		FRHIPipelineStateCache NewDevice(Capabilities(), Backend(Create));
		auto Fresh = NewDevice.PrecacheCompute(Compute.Initializer, "fresh", EPSOPrecachePriority::Low, EPSOPrecacheRetention::Retained);
		ASSERT_TRUE(Fresh);
		EXPECT_NE(Fresh.RequestID, First.RequestID);
		EXPECT_FALSE(NewDevice.ReleasePrecachedPSO(First.RequestID));
		EXPECT_FALSE(NewDevice.GetPrecacheStatus(First.RequestID));
		EXPECT_FALSE(NewDevice.BoostPrecachePriority(First.RequestID, EPSOPrecachePriority::Highest));
		EXPECT_TRUE(NewDevice.ReleasePrecachedPSO(Fresh.RequestID));
		EXPECT_EQ(First.GetState(), ERHIPipelineState::Ready);
	}

	TEST_F(FRHIPipelineCreationTests, FirstUseDropsOnlyAutomaticRetentionAndNeverTurnsHistoryIntoARuntimeHit)
	{
		FTestComputePipeline Compute;
		FRHIPipelineStateCache Cache(Capabilities(), Backend([](const auto&, const auto&) {
			return MakeRefCount<FRHIComputePipelineState>();
		}));
		const auto Warm = Cache.PrecacheCompute(Compute.Initializer, "until used",
			EPSOPrecachePriority::Low, EPSOPrecacheRetention::UntilFirstUse);
		ASSERT_TRUE(Warm);
		EXPECT_FALSE(Warm.RequiresRelease());
		ASSERT_EQ(Warm.Wait(), ERHIPipelineState::Ready);
		Cache.BeginFrame();
		EXPECT_TRUE(Cache.GetPrecacheStatus(Warm.RequestID)->bUntilFirstUse);
		const auto Lease = Cache.PrecacheCompute(Compute.Initializer, "explicit",
			EPSOPrecachePriority::Medium, EPSOPrecacheRetention::Retained);
		EXPECT_TRUE(Lease.RequiresRelease());
		auto Draw = Cache.GetCompute(Compute.Initializer, "first draw");
		ASSERT_TRUE(Draw);
		EXPECT_EQ(Draw->GetStateObservation(), Warm.Observation);
		auto Status = Cache.GetPrecacheStatus(Warm.RequestID);
		ASSERT_TRUE(Status);
		EXPECT_FALSE(Status->bUntilFirstUse);
		EXPECT_EQ(Status->RetainCount, 1u);
		EXPECT_EQ(Status->FirstUse, EPSOPrecacheFirstUse::Ready);
		Cache.BeginFrame();
		Cache.BeginFrame();
		EXPECT_EQ(Cache.GetCompute(Compute.Initializer, "still retained")->GetRHIPipeline(), Draw->GetRHIPipeline());
		EXPECT_TRUE(Cache.ReleasePrecachedPSO(Lease.RequestID));
		Cache.BeginFrame();
		Cache.BeginFrame();
		auto NewDraw = Cache.GetCompute(Compute.Initializer, "new runtime entry");
		ASSERT_TRUE(NewDraw);
		EXPECT_EQ(NewDraw->Wait(), ERHIPipelineState::Ready);
		EXPECT_NE(NewDraw->GetRHIPipeline(), Draw->GetRHIPipeline());
		EXPECT_EQ(Cache.GetStatistics().NativeRequests, 2u);
	}

	TEST_F(FRHIPipelineCreationTests, FailedPrecacheRemainsObservableAndRuntimeRequiresItsOwnOutcome)
	{
		FTestComputePipeline Compute;
		std::atomic<uint32> Calls = 0;
		FRHIPipelineStateCache Cache(Capabilities(), Backend([&](const auto&, const auto&) -> FComputePipelineStateRHIRef {
			if (++Calls == 1) return {};
			return MakeRefCount<FRHIComputePipelineState>();
		}));
		EXPECT_FALSE(Cache.PrecacheCompute({}, "invalid"));
		auto Failed = Cache.PrecacheCompute(Compute.Initializer, "failure");
		ASSERT_TRUE(Failed);
		EXPECT_EQ(Failed.Wait(), ERHIPipelineState::Failed);
		EXPECT_EQ(Cache.PrecacheCompute(Compute.Initializer, "same failure"), Failed);
		auto Runtime = Cache.GetCompute(Compute.Initializer, "runtime");
		ASSERT_TRUE(Runtime);
		EXPECT_EQ(Runtime->Wait(), ERHIPipelineState::Ready);
		EXPECT_EQ(Cache.GetPrecacheStatus(Failed.RequestID)->FirstUse, EPSOPrecacheFirstUse::Failed);
		EXPECT_EQ(Failed.GetState(), ERHIPipelineState::Failed);
		EXPECT_EQ(Calls, 2u);
	}

	TEST_F(FRHIPipelineCreationTests, EarlyReleaseAndFrameRotationPreservePendingWorkAndLateFirstUse)
	{
		FTestComputePipeline Compute;
		std::promise<void> Release;
		auto Gate = Release.get_future().share();
		FRHIPipelineStateCache Cache(Capabilities(), Backend([&](const auto&, const auto&) {
			EXPECT_EQ(Gate.wait_for(std::chrono::seconds(10)), std::future_status::ready);
			return MakeRefCount<FRHIComputePipelineState>();
		}));
		auto Warm = Cache.PrecacheCompute(Compute.Initializer, "early", EPSOPrecachePriority::Low, EPSOPrecacheRetention::Retained);
		ASSERT_TRUE(Warm);
		EXPECT_TRUE(Cache.BoostPrecachePriority(Warm.RequestID, EPSOPrecachePriority::Highest));
		EXPECT_TRUE(Cache.ReleasePrecachedPSO(Warm.RequestID));
		EXPECT_FALSE(Cache.ReleasePrecachedPSO(Warm.RequestID));
		Cache.BeginFrame();
		auto Draw = Cache.GetCompute(Compute.Initializer, "late");
		ASSERT_TRUE(Draw);
		EXPECT_EQ(Draw->GetPriority(), EPSOPrecachePriority::Highest);
		EXPECT_EQ(Draw->GetStateObservation(), Warm.Observation);
		Cache.BeginFrame();
		Cache.BeginFrame();
		EXPECT_EQ(Cache.GetCompute(Compute.Initializer, "pending"), Draw);
		Release.set_value();
		EXPECT_EQ(Warm.Wait(), ERHIPipelineState::Ready);
		EXPECT_FALSE(Cache.BoostPrecachePriority(Warm.RequestID, EPSOPrecachePriority::Highest));
		Cache.BeginFrame();
		Cache.BeginFrame();
		auto Fresh = Cache.GetCompute(Compute.Initializer, "recreate");
		ASSERT_TRUE(Fresh);
		EXPECT_EQ(Fresh->Wait(), ERHIPipelineState::Ready);
		EXPECT_NE(Fresh->GetStateObservation(), Warm.Observation);
		EXPECT_EQ(Cache.GetPrecacheStatus(Warm.RequestID)->FirstUse, EPSOPrecacheFirstUse::TooLate);
		EXPECT_EQ(Cache.GetStatistics().NativeRequests, 2u);
	}

	TEST_F(FRHIPipelineCreationTests, ResidentComputeHitSurvivesWrapperReleaseAndRespectsDescriptorSetOrder)
	{
		FTestComputePipeline Compute;
		auto& Sets = Compute.Initializer.PipelineLayout.BindingLayouts;
		for (uint32 Slot : {0u, 1u})
			Sets.emplace_back().BindingLayouts.emplace_back(EShaderStageFlags::Compute, Slot, ERHIBindingType::UniformBuffer);
		Sets[0].BindingLayouts.emplace_back(EShaderStageFlags::Compute, 2, ERHIBindingType::UniformBuffer);
		const auto Caps = Capabilities();
		const auto Key = BuildComputePipelineStateKey(Compute.Initializer, &Caps);
		ASSERT_TRUE(Key);
		const FComputePipelineStateRHIRef Resident = MakeRefCount<FRHIComputePipelineState>();
		auto BackendWithHit = Backend([](const auto&, const auto&) { return MakeRefCount<FRHIComputePipelineState>(); });
		BackendWithHit.FindCompute = [&](const auto& Candidate) -> FComputePipelineStateRHIRef {
			if (Candidate == *Key) return Resident;
			return {};
		};
		FRHIPipelineStateCache Owner(Caps, std::move(BackendWithHit));
		auto First = Owner.GetCompute(Compute.Initializer, "resident");
		ASSERT_TRUE(First);
		EXPECT_EQ(First->GetRHIPipeline(), Resident);
		std::weak_ptr<FComputePipelineState> Wrapper = First;
		First.reset();
		Owner.BeginFrame();
		EXPECT_FALSE(Wrapper.expired());
		Owner.BeginFrame();
		EXPECT_TRUE(Wrapper.expired());
		auto Again = Owner.GetCompute(Compute.Initializer, "reacquired");
		ASSERT_TRUE(Again);
		EXPECT_EQ(Again->GetRHIPipeline(), Resident);
		std::swap(Sets[0].BindingLayouts[0], Sets[0].BindingLayouts[1]);
		EXPECT_EQ(Owner.GetCompute(Compute.Initializer, "same slots"), Again);
		EXPECT_EQ(Owner.GetStatistics().NativeRequests, 0u);

		std::swap(Sets[0], Sets[1]);
		auto Reordered = Owner.GetCompute(Compute.Initializer, "reordered");
		ASSERT_TRUE(Reordered);
		ASSERT_EQ(Reordered->Wait(), ERHIPipelineState::Ready);
		EXPECT_NE(Reordered->GetRHIPipeline(), Resident);
		EXPECT_EQ(Owner.GetStatistics().NativeRequests, 1u);
	}

	TEST_F(FRHIPipelineCreationTests, FailedComputeResultIsSharedOnlyWhileLiveAndCannotPoisonANewDevice)
	{
		FTestComputePipeline Compute;
		std::atomic<uint32> Calls = 0;
		const auto Create = [&](const auto&, const auto&) -> FComputePipelineStateRHIRef {
			if (++Calls == 1) return {};
			return MakeRefCount<FRHIComputePipelineState>();
		};
		FRHIPipelineStateCache Owner(Capabilities(), Backend(Create));
		auto Failed = Owner.GetCompute(Compute.Initializer, "failed");
		ASSERT_TRUE(Failed);
		ASSERT_EQ(Failed->Wait(), ERHIPipelineState::Failed);
		EXPECT_EQ(Owner.GetCompute(Compute.Initializer, "same failure"), Failed);
		const auto Outcome = Failed->GetStateObservation();
		std::weak_ptr<FComputePipelineState> Wrapper = Failed;
		Failed.reset();
		Owner.BeginFrame();
		Owner.BeginFrame();
		EXPECT_TRUE(Wrapper.expired());

		// A later job on the same worker guarantees the failed job has released its inputs.
		auto Other = Compute.Initializer;
		Other.PipelineLayout.PushConstantRanges.push_back({EShaderStageFlags::Compute, 0, 4});
		auto Barrier = Owner.GetCompute(Other, "advance worker");
		ASSERT_TRUE(Barrier);
		ASSERT_EQ(Barrier->Wait(), ERHIPipelineState::Ready);
		auto Retry = Owner.GetCompute(Compute.Initializer, "retry");
		ASSERT_TRUE(Retry);
		ASSERT_EQ(Retry->Wait(), ERHIPipelineState::Ready);
		Owner.Shutdown();
		FRHIPipelineStateCache Restarted(Capabilities(), Backend(Create));
		auto Fresh = Restarted.GetCompute(Compute.Initializer, "new device");
		ASSERT_TRUE(Fresh);
		ASSERT_EQ(Fresh->Wait(), ERHIPipelineState::Ready);
		EXPECT_NE(Fresh->GetRHIPipeline(), Retry->GetRHIPipeline());
		EXPECT_EQ(Outcome.GetState(), ERHIPipelineState::Failed);
		EXPECT_EQ(Calls, 4u);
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

	TEST_F(FRHIPipelineCreationTests, HistoryAndRuntimeReleaseExactlyTheirOwnMetadata)
	{
		// Synchronous backend hits isolate cache ownership from worker notification and job teardown.
		FRHIPipelineMetadataTracker Budget;
		std::vector<std::weak_ptr<void>> Leases;
		auto Callbacks = Backend([](const auto&, const auto&) -> FComputePipelineStateRHIRef {
			ADD_FAILURE() << "Resident pipelines should bypass creation";
			return {};
		});
		Callbacks.FindCompute = [](const auto&) { return MakeRefCount<FRHIComputePipelineState>(); };
		Callbacks.ReserveMetadata = [&](uint64 Bytes) {
			auto Lease = Budget.Reserve(Bytes);
			Leases.emplace_back(Lease);
			return Lease;
		};
		auto Released = [&] {
			return std::ranges::count_if(Leases, [](const auto& Lease) { return Lease.expired(); });
		};
		FRHIPipelineStateCache Cache(Capabilities(), std::move(Callbacks));
		FTestComputePipeline Compute;
		const auto First = Cache.PrecacheCompute(Compute.Initializer, "history");
		ASSERT_EQ(First.GetState(), ERHIPipelineState::Ready);
		const auto PerRecord = Budget.GetUsedBytes();
		ASSERT_GT(PerRecord, 0u);
		EXPECT_EQ(Leases.size(), 2u);
		EXPECT_EQ(Released(), 1); // Transient compilation, leaving just the record.

		const auto Retained = Cache.PrecacheCompute(Compute.Initializer, "held",
			EPSOPrecachePriority::High, EPSOPrecacheRetention::Retained);
		ASSERT_EQ(Retained.RequestID, First.RequestID);
		ASSERT_TRUE(Retained.RequiresRelease());
		const auto HeldBytes = Budget.GetUsedBytes();
		EXPECT_GT(HeldBytes, PerRecord);
		auto Runtime = Cache.GetCompute(Compute.Initializer, "dispatch");
		ASSERT_TRUE(Runtime);
		const auto LiveBytes = Budget.GetUsedBytes();
		EXPECT_GT(LiveBytes, HeldBytes);
		EXPECT_EQ(Leases.size(), 4u); // Reacquired compilation and one runtime wrapper.
		ASSERT_TRUE(Cache.ReleasePrecachedPSO(First.RequestID));
		Cache.BeginFrame();
		Runtime.reset();
		EXPECT_EQ(Cache.GetStatistics().ComputeRuntimeEntries, 1u);
		EXPECT_EQ(Budget.GetUsedBytes(), LiveBytes);
		EXPECT_EQ(Released(), 1);
		Cache.BeginFrame();
		EXPECT_EQ(Cache.GetStatistics().ComputeRuntimeEntries, 0u);
		EXPECT_EQ(Budget.GetUsedBytes(), PerRecord);
		EXPECT_EQ(Released(), 3);

		for (uint32 Index = 1; Index <= 8; ++Index)
		{
			FXxHash128 Hash{};
			Hash.HashLow = Index;
			auto Shader = MakeRefCount<FRHIShader>(FRHIShaderDesc(EShaderFrequency::Compute, Hash));
			FComputePipelineStateInitializer Input{.ComputeShader = Shader};
			const auto Unique = Cache.PrecacheCompute(Input, "unique");
			ASSERT_EQ(Unique.GetState(), ERHIPipelineState::Ready);
			EXPECT_EQ(Cache.PrecacheCompute(Input, "repeat").RequestID, Unique.RequestID);
			EXPECT_EQ(Cache.GetStatistics().ComputePrecacheRecords, Index + 1);
			EXPECT_EQ(Budget.GetUsedBytes(), PerRecord * (Index + 1));
			EXPECT_EQ(Leases.size(), 4u + 2 * Index);
			EXPECT_EQ(Released(), 3 + Index);
		}
		EXPECT_EQ(Cache.GetStatistics().NativeRequests, 0u);
		Cache.Shutdown();
		EXPECT_EQ(Cache.GetStatistics().ComputePrecacheRecords, 0u);
		EXPECT_EQ(Released(), 20);
		EXPECT_EQ(Budget.GetUsedBytes(), 0u);
		EXPECT_EQ(First.GetState(), ERHIPipelineState::Ready);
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

	TEST_F(FRHIPipelineCreationTests, FrameRotationRetiresColdEntriesAndPreservesSharedPendingWork)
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
			if (Index % 128 == 0) Cache.BeginFrame();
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

	TEST_F(FRHIPipelineCreationTests, OutOfOrderMissesUseReadyQueueOrderAndPublishFailureOncePerSubscriber)
	{
		FTestComputePipeline Compute;
		std::promise<void> Active, ReleaseActive, LookingUp, ReleaseLookup;
		auto WorkerGate = ReleaseActive.get_future().share();
		auto LookupGate = ReleaseLookup.get_future().share();
		std::vector<std::string> Order;
		auto Callbacks = Backend([&](const auto& Inputs, const auto&) -> FComputePipelineStateRHIRef {
			Order.push_back(Inputs.DebugName);
			if (Inputs.DebugName == "active")
			{
				Active.set_value();
				EXPECT_EQ(WorkerGate.wait_for(std::chrono::seconds(10)), std::future_status::ready);
			}
			if (Inputs.DebugName == "earlier") return {};
			return MakeRefCount<FRHIComputePipelineState>();
		});
		Callbacks.FindCompute = [&](const auto& Key) -> FComputePipelineStateRHIRef {
			if (!Key.PipelineLayout->PushConstantRanges.empty() && Key.PipelineLayout->PushConstantRanges.front().Size == 4)
			{
				LookingUp.set_value();
				EXPECT_EQ(LookupGate.wait_for(std::chrono::seconds(5)), std::future_status::ready);
			}
			return {};
		};
		FRHIPipelineStateCache Owner(Capabilities(), std::move(Callbacks));
		auto Running = Owner.GetCompute(Compute.Initializer, "active");
		EXPECT_EQ(Active.get_future().wait_for(std::chrono::seconds(5)), std::future_status::ready);
		auto Earlier = Compute.Initializer;
		Earlier.PipelineLayout.PushConstantRanges.push_back({EShaderStageFlags::Compute, 0, 4});
		auto Producer = std::async(std::launch::async, [&] {
			return Owner.GetCompute(Earlier, "earlier", EPSOPrecachePriority::Low);
		});
		EXPECT_EQ(LookingUp.get_future().wait_for(std::chrono::seconds(5)), std::future_status::ready);
		auto Later = Compute.Initializer;
		Later.PipelineLayout.PushConstantRanges.push_back({EShaderStageFlags::Compute, 0, 8});
		auto Second = Owner.GetCompute(Later, "later", EPSOPrecachePriority::Highest);
		auto Peer = Owner.GetCompute(Earlier, "promote", EPSOPrecachePriority::Highest);
		ReleaseLookup.set_value();
		auto First = Producer.get();
		ASSERT_TRUE(First);
		ASSERT_TRUE(Second);
		EXPECT_EQ(First, Peer);
		const auto Gate = FRHIPipelineStateCacheBackend::GetDispatchPrerequisite(*First);
		std::array<std::atomic<uint32>, 2> Notifications{};
		std::array<Tasks::FTask, 2> Subscribers;
		for (size_t Index = 0; Index < Subscribers.size(); ++Index)
			Subscribers[Index] = Tasks::Launch("Observe failed PSO", [&, Index] {
				EXPECT_EQ(First->GetState(), ERHIPipelineState::Failed);
				EXPECT_EQ(Owner.GetStatistics().UnfinishedRequests, 0u);
				EXPECT_EQ(Second->GetState(), ERHIPipelineState::Ready);
				EXPECT_EQ(Owner.GetCompute(Earlier, "inline hit"), First);
				++Notifications[Index];
			}, Gate, Tasks::ETaskPriority::Default, Tasks::EExtendedTaskPriority::Inline);
		ReleaseActive.set_value();
		EXPECT_EQ(First->Wait(), ERHIPipelineState::Failed);
		EXPECT_EQ(Second->Wait(), ERHIPipelineState::Ready);
		// Outcome publication can wake Wait before inline subscribers finish their cache lookups.
		for (size_t Index = 0; Index < Subscribers.size(); ++Index)
		{
			EXPECT_TRUE(Subscribers[Index].Wait(5.0));
			EXPECT_EQ(Notifications[Index], 1u);
		}
		Owner.Shutdown();
		EXPECT_EQ(Order, (std::vector<std::string>{"active", "later", "earlier"}));
		EXPECT_EQ(Owner.GetStatistics().NativeRequests, 3u);
	}

	TEST_F(FRHIPipelineCreationTests, CloseJoinsLookupAndDiscardsLateHitOrMissWithoutRetainingDevice)
	{
		for (bool Hit : {false, true})
		{
			SCOPED_TRACE(Hit);
			FTestComputePipeline Compute;
			std::promise<void> Entered, Release;
			auto Gate = Release.get_future().share();
			auto Device = std::make_shared<int>(0);
			std::weak_ptr<int> Lifetime = Device;
			auto Callbacks = Backend([](const auto&, const auto&) -> FComputePipelineStateRHIRef {
				ADD_FAILURE() << "Closing lookup started native creation";
				return {};
			});
			Callbacks.FindCompute = [&, Device](const auto&) -> FComputePipelineStateRHIRef {
				Entered.set_value();
				EXPECT_EQ(Gate.wait_for(std::chrono::seconds(10)), std::future_status::ready);
				if (Hit) return MakeRefCount<FRHIComputePipelineState>();
				return {};
			};
			auto Owner = std::make_unique<FRHIPipelineStateCache>(Capabilities(), std::move(Callbacks));
			Device.reset();
			auto Producer = std::async(std::launch::async, [&] {
				return Owner->GetCompute(Compute.Initializer, "in lookup");
			});
			EXPECT_EQ(Entered.get_future().wait_for(std::chrono::seconds(5)), std::future_status::ready);
			auto Peer = Owner->GetCompute(Compute.Initializer, "observer");
			ASSERT_TRUE(Peer);
			const auto Publication = FRHIPipelineStateCacheBackend::GetDispatchPrerequisite(*Peer);
			auto Stop = std::async(std::launch::async, [&] { Owner->Shutdown(); });
			const auto Deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
			while (Owner->GetCompute(Compute.Initializer, "probe") && std::chrono::steady_clock::now() < Deadline)
				std::this_thread::yield();
			EXPECT_FALSE(Owner->GetCompute(Compute.Initializer, "closed"));
			EXPECT_FALSE(Publication.IsCompleted());
			EXPECT_EQ(Stop.wait_for(std::chrono::seconds(0)), std::future_status::timeout);
			Release.set_value();
			EXPECT_EQ(Producer.get(), Peer);
			Stop.get();
			EXPECT_TRUE(Publication.IsCompleted());
			EXPECT_EQ(Peer->GetState(), ERHIPipelineState::Canceled);
			EXPECT_FALSE(Peer->GetRHIPipeline());
			EXPECT_EQ(Owner->GetStatistics().UnfinishedRequests, 0u);
			EXPECT_EQ(Owner->GetStatistics().NativeRequests, 0u);
			Owner.reset();
			EXPECT_TRUE(Lifetime.expired());
		}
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
			std::array<FComputePipelineStateRef, 3> Others;
			constexpr std::array Priorities{EPSOPrecachePriority::Low, EPSOPrecachePriority::High,
				EPSOPrecachePriority::Highest};
			for (uint32 Index = 0; Index < Others.size(); ++Index)
			{
				Compute.Initializer.PipelineLayout.PushConstantRanges.front().Size = 8 + Index * 4;
				Others[Index] = Owner.GetCompute(Compute.Initializer, "also queued", Priorities[Index]);
			}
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
			for (const auto& Other : Others) EXPECT_EQ(Other->GetState(), ERHIPipelineState::Canceled);
			EXPECT_EQ(Owner.GetStatistics().NativeRequests, 1u);
			EXPECT_EQ(Owner.GetStatistics().UnfinishedRequests, 0u);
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
            auto Transient = Owner.PrecacheCompute(Compute.Initializer, "transient");
            ASSERT_TRUE(Transient);
            ASSERT_EQ(Transient.Wait(), ERHIPipelineState::Ready);
            // A second job on the serial creator proves the first job has retired.
            auto Request = Owner.GetCompute(Compute.Initializer, "outcome lifetime");
            ASSERT_TRUE(Request); Outcome = Request->GetStateObservation();
            ASSERT_EQ(Request->Wait(), ERHIPipelineState::Ready);
            RHIFlushDeferredResources();
            EXPECT_EQ(Destroyed.load(), 1u);
            EXPECT_EQ(Transient.GetState(), ERHIPipelineState::Ready);
            EXPECT_EQ(Owner.GetPrecacheStatus(Transient.RequestID)->RetainCount, 0u);
            EXPECT_EQ(Outcome.GetState(), ERHIPipelineState::Ready);
            Request = {};
            Owner.Shutdown();
        }
        RHIFlushDeferredResources();
        EXPECT_EQ(Destroyed.load(), 2u);
        EXPECT_EQ(Outcome.GetState(), ERHIPipelineState::Ready);
    }
}
