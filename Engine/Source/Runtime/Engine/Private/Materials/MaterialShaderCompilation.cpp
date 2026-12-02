#include "Shader/ShaderCompilingManager.h"
#include "Materials/MaterialCompilation.h"
#include "Materials/MaterialShaderMap.h"
#include "Materials/MaterialCompileLifecycle.h"
#include "MaterialPreparedProgram.h"
#include "MaterialCompileTestSupport.h"
#include "MaterialCollectionBinding.h"

#if DURIN_WITH_EDITOR
	#include "DerivedDataRequestOwner.h"
	#include "MaterialTranslation.h"
	#include "MaterialTranslationCodec.h"
	#include "Shader/IShaderBuildModule.h"
	#include "Threading/Task.h"
#endif

namespace Durin
{
	using namespace MaterialBuildPrivate;
	FMaterialCompilation::FMaterialCompilation() = default;
	FMaterialCompilation::~FMaterialCompilation() = default;
	namespace {
		std::mutex CompletionHookMutex;
		std::function<void(EMaterialQualityLevel, bool)> CompletionHook;
	}
	auto MaterialBuildPrivate::SetMaterialBuildCompletionHookForTests(std::function<void(EMaterialQualityLevel, bool)> Hook) -> void
	{ std::lock_guard Lock(CompletionHookMutex); CompletionHook = std::move(Hook); }
	namespace
	{
		auto CanceledMaterial() -> FMaterialCompilerResult
		{ return {.Status = EMaterialProgramStatus::Canceled}; }
		auto FailedMaterial(std::string Diagnostic = {}) -> FMaterialCompilerResult
		{ return {.Diagnostics = {{.Message = Diagnostic.empty() ? "Material compile admission rejected." : std::move(Diagnostic)}}}; }
	}


#if DURIN_WITH_EDITOR
	static auto BindRequestShaderMap(FMaterialBuildResult& Build, const MIR::FCompilerInput& Input) -> void
	{
		if (Build && !BindMaterialShaderMap(Build.Output.Resource, Build.Output.Resource.ShaderMap, Input.Environment, Input.Collections,
			EMaterialCollectionSource::RequestSnapshot, Build.Output.Diagnostics)) {
			Build.Output.Status = EMaterialProgramStatus::Error;
			Build.Output.Resource = {};
			Build.RetainedHit = false;
		}
	}
#endif

	auto FMaterialShaderMap::FindCompilingShaderMap(uint64 Id) -> std::shared_ptr<const FMaterialShaderMap>
	{
#if DURIN_WITH_EDITOR
		auto& Manager = FShaderCompilingManager::Get();
		std::lock_guard Lock(Manager.MaterialMutex);
		const auto Found = Manager.ActiveCompilations.find(Id);
		if (Found != Manager.ActiveCompilations.end()) return Found->second->CompilingShaderMap;
#endif
		return {};
	}

#if DURIN_WITH_EDITOR
	auto FMaterialShaderMap::AcquireCompilingId(const std::shared_ptr<FCompilation>& Producer) -> uint64
	{
		auto& Manager = FShaderCompilingManager::Get();
		if (const auto Id = GetCompilingId()) {
			check(Manager.ActiveCompilations.at(Id) == Producer);
			return Id;
		}

		check(Producer->CompilingShaderMap.get() == this);
		ShaderMapId = Producer->ShaderMapId;
		const auto Id = Manager.NextCompilingId++;
		const auto Active = Manager.ActiveCompilations.emplace(Id, Producer);
		check(Id != 0 && Active.second);
		try {
			Manager.CompilingPrograms.insert_or_assign(ShaderMapId, Id);
		}
		catch (...) {
			Manager.ActiveCompilations.erase(Active.first);
			throw;
		}
		CompilingId = Id;
		return Id;
	}

	void FMaterialShaderMap::ReleaseCompilingId(const FCompilation& CompletingRequest)
	{
		const auto Id = GetCompilingId();
		if (!Id) return;
		auto& Manager = FShaderCompilingManager::Get();
		const auto Active = Manager.ActiveCompilations.find(Id);
		check(Active != Manager.ActiveCompilations.end());
		if (Active->second.get() != &CompletingRequest) return;

		// A replacement producer can already own the same shader-map identity.
		const auto Current = Manager.CompilingPrograms.find(ShaderMapId);
		if (Current != Manager.CompilingPrograms.end() && Current->second == Id)
			Manager.CompilingPrograms.erase(Current);
		Manager.ActiveCompilations.erase(Active);
		CompilingId = 0;
	}

	auto MaterialBuildPrivate::FMaterialCompilation::GetCompilingId() const -> uint64
	{
		auto& Manager = FShaderCompilingManager::Get();
		std::lock_guard Lock(Manager.MaterialMutex);
		return CompilingShaderMap ? CompilingShaderMap->GetCompilingId() : 0;
	}
#endif

