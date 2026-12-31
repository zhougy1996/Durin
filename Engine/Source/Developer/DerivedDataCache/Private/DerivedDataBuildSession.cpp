#include "DerivedDataBuildSession.h"

#include "DerivedDataBuildExecutionPrivate.h"
#include "CacheDispatchPrivate.h"
#include "DerivedDataRequestOwner.h"
#include "CacheDiagnosticsPrivate.h"
#include "DerivedDataCache/DerivedDataCache.h"

namespace Durin::DerivedData
{
	namespace Private
	{
		struct FBuildSessionState
		{
			std::string Name;
			std::shared_ptr<const FBuildRegistry> Registry;
			std::shared_ptr<const IBuildInputResolver> Resolver;
			std::shared_ptr<IBuildScheduler> Scheduler;
			std::shared_ptr<ICache> Cache;
			FBuildRequestLimits Limits;
			FBuildOutputValidator ValidateOutput;
		};
		struct FBuildRequestState : IBuildJob
		{
			FBuildRequestState(std::shared_ptr<FBuildSessionState> InSession, IRequestOwner& Owner,
				std::variant<FBuildDefinition, FBuildAction> InRequest, FBuildInputs InInputs,
				FBuildPolicy InPolicy, FBuildCompletionCallback InCallback)
				: Group(Owner), Session(std::move(InSession)), Inputs(std::move(InInputs)),
				  Policy(InPolicy), Callback(std::move(InCallback))
			{
				if (auto* Value = std::get_if<FBuildDefinition>(&InRequest)) Definition = std::move(*Value);
				else { Action = std::get<FBuildAction>(std::move(InRequest)); Result.CacheKey = Action->GetKey(); }
			}
			auto Pin() -> std::shared_ptr<FBuildRequestState>
			{ return std::static_pointer_cast<FBuildRequestState>(shared_from_this()); }
			auto GetFunction() const -> std::string_view override { return Entry->Descriptor.Name; }
			auto SetError(std::string Diagnostic) -> void override { Fail(std::move(Diagnostic)); }

			IRequestOwner& Group;
			std::shared_ptr<const FRegisteredBuildFunction> Entry;
			std::shared_ptr<FBuildSessionState> Session;
			std::unique_ptr<IBuildJobSchedule> JobSchedule;
			TMoveOnlyFunction<void()> PendingStep;
			std::optional<FBuildDefinition> Definition;
			std::optional<FBuildAction> Action;
			FBuildInputs Inputs;
			FBuildPolicy Policy;
			FBuildCompleteParams Result;
			FBuildCompletionCallback Callback;

