#include "NativeTaskEnvironment.h"
#include "DerivedDataRequestOwner.h"
#include "Tasks/TaskScheduler.h"
#include "DerivedDataBuildOutput.h"
#include "CacheDispatchPrivate.h"
#include "DerivedDataBuildSession.h"

#include "Serialization/CompactBinary.h"
#include "Threading/ThreadEvent.h"
#include <gtest/gtest.h>

namespace
{
	using namespace Durin;
	using namespace Durin::DerivedData;
	auto Ref() -> FBuildInputReference { return {"Source", FXxHash128::HashBuffer("captured"), "Fixture", 1, "Bytes", 1}; }
	auto Definition() -> FBuildDefinition { FBuildDefinitionBuilder B("Execution.Fixture"); B.AddInput("Source", "Captured"); return std::move(B).Build().value(); }
	struct FResolver final : IBuildInputResolver
	{
		mutable uint32 Describes = 0, Resolves = 0;
		bool FailDescribe = false;
		auto ResolveInputMeta(const FBuildDefinition& Definition, IRequestOwner& Owner, FOnBuildInputMetaResolved&& OnResolved) const -> void override
			{
				if (Owner.IsCanceled()) return OnResolved({{}, EStatus::Canceled}); ++Describes; if (FailDescribe) return OnResolved({{}, Owner.IsCanceled() ? EStatus::Canceled : EStatus::Error}); return OnResolved({std::vector{Ref()}, Owner.IsCanceled() ? EStatus::Canceled : EStatus::Ok}); }
		auto ResolveInputData(const FBuildAction& Action, IRequestOwner& Owner, FOnBuildInputDataResolved&& OnResolved) const -> void override
			{
				if (Owner.IsCanceled()) return OnResolved({{}, EStatus::Canceled}); ++Resolves; return OnResolved({std::vector<FBuildInput>{{.Identity = Ref(), .Values = {{"Data", FSharedByteBuffer::Take(FByteBuffer(32, std::byte{3}))}}}}, Owner.IsCanceled() ? EStatus::Canceled : EStatus::Ok}); }
	};
	struct FFunction final : IBuildFunction
	{
		mutable uint32 Builds = 0;
		bool Log = false, Fail = false;
		const FBuildInput* ExpectedInput = nullptr;
		auto GetName() const -> std::string_view override { return "Execution.Fixture"; }
		auto GetVersion() const -> uint32 override { return 1; }
		auto Configure(FBuildConfigContext& C) const -> void override { C.SetConstantsSchema(1); C.SetOutput("Fixture.Output", 1); C.SetCacheBucket(FCacheBucket::FromString("Execution")); }
		auto Build(FBuildContext& C) const -> void override
		{
			++Builds;
			const auto* Input = C.FindInput("Source");
			if (ExpectedInput) EXPECT_EQ(Input, ExpectedInput);
			if (!Input) return C.AddError("missing input"), void();
			C.AddValue(FValueId::FromName("Data"), Input->Values[0].Data);
			if (Log) C.AddLog("Fixture", EBuildLogSeverity::Warning, "transient warning");
			if (Fail) C.FailExecution("producer failed");
		}
	};
	struct FMemoryCache final : ICacheBackend
	{
		mutable uint32 Gets = 0, Puts = 0;
		mutable bool Corrupt = false;
		mutable std::optional<FCacheRecord> Stored;
		auto Get(const FCacheGetBackendRequest& Request) const -> FCacheGetResult override
		{
			++Gets;
			if (Corrupt)
			{
				Corrupt = false;
				return std::unexpected(FCacheError{ECacheError::Corrupt, "fixture corruption"});
			}
			return Stored;
		}
		auto Put(const FCachePutBackendRequest& Request) const -> FCachePutResult override
		{
			++Puts;
			Stored = Request.Record; return Request.Record;
		}
	};
	struct FHarness
	{
		std::shared_ptr<FResolver> Resolver = std::make_shared<FResolver>(); std::shared_ptr<FFunction> Function = std::make_shared<FFunction>(); std::shared_ptr<FMemoryCache> Cache = std::make_shared<FMemoryCache>();
		std::shared_ptr<IBuild> Service;
		FHarness()
		{
			Service = CreateBuild({.Cache = Durin::DerivedData::Private::CreateCacheForBackend(Cache)});
			Service->Register(Function).value();
		}
		auto Run(FBuildRequestLimits Limits = {}, FBuildPolicy Policy = {}) -> FBuildCompleteParams
		{
			auto Configured = CreateBuild({.BuildLimits = Limits, .Cache = Durin::DerivedData::Private::CreateCacheForBackend(Cache)});
			Configured->Register(Function).value();
			auto Session = Configured->CreateSession("Fixture", Resolver);
			FRequestOwner Owner; std::optional<FBuildCompleteParams> Result;
			Session.Build(Definition(), {}, Policy, Owner, [&](auto Value) { Result = std::move(Value); });
			Owner.Wait(); return std::move(*Result);
		}

	};
}

