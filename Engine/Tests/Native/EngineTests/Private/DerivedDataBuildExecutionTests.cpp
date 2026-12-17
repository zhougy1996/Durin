#include "DerivedDataRequestOwner.h"
#include "Tasks/TaskScheduler.h"
#include "BuildServiceBackendPrivate.h"
#include "BuildCacheRecordPrivate.h"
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
		mutable uint32 Builds = 0; bool Log = false;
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
		}
	};
	struct FMemoryCache final : ICacheBackend
	{
		mutable uint32 Gets = 0, Puts = 0;
		mutable bool Corrupt = false;
		mutable std::optional<FCacheRecord> Stored;
		mutable FCacheResourceLimits LastGetLimits, LastPutLimits;
		auto Get(const FCacheGetBackendRequest& Request) const -> FCacheGetResult override
		{
			++Gets;
			LastGetLimits = {Request.RecordLimits, Request.MaximumEncodedBytes, Request.MaximumWorkingSetBytes};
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
			LastPutLimits = {Request.RecordLimits, Request.MaximumEncodedBytes, Request.MaximumWorkingSetBytes};
			Stored = Request.Record; return Request.Record;
		}
	};
	struct FHarness
	{
		std::shared_ptr<FResolver> Resolver = std::make_shared<FResolver>(); std::shared_ptr<FFunction> Function = std::make_shared<FFunction>(); std::shared_ptr<FMemoryCache> Cache = std::make_shared<FMemoryCache>();
		std::shared_ptr<IBuild> Service;
		FCacheResourceLimits CacheLimits;
		FHarness(FCacheResourceLimits Limits = {}) : CacheLimits(Limits)
		{
			Durin::DerivedData::Private::FBuildBackendOptions O;
			O.Cache = Cache;
			O.CacheLimits = Limits;
			Service = Durin::DerivedData::Private::CreateBuildForBackend(std::move(O));
			Service->Register(Function).value();
		}
		auto Run(FBuildRequestLimits Limits = {}, FBuildPolicy Policy = {}) -> FBuildCompleteParams
		{
			auto Configured = Durin::DerivedData::Private::CreateBuildForBackend({.BuildLimits = Limits, .Cache = Cache, .CacheLimits = CacheLimits});
			Configured->Register(Function).value();
			auto Session = Configured->CreateSession("Fixture", Resolver);
			FRequestOwner Owner; std::optional<FBuildCompleteParams> Result;
			Session.Build(Definition(), {}, Policy, Owner, [&](auto Value) { Result = std::move(Value); });
			Owner.Wait(); return std::move(*Result);
		}

	};
}

