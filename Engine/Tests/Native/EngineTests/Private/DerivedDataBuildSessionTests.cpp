#include "NativeTaskEnvironment.h"
#include "InlineCacheTestScheduler.h"
#include "DerivedDataBuildOutput.h"
#include "DerivedDataBuildFunctionFactory.h"
#include "DerivedDataRequestOwner.h"
#include "CacheBackend.h"
#include "DerivedDataBuildSession.h"

#include "CacheDiagnosticsPrivate.h"
#include "Threading/ThreadEvent.h"
#include "Tasks/Task.h"
#include "Tasks/TaskScheduler.h"
#include "CacheDispatchPrivate.h"
#include <gtest/gtest.h>

namespace
{
	using namespace Durin;
	using namespace Durin::DerivedData;
	struct FFunction final : IBuildFunction
	{
		mutable std::atomic<uint32> Builds = 0;
		std::function<void()> OnBuild;
		auto GetName() const -> std::string_view override { return "Session.Fixture"; }
		auto GetVersion() const -> uint32 override { return 1; }
		auto Configure(FBuildConfigContext& Context) const -> void override
		{
			Context.SetConstantsSchema(1);
			Context.SetOutput("Fixture.Output", 1);
			Context.SetCacheBucket(FCacheBucket::FromString("Sessions"));
		}
		auto Build(FBuildContext& Context) const -> void override
		{
			++Builds; if (OnBuild) OnBuild();
			Context.AddValue(FValueId::FromName("Data"), FSharedByteBuffer::Take(FByteBuffer(32, std::byte{7})));
		}
	};
	auto Definition(std::string Name = "Session.Fixture") -> FBuildDefinition
	{ return std::move(FBuildDefinitionBuilder(std::move(Name))).Build().value(); }
	auto Options() -> FBuildPolicy
	{ return EBuildPolicy::Build; }
	struct FFixture
	{
		std::shared_ptr<FFunction> Function = std::make_shared<FFunction>();
		std::shared_ptr<IBuild> Service = Durin::DerivedData::CreateBuild();
		FFixture() { Service->Register(Function).value(); }
		auto Session() -> std::shared_ptr<FBuildSession>
		{ return std::make_shared<Durin::DerivedData::FBuildSession>(Service->CreateSession("Fixture")); }
	};
}

namespace
{
	class FQueuedCacheScheduler final : public ICacheScheduler
	{
	public:
		std::deque<TMoveOnlyFunction<void()>> Work;
		std::vector<ERequestPriority> Priorities;
		auto Schedule(ERequestPriority Priority, TMoveOnlyFunction<void()> Task)
			-> std::shared_ptr<ICacheScheduledWork> override
		{
			Priorities.push_back(Priority);
			Work.push_back(std::move(Task)); return {};
		}
		auto Run() -> void { while (!Work.empty()) { auto Task = std::move(Work.front()); Work.pop_front(); Task(); } }
	};
	class FContinuationCache final : public ICacheBackend
	{
	public:
		mutable std::atomic<uint32> Gets = 0, Puts = 0;
		bool Hit = false;
		std::string OutputSchema = "Fixture.Output";
		uint32 OutputVersion = 1;
		bool Negative = false;
		std::function<void()> BeforeGet, BeforePut;
		auto Get(const FCacheGetBackendRequest& Request) const -> FCacheGetResult override
		{
			++Gets; if (BeforeGet) BeforeGet(); if (!Hit) return std::optional<FCacheRecord>{};
			FBuildOutputBuilder Builder(OutputSchema, OutputVersion);
			if (Negative) Builder.AddMessage(EBuildMessageSeverity::Error, "deterministic fixture failure");
			else Builder.AddValue(FValueId::FromName("Data"), FSharedByteBuffer::Take(FByteBuffer(32, std::byte{7})));
			auto Record = std::move(Builder).Build().value().Save(Request.Key).value();
			return std::optional{std::move(Record)};
		}
		auto Put(const FCachePutBackendRequest& Request) const -> FCachePutResult override
		{
			++Puts;
			if (BeforePut) BeforePut();
			EXPECT_TRUE(Durin::DerivedData::FBuildOutput::Load(Request.Record));
			return Request.Record;
		}
	};
}

TEST(FBuildContinuationTests, SubmissionBarriersRetainNestedInlineCallbacksAndPriority)
{
	auto Service = Durin::DerivedData::CreateBuild();
	auto Function = std::make_shared<FFunction>();
	ASSERT_TRUE(Service->Register(Function));
	auto Session = std::make_shared<Durin::DerivedData::FBuildSession>(Service->CreateSession("Fixture", {}, CreateInlineBuildScheduler()));
	FRequestOwner Owner(ERequestPriority::Low); uint32 Callbacks = 0;
	{
		FRequestBarrier Submission(Owner);
		EXPECT_FALSE(Owner.Poll());
		Owner.SetPriority(ERequestPriority::High);
		Function->OnBuild = [&] { EXPECT_EQ(Owner.GetPriority(), ERequestPriority::High); };
		Session->Build(Definition(), {}, Options(), Owner, [&](auto Result) {
			EXPECT_EQ(Result.Status, EStatus::Ok); ++Callbacks;
			FRequestBarrier Nested(Owner);
			Session->Build(Definition(), {}, Options(), Owner, [&](auto Other) {
				EXPECT_EQ(Other.Status, EStatus::Ok); ++Callbacks;

			}); });
		EXPECT_EQ(Callbacks, 2u);
		EXPECT_FALSE(Owner.Poll());
	}
	EXPECT_TRUE(Owner.Poll()); Owner.Wait();
}

TEST(FBuildContinuationTests, CancellationCannotRetireUnpublishedSubmission)
{
	FRequestOwner Owner; FThreadEvent Entered, Release, Waiting, Retired;
	std::thread Submitter([&] { FRequestBarrier Submission(Owner); Entered.Trigger(); Release.Wait(); });
	Entered.Wait(); EXPECT_FALSE(Owner.Poll());
	std::thread Waiter([&] { Waiting.Trigger(); Owner.Cancel(); Retired.Trigger(); });
	Waiting.Wait(); EXPECT_FALSE(Retired.WaitFor(0.02));
	Release.Trigger(); Submitter.join(); Waiter.join(); EXPECT_TRUE(Owner.Poll());
}

TEST(FBuildContinuationTests, TaskSessionsDoNotChangeInlineSessions)
{
	auto Cache = std::make_shared<FContinuationCache>();
	auto Service = CreateBuild({.Cache = Durin::DerivedData::Private::CreateCacheWithScheduler(Cache, TestSupport::CreateInlineWorkScheduler())});
	auto Function = std::make_shared<FFunction>(); ASSERT_TRUE(Service->Register(Function));
	auto ExistingInline = std::make_shared<Durin::DerivedData::FBuildSession>(Service->CreateSession("Fixture", {}, CreateInlineBuildScheduler()));
	auto TaskSession = std::make_shared<Durin::DerivedData::FBuildSession>(Service->CreateSession("Fixture", {}, CreateTaskBuildScheduler()));
	auto LaterInline = std::make_shared<Durin::DerivedData::FBuildSession>(Service->CreateSession("Fixture", {}, CreateInlineBuildScheduler()));
	const auto Caller = std::this_thread::get_id(); uint32 Callbacks = 0;
	Function->OnBuild = [&] { EXPECT_EQ(std::this_thread::get_id(), Caller); };
	for (const auto& Session : {ExistingInline, LaterInline})
	{
		FRequestOwner RequestOwner;
		Session->Build(Definition(), {}, {}, RequestOwner, [&](auto Completion) {
			EXPECT_EQ(std::this_thread::get_id(), Caller);
			EXPECT_EQ(Completion.Status, EStatus::Ok);
			EXPECT_TRUE(Completion.Output.IsValid());
			++Callbacks;
		});
		RequestOwner.Wait();
	}
	EXPECT_EQ(Callbacks, 2u); EXPECT_EQ(Cache->Gets, 2u); EXPECT_EQ(Cache->Puts, 2u);

}

class FSingleWorkerBuildTests : public Durin::Testing::TTaskTest<1>
{
	auto SetUp() -> void override { ASSERT_EQ(Durin::GetTaskSchedulerWorkerCount(), 1u); }
};
using FAsyncBuildTests = Durin::Testing::FTaskTest;