	auto FShaderCompilingManager::CompileMaterial(std::shared_ptr<const MIR::FCompilerInput> Input,
		FMaterialProgramCompileOptions Options, std::function<void(FMaterialCompilerResult)> Completion)
		-> std::expected<FMaterialProgramCompileHandle, std::string>
	{
		if (!Input) return std::unexpected("Material compile input is missing.");
		if (!Completion) return std::unexpected("Material compile completion callback is missing.");
#if DURIN_WITH_EDITOR
		return Submit(Input, std::move(Options),
			[Input, Completion = std::move(Completion)](FMaterialBuildResult Build) {
				BindRequestShaderMap(Build, *Input);
				Completion(std::move(Build.Output));
			});
#else
		return std::unexpected("Authored material compilation requires an editor build.");
#endif
	}
	auto FShaderCompilingManager::CompileMaterial(const MIR::FCompilerInput& Input,
		FMaterialProgramCompileOptions Options, std::function<void(FMaterialCompilerResult)> Completion)
		-> std::expected<FMaterialProgramCompileHandle, std::string>
	{
		return CompileMaterial(std::make_shared<const MIR::FCompilerInput>(Input), std::move(Options), std::move(Completion));
	}

#if DURIN_WITH_EDITOR
	auto FShaderCompilingManager::Submit(std::shared_ptr<const MIR::FCompilerInput> Input,
		FMaterialProgramCompileOptions Options, std::function<void(FMaterialBuildResult)> Completion, FMaterialProgramCompileHandle Compilation)
		-> std::expected<FMaterialProgramCompileHandle, std::string>
	{
		CleanupFinishedShaderMaps();
		if (!Input) return std::unexpected("Material compile input is missing.");
		if (!Completion) return std::unexpected("Material compile completion callback is missing.");
		// All accepted requests join the task runtime; worker concurrency does not reject submissions.
		std::unique_lock AdmissionLock(MaterialMutex);
		if (!Accepting) return std::unexpected("Shader compilation manager is stopped.");
		if (!Compilation) Compilation = std::make_shared<FMaterialCompilation>();
		if (Options.EncodedInput) Compilation->EncodedInput = std::move(Options.EncodedInput);
		if (Options.Selection) Compilation->Selection = std::move(Options.Selection);
		Compilation->IsCancellationRequested = std::move(Options.IsCancellationRequested);
		Compilation->Owner = std::make_shared<DerivedData::FRequestOwner>();
		Compilation->BuildOwner = std::make_shared<DerivedData::FRequestOwner>();
		Compilation->Input = std::move(Input);
		Compilation->Completion = std::move(Completion);
		Compilation->Inline = !IsTaskSchedulerRunning();
		DerivedData::FRequestBarrier Submission(*Compilation->Owner);
		static_cast<DerivedData::IRequestOwner&>(*Compilation->Owner).Begin(static_cast<DerivedData::IRequest*>(*Compilation->BuildOwner));
		CompilingShaderMaps.push_back(Compilation);
		AdmissionLock.unlock();
		auto Handle = Compilation;
		if (Compilation->ShaderMapId.IsValid())
		{
			const auto Admission = AdmitShaderMap(Compilation);
			if (Admission.Action == ECompileAction::Joined) return Handle;
			Compilation->ResidentShaderMap = Admission.Retained;
		}
		LaunchTask(Compilation, [Compilation] { FMaterialCompilation::Start(Compilation); });
		return Handle;
	}

	auto FShaderCompilingManager::LaunchTask(FMaterialProgramCompileHandle Compilation, std::function<void()> Work) -> void
	{
		if (Compilation->Inline) {
			try { if (PollBuildCancellation(Compilation)) FMaterialCompilation::CompleteCompilation(Compilation, {.Output = CanceledMaterial()}); else Work(); }
			catch (...) { FMaterialCompilation::CompleteCompilation(Compilation, {.Output = FailedMaterial()}); }
			return;
		}
		Compilation->BuildOwner->LaunchTask("MaterialCompileStage", [Compilation, Work = std::move(Work)] {
			try { if (PollBuildCancellation(Compilation)) FMaterialCompilation::CompleteCompilation(Compilation, {.Output = CanceledMaterial()}); else Work(); }
			catch (...) { FMaterialCompilation::CompleteCompilation(Compilation, {.Output = FailedMaterial()}); }
		});
	}




	auto FShaderCompilingManager::PollCancellation(FMaterialProgramCompileHandle Request) -> bool
	{
		bool Canceled = Request->Cancellation.IsCanceled();
		if (!Canceled && Request->IsCancellationRequested) {
			// Only the external observer runs under this lock. Propagation may invoke
			// callbacks, so it must use the common entry point after releasing it.
			std::lock_guard Lock(Request->CancellationMutex);
			Canceled = Request->Cancellation.IsCanceled() || Request->IsCancellationRequested();
		}
		if (Canceled) Get().CancelCompilation(Request);
		return Request->Cancellation.IsCanceled();
	}

