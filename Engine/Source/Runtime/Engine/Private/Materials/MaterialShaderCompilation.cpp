#include "ShaderCore.h"
#include "Tasks/TaskScheduler.h"
#include "Shader/ShaderCompilingManager.h"
#include "Materials/MaterialShaderMap.h"
#include "Materials/MaterialInterface.h"
#include "Materials/MaterialCompileLifecycle.h"
#include "MaterialTranslatedProgram.h"
#include "MaterialDiagnosticSources.h"

#if DURIN_WITH_EDITOR
	#include "DerivedDataRequestOwner.h"
	#include "MaterialTranslation.h"
	#include "Shader/IShaderBuildModule.h"
	#include "Tasks/Task.h"
#endif

namespace Durin
{
	using namespace MaterialBuildPrivate;
#if DURIN_WITH_EDITOR
	auto FMaterialShaderMap::FindCompiling(FMaterialShaderMapId Id) -> std::shared_ptr<FMaterialShaderMap>
	{
		auto& Manager = FShaderCompilingManager::Get();
		const auto It = Manager.CompilingPrograms.find(Id);
		if (It == Manager.CompilingPrograms.end()) return {};
		const auto& Map = Manager.CompilingShaderMaps.at(It->second);
		return Map->bCanceled ? nullptr : Map;
	}

	auto FMaterialShaderMap::AcquireCompilingId(const std::shared_ptr<FMaterialShaderMap>& Map) -> void
	{
		auto& Manager = FShaderCompilingManager::Get();
		Map->Owner = std::make_unique<DerivedData::FRequestOwner>();
		Map->Inline = !IsTaskSchedulerRunning();
		Map->CompilingId = Manager.NextCompilingId++;
		check(Map->CompilingId != 0);
		Manager.CompilingShaderMaps.emplace(Map->CompilingId, Map);
		Manager.CompilingPrograms.insert_or_assign(Map->ShaderMapId, Map->CompilingId);
	}

	auto FMaterialShaderMap::AddCompilingDependency(std::shared_ptr<FMaterial> Material) -> void
	{
		CompilingMaterialDependencies.push_back(std::move(Material));
		auto& Manager = FShaderCompilingManager::Get();
		++Manager.MaterialStatistics.AcceptedRequests;
		++Manager.OutstandingMaterialConsumers;
		if (CompilingMaterialDependencies.size() > 1) ++Manager.MaterialStatistics.SingleFlightConsumers;
	}

	auto FShaderCompilingManager::LaunchTask(std::shared_ptr<FMaterialShaderMap> Compilation, std::function<void()> Work) -> void
	{
		auto Run = [Compilation, Work = std::move(Work)] {
			try {
				if (Compilation->bCanceled) Compilation->CompleteCompilation(EMaterialProgramStatus::Canceled);
				else Work();
			}
			catch (...) {
				Compilation->CompileDiagnostics.push_back({.Message = "Unexpected exception during material compilation."});
				Compilation->CompleteCompilation(EMaterialProgramStatus::Error);
			}
		};
		if (Compilation->Inline) Run();
		else Compilation->Owner->LaunchTask("MaterialCompileStage", std::move(Run));
	}


	auto FShaderCompilingManager::CancelIfUnused(const std::shared_ptr<FMaterialShaderMap>& Compilation) -> void
	{
		std::shared_ptr<FShaderBuildHandle> Jobs;
		{
			std::lock_guard Lock(MaterialMutex);
			if (Compilation->bFinalized || !Compilation->CompilingMaterialDependencies.empty()) return;
			Compilation->bCanceled = true;
			Jobs = Compilation->ShaderJobs;
		}
		// Withdraw queued shader jobs without waiting on a callback of this build owner.
		if (Jobs) Jobs->RequestCancel();
	}
	auto FShaderCompilingManager::IsCompiling(uint64 CompilingId) const -> bool
	{
		std::lock_guard Lock(MaterialMutex);
		const auto It = CompilingShaderMaps.find(CompilingId);
		return It != CompilingShaderMaps.end() && !It->second->Owner->Poll();
	}

	auto FShaderCompilingManager::FinishCompilation(uint64 CompilingId) -> void
	{
		std::shared_ptr<FMaterialShaderMap> Compilation;
		{
			std::lock_guard Lock(MaterialMutex);
			const auto It = CompilingShaderMaps.find(CompilingId);
			if (It == CompilingShaderMaps.end()) return;
			Compilation = It->second;
		}
		Compilation->Owner->SetPriority(DerivedData::ERequestPriority::High);
		Compilation->Owner->Wait();
		require(Compilation->Owner->Poll());
		CleanupFinishedShaderMaps();
	}

