#include "MaterialShaderReload.h"
#include "Shader/ShaderCompilingManager.h"
#include "Materials/MaterialCompilation.h"
#include "Materials/MaterialShaderMap.h"
#include "Materials/MaterialInterface.h"
#include "Materials/MaterialCompileLifecycle.h"
#include "Materials/ObjectCacheContext.h"
#include "DObject/ObjectLifecycle.h"
#include "MaterialTranslationCodec.h"
#include "MaterialCompileTestSupport.h"
#include "CoreGlobals.h"
#include "Threading/RunnableThread.h"
#include "Serialization/BinaryFormat.h"
#include "Templates/AtomicSharedPtr.h"

namespace Durin::MaterialBuildPrivate
{
	// Called at admission with either the accepted graph's identity or a freshly captured one.
	// Source fingerprints live in Selection; the graph revision owns its static switch values.
	auto FindReusableTranslation(const FMaterialResource& Resource, const MIR::FCompilerInput& Input,
		FXxHash128 InputIdentity, const FMaterialCompilerEnvironment& Current, const FResolvedMaterialShaders& Selection)
		-> std::shared_ptr<const FMaterialShaderMap>
	{
		const auto Map = Resource.CompiledProgram ? Resource.CompiledProgram->ShaderMap : nullptr;
		if (!Map || !Map->DebugData || Map->MaterialIdentity.IsZero() || InputIdentity.IsZero()) return {};
		const auto& Stored = Map->DebugData->Translation;
		if (Stored.Input != InputIdentity || Input.Environment.Quality != Current.Quality
			|| Input.Environment.FeatureLevel != Current.FeatureLevel
			|| Stored.Configuration != BuildMaterialConfigurationIdentity(Input.StaticProperties, Current, Map->CollectionLayouts,
				Map->Layout, Selection)) return {};
		if (std::ranges::any_of(Stored.Sources, [&](const auto& Index) { return Index.Ordinal >= Input.Sources.size(); })) return {};
		return Map;
	}

	static TAtomicSharedPtr<const std::function<void()>> ResultFanoutHook;
	auto SetResultFanoutHookForTests(std::function<void()> Hook) -> void
	{ ResultFanoutHook.Store(Hook ? std::make_shared<const std::function<void()>>(std::move(Hook)) : nullptr); }
}

namespace Durin
{
	using MaterialBuildPrivate::FMaterialProgramCompileHandle;

	void FMaterialShaderMap::AddCompilingDependency(const FCompilation& Compilation, std::shared_ptr<FMaterialCompileRequest> Request)
	{
		auto& Group = CompilingMaterialDependencies[&Compilation];
		if (std::ranges::find(Group, Request) == Group.end()) Group.push_back(std::move(Request));
	}

	bool FMaterialShaderMap::RemoveCompilingDependency(const FCompilation& Compilation, const std::shared_ptr<const FMaterialCompileRequest>& Request)
	{
		const auto Group = CompilingMaterialDependencies.find(&Compilation);
		if (Group == CompilingMaterialDependencies.end()) return false;
		if (!std::erase(Group->second, Request) || !Group->second.empty()) return false;
		CompilingMaterialDependencies.erase(Group);
		return true;
	}

	void FMaterialShaderMap::TransferCompilingDependenciesTo(FMaterialShaderMap& Destination)
	{
		Destination.CompilingMaterialDependencies.merge(CompilingMaterialDependencies);
	}

	auto FMaterialShaderMap::GetCompilingDependencies(const FCompilation& Compilation) const -> FDependencies
	{
		const auto Group = CompilingMaterialDependencies.find(&Compilation);
		return Group == CompilingMaterialDependencies.end() ? FDependencies{} : Group->second;
	}

	auto FMaterialShaderMap::TakeCompilingDependencies(const FCompilation& Compilation) -> FDependencies
	{
		auto Group = CompilingMaterialDependencies.extract(&Compilation);
		return Group ? std::move(Group.mapped()) : FDependencies{};
	}