	auto FShaderCompilingManager::PollBuildCancellation(FMaterialProgramCompileHandle Compilation) -> bool
	{
		std::vector<FMaterialProgramCompileHandle> Requests;
		{
			std::lock_guard Lock(Get().MaterialMutex);
			if (Compilation->BuildCancellation.IsCanceled()) return true;
			Requests.push_back(Compilation);
			for (const auto& Subscriber : Compilation->CompileDependencies) Requests.push_back(Subscriber);
		}
		for (const auto& Request : Requests) (void)PollCancellation(Request);
		return Compilation->BuildCancellation.IsCanceled();
	}

	auto FShaderCompilingManager::AdmitShaderMap(FMaterialProgramCompileHandle Compilation)
		-> FCompileAdmission
	{
		auto Owner = Compilation->Owner;
		DerivedData::FRequestBarrier Publication(*Owner);
		std::shared_ptr<DerivedData::FRequestOwner> Shared;
		DerivedData::ERequestPriority Priority = DerivedData::ERequestPriority::Normal;
		{
			std::lock_guard Lock(MaterialMutex);
			// Cache lookup and joining observe the same handoff as completion.
			auto Cached = FMaterialShaderMap::FindId(Compilation->ShaderMapId);
			if (Cached && !Cached->DebugData) Cached.reset(); // Authored compilation needs translation source locations.
			if (Cached) TraceTranslationStep(ETranslationStep::ResidentHit);
			if (Cached) return {ECompileAction::UseRetained, std::move(Cached)};
			const auto Entry = CompilingPrograms.find(Compilation->ShaderMapId);
			auto Existing = Entry == CompilingPrograms.end() ? FMaterialProgramCompileHandle{} : ActiveCompilations.at(Entry->second);
			if (Existing && !Existing->BuildCancellation.IsCanceled()) {
				ProgramJoins.fetch_add(1);
				if (Compilation->CompilingShaderMap)
					Compilation->CompilingShaderMap->TransferCompilingDependenciesTo(*Existing->CompilingShaderMap);
				Compilation->CompilingShaderMap = Existing->CompilingShaderMap;
				Shared = Existing->BuildOwner;
				static_cast<DerivedData::IRequestOwner&>(*Owner).Begin(static_cast<DerivedData::IRequest*>(*Shared));
				static_cast<DerivedData::IRequestOwner&>(*Owner).End(static_cast<DerivedData::IRequest*>(*Compilation->BuildOwner));
				Priority = Owner->GetPriority();
				Existing->CompileDependencies.push_back(Compilation);
			}
			else {
				if (!Compilation->CompilingShaderMap) Compilation->CompilingShaderMap = std::make_shared<FMaterialShaderMap>();
				Compilation->CompilingShaderMap->AcquireCompilingId(Compilation);
			}
		}
		if (Shared && Priority == DerivedData::ERequestPriority::High) Shared->SetPriority(Priority);
		return {Shared ? ECompileAction::Joined : ECompileAction::Compile, {}};
	}

	auto FShaderCompilingManager::FinalizeCompilation(FMaterialProgramCompileHandle Compilation,
		FMaterialBuildResult& Build,
		std::vector<FMaterialProgramCompileHandle>& Subscribers, std::function<void(FMaterialBuildResult)>& Completion) -> void
	{
		std::lock_guard StateLock(MaterialMutex);
		std::lock_guard Lock(Compilation->Mutex);
		if (Compilation->ResultReady) return;
		Compilation->ResultReady = true;
		Completion = std::move(Compilation->Completion);
		Subscribers = std::move(Compilation->CompileDependencies);
		// Publish before removing the in-flight identity, under the lookup lock.
		if (Build && !Build.RetainedHit && !Build.SingleFlight) {
			auto Map = FMaterialShaderMap::Register(Build.Output.Resource.ShaderMap);
			if (Map) Build.Output.Resource = {.ShaderMap = std::move(Map)};
			else Build.Output = FailedMaterial("Cannot register a material shader map without a valid ID.");
		}
		if (Build && !Compilation->Input->Environment.BaseMaterialId.IsValid() && Compilation->RequestKey.IsValid() && Build.Output.Diagnostics.empty())
			RecordShaderMapRequest(Compilation->RequestKey, *Build.Output.Resource.ShaderMap, Compilation->Sources);
		if (Compilation->CompilingShaderMap)
			Compilation->CompilingShaderMap->ReleaseCompilingId(*Compilation);
	}

	auto FShaderCompilingManager::FindProducerLocked(FMaterialProgramCompileHandle Request) const -> FMaterialProgramCompileHandle
	{
		if (!Request->CompilingShaderMap) return Request;
		const auto Found = ActiveCompilations.find(Request->CompilingShaderMap->GetCompilingId());
		return Found == ActiveCompilations.end() ? Request : Found->second;
	}

