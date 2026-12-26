#include "BuildCacheRecordPrivate.h"
#include "DerivedDataBuildSession.h"

#include "DerivedDataBuildExecutionPrivate.h"
#include "CacheDispatchPrivate.h"
#include "BuildServiceBackendPrivate.h"
#include "RequestOwnerPrivate.h"
#include "CacheDiagnosticsPrivate.h"
#include "DerivedDataCache/DerivedDataCache.h"

namespace Durin::DerivedData
{
	namespace Private
	{
		struct FBuildSessionState
		{
			std::string Name;
			FBuildRegistrySnapshot Registry;
			std::shared_ptr<const IBuildInputResolver> Resolver;
			std::shared_ptr<IBuildScheduler> Scheduler;
			std::shared_ptr<ICache> Cache;
			FBuildRequestLimits Limits;
			FBuildOutputValidator ValidateOutput;
		};
		struct FBuildRequestState : IBuildJob
		{
			FBuildRequestState(IRequestOwner& Owner, std::variant<FBuildDefinition, FBuildAction> InRequest, FBuildInputs InInputs, FBuildPolicy InPolicy)
				: Group(Owner), Inputs(std::move(InInputs)), Policy(InPolicy)
			{
				if (auto* Value = std::get_if<FBuildDefinition>(&InRequest)) Definition = std::move(*Value);
				else { Action = std::get<FBuildAction>(std::move(InRequest)); CacheKey = Action->GetKey(); }
			}
			auto Pin() -> std::shared_ptr<FBuildRequestState>
			{ return std::static_pointer_cast<FBuildRequestState>(shared_from_this()); }
			auto GetFunction() const -> std::string_view override { return FunctionName; }
			auto SetError(std::string Diagnostic) -> void override { Fail(std::move(Diagnostic)); }