TEST(FBuildExecutionTests, ScheduleEndsAfterCompletionAcrossInlineAndDeferredPhases)
{
	class FTestScheduler final : public IBuildScheduler
	{
	public:
		uint32 Ended = 0;
		bool HoldLocal = false, RejectStore = false;
		FThreadEvent Entered, Release;
		auto BeginJob(IBuildJob& Job, IRequestOwner& Owner) -> std::unique_ptr<IBuildJobSchedule> override
		{
			class FSchedule final : public IBuildJobSchedule
			{
			public:
				FSchedule(IBuildJob& InJob, IRequestOwner& InOwner, FTestScheduler& InScheduler)
					: Job(InJob), Owner(InOwner), Scheduler(InScheduler) {}
				auto ScheduleResolveInputMeta() -> void override { Job.StepExecution(); }
				auto ScheduleResolveKey() -> void override { Job.StepExecution(); }
				auto ScheduleCacheQuery() -> void override { Job.StepExecution(); }
				auto ScheduleValidateCacheHit() -> void override { Job.StepExecution(); }
				auto ScheduleResolveInputData() -> void override { Job.StepExecution(); }
				auto ScheduleExecuteLocal() -> void override
				{
					if (!Scheduler.HoldLocal) { Job.StepExecution(); return; }
					Owner.LaunchTask("DeferredLocal", [Keep = Job.shared_from_this(), &Gate = Scheduler] {
						Gate.Entered.Trigger();
						Gate.Release.Wait();
						Keep->StepExecution();
					});
				}
				auto ScheduleCacheStore() -> void override
				{
					if (!Scheduler.RejectStore) { Job.StepExecution(); return; }
					Job.SetError("Cache store unavailable.");
				}
				auto EndJob() noexcept -> void override { ++Scheduler.Ended; }
			private:
				IBuildJob& Job;
				IRequestOwner& Owner;
				FTestScheduler& Scheduler;
			};
			EXPECT_EQ(Job.GetFunction(), "Execution.Fixture");
			EXPECT_EQ(Owner.GetPriority(), ERequestPriority::Low);
			return std::make_unique<FSchedule>(Job, Owner, *this);
		}
	};
	FHarness H;
	auto Scheduler = std::make_shared<FTestScheduler>();
	bool Accept = true;
	auto Session = H.Service->CreateSession("Schedule", H.Resolver, Scheduler,
		{.ValidateOutput = [&](const auto&, const auto&, EBuildOutputSource) {
			return Accept ? "" : "Invalid product.";
		}});
	uint32 Completed = 0;
	auto Run = [&](EStatus Expected, EBuildPolicy Policy = EBuildPolicy::Default) {
		FRequestOwner Owner(ERequestPriority::Low);
		const auto Previous = Completed;
		Session.Build(Definition(), {}, Policy, Owner, [&](auto Result) {
			EXPECT_EQ(Result.Status, Expected);
			EXPECT_EQ(Scheduler->Ended, Completed);
			++Completed;
		});
		Owner.Wait();
		EXPECT_EQ(Completed, Previous + 1);
		EXPECT_EQ(Scheduler->Ended, Completed);
	};
	Run(EStatus::Ok);
	Run(EStatus::Ok);
	EXPECT_EQ(H.Function->Builds, 1u);
	Accept = false;
	Run(EStatus::Error);
	Accept = true;
	Scheduler->RejectStore = true;
	Run(EStatus::Ok, EBuildPolicy::Build | EBuildPolicy::CacheStore);
	EXPECT_EQ(H.Cache->Puts, 1u);

	Durin::Testing::FScopedTaskEnvironment Workers;
	const auto BuildsBeforeCancel = H.Function->Builds;
	Scheduler->HoldLocal = true;
	const auto BeforeCancel = Completed;
	FRequestOwner Owner(ERequestPriority::Low);
	Session.Build(Definition(), {}, EBuildPolicy::Build, Owner, [&](auto Result) {
		EXPECT_EQ(Result.Status, EStatus::Canceled);
		EXPECT_EQ(Scheduler->Ended, Completed);
		++Completed;
	});
	EXPECT_TRUE(Scheduler->Entered.WaitFor(5));
	EXPECT_FALSE(Owner.Poll());
	std::jthread Canceler([&] { Owner.Cancel(); });
	while (!Owner.IsCanceled()) std::this_thread::yield();
	Scheduler->Release.Trigger();
	Canceler.join();
	EXPECT_EQ(Completed, BeforeCancel + 1);
	EXPECT_EQ(Scheduler->Ended, Completed);
	EXPECT_EQ(H.Function->Builds, BuildsBeforeCancel);
}