	auto FShaderCompilingManager::PrioritizeCompilation(const FMaterialProgramCompileHandle& Handle) -> void
	{
		if (!Handle) return;
		std::shared_ptr<DerivedData::FRequestOwner> Owner;
		{ std::lock_guard Lock(Handle->Mutex); Owner = Handle->Owner; }
		if (Owner) Owner->SetPriority(DerivedData::ERequestPriority::High);
	}
	auto FShaderCompilingManager::CancelCompilation(const FMaterialProgramCompileHandle& Handle) -> void
	{
		if (!Handle) return;
		Handle->Cancellation.Cancel();
		FMaterialProgramCompileHandle Compilation;
		{
			// Joining and the last-subscriber cancellation share the same lock.
			std::lock_guard Lock(MaterialMutex);
			Compilation = FindProducerLocked(Handle);
			if (Compilation->BuildCancellation.IsCanceled()) return;
			if (!Compilation->Cancellation.IsCanceled()) return;
			for (const auto& Subscriber : Compilation->CompileDependencies)
				if (!Subscriber->Cancellation.IsCanceled()) return;
			Compilation->BuildCancellation.Cancel();
		}
		std::shared_ptr<FShaderBuildHandle> Jobs;
		{ std::lock_guard Lock(Compilation->Mutex); Jobs = Compilation->ShaderJobs; }
		// Withdraw queued shader jobs without waiting on a callback of this build owner.
		if (Jobs) Jobs->RequestCancel();
	}
	auto FShaderCompilingManager::IsCompiling(const FMaterialProgramCompileHandle& Handle) const -> bool
	{
		if (!Handle) return false;
		std::lock_guard Lock(Handle->Mutex);
		return !Handle->ResultReady || (Handle->Owner && !Handle->Owner->Poll());
	}
	auto FShaderCompilingManager::FinishCompilation(const FMaterialProgramCompileHandle& Handle) -> void
	{
		if (!Handle) return;
		PrioritizeCompilation(Handle);
		FMaterialProgramCompileHandle Producer;
		{ std::lock_guard Lock(MaterialMutex); Producer = FindProducerLocked(Handle); }
		(void)PollBuildCancellation(Producer);
		std::shared_ptr<DerivedData::FRequestOwner> Owner;
		{ std::lock_guard Lock(Handle->Mutex); Owner = Handle->Owner; }
		if (Owner) Owner->Wait();
		require(!IsCompiling(Handle));
		CleanupFinishedShaderMaps();
	}
	auto FShaderCompilingManager::CleanupFinishedShaderMaps() -> void
	{
		std::vector<FMaterialProgramCompileHandle> Finished;
		{ std::lock_guard Lock(MaterialMutex); Finished = CompilingShaderMaps; }
		std::erase_if(Finished, [this](const auto& Compilation) { return IsCompiling(Compilation); });
		// Destroy request owners outside the manager lock: destruction propagates cancellation.
		std::vector<std::shared_ptr<DerivedData::FRequestOwner>> RetiredOwners;
		std::lock_guard Lock(MaterialMutex);
		for (const auto& Compilation : Finished) {
			// Complete missing callbacks atomically with cleanup; no separate scan or fanout.
			const auto It = InFlightMaterialRequests.find(Compilation->RequestKey);
			if (Compilation->CompilingShaderMap)
			{
				auto Dependencies = Compilation->CompilingShaderMap->TakeCompilingDependencies(*Compilation);
				if (!Dependencies.empty())
				{
					const bool Canceled = Compilation->Cancellation.IsCanceled();
					for (const auto& Consumer : Dependencies)
						MaterialResults.push_back(MakeMaterialResult(Consumer, {}, nullptr, Canceled));
					(Canceled ? MaterialStatistics.CanceledRequests : MaterialStatistics.FailedRequests) += Dependencies.size();
				}
			}
			if (It != InFlightMaterialRequests.end() && It->second == Compilation) InFlightMaterialRequests.erase(It);
			std::lock_guard RecordLock(Compilation->Mutex);
			Compilation->Input.reset(); Compilation->EncodedInput.reset(); Compilation->Translation.reset();
			Compilation->ShaderJobs.reset();
			Compilation->DiagnosticInput.reset();
			RetiredOwners.push_back(std::move(Compilation->Owner));
			RetiredOwners.push_back(std::move(Compilation->BuildOwner));
			std::erase(CompilingShaderMaps, Compilation);
		}
	}
	auto FShaderCompilingManager::FinishMaterialCompilation() -> void
	{
		for (;;) {
			std::vector<FMaterialProgramCompileHandle> Records;
			{
				std::lock_guard Lock(MaterialMutex);
				Records = CompilingShaderMaps;
			}
			if (Records.empty()) return;
			for (const auto& Compilation : Records) {
				FinishCompilation(Compilation);
			}
			// A completion callback may have submitted another compile while we waited.
		}
	}
	auto FShaderCompilingManager::CancelMaterialCompilation() -> void
	{
		std::vector<FMaterialProgramCompileHandle> Records;
		{ std::lock_guard Lock(MaterialMutex); Records = CompilingShaderMaps; }
		for (const auto& Compilation : Records) CancelCompilation(Compilation);
	}