TEST_F(FSingleWorkerBuildTests, SharedTaskDispatcherCompletesAcrossSessionsWithOneCoreWorker)
{
	auto Cache = std::make_shared<FContinuationCache>(); Cache->Hit = true;
	auto Service = CreateBuild({.Cache = Durin::DerivedData::Private::CreateCacheForBackend(Cache)});
	ASSERT_TRUE(Service->Register(std::make_shared<FFunction>()));
	auto First = std::make_shared<Durin::DerivedData::FBuildSession>(Service->CreateSession("Fixture", {}, CreateTaskBuildScheduler()));
	auto Second = std::make_shared<Durin::DerivedData::FBuildSession>(Service->CreateSession("Fixture", {}, CreateTaskBuildScheduler()));
	std::atomic<uint32> Calls = 0;
	auto Parent = Tasks::Launch("SharedCacheSingleWorker", [&] {
		FRequestOwner Owner;
		const auto Complete = [&](auto Result) { EXPECT_EQ(Result.Status, EStatus::Ok); ++Calls; };
		First->Build(Definition(), {}, {}, Owner, Complete);
		Second->Build(Definition(), {}, {}, Owner, Complete);
		Owner.Wait();
	});
	EXPECT_TRUE(Parent.Wait());
	EXPECT_EQ(Calls.load(), 2u); EXPECT_EQ(Cache->Gets, 2u);

}

TEST(FBuildContinuationTests, PendingCacheQueryAllowsAnotherBuild)
{
	auto IO = std::make_shared<FQueuedCacheScheduler>();
	auto Cache = std::make_shared<FContinuationCache>(); auto Async = Durin::DerivedData::Private::CreateCacheWithScheduler(Cache, IO);
	auto Service = CreateBuild({.Cache = Async});
	auto Function = std::make_shared<FFunction>();
	ASSERT_TRUE(Service->Register(Function)); auto Session = std::make_shared<Durin::DerivedData::FBuildSession>(Service->CreateSession("Fixture", {}, CreateInlineBuildScheduler()));
	FRequestOwner Owner(ERequestPriority::High); uint32 FirstCallbacks = 0, OtherCallbacks = 0;
	Session->Build(Definition(), {}, {}, Owner, [&](auto Completion) {
		EXPECT_EQ(Completion.Status, EStatus::Ok);
		EXPECT_TRUE(Completion.Output.IsValid());
		EXPECT_TRUE(HasBuildExecutionFlag(Completion.BuildStatus, EBuildExecutionFlags::BuildLocal));

		++FirstCallbacks;
	});
	EXPECT_EQ(Function->Builds, 0u);
	EXPECT_EQ(IO->Work.size(), 1u);
	FRequestOwner OtherOwner;
	Session->Build(Definition(), {}, Options(), OtherOwner, [&](auto Completion) { EXPECT_EQ(Completion.Status, EStatus::Ok); ++OtherCallbacks; });
	EXPECT_EQ(OtherCallbacks, 1u);
	EXPECT_EQ(FirstCallbacks, 0u);
	IO->Run();
	EXPECT_EQ(Function->Builds, 2u);
	EXPECT_EQ(FirstCallbacks, 1u);
	Owner.Wait();
	EXPECT_EQ(Cache->Gets, 1u); EXPECT_EQ(Cache->Puts, 1u);
	for (auto Priority : IO->Priorities) EXPECT_EQ(Priority, ERequestPriority::High);
}

TEST(FBuildContinuationTests, InvalidCacheHitsRespectBuildPolicy)
{
	struct FInvalidHit { const char* Schema; uint32 Version; bool Negative; };
	for (const auto& [Schema, Version, Negative] : {
		FInvalidHit{"Other.Output", 1u, false},
		FInvalidHit{"Fixture.Output", 2u, false},
		FInvalidHit{"Fixture.Output", 1u, true}})
	for (bool BuildLocal : {false, true})
	{
		SCOPED_TRACE(std::format("Schema={}, Version={}, Negative={}, BuildLocal={}", Schema, Version, Negative, BuildLocal));
		auto Cache = std::make_shared<FContinuationCache>();
		Cache->Hit = true;
		Cache->Negative = Negative;
		Cache->OutputSchema = Schema;
		Cache->OutputVersion = Version;
		auto Service = CreateBuild({.Cache = Durin::DerivedData::Private::CreateCacheForBackend(Cache)});
		auto Function = std::make_shared<FFunction>();
		ASSERT_TRUE(Service->Register(Function));
		auto Session = Service->CreateSession("Fixture");
		uint32 Calls = 0;
		FRequestOwner RequestOwner;
		Session.Build(Definition(), {}, BuildLocal ? EBuildPolicy::Default : EBuildPolicy::Cache, RequestOwner, [&](auto Completion) {
			++Calls;
			EXPECT_TRUE(HasBuildExecutionFlag(Completion.BuildStatus, EBuildExecutionFlags::CacheQuery));
			EXPECT_FALSE(HasBuildExecutionFlag(Completion.BuildStatus, EBuildExecutionFlags::CacheQueryHit));
			EXPECT_EQ(Completion.Status, BuildLocal ? EStatus::Ok : EStatus::Error);
			EXPECT_EQ(HasBuildExecutionFlag(Completion.BuildStatus, EBuildExecutionFlags::BuildLocal), BuildLocal);
			ASSERT_TRUE(Completion.Output.IsValid());
			if (BuildLocal)
			{
				EXPECT_FALSE(Completion.Output.HasError());
				EXPECT_EQ(Completion.Output.GetSchema(), "Fixture.Output");
				EXPECT_EQ(Completion.Output.GetSchemaVersion(), 1u);
			}
		});
		RequestOwner.Wait();
		EXPECT_EQ(Calls, 1u); EXPECT_EQ(Cache->Gets, 1u);
		EXPECT_EQ(Function->Builds, BuildLocal ? 1u : 0u); EXPECT_EQ(Cache->Puts, BuildLocal ? 1u : 0u);
	}
}

TEST_F(FSingleWorkerBuildTests, SlowCoreIOLeavesSingleWorkerAvailableAndOwnerWaitsForCallback)
{
	auto Cache = std::make_shared<FContinuationCache>(); std::promise<void> Entered, Release, WorkerProgress;
	auto Released = Release.get_future().share(); auto Started = Entered.get_future(); auto Progress = WorkerProgress.get_future();
	Cache->BeforeGet = [&] { Entered.set_value(); Released.wait(); };
	auto Service = CreateBuild({.Cache = Durin::DerivedData::Private::CreateCacheForBackend(Cache)});
	ASSERT_TRUE(Service->Register(std::make_shared<FFunction>()));
	auto Session = std::make_shared<Durin::DerivedData::FBuildSession>(Service->CreateSession("Fixture", {}, CreateTaskBuildScheduler())); std::atomic<uint32> Callbacks = 0;
	FRequestOwner RequestOwner;
	Session->Build(Definition(), {}, {}, RequestOwner, [&](auto Completion) { EXPECT_EQ(Completion.Status, EStatus::Canceled); ++Callbacks; });
	const auto StartStatus = Started.wait_for(std::chrono::seconds(5));
	auto Other = Tasks::Launch("DDCWorkerProgress", [&] { WorkerProgress.set_value(); });
	const auto ProgressStatus = Progress.wait_for(std::chrono::seconds(5));
	std::jthread Canceler([&] { RequestOwner.Cancel(); });
	while (!RequestOwner.IsCanceled()) std::this_thread::yield();

	EXPECT_FALSE(RequestOwner.Poll());
	Release.set_value();
	EXPECT_EQ(StartStatus, std::future_status::ready); EXPECT_EQ(ProgressStatus, std::future_status::ready);
	RequestOwner.Wait();

	EXPECT_EQ(Callbacks, 1u);
	Other.Wait();
}