			// Each phase hands off once. The next step can run inline before the hook returns.
			using FSchedulePhase = void (IBuildJobSchedule::*)();
			auto Schedule(FSchedulePhase Phase, TMoveOnlyFunction<void()> Next) -> void
			{
				require(!PendingStep);
				PendingStep = std::move(Next);
				((*JobSchedule).*Phase)();
			}
			auto StepExecution() -> void override
			{
				require(PendingStep);
				try
				{
					if (Group.IsCanceled()) return Cancel();
					auto Step = std::exchange(PendingStep, {});
					Step();
				}
				catch (...) { Fail("Build execution failed."); }
			}
			auto ReleaseInputs() -> void
			{
				Definition.reset();
				Action.reset();
				Inputs = {};
			}
			auto Finish(EStatus Status = EStatus::Ok) -> void
			{
				auto Notify = std::exchange(Callback, {});
				if (!Notify) return;
				PendingStep = {};
				ReleaseInputs();
				Result.Status = Group.IsCanceled() || Status == EStatus::Canceled ? EStatus::Canceled
					: Result.Output.HasError() ? EStatus::Error : EStatus::Ok;
				try { Notify(std::exchange(Result, {})); } catch (...) {}
				Notify = {};
				if (JobSchedule) JobSchedule->EndJob();
			}
			auto Fail(std::string Diagnostic, EStatus Status = EStatus::Error) -> void
			{
				// A store failure cannot replace an accepted local output.
				if (!Result.Output.IsValid()) Result.Output = FBuildOutput::MakeError(std::move(Diagnostic));
				Finish(Status);
			}
			auto Cancel() -> void { Fail("Build was canceled.", EStatus::Canceled); }
			auto Start() -> void
			{
				const std::string_view Name = Definition ? Definition->GetFunctionName() : Action->GetFunction().Name;
				Entry = Session->Registry->Find(Name);
				if (!Entry) return Fail("Build function is not registered.");
				JobSchedule = Session->Scheduler->BeginJob(*this, Group);
				if (!JobSchedule) return Fail("Build scheduler could not begin the job.");
				if ((Policy.GetFlags() & ~EBuildPolicy::Default) != EBuildPolicy::None) return Fail("Unsupported build policy flags.");
				if (Group.IsCanceled()) return Cancel();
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
				if (Action) {
					if (Action->GetBuildSystemVersion() != CurrentBuildSystemVersion) { Fail("Build action does not match the build system version."); return; }
					if (Action->GetFunction() != Entry->Descriptor) { Fail("Build action does not match the registered function."); return; }
				}
				else {
					if (Inputs.IsValid())
					{
						for (const auto& Input : Inputs.GetInputs()) Identities.push_back(Input.Identity);
					}
					auto Prepared = PrepareBuildAction(*Definition, Entry->Descriptor, Identities);
					if (!Prepared) { Fail(std::move(Prepared.error())); return; }
					Action = std::move(*Prepared);
					Result.CacheKey = Action->GetKey();
				}
				if (!Policy.Has(EBuildPolicy::CacheQuery)) { ResolveData(); return; }
				Schedule(&IBuildJobSchedule::ScheduleCacheQuery, [this] { QueryCache(); });
			}
			auto QueryCache() -> void
			{
				const std::array Requests{FCacheGetRequest{.Key = Result.CacheKey, .Name = Entry->Descriptor.Name}};
				Result.BuildStatus |= EBuildExecutionFlags::CacheQuery;
				Session->Cache->Get(Requests, Group, [Self = Pin()](FCacheGetResponse Response) {
					try { Self->ReceiveCache(std::move(Response)); } catch (...) { Self->Fail("Cache response failed."); }
				});
			}
			auto ReceiveCache(FCacheGetResponse Response) -> void
			{
				if (Group.IsCanceled() || Response.Status == EStatus::Canceled) { Cancel(); return; }
				if (Response.Status == EStatus::Ok) {
					if (Response.Record.GetKey() != Result.CacheKey || std::ranges::any_of(Response.Record.GetValues(),
						[](const auto& Item) { return !Item.Value.HasData(); }))
					{
						ObserveCache(Result.CacheKey, ECacheObservation::RecordRejected);
						return CacheMiss();
					}
					auto Output = FBuildOutput::Load(Response.Record, Session->Limits.Output);
					const bool SchemaMismatch = Output && (Output->GetSchema() != Action->GetFunction().OutputType || Output->GetSchemaVersion() != Action->GetFunction().OutputSchema);
					if (Output && !SchemaMismatch)
					{
						if (Output->HasError() || !Session->ValidateOutput) return AcceptHit(std::move(*Output));
						// Keep product parsing off the cache I/O worker. The same action and
						// resolver remain available until the hit has been accepted.
						return Schedule(&IBuildJobSchedule::ScheduleValidateCacheHit, [this, Candidate = std::move(*Output)]() mutable {
							auto Error = Session->ValidateOutput(*Action, Candidate, EBuildOutputSource::Cache);
							if (Error.empty()) return AcceptHit(std::move(Candidate));
							Candidate = {};
							ObserveCache(Result.CacheKey, ECacheObservation::RecordRejected);
							if (!Policy.Has(EBuildPolicy::BuildLocal) && !Group.IsCanceled()) return Fail(std::move(Error));
							CacheMiss();
						});
					}
					ObserveCache(Result.CacheKey, SchemaMismatch ? ECacheObservation::SchemaRejected : ECacheObservation::RecordRejected);
				}
				CacheMiss();
			}
			auto AcceptHit(FBuildOutput Output) -> void
			{
				Result.Output = std::move(Output);
				Result.BuildStatus |= EBuildExecutionFlags::CacheQueryHit;
				Finish();
			}
			auto CacheMiss() -> void
			{
				if (!Group.IsCanceled() && Policy.Has(EBuildPolicy::BuildLocal)) ObserveCache(Result.CacheKey, ECacheObservation::Fallback);
				ResolveData();
			}
			auto ResolveData() -> void
			{
				if (Group.IsCanceled()) return Cancel();
				if (!Policy.Has(EBuildPolicy::BuildLocal)) { Fail("No usable cache value is available and local build is disabled."); return; }
				if (Inputs.IsValid() || Action->GetInputs().empty()) { ScheduleLocal(); return; }
				if (!Session->Resolver) { Fail("Build input payloads are unavailable."); return; }
				Schedule(&IBuildJobSchedule::ScheduleResolveInputData, [this] { ResolvePayloads(); });
			}
			auto ResolvePayloads() -> void
			{
				Session->Resolver->ResolveInputData(*Action, Group, [Self = Pin()](FBuildInputDataResolvedParams&& Params) {
					try {
						if (Params.Status != EStatus::Ok) { Self->Fail("Build input data resolution failed.", Params.Status); return; }
						Self->Inputs = FBuildInputs::FromInputs(std::move(Params.Inputs));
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
				auto Output = ExecuteBuildLocal(*Action, *Entry->Function, Inputs, Session->Limits, Group, Result.BuildStatus);
				if (!Output.HasError() && Session->ValidateOutput && !Group.IsCanceled())
				{
					auto Error = Session->ValidateOutput(*Action, Output, EBuildOutputSource::Local);
					if (!Error.empty()) return Fail(std::move(Error));
				}
				Result.Output = std::move(Output);
				if (Group.IsCanceled() || Result.Output.HasError() || Result.Output.HasLogs() || !Policy.Has(EBuildPolicy::CacheStoreOnBuild))
					return Finish();

				ReleaseInputs();
				Schedule(&IBuildJobSchedule::ScheduleCacheStore, [this] { Store(); });
			}
			auto Store() -> void
			{
				auto Record = Result.Output.Save(Result.CacheKey);
				if (!Record) return Finish();
				const FCachePutRequest Request{.Record = std::move(*Record), .Policy = ECachePolicy::Store, .Name = Entry->Descriptor.Name};
				Result.BuildStatus |= EBuildExecutionFlags::CacheStore;
				Session->Cache->Put(std::span(&Request, 1), Group, [Self = Pin()](FCachePutResponse Response) {
					if (Response.Status == EStatus::Ok) Self->Result.BuildStatus |= EBuildExecutionFlags::CacheStoreHit;
					Self->Finish();
				});
			}
		};
	}

	namespace Private
	{
		class FBuild final : public IBuild
		{
		public:
			explicit FBuild(FBuildServiceOptions Options, bool DiscoverFactories = false)
				: Registry(std::make_shared<FBuildRegistry>(DiscoverFactories)), Limits(Options.BuildLimits),
				  Cache(Options.Cache ? std::move(Options.Cache) : GetSharedCache()) {}
			auto Register(std::shared_ptr<const IBuildFunction> Function)
				-> std::expected<void, std::string> override
			{
				return Registry->Register(std::move(Function));
			}
			auto CreateAction(const FBuildDefinition& Definition, std::span<const FBuildInputReference> Identities)
				-> std::expected<FBuildAction, std::string> override
			{
				const auto Entry = Registry->Find(Definition.GetFunctionName());
				if (!Entry) return std::unexpected("Build function is not registered.");
				return PrepareBuildAction(Definition, Entry->Descriptor, Identities);
			}
			auto CreateSession(std::string Name, std::shared_ptr<const IBuildInputResolver> Resolver,
				std::shared_ptr<IBuildScheduler> Scheduler, FBuildSessionOptions SessionOptions) -> FBuildSession override
			{
				auto SessionState = std::make_shared<Private::FBuildSessionState>();
				SessionState->Name = std::move(Name);
				SessionState->Limits = SessionOptions.BuildLimits.value_or(Limits);
				SessionState->Registry = Registry;
				SessionState->Resolver = std::move(Resolver);
				SessionState->Scheduler = Scheduler ? std::move(Scheduler) : DefaultScheduler;
				SessionState->Cache = SessionOptions.Cache ? std::move(SessionOptions.Cache) : Cache;
				SessionState->ValidateOutput = std::move(SessionOptions.ValidateOutput);
				return FBuildSession(std::move(SessionState));
			}
		private:
			const std::shared_ptr<FBuildRegistry> Registry;
			const FBuildRequestLimits Limits;
			const std::shared_ptr<ICache> Cache;
			const std::shared_ptr<IBuildScheduler> DefaultScheduler = CreateTaskBuildScheduler();
		};
	}

	auto CreateBuild(FBuildServiceOptions Options) -> std::shared_ptr<IBuild>
	{ return std::make_shared<Private::FBuild>(std::move(Options)); }

	auto GetBuild() -> IBuild&
	{
		static Private::FBuild Build({}, true);
		return Build;
	}

	auto FBuildSessionFactory::CreateSession(std::string Name, std::shared_ptr<const IBuildInputResolver> Resolver,
		FBuildOutputValidator ValidateOutput) -> FBuildSession
	{
		std::shared_ptr<ICache> SessionCache;
		{
			std::lock_guard Lock(Mutex);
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
		auto Request = std::make_shared<Private::FBuildRequestState>(State, RequestOwner, std::move(BuildRequest),
			std::move(Inputs), Policy, std::move(Completion));
		try { Request->Start(); }
		catch (...) { Request->Fail("Build submission failed."); }
	}
	auto FBuildSession::GetName() const -> std::string_view { return State->Name; }
}