TEST(FBuildExecutionTests, RejectedHitRespectsCacheOnlyAndReadOnlyPolicies)
{
	FHarness H;
	ASSERT_EQ(H.Run().Status, EStatus::Ok);
	auto Session = H.Service->CreateSession("Reject", H.Resolver, {},
		{.ValidateOutput = [](const auto&, const auto&, EBuildOutputSource Source) {
			return Source == EBuildOutputSource::Local ? "" : "Invalid hit.";
		}});
	auto Run = [&](FBuildPolicy Policy, EStatus Expected) {
		FRequestOwner Owner;
		uint32 Calls = 0;
		Session.Build(Definition(), {}, Policy, Owner, [&](auto Result) {
			++Calls;
			EXPECT_EQ(Result.Status, Expected);
			EXPECT_TRUE(HasBuildExecutionFlag(Result.BuildStatus, EBuildExecutionFlags::CacheQuery));
			EXPECT_FALSE(HasBuildExecutionFlag(Result.BuildStatus, EBuildExecutionFlags::CacheQueryHit | EBuildExecutionFlags::CacheStore));
		});
		Owner.Wait();
		EXPECT_EQ(Calls, 1u);
	};
	Run(EBuildPolicy::Cache, EStatus::Error);
	EXPECT_EQ(H.Function->Builds, 1u);
	Run(EBuildPolicy::CacheQuery | EBuildPolicy::BuildLocal, EStatus::Ok);
	EXPECT_EQ(H.Function->Builds, 2u);
	EXPECT_EQ(H.Cache->Gets, 3u);
	EXPECT_EQ(H.Cache->Puts, 1u);
}

TEST(FBuildExecutionTests, ColdBuildPersistsAndWarmHitAvoidsResolve)
{
	FHarness H; auto Cold = H.Run(); ASSERT_EQ(Cold.Status, EStatus::Ok); EXPECT_EQ(H.Function->Builds, 1u); EXPECT_EQ(H.Resolver->Resolves, 1u); EXPECT_EQ(H.Cache->Puts, 1u); EXPECT_EQ(H.Resolver->Describes, 1u);
	auto Warm = H.Run(); ASSERT_EQ(Warm.Status, EStatus::Ok); EXPECT_TRUE(HasBuildExecutionFlag(Warm.BuildStatus, EBuildExecutionFlags::CacheQueryHit)); EXPECT_EQ(H.Function->Builds, 1u); EXPECT_EQ(H.Resolver->Resolves, 1u); EXPECT_EQ(H.Resolver->Describes, 2u);
	EXPECT_TRUE(HasBuildExecutionFlag(Cold.BuildStatus, EBuildExecutionFlags::CacheQuery));
	EXPECT_FALSE(HasBuildExecutionFlag(Cold.BuildStatus, EBuildExecutionFlags::CacheQueryHit));
	EXPECT_TRUE(HasBuildExecutionFlag(Warm.BuildStatus, EBuildExecutionFlags::CacheQuery));
	ASSERT_TRUE(Cold.Output.IsValid()); ASSERT_TRUE(Warm.Output.IsValid());
	ASSERT_EQ(Cold.Output.GetValues().size(), 1u); ASSERT_EQ(Warm.Output.GetValues().size(), 1u);
	EXPECT_EQ(Cold.Output.GetValues()[0].Value.GetRawHash(), Warm.Output.GetValues()[0].Value.GetRawHash());
}