TEST(FBuildContinuationTests, BuildAndCacheShareOwnerAcrossNestedCallbacks)
{
	auto IO = std::make_shared<FQueuedCacheScheduler>();
	auto Cache = std::make_shared<FContinuationCache>();
	auto Async = Durin::DerivedData::Private::CreateCacheWithScheduler(Cache, IO);
	auto Service = CreateBuild({.Cache = Async});
	ASSERT_TRUE(Service->Register(std::make_shared<FFunction>()));
	auto Session = std::make_shared<Durin::DerivedData::FBuildSession>(Service->CreateSession("Fixture", {}, CreateInlineBuildScheduler()));
	FRequestOwner Owner;
	uint32 Calls = 0;
	Session->Build(Definition(), {}, {}, Owner, [&](auto Result) {
		EXPECT_EQ(Result.Status, EStatus::Ok);

		const std::array Reads{FCacheGetRequest{Result.CacheKey}};
		Async->Get(Reads, Owner, [&](auto Response) {

			++Calls;
		});
		++Calls;
	});
	EXPECT_FALSE(Owner.Poll());
	IO->Run();
	EXPECT_TRUE(Owner.Poll());
	EXPECT_EQ(Calls, 2u);
	Owner.Wait();
	EXPECT_TRUE(Owner.Poll());
}

TEST(FBuildSessionTests, ExistingSessionSeesExplicitRegistration)
{
	auto Service = CreateBuild();
	auto Session = Service->CreateSession("Isolated", {}, CreateInlineBuildScheduler());
	auto Function = std::make_shared<FFunction>();
	ASSERT_TRUE(Service->Register(Function));
	EXPECT_FALSE(Service->Register(std::make_shared<FFunction>()));
	FRequestOwner Owner;
	Session.Build(Definition(), {}, Options(), Owner, [](auto Result) { EXPECT_EQ(Result.Status, EStatus::Ok); });
	Owner.Wait();
	EXPECT_EQ(Function->Builds, 1u);
}

TEST(FBuildSessionTests, FactoryReplacementOnlyAffectsLaterSubmissions)
{
	auto IO = std::make_shared<FQueuedCacheScheduler>();
	auto Cache = Durin::DerivedData::Private::CreateCacheWithScheduler(std::make_shared<FContinuationCache>(), IO);
	auto Session = GetBuild().CreateSession("Modular", {}, CreateInlineBuildScheduler(), {.Cache = Cache});
	constexpr auto MakeFunction = [] { return std::make_shared<FFunction>(); };
	using FFactory = TBuildFunctionFactory<MakeFunction>;
	std::optional<FFactory> Factory(std::in_place);
	const std::weak_ptr<const IBuildFunction> Original = Factory->GetFunction();
	std::optional<EStatus> Status;
	FRequestOwner Owner;
	Session.Build(Definition(), {}, {}, Owner, [&](auto Result) { Status = Result.Status; });
	EXPECT_FALSE(Status.has_value());

	Factory.reset();
	EXPECT_FALSE(Original.expired());
	EXPECT_FALSE(GetBuild().CreateAction(Definition(), {}));
	FFactory Replacement;
	const auto Current = std::static_pointer_cast<const FFunction>(Replacement.GetFunction());
	IO->Run();
	Owner.Wait();
	EXPECT_EQ(Status, EStatus::Ok);
	EXPECT_TRUE(Original.expired());
	EXPECT_EQ(Current->Builds, 0u);

	FRequestOwner Next;
	Session.Build(Definition(), {}, Options(), Next, [](auto Result) { EXPECT_EQ(Result.Status, EStatus::Ok); });
	Next.Wait();
	EXPECT_EQ(Current->Builds, 1u);
}

TEST(FBuildSessionTests, InvalidRequestsCompleteExactlyOnce)
{
	FFixture Fixture;
	auto Session = Fixture.Session();
	uint32 Calls = 0;
	std::optional<EStatus> MissingFunctionStatus;
	FRequestOwner MissingFunctionOwner;
	Session->Build(Definition("Missing.Function"), {}, Options(), MissingFunctionOwner, [&](auto Result) { MissingFunctionStatus = Result.Status; ++Calls; });
	ASSERT_EQ(MissingFunctionStatus, EStatus::Error);
	FBuildFunctionDescriptor Mismatch{
		.Name = "Session.Fixture",
		.Version = 1,
		.ConstantsSchema = 1,
		.OutputType = "Fixture.Output",
		.OutputSchema = 1,
		.Bucket = FCacheBucket::FromString("Sessions")};
	++Mismatch.Version;
	auto InvalidAction = std::move(FBuildActionBuilder(Definition(), std::move(Mismatch))).Build().value();
	std::optional<EStatus> InvalidRequestStatus;
	FRequestOwner InvalidRequestOwner;
	Session->Build(std::move(InvalidAction), {}, Options(), InvalidRequestOwner, [&](auto Result) { InvalidRequestStatus = Result.Status; ++Calls; });
	ASSERT_EQ(InvalidRequestStatus, EStatus::Error);

	EXPECT_EQ(Calls, 2u);
}

TEST(FBuildSessionTests, CreateActionUsesTheRegisteredFunctionAndMatchesDefinitionSubmission)
{
	FFixture Fixture;
	const auto Request = Definition();
	const auto Action = Fixture.Service->CreateAction(Request, {});
	ASSERT_TRUE(Action);
	EXPECT_EQ(Action->GetFunction().Version, Fixture.Function->GetVersion());
	EXPECT_FALSE(Fixture.Service->CreateAction(Definition("Missing.Function"), {}));
	EXPECT_EQ(Fixture.Function->Builds.load(), 0u);

	auto Session = Fixture.Service->CreateSession("Fixture", {}, CreateInlineBuildScheduler());
	FRequestOwner Owner;
	std::optional<FBuildCompleteParams> Completion;
	EXPECT_EQ(Session.GetName(), "Fixture");
	Session.Build(Request, {}, Options(), Owner, [Once = std::make_unique<bool>(false), &Completion](auto Result) {
		EXPECT_FALSE(std::exchange(*Once, true));
		Completion = std::move(Result);
	});
	Owner.Wait();
	ASSERT_TRUE(Completion);
	EXPECT_EQ(Completion->Status, EStatus::Ok);
	EXPECT_EQ(Completion->CacheKey, Action->GetKey());
}

TEST_F(FAsyncBuildTests, OwnerWaitIncludesCallbacksAndSessionRemainsReusable)
{
	FFixture Fixture; auto Session = Fixture.Session(); FRequestOwner Owner;
	FThreadEvent Entered, Release, Returned;
	Session->Build(Definition(), {}, Options(), Owner, [&](auto Result) { EXPECT_EQ(Result.Status, EStatus::Ok); Entered.Trigger(); Release.Wait(); });
	ASSERT_TRUE(Entered.WaitFor(5.0));
	std::jthread Waiter([&] { Owner.Wait(); Returned.Trigger(); });
	EXPECT_FALSE(Returned.WaitFor(0.05)); Release.Trigger(); Waiter.join();
	EXPECT_TRUE(Owner.Poll());
	Session->Build(Definition(), {}, Options(), Owner, {}); Owner.Wait();
	EXPECT_EQ(Fixture.Function->Builds, 2u);
}


TEST(FBuildSessionTests, OwnerCancellationCoversExistingAndFutureRequestsAcrossSessions)
{
	auto IO = std::make_shared<FQueuedCacheScheduler>();
	auto Service = CreateBuild({.Cache = Durin::DerivedData::Private::CreateCacheWithScheduler(std::make_shared<FContinuationCache>(), IO)});
	ASSERT_TRUE(Service->Register(std::make_shared<FFunction>()));
	auto First = Service->CreateSession("First", {}, CreateInlineBuildScheduler());
	auto Second = Service->CreateSession("Second", {}, CreateInlineBuildScheduler());
	FRequestOwner Owner;
	uint32 Calls = 0;
	auto Completed = [&](FBuildCompleteParams Result) {
		++Calls; EXPECT_EQ(Result.Status, EStatus::Canceled);
		ASSERT_TRUE(Result.Output.IsValid()); EXPECT_TRUE(Result.Output.HasError());
	};
	First.Build(Definition(), {}, {}, Owner, Completed);
	EXPECT_FALSE(Owner.Poll());
	Owner.Cancel();
	Second.Build(Definition(), {}, {}, Owner, Completed);
	Owner.Wait();
	EXPECT_TRUE(Owner.IsCanceled());
	EXPECT_EQ(Calls, 2u);
	IO->Run();
	EXPECT_EQ(Calls, 2u);
}