	auto FShaderCompilingManager::CleanupFinishedShaderMaps() -> void
	{
		std::vector<std::shared_ptr<FMaterialShaderMap>> Retired;
		std::lock_guard Lock(MaterialMutex);
		std::erase_if(CompilingShaderMaps, [&](const auto& Entry) {
			const auto& Map = Entry.second;
			if (!Map->CompilingMaterialDependencies.empty() || !Map->Owner->Poll()) return false;
			Retired.push_back(Map);
			return true;
		});
	}

	auto FShaderCompilingManager::FinishMaterialCompilation() -> void
	{
		std::vector<std::shared_ptr<FMaterialShaderMap>> Pending;
		{
			std::lock_guard Lock(MaterialMutex);
			for (const auto& [Id, Map] : CompilingShaderMaps)
				if (!Map->Owner->Poll()) Pending.push_back(Map);
		}
		for (const auto& Map : Pending) Map->Owner->SetPriority(DerivedData::ERequestPriority::High);
		for (const auto& Map : Pending) Map->Owner->Wait();
		CleanupFinishedShaderMaps();
	}

	auto FShaderCompilingManager::CancelMaterialCompilation() -> void
	{
		std::vector<std::shared_ptr<FShaderBuildHandle>> Jobs;
		{
			std::lock_guard Lock(MaterialMutex);
			for (const auto& [Id, Map] : CompilingShaderMaps)
			{
				if (Map->bFinalized) continue;
				Map->bCanceled = true;
				if (Map->ShaderJobs) Jobs.push_back(Map->ShaderJobs);
			}
		}
		for (const auto& Job : Jobs) Job->RequestCancel();
	}
#else
	auto FShaderCompilingManager::FinishCompilation(uint64) -> void {}
	auto FShaderCompilingManager::CancelIfUnused(const std::shared_ptr<FMaterialShaderMap>&) -> void {}
	auto FShaderCompilingManager::IsCompiling(uint64) const -> bool { return false; }
	auto FShaderCompilingManager::CleanupFinishedShaderMaps() -> void {}
	auto FShaderCompilingManager::FinishMaterialCompilation() -> void {}
	auto FShaderCompilingManager::CancelMaterialCompilation() -> void {}
#endif

	auto FShaderCompilingManager::GetNumRemainingMaterialShaderMaps() const -> uint64
	{
#if DURIN_WITH_EDITOR
		std::lock_guard Lock(MaterialMutex);
		return std::ranges::count_if(CompilingShaderMaps, [](const auto& Entry) {
			return Entry.second->CompilingMaterialDependencies.empty() && !Entry.second->Owner->Poll();
		});
#else
		return 0;
#endif
	}
#if DURIN_WITH_EDITOR
	auto FMaterialShaderMap::CanReuseTranslation(const FMaterialGraphCapture& Capture,
		const FMaterialCompilerEnvironment& Environment, const FMaterialShaderMapLayout& Layout) const -> bool
	{
		if (!HasAuthoredTranslation() || MaterialIdentity.IsZero()) return false;
		const auto& Uniforms = GetUniformExpressionSet();
		return TranslationData->InputIdentity == Capture.InputIdentity
			&& GetCompilationOutput().Quality == Environment.Quality
			&& GetCompilationOutput().FeatureLevel == Environment.FeatureLevel
			&& TranslationData->ConfigurationIdentity == BuildMaterialConfigurationIdentity(Environment, Uniforms.CollectionLayouts, Uniforms.Layout, Layout)
			&& CanRebindMaterialSources(Capture.Graph.Sources, *SourceMap);
	}

	auto FMaterialShaderMap::Compile(const std::shared_ptr<FMaterialShaderMap>& Map, const FMaterialCompilerEnvironment& Environment,
		std::shared_ptr<const FMaterialShaderMapLayout> Selection, const FMaterialShaderMap* Previous) -> void
	{
		const auto& Capture = *Map->CompileInput;
		const bool Reuse = Previous && Previous->CanReuseTranslation(Capture, Environment, *Selection);
		auto Translation = TranslateValidatedMaterialGraph(Capture.Graph, Environment, std::move(Selection),
			Capture.InputIdentity, Map->ShaderMapId, Reuse ? Previous : nullptr);
		if (!Translation)
		{
			Map->CompileDiagnostics = std::move(Translation.Diagnostics);
			return Map->CompleteCompilation(Translation.Status);
		}
		if (Map->bCanceled) return Map->CompleteCompilation(EMaterialProgramStatus::Canceled);
		FShaderCompilingManager::SubmitCompileJobs(Map, std::make_shared<FMaterialTranslatedProgram>(std::move(Translation)), Previous);
	}