	namespace
	{
		auto CheckMaterialCompileGameThread() -> void
		{
			if (GIsGameThreadIdInitialized) CheckGameThread();
		}
		auto SameOwner(FWeakObjectPtr Left, FWeakObjectPtr Right) -> bool
		{
			return Left.GetKey() == Right.GetKey();
		}

		auto BuildMaterialRequestKey(const FMaterialCompileRequest& Request) -> FMaterialCompileRequestKey
		{
			FBinaryWriter Identity;
			Identity.WriteHash128(Request.InputIdentity);
			const auto& Environment = Request.CompilerInput->Environment;
			Identity.WriteString(Environment.CompilerIdentity); Identity.WriteString(Environment.Target); Identity.WriteU32(Environment.PassContractVersion);
			const auto& Dependencies = Request.Selection->Dependencies;
			for (const auto& Dependency : Dependencies) { Identity.WriteString(Dependency.VirtualPath); Identity.WriteHash128(Dependency.ContentHash); }
			auto RequestBytes = Identity.TakeBytes();
			RequestBytes.insert(RequestBytes.end(), Request.Selection->Contract.begin(), Request.Selection->Contract.end());
			return {.Digest = FXxHash128::HashBuffer(RequestBytes)};
		}
	}

	auto FMaterial::GetGameThreadCompilingShaderMapId() const -> uint64
	{
		CheckMaterialCompileGameThread();
		const auto Request = Compilation.lock();
		if (!Request) return 0;
		auto& Manager = FShaderCompilingManager::Get();
		std::lock_guard Lock(Manager.MaterialMutex);
		const auto Found = Manager.MaterialRequests.find(Request->Resource);
		if (Found == Manager.MaterialRequests.end() || Found->second.Association != Request) return 0;
		const auto& Handle = Found->second.Request;
		return Handle && Handle->CompilingShaderMap ? Handle->CompilingShaderMap->GetCompilingId() : 0;
	}

	auto FShaderCompilingManager::PollMaterialCancellation() -> void
	{
#if DURIN_WITH_EDITOR
		std::vector<FMaterialProgramCompileHandle> Pending;
		{ std::scoped_lock Lock(MaterialMutex); Pending = CompilingShaderMaps; }
		for (const auto& Compilation : Pending) (void)PollCancellation(Compilation);
#endif
	}

	auto FShaderCompilingManager::RaiseMaterialPriority(std::span<const FWeakObjectPtr> Owners) -> void
	{
		std::vector<FMaterialProgramCompileHandle> Pending;
		{
			std::scoped_lock Lock(MaterialMutex);
			if (Owners.empty()) Pending = CompilingShaderMaps;
			else for (const auto& [Resource, Association] : MaterialRequests)
				if (Association.Request && std::ranges::any_of(Owners, [&](auto Owner) { return SameOwner(Resource->Material, Owner); }))
					Pending.push_back(Association.Request);
		}
		for (const auto& Compilation : Pending) PrioritizeCompilation(Compilation);
	}