TEST(FBuildSessionTests, OwnerDestructionCancelsQueuedWork)
{
	auto IO = std::make_shared<FQueuedCacheScheduler>();
	auto Service = CreateBuild({.Cache = Durin::DerivedData::Private::CreateCacheWithScheduler(std::make_shared<FContinuationCache>(), IO)});
	ASSERT_TRUE(Service->Register(std::make_shared<FFunction>()));
	auto Session = Service->CreateSession("Queued", {}, CreateInlineBuildScheduler());
	uint32 Calls = 0;
	{
		FRequestOwner Owner;
		Session.Build(Definition(), {}, {}, Owner, [&](FBuildCompleteParams Result) {
			++Calls; EXPECT_EQ(Result.Status, EStatus::Canceled); });
	}
	EXPECT_EQ(Calls, 1u);
	IO->Run();
	EXPECT_EQ(Calls, 1u);
}

TEST_F(FSingleWorkerBuildTests, TaskSchedulerWaitHelpsNestedBuildWithOneWorker)
{
	FFixture Fixture;
	auto Session = std::make_shared<Durin::DerivedData::FBuildSession>(Fixture.Service->CreateSession("Fixture", {}, CreateTaskBuildScheduler()));
	std::atomic<uint32> Calls = 0;
	auto Parent = Tasks::Launch("NestedDerivedData", [&] {
		FRequestOwner Owner(ERequestPriority::High);
		Session->Build(Definition(), {}, Options(), Owner, [&](FBuildCompleteParams Result) {
			EXPECT_EQ(Result.Status, EStatus::Ok); ++Calls; });
		EXPECT_EQ(Owner.GetPriority(), ERequestPriority::High);
		Owner.Wait();
		EXPECT_TRUE(Owner.Poll());
	});
	EXPECT_TRUE(Parent.Wait());
	EXPECT_EQ(Calls.load(), 1u);
	EXPECT_EQ(Fixture.Function->Builds.load(), 1u);
}

TEST(FBuildSessionTests, BootstrapBuildCompletesWithoutCoreScheduler)
{
	ASSERT_FALSE(IsTaskSchedulerRunning());
	FFixture Fixture;
	auto Session = std::make_shared<Durin::DerivedData::FBuildSession>(Fixture.Service->CreateSession("Fixture", {}, CreateTaskBuildScheduler()));
	FRequestOwner Owner;
	uint32 Calls = 0;
	std::optional<EStatus> RequestStatus;
	Session->Build(Definition(), {}, Options(), Owner, [&](auto Result) { RequestStatus = Result.Status; ++Calls; });
	ASSERT_EQ(RequestStatus, EStatus::Ok);
	EXPECT_EQ(Calls, 1u);
	EXPECT_TRUE(Owner.Poll());
	Owner.Wait();
}

TEST(FBuildSessionTests, ReusedPolicyDoesNotShareCancellationAcrossOwners)
{
	FFixture Fixture;
	auto Session = std::make_shared<FBuildSession>(Fixture.Service->CreateSession("Fixture", {}, CreateInlineBuildScheduler()));
	FRequestOwner First, Second;
	const auto SharedOptions = Options();
	uint32 Canceled = 0, Completed = 0;
	std::jthread Canceler;
	Fixture.Function->OnBuild = [&] {
		if (!Canceler.joinable()) Canceler = std::jthread([&] { First.Cancel(); });
		while (!First.IsCanceled()) std::this_thread::yield();
	};
	Session->Build(Definition(), {}, SharedOptions, First, [&](auto Result) {
		EXPECT_EQ(Result.Status, EStatus::Canceled);
		EXPECT_TRUE(Result.Output.IsValid());
		++Canceled;
	});
	First.Wait();
	EXPECT_FALSE(Second.IsCanceled());
	Session->Build(Definition(), {}, SharedOptions, Second, [&](auto Result) {
		EXPECT_EQ(Result.Status, EStatus::Ok);
		EXPECT_TRUE(Result.Output.IsValid());
		++Completed;
	});
	Second.Wait();
	Session->Build(Definition(), {}, SharedOptions, First, [&](auto Result) {
		EXPECT_EQ(Result.Status, EStatus::Canceled);
		++Canceled;
	});
	First.Wait();
	EXPECT_EQ(Canceled, 2u);
	EXPECT_EQ(Completed, 1u);
	EXPECT_EQ(Fixture.Function->Builds, 2u);
}

TEST(FBuildSessionTests, UnsupportedPolicyCompletesOnceWithoutBuilding)
{
	FFixture Fixture;
	auto Session = std::make_shared<FBuildSession>(Fixture.Service->CreateSession("Fixture", {}, CreateInlineBuildScheduler()));
	FRequestOwner Owner;
	uint32 Calls = 0;
	Session->Build(Definition(), {}, static_cast<EBuildPolicy>(1 << 7), Owner, [&](auto Result) {
		EXPECT_EQ(Result.Status, EStatus::Error);
		EXPECT_FALSE((Result.Output.GetLogs().empty() ? std::string_view{} : std::string_view(Result.Output.GetLogs().front().Text)).empty());
		++Calls;
	});
	Owner.Wait();
	EXPECT_EQ(Calls, 1u);
	EXPECT_EQ(Fixture.Function->Builds, 0u);
}

TEST(FBuildSessionTests, CancellationWaitsForCompletionCallback)
{
	FFixture Fixture;
	auto Session = Fixture.Session();
	FRequestOwner Owner;
	FThreadEvent Entered, Release;
	std::atomic_bool Returned = false;
	std::jthread Submitter([&] { Session->Build(Definition(), {}, Options(), Owner, [&](auto) {
		Entered.Trigger(); Release.Wait();
	}); });
	Entered.Wait();
	std::jthread Canceler([&] { Owner.Cancel(); Returned = true; });
	while (!Owner.IsCanceled()) std::this_thread::yield();
	EXPECT_FALSE(Returned.load()); EXPECT_FALSE(Owner.Poll());
	Release.Trigger(); Submitter.join(); Canceler.join();
	EXPECT_TRUE(Returned.load()); EXPECT_TRUE(Owner.Poll());
}

TEST(FBuildSessionDeathTests, OwnerDestructionInsideCompletionIsRejected)
{
	EXPECT_DEATH({
		FFixture Fixture; auto Session = Fixture.Session(); auto Owner = std::make_unique<FRequestOwner>();
		(void)Session->Build(Definition(), {}, Options(), *Owner, [&](auto) { Owner.reset(); });
	}, "outside their callbacks");
}

TEST(FBuildContinuationTests, InlineNestedBuildCompletesBeforeOuterCallbackReturns)
{
	auto Cache = std::make_shared<FContinuationCache>();
	auto Service = CreateBuild({.Cache = Durin::DerivedData::Private::CreateCacheWithScheduler(Cache, TestSupport::CreateInlineWorkScheduler())});
	ASSERT_TRUE(Service->Register(std::make_shared<FFunction>()));
	auto Session = std::make_shared<Durin::DerivedData::FBuildSession>(Service->CreateSession("Fixture")); FRequestOwner Owner; uint32 Calls = 0;
	Session->Build(Definition(), {}, {}, Owner, [&](auto Completion) {
		EXPECT_EQ(Completion.Status, EStatus::Ok);
		++Calls;
		Session->Build(Definition(), {}, {}, Owner, [&](auto Result) { EXPECT_EQ(Result.Status, EStatus::Ok); ++Calls; });
		EXPECT_FALSE(Owner.Poll());

		EXPECT_EQ(Calls, 2u);
	});
	Owner.Wait();
	EXPECT_EQ(Calls, 2u);
}

TEST_F(FAsyncBuildTests, SynchronousCancelWaitsForRunningCallbackAndCaptureRelease)
{
	FFixture Fixture; auto Session = Fixture.Session(); FRequestOwner Owner;
	FThreadEvent Entered, Release, CancelStarted, Returned;
	auto Capture = std::make_shared<int>(1); std::weak_ptr<int> Weak = Capture;
	Session->Build(Definition(), {}, Options(), Owner, [Capture, &Entered, &Release](auto) { Entered.Trigger(); Release.Wait(); });
	Capture.reset(); ASSERT_TRUE(Entered.WaitFor(5.0));
	std::jthread Canceler([&] { CancelStarted.Trigger(); Owner.Cancel(); Returned.Trigger(); });
	CancelStarted.Wait(); EXPECT_FALSE(Returned.WaitFor(0.05)); Release.Trigger(); Canceler.join();
	EXPECT_TRUE(Weak.expired()); EXPECT_TRUE(Owner.Poll());
}