	auto MaterialBuildPrivate::CompileMaterialInput(const MIR::FCompilerInput& Input) -> FMaterialBuildResult
	{
		FMaterialBuildResult Result;
		auto& Manager = FShaderCompilingManager::Get();
		const auto Snapshot = std::make_shared<const MIR::FCompilerInput>(Input);
		auto Submitted = Manager.Submit(Snapshot, {},
			[&](FMaterialBuildResult Value) { Result = std::move(Value); });
		if (!Submitted) return {.Output = FailedMaterial(Submitted.error())};
		Manager.FinishCompilation(*Submitted);
		BindRequestShaderMap(Result, *Snapshot);
		return Result;
	}
#else
	auto FShaderCompilingManager::Submit(std::shared_ptr<const MIR::FCompilerInput>, FMaterialProgramCompileOptions,
		std::function<void(FMaterialBuildResult)>, FMaterialProgramCompileHandle) -> std::expected<FMaterialProgramCompileHandle, std::string>
	{ return std::unexpected("Authored material compilation requires an editor build."); }
	auto FShaderCompilingManager::FinishCompilation(const FMaterialProgramCompileHandle&) -> void {}
	auto FShaderCompilingManager::CancelCompilation(const FMaterialProgramCompileHandle&) -> void {}
	auto FShaderCompilingManager::PrioritizeCompilation(const FMaterialProgramCompileHandle&) -> void {}
	auto FShaderCompilingManager::IsCompiling(const FMaterialProgramCompileHandle&) const -> bool { return false; }
	auto FShaderCompilingManager::CleanupFinishedShaderMaps() -> void {}
	auto FShaderCompilingManager::FinishMaterialCompilation() -> void {}
	auto FShaderCompilingManager::CancelMaterialCompilation() -> void {}
	auto MaterialBuildPrivate::CompileMaterialInput(const MIR::FCompilerInput&) -> FMaterialBuildResult
	{ return {.Output = {.Diagnostics = {{.Message = "Material has no authored program."}}}}; }
#endif