			using FSchedulePhase = void (IBuildJobSchedule::*)();
			auto Schedule(FSchedulePhase Phase, TMoveOnlyFunction<void()> Next) -> void
			{
				std::shared_ptr<IBuildJobSchedule> Active;
				{
					std::lock_guard Lock(Mutex);
					if (!Callback) return;
					require(!PendingStep);
					PendingStep = std::move(Next);
					Active = JobSchedule;
				}
				// Inline progression may finish the job before the scheduling call returns.
				((*Active).*Phase)();
			}
			auto StepExecution() -> void override
			{
				TMoveOnlyFunction<void()> Step;
				{
					std::lock_guard Lock(Mutex);
					if (!Callback) return;
					require(PendingStep);
					Step = std::exchange(PendingStep, {});
				}
				try
				{
					if (Group.IsCanceled()) Fail("Build canceled.", EStatus::Canceled);
					else Step();
				}
				catch (...) { Fail("Build execution failed."); }
			}
			IRequestOwner& Group;
			std::string FunctionName;
			std::shared_ptr<IBuildJobSchedule> JobSchedule;
			TMoveOnlyFunction<void()> PendingStep;
			std::mutex Mutex;
			std::shared_ptr<FBuildSessionState> Session;
			std::optional<FBuildDefinition> Definition;
			std::optional<FBuildAction> Action;
			FBuildInputs Inputs;
			FBuildPolicy Policy;
			FCacheKey CacheKey; // Completion identity survives retiring action metadata.
			bool CacheQuerySubmitted = false; // Protected by Mutex.
			std::optional<FBuildCompleteParams> LocalCompletion;
			FBuildCompletionCallback Callback;
			auto Finish(FBuildCompleteParams Completion) -> void
			{
				FBuildCompletionCallback Notify;
				std::shared_ptr<IBuildJobSchedule> FinishedSchedule;
				{
					std::optional<FBuildDefinition> RetiredDefinition;
					std::optional<FBuildAction> RetiredAction;
					FBuildInputs RetiredInputs;
					std::optional<FBuildCompleteParams> RetiredCompletion;
					{ std::lock_guard Lock(Mutex); if (!Callback) return;
						const bool Canceled = Group.IsCanceled() || Completion.Status == EStatus::Canceled;
						// Cache store is best-effort once local production has succeeded.
						if (LocalCompletion) Completion = std::move(*LocalCompletion);
						if (CacheQuerySubmitted) Completion.BuildStatus |= EBuildExecutionFlags::CacheQuery;
						if (Canceled) Completion = FBuildCompleteParams::Canceled(Completion.CacheKey, Completion.BuildStatus, std::move(Completion.Output));
						Notify = std::exchange(Callback, {});
						FinishedSchedule = std::move(JobSchedule);
						PendingStep = {};
						RetiredDefinition = std::exchange(Definition, {});
						RetiredAction = std::exchange(Action, {});
						RetiredInputs = std::exchange(Inputs, {});
						RetiredCompletion = std::exchange(LocalCompletion, {});
					}
				}
				if (FinishedSchedule) FinishedSchedule->EndJob();
				try { Notify(std::move(Completion)); } catch (...) {}
			}
			auto Fail(std::string Diagnostic, EStatus Status = EStatus::Error) -> void
			{
				FCacheKey Key;
				{ std::lock_guard Lock(Mutex); if (!Callback) return;
					Key = CacheKey;
				}
				Finish(Status == EStatus::Canceled ? FBuildCompleteParams::Canceled(Key, EBuildExecutionFlags::None) : FBuildCompleteParams::Error(Key, EBuildExecutionFlags::None, std::move(Diagnostic)));
			}
			auto Start() -> void
			{
				if (Group.IsCanceled()) { Finish(FBuildCompleteParams::Canceled({}, EBuildExecutionFlags::None)); return; }
				if (Action || Inputs.IsValid() || Definition->GetSources().empty()) { ScheduleKey({}); return; }
				Schedule(&IBuildJobSchedule::ScheduleResolveInputMeta, [this] { ResolveMeta(); });
			}
			auto ResolveMeta() -> void
			{
				if (!Session->Resolver) { Fail("No build input resolver is available."); return; }
				Session->Resolver->ResolveInputMeta(*Definition, Group, [Self = Pin()](FBuildInputMetaResolvedParams&& Params) {
					try {
						if (Params.Status != EStatus::Ok) { Self->Fail("Build input metadata resolution failed.", Params.Status); return; }
						Self->ScheduleKey(std::move(Params.Inputs));
					} catch (...) { Self->Fail("Build input metadata completion failed."); }
				});
			}
			auto ScheduleKey(std::vector<FBuildInputReference> Identities) -> void
			{
				Schedule(&IBuildJobSchedule::ScheduleResolveKey, [this, Identities = std::move(Identities)]() mutable {
					Prepare(std::move(Identities));
				});
			}
			auto Prepare(std::vector<FBuildInputReference> Identities) -> void
			{
				{ std::lock_guard Lock(Mutex); if (!Callback) return; }
				if (Action) {
					if (Action->GetBuildSystemVersion() != CurrentBuildSystemVersion) { Fail("Build action does not match the build system version."); return; }
					const auto Entry = Session->Registry.Find(Action->GetFunction().Name);
					if (!Entry) { Fail("Build function is not registered."); return; }
					if (Action->GetFunction() != Entry->Descriptor) { Fail("Build action does not match the registered function."); return; }
				}
				else {
					if (Inputs.IsValid())
					{
						for (const auto& Input : Inputs.GetInputs()) Identities.push_back(Input.Identity);
					}
					auto Prepared = PrepareBuildAction(*Definition, Session->Registry, Identities);
					if (!Prepared) { Fail(std::move(Prepared.error())); return; }
					{ std::lock_guard Lock(Mutex); if (!Callback) return; Action = std::move(*Prepared); CacheKey = Action->GetKey(); }
				}
				if (!Policy.Has(EBuildPolicy::CacheQuery)) { ResolveData(); return; }
				Schedule(&IBuildJobSchedule::ScheduleCacheQuery, [this] { QueryCache(); });
			}
			auto QueryCache() -> void
			{
				const std::array Requests{FCacheGetRequest{.Key = Action->GetKey(), .Name = Action->GetFunction().Name}};
				{ std::lock_guard Lock(Mutex); CacheQuerySubmitted = true; }
				Session->Cache->Get(Requests, Group, [Self = Pin()](FCacheGetResponse Response) {
					try { Self->ReceiveCache(std::move(Response)); } catch (...) { Self->Fail("Cache response failed."); }
				});
			}
			auto ReceiveCache(FCacheGetResponse Response) -> void
			{
				{ std::lock_guard Lock(Mutex); if (!Callback) return; }
				if (Group.IsCanceled() || Response.Status == EStatus::Canceled) { Finish(FBuildCompleteParams::Canceled(Action->GetKey(), EBuildExecutionFlags::None)); return; }
				if (Response.Status == EStatus::Ok) {
					auto Output = ReadBuildOutput(Action->GetKey(), Response.Record, Session->Limits.Output);
					const bool SchemaMismatch = Output && (Output->GetSchema() != Action->GetFunction().OutputType || Output->GetSchemaVersion() != Action->GetFunction().OutputSchema);
					if (Output && !SchemaMismatch && !Output->HasError())
					{
						if (!Session->ValidateOutput) return AcceptHit(std::move(*Output));
						// Keep product parsing off the cache I/O worker. The same action and
						// resolver remain available until the hit has been accepted.
						return Schedule(&IBuildJobSchedule::ScheduleValidateCacheHit, [this, Candidate = std::move(*Output)]() mutable {
							auto Error = Session->ValidateOutput(*Action, Candidate, EBuildOutputSource::Cache);
							if (Error.empty()) return AcceptHit(std::move(Candidate));
							Candidate = {};
							ObserveCache(CacheKey, ECacheObservation::RecordRejected);
							if (!Policy.Has(EBuildPolicy::BuildLocal) && !Group.IsCanceled()) return Fail(std::move(Error));
							CacheMiss();
						});
					}
					ObserveCache(CacheKey, SchemaMismatch ? ECacheObservation::SchemaRejected : ECacheObservation::RecordRejected);
				}
				CacheMiss();
			}
			auto AcceptHit(FBuildOutput Output) -> void
			{
				Finish({CacheKey, std::move(Output), EBuildExecutionFlags::CacheQueryHit, EStatus::Ok});
			}
			auto CacheMiss() -> void
			{
				if (!Group.IsCanceled() && Policy.Has(EBuildPolicy::BuildLocal)) ObserveCache(CacheKey, ECacheObservation::Fallback);
				ResolveData();
			}
			auto ResolveData() -> void
			{
				bool HasInputs;
				{ std::lock_guard Lock(Mutex); if (!Callback) return; HasInputs = Inputs.IsValid(); }
				if (Group.IsCanceled()) { Finish(FBuildCompleteParams::Canceled(Action->GetKey(), EBuildExecutionFlags::None)); return; }
				if (!Policy.Has(EBuildPolicy::BuildLocal)) { Fail("No usable cache value is available and local build is disabled."); return; }
				if (HasInputs || Action->GetInputs().empty()) { ScheduleLocal(); return; }
				if (!Session->Resolver) { Fail("Build input payloads are unavailable."); return; }
				Schedule(&IBuildJobSchedule::ScheduleResolveInputData, [this] { ResolvePayloads(); });
			}
			auto ResolvePayloads() -> void
			{
				Session->Resolver->ResolveInputData(*Action, Group, [Self = Pin()](FBuildInputDataResolvedParams&& Params) {
					try {
						if (Params.Status != EStatus::Ok) { Self->Fail("Build input data resolution failed.", Params.Status); return; }
						auto Resolved = FBuildInputs::FromInputs(std::move(Params.Inputs));
						{ std::lock_guard Lock(Self->Mutex); if (!Self->Callback) return; Self->Inputs = std::move(Resolved); }
						Self->ScheduleLocal();
					} catch (...) { Self->Fail("Build input data completion failed."); }
				});
			}
			auto ScheduleLocal() -> void
			{
				Schedule(&IBuildJobSchedule::ScheduleExecuteLocal, [this] { RunLocal(); });
			}
			auto RunLocal() -> void
			{
				FBuildInputs Resolved;
				std::optional<FBuildAction> LocalAction;
				{ std::lock_guard Lock(Mutex); if (!Callback) return; Resolved = std::exchange(Inputs, {}); LocalAction = std::exchange(Action, {}); }
				const auto Key = CacheKey;
				try {
					auto Completion = ExecuteBuildLocal(*LocalAction, Session->Registry, std::move(Resolved), Policy, Session->Limits, Group);
					if (Completion.Status == EStatus::Ok && Session->ValidateOutput && !Group.IsCanceled())
					{
						auto Error = Session->ValidateOutput(*LocalAction, Completion.Output, EBuildOutputSource::Local);
						if (!Error.empty())
							return Finish(FBuildCompleteParams::Error(Key, Completion.BuildStatus, std::move(Error), std::move(Completion.Output)));
					}
					if (Group.IsCanceled() || Completion.Status != EStatus::Ok || !Policy.Has(EBuildPolicy::CacheStoreOnBuild) || Completion.Output.HasLogs()) { LocalAction.reset(); Finish(std::move(Completion)); return; }
					auto Record = MakeBuildCacheRecord(Completion.CacheKey, Completion.Output, Session->Limits.Output);
					if (!Record) { LocalAction.reset(); Finish(std::move(Completion)); return; }
					const std::string Name(LocalAction->GetFunction().Name); LocalAction.reset();
					FCachePutRequest Request{.Record = std::move(*Record), .Policy = ECachePolicy::Store, .Name = Name};
					{ std::lock_guard Lock(Mutex); if (!Callback) return; LocalCompletion = std::move(Completion); Definition.reset(); }
					Schedule(&IBuildJobSchedule::ScheduleCacheStore, [this, Request = std::move(Request)] {
						{ std::lock_guard Lock(Mutex); LocalCompletion->BuildStatus |= EBuildExecutionFlags::CacheStore; }
						Session->Cache->Put(std::span(&Request, 1), Group, [Self = Pin()](FCachePutResponse Response) { Self->FinishStore(Response.Status); });
					});
				} catch (...) { Finish(FBuildCompleteParams::Error(Key, EBuildExecutionFlags::None, "Local build execution failed.")); }
			}
			auto FinishStore(EStatus Status) -> void
			{
				std::optional<FBuildCompleteParams> Completion;
				{ std::lock_guard Lock(Mutex); if (!Callback || !LocalCompletion) return; Completion = std::exchange(LocalCompletion, {}); }
				if (Status == EStatus::Ok) Completion->BuildStatus |= EBuildExecutionFlags::CacheStoreHit;
				Finish(std::move(*Completion));
			}
		};
	}