	auto FShaderCompilingManager::CacheMaterialShaders(std::shared_ptr<FMaterialCompileRequest> Request) -> void
	{
		CheckMaterialCompileGameThread();
		require(Request->CompilerInput);
		CleanupFinishedShaderMaps();
		// Invalid input and shutdown produce terminal results, never capacity retries.
		const auto Fail = [&](std::string Message) {
			auto Result = MakeMaterialResult(Request, {.Output = {.Diagnostics = {{.Message = std::move(Message)}}}});
			std::lock_guard Lock(MaterialMutex);
			MaterialRequests.insert_or_assign(Request->Resource, FMaterialRequestAssociation{{}, Request});
			MaterialResults.push_back(std::move(Result));
			++MaterialStatistics.AcceptedRequests; ++MaterialStatistics.FailedRequests; ++OutstandingMaterialConsumers;
		};
		if (!IsAcceptingMaterialRequests()) { Fail("Shader compilation manager is stopped."); return; }
		const auto& Captured = *Request->CompilerInput;
		std::shared_ptr<const FMaterialTranslationInput> TranslationInput;
		if (!Request->ReusableTranslation)
		{
			if (auto Error = ValidateMaterialCompileRequest(Captured); !Error.empty()) { Fail(std::move(Error)); return; }
			TranslationInput = Request->EncodedInput ? Request->EncodedInput : MaterialBuildPrivate::CaptureTranslationInput(Captured, Request->Selection->Names);
			if (!TranslationInput) { Fail("Material translation input could not be encoded."); return; }
			Request->InputIdentity = TranslationInput->Identity;
			Request->ReusableTranslation = MaterialBuildPrivate::FindReusableTranslation(*Request->Resource, Captured,
				Request->InputIdentity, Captured.Environment, *Request->Selection);
		}
		auto MapId = Request->ShaderMapId;
		if (!MapId.IsValid() && Captured.Environment.BaseMaterialId.IsValid())
			MapId = BuildAuthoredShaderMapId(Captured.Environment, Captured.StaticProperties, *Request->Selection);
		const auto Key = MapId.IsValid() ? FMaterialCompileRequestKey{} : BuildMaterialRequestKey(*Request);
		FMaterialProgramCompileHandle NewCompilation;
		{
			std::lock_guard Lock(MaterialMutex);
			FMaterialProgramCompileHandle Existing;
			if (MapId.IsValid())
			{
				if (const auto It = CompilingPrograms.find(MapId); It != CompilingPrograms.end())
				{
					const auto& Producer = ActiveCompilations.at(It->second);
					if (Producer->DiagnosticInput && !Producer->BuildCancellation.IsCanceled()) Existing = Producer;
				}
			}
			else if (const auto It = InFlightMaterialRequests.find(Key); It != InFlightMaterialRequests.end()) Existing = It->second;
			if (Existing && !Existing->Cancellation.IsCanceled())
			{
				Request->bSingleFlightConsumer = true;
				MaterialRequests.insert_or_assign(Request->Resource, FMaterialRequestAssociation{Existing, Request});
				Existing->CompilingShaderMap->AddCompilingDependency(*Existing, std::move(Request));
				++MaterialStatistics.AcceptedRequests; ++MaterialStatistics.SingleFlightConsumers; ++OutstandingMaterialConsumers;
				return;
			}
			NewCompilation = std::make_shared<MaterialBuildPrivate::FMaterialCompilation>();
			NewCompilation->RequestKey = Key;
			NewCompilation->ShaderMapId = MapId;
			NewCompilation->bReusePreviousTranslation = bool(Request->ReusableTranslation);
			NewCompilation->Selection = Request->Selection;
			if (Request->ReusableTranslation) NewCompilation->PreviousShaderMap = Request->ReusableTranslation;
			else if (Request->Resource->CompiledProgram)
				NewCompilation->PreviousShaderMap = Request->Resource->CompiledProgram->ShaderMap;
			MaterialRequests.insert_or_assign(Request->Resource, FMaterialRequestAssociation{NewCompilation, Request});
			NewCompilation->CompilingShaderMap = std::make_shared<FMaterialShaderMap>();
			NewCompilation->CompilingShaderMap->AddCompilingDependency(*NewCompilation, Request);
			if (Key.IsValid()) InFlightMaterialRequests.insert_or_assign(Key, NewCompilation);
			++MaterialStatistics.AcceptedRequests; ++OutstandingMaterialConsumers;
		}
		const auto Input = Request->CompilerInput;
		NewCompilation->DiagnosticInput = Input;
		NewCompilation->EncodedInput = std::move(TranslationInput);
		const auto Submitted = Submit(Input, {},
			[this, Weak = std::weak_ptr(NewCompilation)](MaterialBuildPrivate::FMaterialBuildResult Build) {
				if (const auto Compilation = Weak.lock()) CompleteMaterialRequests(Compilation, std::move(Build));
			}, NewCompilation);
		if (!Submitted) CompleteMaterialRequests(NewCompilation, {.Output = {.Diagnostics = {{.Message = Submitted.error()}}}});
	}