TEST(FBuildSessionDeathTests, SynchronousOwnerCancellationInsideCallbackIsRejected)
{
	EXPECT_DEATH({
		FFixture Fixture; auto Session = Fixture.Session(); FRequestOwner Owner;
		(void)Session->Build(Definition(), {}, Options(), Owner, [&](auto) { Owner.Cancel(); });
	}, "outside their callbacks");
}

TEST(FBuildContinuationTests, OwnerWaitCompletesQueuedStoreAndReleasesCaptures)
{
	auto IO = std::make_shared<FQueuedCacheScheduler>();
	auto Cache = std::make_shared<FContinuationCache>();
	auto Service = CreateBuild({.Cache = Durin::DerivedData::Private::CreateCacheWithScheduler(Cache, IO)});
	auto Function = std::make_shared<FFunction>();
	ASSERT_TRUE(Service->Register(Function)); auto Session = std::make_shared<Durin::DerivedData::FBuildSession>(Service->CreateSession("Fixture", {}, CreateInlineBuildScheduler()));
	FRequestOwner Owner; uint32 Calls = 0; std::optional<FBuildOutput> Delivered;
	auto Capture = std::make_shared<int>(1); std::weak_ptr<int> Weak = Capture;
	Cache->BeforePut = [&] { EXPECT_EQ(Calls, 0u); EXPECT_FALSE(Weak.expired()); };
	Session->Build(Definition(), {}, EBuildPolicy::Build | EBuildPolicy::CacheStore, Owner, [&, Capture](auto Completion) {
		++Calls;
		EXPECT_EQ(Cache->Puts, 1u);
		EXPECT_EQ(Completion.Status, EStatus::Ok);
		ASSERT_TRUE(Completion.Output.IsValid());
		Delivered = Completion.Output;
		EXPECT_FALSE(Weak.expired());

	});
	Capture.reset();
	EXPECT_EQ(Calls, 0u); EXPECT_FALSE(Weak.expired()); EXPECT_FALSE(Owner.Poll());
	ASSERT_EQ(IO->Work.size(), 1u); EXPECT_EQ(Cache->Puts, 0u);
	Owner.Wait();
	EXPECT_EQ(Calls, 1u); EXPECT_TRUE(Weak.expired()); EXPECT_TRUE(Owner.Poll());
	ASSERT_TRUE(Delivered); EXPECT_FALSE(Delivered->HasError());
	ASSERT_NE(Delivered->FindValue(FValueId::FromName("Data")), nullptr);
	EXPECT_EQ(Delivered->FindValue(FValueId::FromName("Data"))->GetRawSize(), 32u);
}

TEST(FBuildContinuationTests, CancellationWhileStoreQueuedKeepsFrozenOutput)
{
	auto IO = std::make_shared<FQueuedCacheScheduler>(); auto Cache = std::make_shared<FContinuationCache>();
	auto Service = CreateBuild({.Cache = Durin::DerivedData::Private::CreateCacheWithScheduler(Cache, IO)});
	auto Function = std::make_shared<FFunction>(); ASSERT_TRUE(Service->Register(Function));
	auto Session = std::make_shared<Durin::DerivedData::FBuildSession>(Service->CreateSession("Fixture")); FRequestOwner Owner; uint32 Calls = 0;
	Session->Build(Definition(), {}, EBuildPolicy::Build | EBuildPolicy::CacheStore, Owner, [&](auto Completion) {
		++Calls; EXPECT_EQ(Completion.Status, EStatus::Canceled); EXPECT_TRUE(Completion.Output.IsValid());
		ASSERT_NE(Completion.Output.FindValue(FValueId::FromName("Data")), nullptr);
		EXPECT_FALSE(Completion.Output.HasError());
		EXPECT_TRUE(HasBuildExecutionFlag(Completion.BuildStatus, EBuildExecutionFlags::CacheStore));
		EXPECT_FALSE(HasBuildExecutionFlag(Completion.BuildStatus, EBuildExecutionFlags::CacheStoreHit));
	});
	EXPECT_EQ(Function->Builds, 1u); EXPECT_EQ(Calls, 0u); ASSERT_EQ(IO->Work.size(), 1u);
	Owner.Cancel();
	EXPECT_EQ(Calls, 1u); EXPECT_TRUE(Owner.Poll()); EXPECT_EQ(Cache->Puts, 0u);
	IO->Run(); EXPECT_EQ(Calls, 1u); EXPECT_EQ(Cache->Puts, 0u);

}

TEST(FBuildContinuationTests, CancellationWhileStoreRunningWaitsForStoreRetirement)
{
	auto IO = std::make_shared<FQueuedCacheScheduler>(); auto Cache = std::make_shared<FContinuationCache>();
	auto Service = CreateBuild({.Cache = Durin::DerivedData::Private::CreateCacheWithScheduler(Cache, IO)});
	ASSERT_TRUE(Service->Register(std::make_shared<FFunction>())); auto Session = std::make_shared<Durin::DerivedData::FBuildSession>(Service->CreateSession("Fixture"));
	FThreadEvent Entered, Release; FRequestOwner Owner; std::atomic<uint32> Calls = 0;
	auto Capture = std::make_shared<int>(1); std::weak_ptr<int> Weak = Capture;
	Cache->BeforePut = [&] { Entered.Trigger(); EXPECT_TRUE(Release.WaitFor(5.0)); };
	Session->Build(Definition(), {}, EBuildPolicy::Build | EBuildPolicy::CacheStore, Owner, [&, Capture](auto Completion) {
		EXPECT_EQ(Completion.Status, EStatus::Canceled); EXPECT_TRUE(Completion.Output.IsValid()); ++Calls;
	});
	Capture.reset(); EXPECT_EQ(Calls.load(), 0u); ASSERT_EQ(IO->Work.size(), 1u);
	std::jthread Worker([&] { IO->Run(); });
	const bool Started = Entered.WaitFor(5.0);
	EXPECT_TRUE(Started);
	std::jthread Canceler([&] { Owner.Cancel(); });
	while (!Owner.IsCanceled()) std::this_thread::yield();
	EXPECT_EQ(Calls.load(), 0u); EXPECT_FALSE(Owner.Poll()); EXPECT_FALSE(Weak.expired());
	Release.Trigger(); Worker.join();
	Owner.Wait();
	EXPECT_EQ(Calls.load(), 1u); EXPECT_EQ(Cache->Puts, 1u); EXPECT_TRUE(Weak.expired());

}

TEST_F(FSingleWorkerBuildTests, CompletionAndPersistenceDrainRemainLiveWithOneWorker)
{
	auto Cache = std::make_shared<FContinuationCache>();
	auto Service = CreateBuild({.Cache = Durin::DerivedData::Private::CreateCacheForBackend(Cache)});
	ASSERT_TRUE(Service->Register(std::make_shared<FFunction>()));
	auto Session = std::make_shared<Durin::DerivedData::FBuildSession>(Service->CreateSession("Fixture", {}, CreateTaskBuildScheduler()));
	std::atomic<uint32> Calls = 0;
	auto Parent = Tasks::Launch("BuildCompletionSingleWorker", [&] {
		FRequestOwner Owner;
		std::optional<EStatus> RequestStatus;
		Session->Build(Definition(), {}, EBuildPolicy::Build | EBuildPolicy::CacheStore, Owner, [&](auto Result) {
			RequestStatus = Result.Status;
			EXPECT_EQ(Result.Status, EStatus::Ok);
			++Calls;
		});
		Owner.Wait();
		EXPECT_TRUE(RequestStatus.has_value());
		EXPECT_TRUE(Owner.Poll());
	});
	EXPECT_TRUE(Parent.Wait());
	EXPECT_EQ(Calls.load(), 1u); EXPECT_EQ(Cache->Puts, 1u);
}