	auto FShaderCompilingManager::GetNumRemainingMaterialShaderMaps() const -> uint64
	{
#if DURIN_WITH_EDITOR
		std::lock_guard Lock(MaterialMutex);
		return std::ranges::count_if(CompilingShaderMaps, [this](const auto& Map) { return !Map->DiagnosticInput && IsCompiling(Map); });
#else
		return 0;
#endif
	}
	auto MaterialBuildPrivate::GetMaterialProgramCompileStatsForTests() -> FMaterialProgramCompileStats
	{ return {FShaderCompilingManager::Get().ProgramJoins.load()}; }
#if DURIN_WITH_EDITOR
	// The installed map owns validated, immutable translation data. Rebind its ordered
	// contracts and source locations to the new request, leaving reflection to final assembly.
	static auto RebindMaterialTranslation(const FMaterialShaderMap& Map, const MIR::FCompilerInput& Input,
		FMaterialShaderSelection Selection) -> FMaterialTranslatedProgram
	{
		const auto& Env = Input.Environment;
		const auto& Stored = Map.DebugData->Translation;
		FMaterialTranslatedProgram Result;
		Result.MaterialIdentity = Map.MaterialIdentity;
		Result.Selection = std::move(Selection);
		Result.Identity = BuildMaterialShaderMapIdentity(Result.MaterialIdentity, *Result.Selection,
			&Result.CompiledShaders, &Map);
		if (Env.BaseMaterialId.IsValid()) Result.Identity = BuildAuthoredShaderMapId(Env, Input.StaticProperties, *Result.Selection);
		static_cast<FMaterialCompilationOutput&>(Result) = Map;
		for (auto& Entry : Result.Entries)
		{
			Entry.Shader.Material.ProgramIdentity = Result.Identity;
			if (Entry.Mesh) Entry.Mesh->Material = Entry.Shader;
			Entry.Bindings.clear();
			Entry.ParameterMapIdentity = {};
		}
		Result.Sources.reserve(Stored.Sources.size());
		for (const auto& Index : Stored.Sources)
		{
			auto& Location = Result.Sources.emplace_back(FMaterialTranslationSource{Input.Sources[Index.Ordinal], Index.Ordinal});
			Location.Source.ExpressionIndex = Index.ExpressionIndex;
		}
		Result.CompilerIdentity = Env.CompilerIdentity;
		Result.Target = Env.Target;
		Result.PassContractVersion = Env.PassContractVersion;
		Result.StaticBools = Env.StaticBools;
		Result.RequiredEntries = Map.RequiredEntries;
		Result.ActiveCollections = Map.CollectionLayouts;
		Result.ResourceLimits = Env.ResourceLimits;
		Result.RetainedTranslation = Map.DebugData;
		Result.Analysis = AnalyzeMaterialEntries(Result.GetIR(), Result.StaticProperties, Result.RequiredEntries);
		TraceTranslationStep(ETranslationStep::Reuse);
		Result.Status = EMaterialProgramStatus::Ok;
		return Result;
	}
	auto MaterialBuildPrivate::FMaterialCompilation::Start(std::shared_ptr<FMaterialCompilation> Compilation) -> void
	{
		const auto& Input = Compilation->Input;
		if (Input->Environment.BaseMaterialId.IsValid())
		{
			if (!Compilation->Selection) Compilation->Selection = ResolveMaterialShaders(Input->StaticProperties, Input->Environment, Input->IR.Domain);
			if (!Compilation->EncodedInput && !Compilation->bReusePreviousTranslation)
				Compilation->EncodedInput = CaptureTranslationInput(*Input, Compilation->Selection->Names);
			if (!Compilation->EncodedInput && !Compilation->bReusePreviousTranslation)
				return CompleteCompilation(Compilation, {.Output = FailedMaterial("Could not encode authored material inputs.")});
			if (!Compilation->ShaderMapId.IsValid())
			{
				const auto Id = BuildAuthoredShaderMapId(Input->Environment, Input->StaticProperties, *Compilation->Selection);
				{ std::lock_guard Lock(Compilation->Mutex); Compilation->ShaderMapId = Id; }
				const auto Admission = FShaderCompilingManager::Get().AdmitShaderMap(Compilation);
				if (Admission.Action == FShaderCompilingManager::ECompileAction::Joined) return;
				Compilation->ResidentShaderMap = Admission.Retained;
			}
			if (const auto& Map = Compilation->ResidentShaderMap)
			{
				if (Map->DebugData)
					for (const auto& Index : Map->DebugData->Translation.Sources)
					{
						auto Source = Input->Sources.at(Index.Ordinal);
						Source.ExpressionIndex = Index.ExpressionIndex;
						Compilation->Sources.push_back({std::move(Source), Index.Ordinal});
					}
				return CompleteCompilation(Compilation, {.Output = {.Resource = {.ShaderMap = Map},
					.Status = EMaterialProgramStatus::Ok}, .RetainedHit = true});
			}
		}
		else if (Compilation->RequestKey.IsValid()) {
			if (auto Map = FindRetainedShaderMapForRequest(Compilation->RequestKey, *Compilation->Input, Compilation->Sources)) {
				{ std::lock_guard Lock(Compilation->Mutex); Compilation->ShaderMapId = Map->ShaderMapId; }
				return CompleteCompilation(Compilation, {.Output = {.Resource = {.ShaderMap = std::move(Map)},
					.Status = EMaterialProgramStatus::Ok}, .RetainedHit = true});
			}
		}
		if (Compilation->bReusePreviousTranslation)
			return ProcessTranslation(Compilation, RebindMaterialTranslation(*Compilation->PreviousShaderMap, *Input, Compilation->Selection));
		MaterialBuildPrivate::SubmitTranslation(Input, *Compilation->BuildOwner,
			[Compilation](FMaterialTranslatedProgram Product) {
				try { ProcessTranslation(Compilation, std::move(Product)); }
				catch (...) { CompleteCompilation(Compilation, {.Output = FailedMaterial("Material compile admission was rejected.")}); }
			}, Compilation->EncodedInput, Compilation->Selection);
	}
	auto MaterialBuildPrivate::FMaterialCompilation::ProcessTranslation(std::shared_ptr<FMaterialCompilation> Compilation, FMaterialTranslatedProgram Translation) -> void
	{
		if (FShaderCompilingManager::PollBuildCancellation(Compilation)) return CompleteCompilation(Compilation, {.Output = FMaterialCompilerResult{.Status = EMaterialProgramStatus::Canceled}});
		Compilation->Sources = std::move(Translation.Sources);
		if (!Translation) return CompleteCompilation(Compilation, {.Output = FinalizeMaterialShaderMap(std::move(Translation), {})});
		if (Compilation->Input->Environment.BaseMaterialId.IsValid())
		{
			if (Compilation->ShaderMapId != Translation.Identity)
				return CompleteCompilation(Compilation, {.Output = FailedMaterial("Translated shader map ID differs from the admitted ID.")});
		}
		else
		{
			{ std::lock_guard Lock(Compilation->Mutex); Compilation->ShaderMapId = Translation.Identity; }
			auto Admission = FShaderCompilingManager::Get().AdmitShaderMap(Compilation);
			using EAction = FShaderCompilingManager::ECompileAction;
			switch (Admission.Action)
			{
			case EAction::UseRetained:
				return CompleteCompilation(Compilation, {.Output = {.Resource = {.ShaderMap = std::move(Admission.Retained)},
					.Status = EMaterialProgramStatus::Ok}, .RetainedHit = true});
			case EAction::Joined:
				return;
			case EAction::Compile:
				break;
			}
		}
		Compilation->Translation = std::make_unique<FMaterialTranslatedProgram>(std::move(Translation));
		Compilation->CompilationBegin = std::chrono::steady_clock::now();
		FShaderCompilingManager::SubmitCompileJobs(Compilation);
	}