	auto FShaderCompilingManager::RecordResidentHit() -> void
	{
		std::lock_guard Lock(MaterialMutex);
		++MaterialStatistics.RetainedHits;
	}

	auto FShaderCompilingManager::CancelCompilation(FWeakObjectPtr Owner) -> bool
	{ return CancelCompilation(Owner, true); }

	auto FShaderCompilingManager::CancelCompilation(FWeakObjectPtr Owner, bool bCountCancellation) -> bool
	{
		CheckMaterialCompileGameThread();
		std::vector<std::shared_ptr<FMaterialResource>> Resources;
		bool Canceled = false;
		std::vector<FMaterialProgramCompileHandle> Requests;
		{
			std::scoped_lock Lock(MaterialMutex);
			for (const auto& [Resource, Association] : MaterialRequests)
				if (SameOwner(Resource->Material, Owner)) Resources.push_back(Resource);
			for (const auto& Resource : Resources)
				Canceled |= DetachMaterialResourceLocked(Resource, Requests, bCountCancellation);
		}
		for (const auto& Resource : Resources) MaterialReload::Track(Resource);
		for (const auto& Request : Requests) CancelCompilation(Request);
		return Canceled;
	}

	auto FShaderCompilingManager::CancelCompilation(const std::shared_ptr<FMaterialResource>& Resource) -> void
	{
		CheckMaterialCompileGameThread();
		const bool HadInput = !Resource->Compilation.expired();
		std::vector<FMaterialProgramCompileHandle> Requests;
		{ std::scoped_lock Lock(MaterialMutex); DetachMaterialResourceLocked(Resource, Requests, false); }
		Resource->Compilation.reset();
		if (HadInput) MaterialReload::Track(Resource);
		for (const auto& Request : Requests) CancelCompilation(Request);
	}


	auto FShaderCompilingManager::ProcessMaterialResults(uint32 MaximumCompletions,
		std::optional<std::chrono::steady_clock::time_point> Deadline, std::vector<FWeakObjectPtr>& CompiledAssets,
		const std::shared_ptr<FMaterialResource>& Resource) -> void
	{
		CheckMaterialCompileGameThread();
		uint32 Consumed = 0;
		while (Consumed < MaximumCompletions && (!Deadline || std::chrono::steady_clock::now() < *Deadline)) {
			FMaterialCompileResult Result;
			{
				std::scoped_lock Lock(MaterialMutex);
				if (MaterialResults.empty()) break;
				const auto Next = Resource ? std::ranges::find_if(MaterialResults, [&](const auto& Item) { return Item.Request->Resource == Resource; }) : MaterialResults.begin();
				if (Next == MaterialResults.end()) break;
				Result = std::move(*Next); MaterialResults.erase(Next);
				const auto Entry = MaterialRequests.find(Result.Request->Resource);
				if (Entry != MaterialRequests.end() && Entry->second.Association == Result.Request) MaterialRequests.erase(Entry);
			}
			try {
				auto* Material = Cast<DMaterialInterface>(Result.Request->Resource->Material.Get());
				FObjectCacheContext Context;
				if (IsValid(Material) && Private::FMaterialCompilationLifecycle::Admit(*Material, std::move(Result), &Context))
					CompiledAssets.emplace_back(Material);
			}
			catch (...) {
				std::scoped_lock Lock(MaterialMutex);
				check(OutstandingMaterialConsumers > 0); --OutstandingMaterialConsumers;
				throw;
			}
			std::scoped_lock Lock(MaterialMutex);
			check(OutstandingMaterialConsumers > 0); --OutstandingMaterialConsumers; ++Consumed;
		}
	}