TEST(FBuildContinuationTests, DiagnosticsCountRebuildFallbackAndSchemaRejectionWithoutChangingCompletion)
{
	Durin::DerivedData::Private::ResetCacheDiagnosticsForTests();
	auto Cache = std::make_shared<FContinuationCache>();
	auto Service = CreateBuild({.Cache = Durin::DerivedData::Private::CreateCacheForBackend(Cache)});
	ASSERT_TRUE(Service->Register(std::make_shared<FFunction>())); auto Session = std::make_shared<Durin::DerivedData::FBuildSession>(Service->CreateSession("Fixture"));
	uint32 Calls = 0;
	FRequestOwner RequestOwner3;
	Session->Build(Definition(), {}, {}, RequestOwner3, [&](auto Result) { EXPECT_EQ(Result.Status, EStatus::Ok); ++Calls; });
	RequestOwner3.Wait();
	Cache->Hit = true; Cache->OutputSchema = "Wrong.Schema";
	FRequestOwner RequestOwner2;
	Session->Build(Definition(), {}, {}, RequestOwner2, [&](auto Result) { EXPECT_EQ(Result.Status, EStatus::Ok); ++Calls; });
	RequestOwner2.Wait();
	FRequestOwner RequestOwner1;
	Session->Build(Definition(), {}, EBuildPolicy::Cache, RequestOwner1, [&](auto Result) { EXPECT_EQ(Result.Status, EStatus::Error); ++Calls; });
	RequestOwner1.Wait();
	const auto Stats = GetCacheDiagnostics();
	EXPECT_EQ(Stats.Total.BuildFallbacks, 2u); EXPECT_EQ(Stats.Total.SchemaRejections, 2u); EXPECT_EQ(Calls, 3u);
}

TEST_F(FSingleWorkerBuildTests, PublicLaunchRetiresNestedWorkWithOneWorker)
{
	std::atomic_uint32_t Calls = 0;
	auto Parent = Tasks::Launch("OwnerPublicLaunchParent", [&] {
		FRequestOwner Owner;
		Owner.LaunchTask("OwnerPublicLaunchChild", [&] { ++Calls;  });
		Owner.Wait();
		EXPECT_TRUE(Owner.Poll());
	});
	EXPECT_TRUE(Parent.Wait());
	EXPECT_EQ(Calls, 1u);
}

TEST(FRequestOwnerTests, PublicLaunchStillInvokesBodyForCanceledOwnerAndStoppedScheduler)
{
	ASSERT_FALSE(IsTaskSchedulerRunning());
	FRequestOwner Owner;
	uint32 Calls = 0;
	Owner.LaunchTask("StoppedOwnerTask", [&] { ++Calls;  });
	Owner.Cancel();
	Owner.LaunchTask("CanceledOwnerTask", [&] { ++Calls; EXPECT_TRUE(Owner.IsCanceled()); });
	Owner.Wait();
	EXPECT_EQ(Calls, 2u);
}

TEST(FBuildContinuationTests, CacheStoreStatusRecordsOutcomeAndPreservesLocalOutput)
{
	class FStatusCache final : public ICache
	{
	public:
		EStatus GetStatus = EStatus::Error, PutStatus = EStatus::Error;
		uint32 Gets = 0, Puts = 0;
		auto Get(std::span<const FCacheGetRequest> Requests, IRequestOwner&, FOnCacheGetComplete&& Complete) -> void override
		{ for (const auto& Request : Requests) { ++Gets; Complete(Request.MakeResponse(GetStatus)); } }
		auto Put(std::span<const FCachePutRequest> Requests, IRequestOwner&, FOnCachePutComplete&& Complete) -> void override
		{ for (const auto& Request : Requests) { ++Puts; Complete(Request.MakeResponse(PutStatus)); } }
		auto GetChunks(std::span<const FCacheGetChunkRequest>, IRequestOwner&, FOnCacheGetChunkComplete&&) -> void override
		{ FAIL() << "Unexpected chunk query"; }
	};
	for (const auto GetStatus : {EStatus::Error, EStatus::Canceled}) for (const auto PutStatus : {EStatus::Ok, EStatus::Error, EStatus::Canceled}) {
		auto Cache = std::make_shared<FStatusCache>(); Cache->GetStatus = GetStatus; Cache->PutStatus = PutStatus;
		auto Service = CreateBuild({.Cache = Cache}); auto Function = std::make_shared<FFunction>(); ASSERT_TRUE(Service->Register(Function));
		auto Session = std::make_shared<Durin::DerivedData::FBuildSession>(Service->CreateSession("Fixture")); FRequestOwner Owner; uint32 Calls = 0;
		Session->Build(Definition(), {}, {}, Owner, [&](auto Result) {
			const bool BuiltLocally = GetStatus != EStatus::Canceled;
			EXPECT_EQ(Result.Status, BuiltLocally ? EStatus::Ok : EStatus::Canceled);
			EXPECT_TRUE(Result.Output.IsValid());
			EXPECT_EQ(Result.Output.GetValues().size(), BuiltLocally ? 1u : 0u);
			EXPECT_TRUE(HasBuildExecutionFlag(Result.BuildStatus, EBuildExecutionFlags::CacheQuery));
			EXPECT_EQ(HasBuildExecutionFlag(Result.BuildStatus, EBuildExecutionFlags::CacheStore), BuiltLocally);
			EXPECT_EQ(HasBuildExecutionFlag(Result.BuildStatus, EBuildExecutionFlags::CacheStoreHit), BuiltLocally && PutStatus == EStatus::Ok);
			++Calls;
		});
		Owner.Wait(); EXPECT_EQ(Calls, 1u);
		EXPECT_EQ(Function->Builds, GetStatus == EStatus::Canceled ? 0u : 1u);
		EXPECT_EQ(Cache->Gets, 1u); EXPECT_EQ(Cache->Puts, GetStatus == EStatus::Canceled ? 0u : 1u);
	}
}

TEST(FBuildSessionTests, ReleasingSessionAndServiceDoesNotCancelOwnerRequests)
{
	auto IO = std::make_shared<FQueuedCacheScheduler>();
	auto Service = CreateBuild({.Cache = Durin::DerivedData::Private::CreateCacheWithScheduler(std::make_shared<FContinuationCache>(), IO)});
	ASSERT_TRUE(Service->Register(std::make_shared<FFunction>()));
	auto Session = std::make_shared<FBuildSession>(Service->CreateSession("DetachedSession", {}, CreateInlineBuildScheduler()));
	FRequestOwner Owner; uint32 Calls = 0;
	Session->Build(Definition(), {}, {}, Owner, [&](auto Completion) { EXPECT_EQ(Completion.Status, EStatus::Ok); ++Calls; });
	Session.reset(); Service.reset();
	EXPECT_FALSE(Owner.Poll()); EXPECT_EQ(Calls, 0u);
	IO->Run(); Owner.Wait();
	EXPECT_EQ(Calls, 1u); EXPECT_TRUE(Owner.Poll());
}

namespace
{
	class FOwnerTestRequest final : public IRequest
	{
	public:
		std::function<void(ERequestPriority)> OnPriority;
		std::shared_ptr<bool> Destroyed;
		~FOwnerTestRequest() override { if (Destroyed) *Destroyed = true; }
		auto Cancel() -> void override {}
		auto Wait() -> void override {}
		auto SetPriority(ERequestPriority Priority) -> void override { if (OnPriority) OnPriority(Priority); }
	};
}

TEST(FRequestOwnerTests, EndCallbackRetainsRequestAndGuardsContinuationSubmission)
{
	FRequestOwner Owner;
	auto Request = MakeRefCount<FOwnerTestRequest>();
	auto Destroyed = std::make_shared<bool>(false); Request->Destroyed = Destroyed;
	static_cast<IRequestOwner&>(Owner).Begin(Request);
	auto* Raw = Request.GetReference(); Request = nullptr;
	auto Next = MakeRefCount<FOwnerTestRequest>();
	auto Retained = static_cast<IRequestOwner&>(Owner).End(Raw, [&, Capture = std::make_unique<int>(42)] {
		EXPECT_EQ(*Capture, 42);
		EXPECT_FALSE(*Destroyed);
		EXPECT_FALSE(Owner.Poll());
		static_cast<IRequestOwner&>(Owner).Begin(Next);
	});
	EXPECT_FALSE(Owner.Poll());
	Retained = nullptr; EXPECT_TRUE(*Destroyed);
	static_cast<IRequestOwner&>(Owner).End(Next.GetReference()); Owner.Wait(); EXPECT_TRUE(Owner.Poll());
}