	namespace Private
	{
		class FBuild final : public IBuild
		{
		public:
			explicit FBuild(FBuildServiceOptions InOptions, std::shared_ptr<ICacheBackend> InBackend = {},
				bool InUseRegisteredFunctions = false)
				: Options(std::move(InOptions)), Backend(std::move(InBackend)), UseRegisteredFunctions(InUseRegisteredFunctions) {}
			auto Register(std::shared_ptr<const IBuildFunction> Function)
				-> std::expected<void, std::string> override
			{
				if (UseRegisteredFunctions)
					return std::unexpected("Publish a build function factory for this service.");
				return Registry.Register(std::move(Function));
			}
			auto CreateAction(const FBuildDefinition& Definition, std::span<const FBuildInputReference> Identities)
				-> std::expected<FBuildAction, std::string> override
			{
				return PrepareBuildAction(Definition, GetRegistrySnapshot(), Identities);
			}
			auto CreateSession(std::string Name, std::shared_ptr<const IBuildInputResolver> Resolver,
				std::shared_ptr<IBuildScheduler> Scheduler, FBuildSessionOptions SessionOptions) -> FBuildSession override
			{
				auto Snapshot = GetRegistrySnapshot();
				auto SessionCache = SessionOptions.Cache ? std::move(SessionOptions.Cache) : Options.Cache;
				if (!SessionCache) {
					std::lock_guard Lock(Mutex);
					if (!Cache) Cache = Private::CreateCacheForBackend(Backend,
						Options.CacheDispatchLimits, Options.CacheLimits);
					SessionCache = Cache;
				}
				auto SessionState = std::make_shared<Private::FBuildSessionState>();
				SessionState->Name = std::move(Name);
				SessionState->Limits = SessionOptions.BuildLimits.value_or(Options.BuildLimits);
				SessionState->Registry = std::move(Snapshot);
				SessionState->Resolver = std::move(Resolver);
				SessionState->Scheduler = Scheduler ? std::move(Scheduler) : DefaultScheduler;
				SessionState->Cache = std::move(SessionCache);
				SessionState->ValidateOutput = std::move(SessionOptions.ValidateOutput);
				return FBuildSession(std::move(SessionState));
			}
		private:
			auto GetRegistrySnapshot() -> FBuildRegistrySnapshot
			{
				return UseRegisteredFunctions ? GetBuildFunctionRegistrySnapshot() : Registry.Freeze();
			}
			std::mutex Mutex;
			FBuildRegistry Registry;
			FBuildServiceOptions Options;
			const std::shared_ptr<IBuildScheduler> DefaultScheduler = CreateTaskBuildScheduler();
			std::shared_ptr<ICache> Cache;
			std::shared_ptr<ICacheBackend> Backend;
			const bool UseRegisteredFunctions;
		};
	}