	auto FMaterialShaderMap::CompleteCompilation(EMaterialProgramStatus Status) -> void
	{
		auto& Manager = FShaderCompilingManager::Get();
		std::lock_guard Lock(Manager.MaterialMutex);
		if (bFinalized) return;
		const auto Id = ShaderMapId;
		if (Status == EMaterialProgramStatus::Canceled) bCanceled = true;
		if (!bCanceled && Status == EMaterialProgramStatus::Ok)
		{
			// Publish only the validated content. This map remains writable for delivery and cancellation.
			auto Snapshot = std::make_shared<FMaterialShaderMap>();
			static_cast<FMaterialShaderMapContent&>(*Snapshot) = std::move(static_cast<FMaterialShaderMapContent&>(*this));
			FinalizedShaderMap = Register(std::move(Snapshot));
			if (!FinalizedShaderMap)
				CompileDiagnostics.push_back({.Message = "Cannot register a material shader map without a valid ID."});
		}
		bFinalized = true;
		const auto Active = Manager.CompilingPrograms.find(Id);
		if (Active != Manager.CompilingPrograms.end() && Active->second == CompilingId)
			Manager.CompilingPrograms.erase(Active);
		if (!CompilingMaterialDependencies.empty()) Manager.ShaderMapsToUpdate.push_back(CompilingId);
	}

	auto FMaterialShaderMap::ProcessCompilationResults(FMaterialTranslatedProgram Translation, FShaderCompilerOutput Output,
		std::vector<FMaterialProgramDiagnostic>& Diagnostics) -> EMaterialProgramStatus
	{
		Diagnostics.clear();
		if (Translation.Status == EMaterialProgramStatus::Canceled || Output.Status == EShaderBuildStatus::Canceled)
			return EMaterialProgramStatus::Canceled;

		Diagnostics = std::move(Translation.Diagnostics);
		if (!Translation) return EMaterialProgramStatus::Error;
		for (const auto& Diagnostic : Output.Errors) {
			if (Diagnostics.size() >= MaterialProgramMaxDiagnosticCount) break;
			Diagnostics.push_back({.Message = Diagnostic.GetErrorString()});
		}
		if (!Output) return EMaterialProgramStatus::Error;

		auto& Stages = Translation.CompiledShaders;
		if (!std::ranges::all_of(Stages, [&](const auto& Shader) { return Shader.Target == Translation.Target; })) {
			Diagnostics.push_back({.Message = "Compiled material shader target does not match the requested target."});
			return EMaterialProgramStatus::Error;
		}
		auto OrderedEntries = Translation.Selection ? Translation.Selection->GetVariants() : FMaterialShaderEntrySet{};
		std::ranges::sort(OrderedEntries);
		const auto Layout = ValidateCompiledMaterialLayout(Translation.UniformExpressionSet.Layout, Translation.ResourceLimits);
		const auto Sequence = Layout ? ValidateMaterialStageSequence(Stages, OrderedEntries) : Layout;
		if (!Sequence) {
			Diagnostics.push_back({.Message = std::format("{}{} [index {}]", GetMaterialLayoutErrorText(Sequence.Error),
				Sequence.ParameterId.IsValid() ? std::format(" [parameter {}]", Sequence.ParameterId.ToString()) : "", Sequence.FieldIndex)});
			return EMaterialProgramStatus::Error;
		}
		if (!FinalizeMaterialCompilationOutput(Translation, Translation.Target, Stages, Diagnostics, Translation.Selection.get()))
			return EMaterialProgramStatus::Error;

		CompilationOutput = std::move(static_cast<FMaterialCompilationOutput&>(Translation));
		Dependencies = std::move(Translation.Dependencies);
		// Registered maps already expose their admitted ID to game-thread reload checks.
		if (!CompilingId) ShaderMapId = Translation.Identity;
		CompilerIdentity = std::move(Translation.CompilerIdentity);
		Target = std::move(Translation.Target);
		PassContractVersion = Translation.PassContractVersion;
		if (Translation.Selection) RequiredEntries = Translation.Selection->GetVariants();
		MaterialIdentity = Translation.MaterialIdentity;
		TranslationData = std::move(Translation.TranslationData);
		SourceMap = std::move(Translation.SourceMap);
		CompiledShaders = std::move(Stages);
		CompileTime = Translation.CompileTime;
		if (auto Result = FinalizeContent(Translation.Selection.get()); !Result)
		{
			Diagnostics.push_back({.Message = std::move(Result.error())});
			return EMaterialProgramStatus::Error;
		}
		return EMaterialProgramStatus::Ok;
	}
#endif

}