TEST(FBuildSessionTests, CanceledOwnerAlsoControlsValidationFailure)
{
	FFixture Fixture; auto Session = Fixture.Session();
	FRequestOwner Owner; Owner.Cancel(); uint32 Calls = 0;
	Session->Build(Definition(), {}, FBuildPolicy(EBuildPolicy(0x80)), Owner, [&](auto Result) {
		++Calls; EXPECT_EQ(Result.Status, EStatus::Canceled); EXPECT_FALSE(Owner.Poll());
	});
	Owner.Wait(); EXPECT_EQ(Calls, 1u); EXPECT_TRUE(Owner.Poll());
}

TEST_F(FSingleWorkerBuildTests, SingleWorkerCancellationHelpsRetiringBuildDispatch)
{
	FFixture Fixture; auto Session = Fixture.Session();
	FThreadEvent Finished; std::atomic<uint32> Calls = 0;
	auto Parent = Tasks::Launch("CancelQueuedBuild", [&] {
		FRequestOwner Owner;
		Session->Build(Definition(), {}, Options(), Owner, [&](auto Result) {
			EXPECT_EQ(Result.Status, EStatus::Canceled); ++Calls;
		});
		Owner.Cancel(); EXPECT_TRUE(Owner.Poll()); Finished.Trigger();
	});
	EXPECT_TRUE(Finished.WaitFor(5.0));
	Parent.Wait(); EXPECT_EQ(Calls, 1u);
}

TEST(FRequestOwnerTests, MoveTransfersControlAndSupportsRequestView)
{
	FRequestOwner First;
	IRequestOwner& Interface = First;
	auto Request = MakeRefCount<FOwnerTestRequest>(); Interface.Begin(Request.GetReference());
	FRequestOwner Moved(std::move(First));
	EXPECT_FALSE(Moved.Poll());
	TRefCountPtr<IRequest> Control(static_cast<IRequest*>(Moved));
	Control->SetPriority(ERequestPriority::High);
	EXPECT_EQ(Moved.GetPriority(), ERequestPriority::High);
	Interface.End(Request.GetReference());
	Moved.Wait(); EXPECT_TRUE(Moved.Poll());
	FRequestOwner Assigned; Assigned = std::move(Moved); EXPECT_TRUE(Assigned.Poll());
}

TEST_F(FAsyncBuildTests, KeepAliveAllowsPendingTaskToOutliveFacade)
{
	FThreadEvent Release, FacadeDestroyed, Finished;
	std::atomic<uint32> Calls = 0;
	std::jthread Submitter([&] {
		{
			FRequestOwner Owner;
			Owner.LaunchTask("KeepAliveBody", [&] {
				Release.Wait();
				++Calls;
				Finished.Trigger();
			});
			Owner.KeepAlive();
		}
		FacadeDestroyed.Trigger();
	});
	EXPECT_TRUE(FacadeDestroyed.WaitFor(5.0));
	EXPECT_EQ(Calls, 0u);
	Release.Trigger();
	Submitter.join();
	EXPECT_TRUE(Finished.WaitFor(5.0));
	EXPECT_EQ(Calls, 1u);
}

TEST(FBuildSessionTests, ServiceBuildLimitsApplyWithoutRequestOptions)
{
	FBuildServiceOptions Options; Options.BuildLimits.Output.MaximumTotalBytes = 1;
	auto Service = CreateBuild(std::move(Options)); ASSERT_TRUE(Service->Register(std::make_shared<FFunction>()));
	auto Session = Service->CreateSession("BoundedService"); FRequestOwner Owner; uint32 Calls = 0;
	Session.Build(Definition(), {}, EBuildPolicy::Build, Owner, [&](auto Result) { ++Calls; EXPECT_EQ(Result.Status, EStatus::Error); });
	Owner.Wait(); EXPECT_EQ(Calls, 1u);
}

TEST(FBuildSessionTests, ModuleBuildKeepsSessionCachesAndProductLimitsIndependent)
{
	constexpr auto MakeFunction = [] { return std::make_shared<FFunction>(); };
	TBuildFunctionFactory<MakeFunction> Factory;
	auto BoundedBackend = std::make_shared<FContinuationCache>();
	BoundedBackend->Hit = true;
	auto DefaultBackend = std::make_shared<FContinuationCache>();
	FBuildRequestLimits Limits;
	Limits.Output.MaximumTotalBytes = 1;

	FBuildSessionFactory FactoryWithLimits(Limits);
	FactoryWithLimits.Reset(Durin::DerivedData::Private::CreateCacheForBackend(BoundedBackend));
	auto Bounded = FactoryWithLimits.CreateSession("Bounded");
	FactoryWithLimits.Reset();
	auto Default = GetBuild().CreateSession("Default", {}, CreateInlineBuildScheduler(), {
		.Cache = Durin::DerivedData::Private::CreateCacheForBackend(DefaultBackend),
	});
	FRequestOwner Owner;
	std::optional<FBuildCompleteParams> BoundedResult, DefaultResult;
	Bounded.Build(Definition(), {}, {}, Owner, [&](auto Result) { BoundedResult = std::move(Result); });
	Default.Build(Definition(), {}, {}, Owner, [&](auto Result) { DefaultResult = std::move(Result); });
	Owner.Wait();

	ASSERT_TRUE(BoundedResult && DefaultResult);
	EXPECT_EQ(BoundedResult->Status, EStatus::Error);
	EXPECT_FALSE(HasBuildExecutionFlag(BoundedResult->BuildStatus, EBuildExecutionFlags::CacheQueryHit));
	EXPECT_EQ(DefaultResult->Status, EStatus::Ok);
	EXPECT_TRUE(HasBuildExecutionFlag(DefaultResult->BuildStatus, EBuildExecutionFlags::CacheStoreHit));
	EXPECT_EQ(BoundedBackend->Gets, 1u);
	EXPECT_EQ(BoundedBackend->Puts, 0u);
	EXPECT_EQ(DefaultBackend->Gets, 1u);
	EXPECT_EQ(DefaultBackend->Puts, 1u);
}

TEST(FRequestOwnerTests, KeepAlivePreservesPublicOwnerUntilExternalRequestEnds)
{
	IRequestOwner* Shared = nullptr;
	auto Request = MakeRefCount<FOwnerTestRequest>();
	{
		FRequestOwner Owner(ERequestPriority::High);
		Shared = &static_cast<IRequestOwner&>(Owner);
		Shared->Begin(Request);
		Owner.KeepAlive();
	}
	EXPECT_EQ(Shared->GetPriority(), ERequestPriority::High);
	EXPECT_FALSE(Shared->IsCanceled());
	auto Retained = Shared->End(Request);
	EXPECT_EQ(Retained.GetReference(), Request.GetReference());
}

TEST(FRequestOwnerTests, KeepAlivePreservesPublicOwnerUntilBarrierEnds)
{
	IRequestOwner* Shared = nullptr;
	std::unique_ptr<FRequestBarrier> Barrier;
	{
		FRequestOwner Owner(ERequestPriority::Low);
		Shared = &static_cast<IRequestOwner&>(Owner);
		Barrier = std::make_unique<FRequestBarrier>(*Shared);
		Owner.KeepAlive();
	}
	EXPECT_EQ(Shared->GetPriority(), ERequestPriority::Low);
	Barrier.reset();
}