TEST(FBuildExecutionTests, CorruptRecordFallsBackOnce)
{
	FHarness H; H.Cache->Corrupt = true; auto Result = H.Run(); EXPECT_EQ(Result.Status, EStatus::Ok); EXPECT_EQ(H.Function->Builds, 1u); EXPECT_EQ(H.Cache->Gets, 1u); EXPECT_EQ(H.Cache->Puts, 1u);
}

TEST(FBuildExecutionTests, CachedErrorCompletesWithoutRetry)
{
	FHarness H;
	ASSERT_EQ(H.Run().Status, EStatus::Ok);
	ASSERT_TRUE(H.Cache->Stored);
	FBuildOutputBuilder Failed("Fixture.Output", 1);
	Failed.AddMessage(EBuildMessageSeverity::Error, "cached failure");
	H.Cache->Stored = std::move(Failed).Build().value().Save(H.Cache->Stored->GetKey()).value();
	const auto Result = H.Run();
	EXPECT_EQ(Result.Status, EStatus::Error);
	EXPECT_TRUE(HasBuildExecutionFlag(Result.BuildStatus, EBuildExecutionFlags::CacheQueryHit));
	EXPECT_TRUE(Result.Output.HasError());
	EXPECT_EQ(H.Function->Builds, 1u);
	EXPECT_EQ(H.Cache->Puts, 1u);
}

TEST(FBuildExecutionTests, DescriptorOnlyRecordFallsBackAndIsReplacedByCompleteOutput)
{
	FHarness H;
	ASSERT_EQ(H.Run().Status, EStatus::Ok);
	ASSERT_TRUE(H.Cache->Stored);
	H.Cache->Stored = H.Cache->Stored->RemoveValueData();
	auto Result = H.Run();
	ASSERT_EQ(Result.Status, EStatus::Ok);
	EXPECT_FALSE(HasBuildExecutionFlag(Result.BuildStatus, EBuildExecutionFlags::CacheQueryHit));
	EXPECT_EQ(H.Function->Builds, 2u);
	EXPECT_EQ(H.Resolver->Resolves, 2u);
	EXPECT_EQ(H.Cache->Puts, 2u);
	ASSERT_TRUE(H.Cache->Stored);
	ASSERT_TRUE(Result.CacheKey.IsValid());
	EXPECT_TRUE(HasBuildExecutionFlag(H.Run().BuildStatus, EBuildExecutionFlags::CacheQueryHit));
	EXPECT_EQ(H.Function->Builds, 2u);
}

TEST(FBuildExecutionTests, ExecutionFailureRetainsEarlierDiagnostics)
{
	FHarness H;
	H.Function->Log = true;
	H.Function->Fail = true;
	const auto Result = H.Run();
	ASSERT_EQ(Result.Status, EStatus::Error);
	EXPECT_TRUE(Result.Output.GetValues().empty());
	ASSERT_EQ(Result.Output.GetLogs().size(), 2u);
	EXPECT_EQ(Result.Output.GetLogs()[0].Text, "transient warning");
	EXPECT_EQ(Result.Output.GetLogs()[1].Severity, EBuildLogSeverity::Error);
	EXPECT_EQ(H.Cache->Puts, 0u);
}

TEST(FBuildExecutionTests, TransientLogsPreventCacheStorage)
{
	FHarness H; H.Function->Log = true; auto Result = H.Run(); ASSERT_EQ(Result.Status, EStatus::Ok); ASSERT_TRUE(Result.Output.IsValid()); EXPECT_TRUE(Result.Output.HasLogs()); EXPECT_EQ(H.Cache->Puts, 0u);
}