	auto CreateBuild(FBuildServiceOptions Options) -> std::shared_ptr<IBuild>
	{ return std::make_shared<Private::FBuild>(std::move(Options)); }

	auto Private::CreateBuildForBackend(FBuildBackendOptions Options) -> std::shared_ptr<IBuild>
	{
		return std::make_shared<Private::FBuild>(FBuildServiceOptions{.BuildLimits = Options.BuildLimits.value_or(FBuildRequestLimits{}), .CacheDispatchLimits = Options.CacheDispatchLimits, .CacheLimits = Options.CacheLimits}, std::move(Options.Cache));
	}
	auto GetBuild() -> IBuild&
	{
		static Private::FBuild Build = [] {
			(void)Private::GetBuildFunctionRegistrySnapshot();
			return Private::FBuild({}, {}, true);
		}();
		return Build;
	}

	auto FBuildSessionFactory::CreateSession(std::string Name, std::shared_ptr<const IBuildInputResolver> Resolver,
		FBuildOutputValidator ValidateOutput) -> FBuildSession
	{
		std::shared_ptr<ICache> SessionCache;
		{
			std::lock_guard Lock(Mutex);
			if (!Cache) Cache = Private::CreateCacheForBackend({}, Dispatch);
			SessionCache = Cache;
		}
		return GetBuild().CreateSession(std::move(Name), std::move(Resolver), {},
			{.BuildLimits = Limits, .Cache = std::move(SessionCache), .ValidateOutput = std::move(ValidateOutput)});
	}