	static auto RemapSubscriberDiagnostics(FMaterialCompilerResult& Output, const FMaterialCompilation& Producer,
		const FMaterialCompilation& Subscriber) -> void
	{
		for (auto& Diagnostic : Output.Diagnostics) {
			const auto Origin = std::ranges::find_if(Producer.Sources, [&](const auto& Location) {
				return MatchesDiagnosticOrigin(Location.Source, Diagnostic);
			});
			if (Origin == Producer.Sources.end()) continue;
			const auto ByValue = [](const auto& Location) { return Location.Source.ExpressionIndex; };
			const auto Candidates = std::ranges::equal_range(Subscriber.Sources, Origin->Source.ExpressionIndex, {}, ByValue);
			if (Candidates.empty()) continue;
			// Equal captured inputs share source ordinals, even when several calls
			// normalize to one value. Other graph shapes may share only the value.
			auto Location = Candidates.begin();
			if (Producer.EncodedInput && Subscriber.EncodedInput
				&& Producer.EncodedInput->Identity == Subscriber.EncodedInput->Identity)
			{
				const auto Same = std::ranges::find(Candidates, Origin->Ordinal, &FMaterialTranslationSource::Ordinal);
				if (Same != Candidates.end()) Location = Same;
			}
			else if (const auto Same = std::ranges::find_if(Candidates, [&](const auto& Candidate) {
				return MatchesDiagnosticOrigin(Candidate.Source, Diagnostic);
			}); Same != Candidates.end()) Location = Same;
			const auto& Source = Location->Source;
			Diagnostic.NodeId = Source.NodeId; Diagnostic.PortId = Source.PortId;
			Diagnostic.FunctionAssetPath = Source.FunctionAssetPath; Diagnostic.CallPath = Source.CallPath;
		}
	}

	auto MaterialBuildPrivate::FMaterialCompilation::CompleteCompilation(std::shared_ptr<FMaterialCompilation> Compilation, FMaterialBuildResult Build) -> void
	{
		DerivedData::FRequestBarrier DeliveryBarrier(*Compilation->Owner);
		std::function<void(MaterialBuildPrivate::FMaterialBuildResult)> Callback;
		std::vector<std::shared_ptr<FMaterialCompilation>> Subscribers;
		const auto Quality = Compilation->Input->Environment.Quality;
		FShaderCompilingManager::Get().FinalizeCompilation(Compilation, Build, Subscribers, Callback);
		if (!Callback) return;
		std::function<void(EMaterialQualityLevel, bool)> Hook;
		{ std::lock_guard Lock(CompletionHookMutex); Hook = CompletionHook; }
		for (const auto& Subscriber : Subscribers) {
			auto Output = Build.Output;
			if (Subscriber->Input->Environment.BaseMaterialId.IsValid())
			{
				for (const auto& Location : Compilation->Sources)
				{
					auto Source = Subscriber->Input->Sources.at(Location.Ordinal);
					Source.ExpressionIndex = Location.Source.ExpressionIndex;
					Subscriber->Sources.push_back({std::move(Source), Location.Ordinal});
				}
			}
			RemapSubscriberDiagnostics(Output, *Compilation, *Subscriber);
			// Transfer from the shared producer to this subscriber's own completion task.
			static_cast<DerivedData::IRequestOwner&>(*Subscriber->Owner).End(static_cast<DerivedData::IRequest*>(*Compilation->BuildOwner), [&] {
				Subscriber->Owner->LaunchTask("MaterialCompletion", [Subscriber, Output = std::move(Output)]() mutable {
					CompleteCompilation(Subscriber, {.Output = std::move(Output), .SingleFlight = true});
				});
			});
		}
		const bool Joined = Build.SingleFlight;
		auto Deliver = [Compilation, Build = std::move(Build), Callback = std::move(Callback), Hook = std::move(Hook), Quality]() mutable {
			if (Hook) Hook(Quality, true);
			if (FShaderCompilingManager::PollCancellation(Compilation)) { Build.Output = CanceledMaterial(); Build.RetainedHit = false; }
			Build.Sources = std::move(Compilation->Sources);
			Callback(std::move(Build));
			if (Hook) Hook(Quality, false);
		};
		if (Joined) Deliver();
		else static_cast<DerivedData::IRequestOwner&>(*Compilation->Owner).End(static_cast<DerivedData::IRequest*>(*Compilation->BuildOwner), [&] {
			Compilation->Owner->LaunchTask("MaterialCompletion", std::move(Deliver));
		});
	}

#endif