TEST(FBuildExecutionTests, UniformPoliciesControlQueryBuildAndStoreIndependently)
{
	FHarness H;
	auto Run = [&](EBuildPolicy Policy) { return H.Run({}, Policy); };
	EXPECT_EQ(Run(EBuildPolicy::None).Status, EStatus::Error);
	EXPECT_EQ(Run(EBuildPolicy::Cache).Status, EStatus::Error);
	EXPECT_EQ(H.Function->Builds, 0u);
	EXPECT_EQ(H.Cache->Gets, 1u);
	const auto BuildOnly = Run(EBuildPolicy::Build);
	EXPECT_EQ(BuildOnly.Status, EStatus::Ok);
	EXPECT_FALSE(HasBuildExecutionFlag(BuildOnly.BuildStatus, EBuildExecutionFlags::CacheQuery));
	EXPECT_FALSE(HasBuildExecutionFlag(BuildOnly.BuildStatus, EBuildExecutionFlags::CacheQueryHit));
	EXPECT_EQ(H.Cache->Gets, 1u);
	EXPECT_EQ(H.Cache->Puts, 0u);
	EXPECT_EQ(Run(EBuildPolicy::Build | EBuildPolicy::CacheStore).Status, EStatus::Ok);
	EXPECT_EQ(H.Cache->Gets, 1u);
	EXPECT_EQ(H.Cache->Puts, 1u);
	auto Hit = Run(EBuildPolicy::CacheQuery);
	EXPECT_EQ(Hit.Status, EStatus::Ok);
	EXPECT_TRUE(HasBuildExecutionFlag(Hit.BuildStatus, EBuildExecutionFlags::CacheQueryHit));
	EXPECT_EQ(H.Function->Builds, 2u);
	EXPECT_EQ(Run(EBuildPolicy::Build | EBuildPolicy::CacheStore).Status, EStatus::Ok);
	EXPECT_EQ(H.Function->Builds, 3u);
	EXPECT_EQ(H.Cache->Gets, 2u);
	EXPECT_EQ(H.Cache->Puts, 2u);
}

TEST(FBuildExecutionTests, ProductLimitRejectsBothLocalOutputAndWarmCacheOutput)
{
	FHarness H;
	ASSERT_EQ(H.Run().Status, EStatus::Ok);
	FBuildRequestLimits Limited; Durin::DerivedData::FBuildPolicy LimitedPolicy = EBuildPolicy::CacheQuery;
	Limited.Output.MaximumTotalBytes = 1;
	EXPECT_EQ(H.Run(Limited, LimitedPolicy).Status, EStatus::Error);
	EXPECT_EQ(H.Function->Builds, 1u);
	LimitedPolicy = EBuildPolicy::Build;
	EXPECT_EQ(H.Run(Limited, LimitedPolicy).Status, EStatus::Error);
	EXPECT_EQ(H.Function->Builds, 2u);
	EXPECT_EQ(H.Cache->Puts, 1u);
	EXPECT_EQ(H.Run().Status, EStatus::Ok);
	EXPECT_EQ(H.Function->Builds, 2u);
}

TEST(FBuildExecutionTests, RequestDescriptionFailureCompletesWithoutProducerOrCacheQuery)
{
	FHarness H; H.Resolver->FailDescribe = true;
	auto Result = H.Run();
	EXPECT_EQ(Result.Status, EStatus::Error);
	EXPECT_TRUE(Result.Output.IsValid());
	EXPECT_EQ(H.Resolver->Describes, 1u);
	EXPECT_EQ(H.Resolver->Resolves, 0u);
	EXPECT_EQ(H.Function->Builds, 0u);
	EXPECT_EQ(H.Cache->Gets, 0u);
}

TEST(FBuildExecutionTests, CapturedInputsAreOrderedAndBorrowedWithSessionResolver)
{
	FHarness H;
	FBuildInputsBuilder Builder;
	Builder.AddInput({.Identity = Ref(), .Values = {{"Zebra", {}}, {"Data", FSharedByteBuffer::Take(FByteBuffer(32, std::byte{3}))}}});
	const auto Inputs = std::move(Builder).Build();
	const auto& Input = Inputs.GetInputs().front();
	ASSERT_EQ(Input.Values.front().Name, "Data");
	H.Function->ExpectedInput = &Input;
	FRequestOwner Owner;

	uint32 Calls = 0;
	H.Service->CreateSession("Fixture", H.Resolver).Build(Definition(), Inputs, {}, Owner, [&](auto Result) {
		EXPECT_EQ(Result.Status, EStatus::Ok);
		ASSERT_EQ(Result.Output.GetValues().size(), 1u);
		EXPECT_EQ(Result.Output.GetValues().front().Value.GetRawSize(), 32u);
		++Calls;
	});
	Owner.Wait();
	EXPECT_EQ(Calls, 1u);
	EXPECT_EQ(H.Resolver->Describes, 0u);
	EXPECT_EQ(H.Resolver->Resolves, 0u);
}