	auto FBuildSessionFactory::Reset(std::shared_ptr<ICache> Replacement) -> void
	{
		std::lock_guard Lock(Mutex);
		Cache.swap(Replacement); // Release the old dispatcher after unlocking.
	}

	FBuildSession::FBuildSession(std::shared_ptr<Private::FBuildSessionState> InState) : State(std::move(InState)) {}
	FBuildSession::~FBuildSession() = default;
	auto FBuildSession::Build(const FBuildDefinition& Definition, const FBuildInputs& Inputs, const FBuildPolicy& Policy, IRequestOwner& Owner, FBuildCompletionCallback&& Completion) -> void
	{ BuildImpl(Definition, std::move(Completion), Inputs, Policy, Owner); }
	auto FBuildSession::Build(const FBuildAction& Action, const FBuildInputs& Inputs, const FBuildPolicy& Policy, IRequestOwner& Owner, FBuildCompletionCallback&& Completion) -> void
	{ BuildImpl(Action, std::move(Completion), Inputs, Policy, Owner); }
	auto FBuildSession::BuildImpl(std::variant<FBuildDefinition, FBuildAction> BuildRequest, FBuildCompletionCallback Completion, FBuildInputs Inputs, FBuildPolicy Policy, IRequestOwner& RequestOwner) -> void
	{
		if (!Completion) Completion = [](FBuildCompleteParams&&) {};
		FRequestBarrier Barrier(RequestOwner, ERequestBarrierFlags::Priority);
		auto Owner = State;
		auto Request = std::make_shared<Private::FBuildRequestState>(RequestOwner, std::move(BuildRequest), std::move(Inputs), Policy);
		Request->Callback = std::move(Completion);
		try {
			Request->Session = Owner;
			Request->FunctionName = Request->Definition ? Request->Definition->GetFunctionName() : Request->Action->GetFunction().Name;
			Request->JobSchedule = Owner->Scheduler->BeginJob(*Request, RequestOwner);
			if (!Request->JobSchedule) { Request->Fail("Build scheduler could not begin the job."); return; }
			auto Fail = [&](std::string Diagnostic) { Request->Finish(FBuildCompleteParams::Error({}, EBuildExecutionFlags::None, std::move(Diagnostic))); };
			if ((Policy.GetFlags() & ~EBuildPolicy::Default) != EBuildPolicy::None) { Fail("Unsupported build policy flags."); return; }
			if (RequestOwner.IsCanceled()) { Request->Finish(FBuildCompleteParams::Canceled({}, EBuildExecutionFlags::None)); return; }
			Request->Start();
		}
		catch (...) { Request->Fail("Build submission failed."); }
	}
	auto FBuildSession::GetName() const -> std::string_view { return State->Name; }
}