TEST_F(FAsyncBuildTests, PublicOwnerProtocolSupportsIndependentImplementations)
{
	class FOwner final : public IRequestOwner
	{
	public:
		FRequestOwner Control;
		auto Begin(IRequest* Request) -> void override { static_cast<IRequestOwner&>(Control).Begin(Request); }
		auto End(IRequest* Request) -> TRefCountPtr<IRequest> override { return static_cast<IRequestOwner&>(Control).End(Request); }
		auto BeginBarrier(const FRequestBarrier& Barrier) -> void override { static_cast<IRequestOwner&>(Control).BeginBarrier(Barrier); }
		auto EndBarrier(const FRequestBarrier& Barrier) -> void override { static_cast<IRequestOwner&>(Control).EndBarrier(Barrier); }
		auto GetPriority() const -> ERequestPriority override { return Control.GetPriority(); }
		auto IsCanceled() const -> bool override { return Control.IsCanceled(); }
	};
	class FResolver final : public IBuildInputResolver
	{
	public:
		auto ResolveInputMeta(const FBuildDefinition&, IRequestOwner& Owner, FOnBuildInputMetaResolved&& Notify) const -> void override
		{ Owner.LaunchTask("ResolveMeta", [Notify = std::move(Notify)]() mutable { Notify({{{"Source", FXxHash128::HashBuffer("input"), "Fixture", 1, "Bytes", 1}}, EStatus::Ok}); }); }
		auto ResolveInputData(const FBuildAction& Action, IRequestOwner& Owner, FOnBuildInputDataResolved&& Notify) const -> void override
		{ auto Identity = Action.GetInputs().front(); Owner.LaunchTask("ResolveData", [Identity, Notify = std::move(Notify)]() mutable { Notify({{{.Identity = Identity, .Values = {{"Data", FSharedByteBuffer::Take(FByteBuffer(8))}}}}, EStatus::Ok}); }); }
	};
	FFixture Fixture;
	auto Session = Fixture.Service->CreateSession("Protocol", std::make_shared<FResolver>());
	FBuildDefinitionBuilder Builder("Session.Fixture"); Builder.AddInput("Source", "Capture"); auto Request = std::move(Builder).Build().value();
	FOwner Owner; std::atomic_uint Calls = 0;
	Session.Build(Request, {}, {}, Owner, [&](auto Result) { EXPECT_EQ(Result.Status, EStatus::Ok); ++Calls; });
	Owner.Control.Wait(); EXPECT_EQ(Calls, 1u);
	{ FRequestBarrier Submission(Owner); Owner.LaunchTask("ProtocolTask", [&] { ++Calls; }); } Owner.Control.Wait(); EXPECT_EQ(Calls, 2u);
}

TEST(FRequestOwnerTests, PriorityBarrierReplaysChangesToRequestsAddedDuringForwarding)
{
	FRequestOwner Owner;
	auto Request = MakeRefCount<FOwnerTestRequest>(), Next = MakeRefCount<FOwnerTestRequest>();
	static_cast<IRequestOwner&>(Owner).Begin(Request);
	bool Registered = false; auto Applied = ERequestPriority::Normal;
	Next->OnPriority = [&](ERequestPriority Value) { Applied = Value; };
	Request->OnPriority = [&](ERequestPriority Value) {
		Owner.SetPriority(Value);
		if (!Registered) { Registered = true; static_cast<IRequestOwner&>(Owner).Begin(Next); }
	};
	{
		FRequestBarrier Barrier(Owner, ERequestBarrierFlags::Priority);
		Owner.SetPriority(ERequestPriority::High);
		EXPECT_TRUE(Registered); EXPECT_EQ(Applied, ERequestPriority::High);
		static_cast<IRequestOwner&>(Owner).End(Request); static_cast<IRequestOwner&>(Owner).End(Next);
	}
	EXPECT_TRUE(Owner.Poll());
}


TEST(FRequestOwnerTests, CancelJoinsScheduledTaskExecutionAndItsCallback)
{
	ASSERT_FALSE(IsTaskSchedulerRunning()); ASSERT_TRUE(InitializeTaskScheduler({.NumBackgroundWorkers = 1, .OversubscriptionRatio = 1.0f}));
	struct FShutdown { ~FShutdown() { ShutdownTaskScheduler(); } } Shutdown;
	FThreadEvent Entered, ReleaseWorker, BodyEntered, ReleaseBody, Returned;
	auto Blocker = Tasks::Launch("BlockWorker", [&] { Entered.Trigger(); ReleaseWorker.Wait(); }); Entered.Wait();
	FRequestOwner Owner; std::atomic_uint Calls = 0;
	Owner.LaunchTask("QueuedOwnerTask", [&] {
		EXPECT_TRUE(Owner.IsCanceled()); BodyEntered.Trigger(); ReleaseBody.Wait(); ++Calls;
	});
	std::jthread Canceler([&] { Owner.Cancel(); Returned.Trigger(); });
	const bool Started = BodyEntered.WaitFor(5.0);
	if (!Started) ReleaseWorker.Trigger();
	EXPECT_TRUE(Started); EXPECT_FALSE(Returned.WaitFor(0.05));
	ReleaseBody.Trigger(); ReleaseWorker.Trigger(); Canceler.join(); Blocker.Wait();
	EXPECT_EQ(Calls, 1u); EXPECT_TRUE(Owner.Poll());
}

TEST(FBuildSessionTests, ResolverFailureAndCancellationUseTheCompletionProtocol)
{
	class FResolver final : public IBuildInputResolver
	{
	public:
		EStatus Meta = EStatus::Ok, Data = EStatus::Error;
		auto ResolveInputMeta(const FBuildDefinition&, IRequestOwner&, FOnBuildInputMetaResolved&& Notify) const -> void override
		{ Notify({{{"Source", FXxHash128::HashBuffer("input"), "Fixture", 1, "Bytes", 1}}, Meta}); }
		auto ResolveInputData(const FBuildAction&, IRequestOwner&, FOnBuildInputDataResolved&& Notify) const -> void override { Notify({{}, Data}); }
	};
	for (bool Metadata : {false, true}) for (const auto Status : {EStatus::Error, EStatus::Canceled}) {
		FFixture Fixture; auto Resolver = std::make_shared<FResolver>();
		if (Metadata) Resolver->Meta = Status; else Resolver->Data = Status;
		auto Session = Fixture.Service->CreateSession("ResolveStatus", Resolver);
		FBuildDefinitionBuilder Builder("Session.Fixture"); Builder.AddInput("Source", "Capture"); auto Request = std::move(Builder).Build().value();
		FRequestOwner Owner; uint32 Calls = 0;
		Session.Build(Request, {}, EBuildPolicy::Build, Owner, [&](auto Result) {
			++Calls; EXPECT_EQ(Result.Status, Status); EXPECT_TRUE(Result.Output.IsValid()); EXPECT_TRUE(Result.Output.HasError());
			EXPECT_EQ(Result.CacheKey.IsValid(), !Metadata); EXPECT_FALSE(Owner.IsCanceled());
		});
		Owner.Wait(); EXPECT_EQ(Calls, 1u); EXPECT_EQ(Fixture.Function->Builds, 0u);
	}
}

TEST_F(FSingleWorkerBuildTests, CancellationDrainsAcceptedNativeTasks)
{
	FRequestOwner Owner;
	std::atomic_uint32_t Calls = 0;
	std::atomic_bool Returned = false;
	FThreadEvent Entered, Release;
	Owner.LaunchTask("RunningNativeTask", [&] { Entered.Trigger(); Release.Wait(); ++Calls; });
	Entered.Wait();
	Owner.LaunchTask("QueuedNativeTask", [&] { ++Calls; });
	std::jthread Canceler([&] { Owner.Cancel(); Returned = true; });
	while (!Owner.IsCanceled()) std::this_thread::yield();
	EXPECT_FALSE(Returned.load());
	Release.Trigger(); Canceler.join();
	EXPECT_EQ(Calls.load(), 2u); EXPECT_TRUE(Returned.load()); EXPECT_TRUE(Owner.Poll());
}

TEST(FBuildSessionTests, EarlyCompletionReplaysPriorityToContinuations)
{
	FFixture Fixture; auto Session = Fixture.Session(); FRequestOwner Owner(ERequestPriority::Low);
	auto Next = MakeRefCount<FOwnerTestRequest>(); ERequestPriority Applied = ERequestPriority::Low;
	Next->OnPriority = [&](auto Priority) { Applied = Priority; };
	Session->Build(Definition(), {}, EBuildPolicy(uint8{0x80}), Owner, [&](auto Result) {
		EXPECT_EQ(Result.Status, EStatus::Error); Owner.SetPriority(ERequestPriority::High);
		static_cast<IRequestOwner&>(Owner).Begin(Next);
	});
	EXPECT_EQ(Applied, ERequestPriority::High);
	static_cast<IRequestOwner&>(Owner).End(Next); Owner.Wait();
}