	auto MaterialBuildPrivate::FinalizeMaterialShaderMap(FMaterialTranslatedProgram Translation,
		FShaderCompilerOutput Output) -> FMaterialCompilerResult
	{
		auto Artifact = std::make_shared<FMaterialShaderMap>();
		static_cast<FMaterialCompilationOutput&>(*Artifact) = static_cast<const FMaterialCompilationOutput&>(Translation);
		if (Translation.Selection) Artifact->Dependencies = Translation.Selection->Dependencies;
		Artifact->ShaderMapId = Translation.Identity;
		Artifact->CompilerIdentity = std::move(Translation.CompilerIdentity);
		Artifact->Target = std::move(Translation.Target);
		Artifact->PassContractVersion = Translation.PassContractVersion;
		Artifact->RequiredEntries = Translation.RequiredEntries;
		Artifact->MaterialIdentity = Translation.MaterialIdentity;
		Artifact->DebugData = Translation.RetainedTranslation ? std::move(Translation.RetainedTranslation)
			: std::make_shared<const FMaterialProgramDebugData>(FMaterialProgramDebugData{
				.IR = std::move(Translation.IR), .GeneratedSource = std::move(Translation.GeneratedSource),
				.Translation = std::move(Translation.TranslationIdentity)});
		FMaterialCompilerResult Result;
		Result.Resource.Quality = Translation.Quality;
		Result.Resource.FeatureLevel = Translation.FeatureLevel;
		Result.Resource.StaticBools = std::move(Translation.StaticBools);
		Result.Resource.ActiveCollections = std::move(Translation.ActiveCollections);
		Result.Resource.ShaderMap = Artifact;
		Result.Diagnostics = std::move(Translation.Diagnostics);
		if (Translation.Status == EMaterialProgramStatus::Canceled || Output.Status == EShaderBuildStatus::Canceled)
			return {.Status = EMaterialProgramStatus::Canceled};
		if (!Translation) return Result;
		for (const auto& Diagnostic : Output.Errors) {
			if (Result.Diagnostics.size() >= MaterialProgramMaxDiagnosticCount) break;
			Result.Diagnostics.push_back({.Message = Diagnostic.GetErrorString()});
		}
		if (!Output) return Result;

		auto Stages = std::move(Translation.CompiledShaders);
		// Standalone assembly accepts the compiler's ordered batch. Managed jobs already wrote
		// each result directly into its own record, including stages reused without submission.
		if (!Output.CompiledShaders.empty())
		{
			if (Output.CompiledShaders.size() != Artifact->Entries.size())
			{
				Result.Diagnostics.push_back({.Message = "Compiled material shader count does not match its contracts."});
				return Result;
			}
			if (Stages.empty())
				for (const auto& Entry : Artifact->Entries)
					Stages.push_back({.ShaderType = Entry.Shader.ShaderType});
			if (Stages.size() != Output.CompiledShaders.size())
			{
				Result.Diagnostics.push_back({.Message = "Material stage records do not match the compiled batch."});
				return Result;
			}
			for (size_t Index = 0; Index < Stages.size(); ++Index)
				static_cast<FShaderCode&>(Stages[Index]) = std::move(Output.CompiledShaders[Index]);
		}
		const auto Target = Artifact->Target == "metal-library-1" ? MetalLibraryShaderTarget
			: Artifact->Target == "metal-msl-2.0" ? MetalShaderTarget : VulkanShaderTarget;
		if (!std::ranges::all_of(Stages, [&](const auto& Shader) { return Shader.Target == Target; })) {
			Result.Diagnostics.push_back({.Message = "Compiled material shader target does not match the requested target."});
			return Result;
		}
		auto OrderedEntries = Artifact->RequiredEntries;
		std::ranges::sort(OrderedEntries);
		const auto Sequence = ValidateMaterialStageSequence(Stages, Artifact->Layout,
			Translation.ResourceLimits, OrderedEntries);
		if (!Sequence) {
			Result.Diagnostics.push_back({.Message = std::format("{}{} [index {}]", GetMaterialLayoutErrorText(Sequence.Error),
				Sequence.ParameterId.IsValid() ? std::format(" [parameter {}]", Sequence.ParameterId.ToString()) : "", Sequence.FieldIndex)});
			return Result;
		}
		if (!std::ranges::equal(Artifact->CollectionLayouts, Result.Resource.ActiveCollections,
			&FMaterialParameterCollectionLayout::HasCompatibleSchema)) {
			Result.Diagnostics.push_back({.Message = "Compiled material collection schemas do not match the active collections."});
			return Result;
		}
		if (!FinalizeMaterialCompilationOutput(*Artifact, Artifact->ShaderMapId, Artifact->Target, Stages, Result.Diagnostics, Translation.Selection ? &Translation.Selection->Names : nullptr))
			return Result;
		Artifact->CompiledShaders = std::move(Stages);
		Artifact->CompileTime = Translation.CompileTime;
		Artifact->SetCollectionLayouts(Result.Resource.ActiveCollections);
		Result.Status = EMaterialProgramStatus::Ok;
		return Result;
	}

}