	auto FShaderCompilingManager::GetMaterialStatistics() const -> FMaterialCompilationStatistics
	{
		std::scoped_lock Lock(MaterialMutex);
		FMaterialCompilationStatistics Result = MaterialStatistics;
		Result.bAcceptingRequests = IsAcceptingMaterialRequests();
		Result.InFlightCount = static_cast<uint32>(std::ranges::count_if(CompilingShaderMaps, [](const auto& Map) { return bool(Map->DiagnosticInput); }));
		Result.OutstandingConsumerCount = OutstandingMaterialConsumers;
		Result.PendingPublicationCount = static_cast<uint32>(MaterialResults.size());
		const auto Cache = FMaterialShaderMap::GetCacheStats();
		Result.RetainedProgramCount = Cache.first; Result.RetainedProgramBytes = Cache.second;
		return Result;
	}

	auto FShaderCompilingManager::MakeMaterialResult(const std::shared_ptr<FMaterialCompileRequest>& Request,
		const MaterialBuildPrivate::FMaterialBuildResult& Build, const MIR::FCompilerInput* DiagnosticInput, bool Canceled) -> FMaterialCompileResult
	{
		const auto State = Canceled || Build.Output.Status == EMaterialProgramStatus::Canceled
			? EMaterialProgramStatus::Canceled : Build ? EMaterialProgramStatus::Ok : EMaterialProgramStatus::Error;
		FMaterialCompileResult Result{
			.Request = Request,
			.StaticProperties = Request->CompilerInput->StaticProperties,
			.Outcome = State};
		for (const auto& Location : Build.Sources) {
			auto Source = Request->CompilerInput->Sources[Location.Ordinal];
			Source.ExpressionIndex = Location.Source.ExpressionIndex;
			Result.ExpressionSources.push_back(std::move(Source));
		}
		if (State == EMaterialProgramStatus::Ok) {
			Result.CompiledShaderMap = Build.Output.Resource.ShaderMap;
			Result.CacheInfo = {.bRetainedHit = Build.RetainedHit,
				.bSharedCompilation = Build.SingleFlight || Request->bSingleFlightConsumer};
		}
		if (State != EMaterialProgramStatus::Canceled) {
			for (auto Diagnostic : Build.Output.Diagnostics) {
				if (Result.Diagnostics.size() >= MaterialProgramMaxDiagnosticCount) break;
				if (Diagnostic.NodeId.IsValid() && DiagnosticInput) {
					const auto Origin = std::ranges::find_if(DiagnosticInput->Sources, [&](const auto& Source) {
						return MaterialBuildPrivate::MatchesDiagnosticOrigin(Source, Diagnostic);
					});
					if (Origin != DiagnosticInput->Sources.end()) {
						const auto& Source = Request->CompilerInput->Sources[std::distance(DiagnosticInput->Sources.begin(), Origin)];
						Diagnostic.NodeId = Source.NodeId; Diagnostic.PortId = Source.PortId;
						Diagnostic.FunctionAssetPath = Source.FunctionAssetPath; Diagnostic.CallPath = Source.CallPath;
					}
				}
				if (Diagnostic.Message.size() > MaterialProgramMaxDiagnosticMessageBytes)
					Diagnostic.Message.resize(MaterialProgramMaxDiagnosticMessageBytes);
				Result.Diagnostics.push_back(std::move(Diagnostic));
			}
		}
		if (Result.Outcome == EMaterialProgramStatus::Error && Result.Diagnostics.empty())
			Result.Diagnostics.push_back({.Message = "Material compile request completed without a result."});
		return Result;
	}