TEST(FBuildExecutionTests, JobSchedulePairsBeginAndEndAndSkipsUnneededStages)
{
	class FTraceScheduler final : public IBuildScheduler
	{
	public:
		std::vector<std::string> Trace;
		bool HoldLocal = false, RejectStore = false;
		FThreadEvent Entered, Release;
		auto BeginJob(IBuildJob& Job, IRequestOwner& Owner) -> std::unique_ptr<IBuildJobSchedule> override
		{
			class FSchedule final : public IBuildJobSchedule
			{
			public:
				FSchedule(IBuildJob& InJob, IRequestOwner& InOwner, FTraceScheduler& InScheduler)
					: Job(InJob), Owner(InOwner), Scheduler(InScheduler) {}
				auto ScheduleResolveInputMeta() -> void override { Step("meta"); }
				auto ScheduleResolveKey() -> void override { Step("key"); }
				auto ScheduleCacheQuery() -> void override { Step("query"); }
				auto ScheduleValidateCacheHit() -> void override { Step("validate"); }
				auto ScheduleResolveInputData() -> void override { Step("data"); }
				auto ScheduleExecuteLocal() -> void override
				{
					if (!Scheduler.HoldLocal) { Step("local"); return; }
					Scheduler.Trace.emplace_back("local");
					Owner.LaunchTask("DeferredLocal", [Keep = Job.shared_from_this(), &Gate = Scheduler] {
						Gate.Entered.Trigger();
						Gate.Release.Wait();
						Keep->StepExecution();
					});
				}
				auto ScheduleCacheStore() -> void override
				{
					if (!Scheduler.RejectStore) { Step("store"); return; }
					Scheduler.Trace.emplace_back("rejected store");
					Job.SetError("Cache store unavailable.");
				}
				auto EndJob() noexcept -> void override { Scheduler.Trace.emplace_back("end"); }
			private:
				auto Step(const char* Phase) -> void { Scheduler.Trace.emplace_back(Phase); Job.StepExecution(); }
				IBuildJob& Job;
				IRequestOwner& Owner;
				FTraceScheduler& Scheduler;
			};
			EXPECT_EQ(Job.GetFunction(), "Execution.Fixture");
			EXPECT_EQ(Owner.GetPriority(), ERequestPriority::Low);
			Trace.emplace_back("begin");
			return std::make_unique<FSchedule>(Job, Owner, *this);
		}
	};
	FHarness H;
	auto Scheduler = std::make_shared<FTraceScheduler>();
	bool Accept = true, AcceptLocal = true;
	auto Session = H.Service->CreateSession("Trace", H.Resolver, Scheduler,
		{.ValidateOutput = [&](const auto&, const auto&, EBuildOutputSource Source) {
			return (Source == EBuildOutputSource::Local ? AcceptLocal : Accept) ? "" : "Invalid product.";
		}});
	auto Run = [&](EStatus Expected, std::vector<std::string> Phases, bool Cancel = false) {
		Scheduler->Trace.clear();
		FRequestOwner Owner(ERequestPriority::Low);
		if (Cancel) Owner.Cancel();
		Session.Build(Definition(), {}, {}, Owner, [&](auto Result) {
			EXPECT_EQ(Result.Status, Expected);
			Scheduler->Trace.emplace_back("complete");
		});
		Owner.Wait();
		EXPECT_EQ(Scheduler->Trace, Phases);
	};
	Run(EStatus::Ok, {"begin", "meta", "key", "query", "data", "local", "store", "end", "complete"});
	Run(EStatus::Ok, {"begin", "meta", "key", "query", "validate", "end", "complete"});
	Accept = false;
	AcceptLocal = false;
	Run(EStatus::Error, {"begin", "meta", "key", "query", "validate", "data", "local", "end", "complete"});
	EXPECT_EQ(H.Cache->Puts, 1u);
	AcceptLocal = true;
	Scheduler->RejectStore = true;
	Run(EStatus::Ok, {"begin", "meta", "key", "query", "validate", "data", "local", "rejected store", "end", "complete"});
	EXPECT_EQ(H.Cache->Puts, 1u);
	H.Resolver->FailDescribe = true;
	Run(EStatus::Error, {"begin", "meta", "end", "complete"});
	Run(EStatus::Canceled, {"begin", "end", "complete"}, true);

	ShutdownTaskScheduler();
	ASSERT_TRUE(InitializeTaskScheduler(1));
	struct FShutdown { ~FShutdown() { ShutdownTaskScheduler(); } } Shutdown;
	H.Resolver->FailDescribe = false;
	const auto BuildsBeforeCancel = H.Function->Builds;
	Scheduler->HoldLocal = true;
	Scheduler->Trace.clear();
	FRequestOwner Owner(ERequestPriority::Low);
	Session.Build(Definition(), {}, EBuildPolicy::Build, Owner, [&](auto Result) {
		EXPECT_EQ(Result.Status, EStatus::Canceled);
		Scheduler->Trace.emplace_back("complete");
	});
	EXPECT_TRUE(Scheduler->Entered.WaitFor(5));
	EXPECT_FALSE(Owner.Poll());
	std::jthread Canceler([&] { Owner.Cancel(); });
	while (!Owner.IsCanceled()) std::this_thread::yield();
	Scheduler->Release.Trigger();
	Canceler.join();
	EXPECT_EQ(Scheduler->Trace, (std::vector<std::string>{"begin", "meta", "key", "data", "local", "end", "complete"}));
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
	EXPECT_TRUE(Durin::DerivedData::Private::ReadBuildOutput(Result.CacheKey, *H.Cache->Stored));
	EXPECT_TRUE(HasBuildExecutionFlag(H.Run().BuildStatus, EBuildExecutionFlags::CacheQueryHit));
	EXPECT_EQ(H.Function->Builds, 2u);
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

TEST(FBuildExecutionTests, ServiceResourceCeilingsReachCacheIndependentlyOfProductLimits)
{
	FCacheResourceLimits Limits{.Record = {.MaximumTotalBytes = 1234, .MaximumMetadataBytes = 512, .MaximumValues = 7},
		.MaximumEncodedBytes = 2345, .MaximumWorkingSetBytes = 3456};
	FHarness H(Limits);
	ASSERT_EQ(H.Run().Status, EStatus::Ok);
	const auto Check = [&](const FCacheResourceLimits& Actual) {
		EXPECT_EQ(Actual.Record.MaximumTotalBytes, Limits.Record.MaximumTotalBytes);
		EXPECT_EQ(Actual.Record.MaximumMetadataBytes, Limits.Record.MaximumMetadataBytes);
		EXPECT_EQ(Actual.Record.MaximumValues, Limits.Record.MaximumValues);
		EXPECT_EQ(Actual.MaximumEncodedBytes, Limits.MaximumEncodedBytes);
		EXPECT_EQ(Actual.MaximumWorkingSetBytes, Limits.MaximumWorkingSetBytes);
	};
	Check(H.Cache->LastGetLimits);
	Check(H.Cache->LastPutLimits);
	FBuildRequestLimits Options; Options.Output.MaximumTotalBytes = 8192;
	ASSERT_EQ(H.Run(Options).Status, EStatus::Ok);
	Check(H.Cache->LastGetLimits);
	EXPECT_EQ(H.Function->Builds, 1u);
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

TEST(FBuildExecutionTests, ConfiguredResolverIsReleasedAfterOwnerCompletes)
{
	FHarness H;
	std::weak_ptr<const IBuildInputResolver> Captured = H.Resolver;

	FRequestOwner Owner;
	H.Service->CreateSession("Fixture", std::move(H.Resolver)).Build(Definition(), {}, {}, Owner, [&](FBuildCompleteParams Result) {
		EXPECT_EQ(Result.Status, EStatus::Ok);
		EXPECT_FALSE(Captured.expired()); });

	Owner.Wait();
	EXPECT_TRUE(Captured.expired());
}