	auto FShaderCompilingManager::CompleteMaterialRequests(
		const FMaterialProgramCompileHandle& Compilation,
		MaterialBuildPrivate::FMaterialBuildResult Build) -> void
	{
		std::vector<std::shared_ptr<FMaterialCompileRequest>> Consumers;
		{
			std::scoped_lock Lock(MaterialMutex);
			const auto It = InFlightMaterialRequests.find(Compilation->RequestKey);
			// A canceled map may have been replaced under the same identity. Its
			// remaining consumers still receive their own terminal result.
			if (It != InFlightMaterialRequests.end() && It->second == Compilation) InFlightMaterialRequests.erase(It);
			// Normalize attribution at delivery; asset consumers can join until this lock.
			Consumers = Compilation->CompilingShaderMap->GetCompilingDependencies(*Compilation);
			for (auto& Consumer : Consumers)
				if (Build.SingleFlight && !Consumer->bSingleFlightConsumer) { Consumer->bSingleFlightConsumer = true; ++MaterialStatistics.SingleFlightConsumers; }
		}
		std::vector<FMaterialCompileResult> Results;
		const bool Canceled = Compilation->Cancellation.IsCanceled();
		EMaterialProgramStatus State = EMaterialProgramStatus::Error;
		try {
			if (const auto Hook = MaterialBuildPrivate::ResultFanoutHook.Load()) (*Hook)();
			for (const auto& Consumer : Consumers) {
				auto Result = MakeMaterialResult(Consumer, Build, Compilation->DiagnosticInput.get(), Canceled);
				State = Result.Outcome; Results.push_back(std::move(Result));
			}
		}
		catch (...)
		{
			State = EMaterialProgramStatus::Error; Results.clear();
			for (const auto& Consumer : Consumers)
			{
				auto Result = MakeMaterialResult(Consumer, {});
				Result.Diagnostics.push_back({.Message = "Material compile admission was rejected."});
				Results.push_back(std::move(Result));
			}
		}

		{
			std::scoped_lock Lock(MaterialMutex);
			// Detachment wins completion; subsequent cancellation withdraws publication separately.
			if (State == EMaterialProgramStatus::Ok)
			{
				MaterialStatistics.CompletedRequests += Consumers.size();
				if (Build.RetainedHit) MaterialStatistics.RetainedHits += Consumers.size();
			}
			else if (State == EMaterialProgramStatus::Error)
				MaterialStatistics.FailedRequests += Consumers.size();
			else if (State == EMaterialProgramStatus::Canceled)
				MaterialStatistics.CanceledRequests += Consumers.size();

			for (auto& Result : Results)
			{
				const auto Entry = MaterialRequests.find(Result.Request->Resource);
				if (Entry != MaterialRequests.end() && Entry->second.Association == Result.Request)
					MaterialResults.push_back(std::move(Result));
			}
			Compilation->CompilingShaderMap->TakeCompilingDependencies(*Compilation);
		}
	}

	auto FShaderCompilingManager::DetachMaterialResourceLocked(const std::shared_ptr<FMaterialResource>& Resource, std::vector<FMaterialProgramCompileHandle>& CanceledRequests, bool bCountCancellation) -> bool
	{
		const auto Entry = MaterialRequests.find(Resource);
		if (Entry == MaterialRequests.end()) return false;
		const auto Request = Entry->second.Request;
		Resource->Compilation.reset();
		if (bCountCancellation) Resource->Outcome = EMaterialCompileState::Canceled;
		if (Request && Request->CompilingShaderMap->RemoveCompilingDependency(*Request, Entry->second.Association))
			CanceledRequests.push_back(Request);
		MaterialRequests.erase(Entry);
		std::erase_if(MaterialResults, [&](const auto& Result) { return Result.Request->Resource == Resource; });
		check(OutstandingMaterialConsumers > 0);
		--OutstandingMaterialConsumers;
		if (bCountCancellation) ++MaterialStatistics.CanceledRequests;
		return true;
	}
}
