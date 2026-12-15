#include "Shader/ShaderMapPreparation.h"
#include "Materials/MaterialShaderMap.h"
#include "Shader/ShaderCompilingManager.h"
#include "Shader/IShaderBuildModule.h"
#include "Shader/Shader.h"
#include "Shader/ShaderData.h"
#include "RenderResourceCreation.h"
#include "Threading/RunnableThread.h"

namespace Durin
{
	struct FPreparedShaderMapState : FRenderPreparationDependency
	{
		explicit FPreparedShaderMapState(const FShaderCompileOptions& InOptions) : Options(InOptions) {}
		uint64 Generation = 0;
		uint64 Epoch = 0;
		std::vector<const FShaderType*> Types;
		FShaderCompileOptions Options;
		mutable std::mutex Mutex;
		std::optional<FShaderCompilerOutput> Output;
		FShaderBuildHandle Handle;
		EShaderBuildPriority Priority = EShaderBuildPriority::Low;
		auto IsPending() const -> bool override;
	};

	namespace
	{
		std::mutex PreparationMutex;
		std::vector<std::weak_ptr<FPreparedShaderMapState>> Preparations;
		std::atomic<uint64> PreparationEpoch = 1;

		auto MatchesPreparation(const FPreparedShaderMapState& State,
			std::span<const FShaderType* const> Types, const FShaderCompileOptions& Options) -> bool
		{
			if (State.Generation != GetShaderReloadGeneration() || State.Epoch != PreparationEpoch.load() || !std::ranges::equal(State.Types, Types)
				|| State.Options.Target != Options.Target
				|| State.Options.Macros.size() != Options.Macros.size()) return false;
			for (size_t Index = 0; Index < Options.Macros.size(); ++Index)
				if (State.Options.Macros[Index].Name != Options.Macros[Index].Name
					|| State.Options.Macros[Index].Value != Options.Macros[Index].Value) return false;
			return true;
		}

		// Requires PreparationMutex; querying never changes priority or retires work.
		auto FindPreparationLocked(std::span<const FShaderType* const> Types, const FShaderCompileOptions& Options)
			-> std::shared_ptr<FPreparedShaderMapState>
		{
			for (const auto& Entry : Preparations)
				if (auto State = Entry.lock(); State && MatchesPreparation(*State, Types, Options)) return State;
			return {};
		}
		auto FindPreparation(std::span<const FShaderType* const> Types, const FShaderCompileOptions& Options)
			-> std::shared_ptr<const FPreparedShaderMapState>
		{
			std::lock_guard Lock(PreparationMutex);
			return FindPreparationLocked(Types, Options);
		}
		auto RequestPreparation(std::span<const FShaderType* const> Types, const FShaderCompileOptions& Options,
			EShaderBuildPriority Priority) -> std::shared_ptr<FPreparedShaderMapState>
		{
			std::vector<std::shared_ptr<FPreparedShaderMapState>> Retired;
			std::shared_ptr<FPreparedShaderMapState> State;
			bool bSubmit = false;
			{
				std::lock_guard Lock(PreparationMutex);
				std::erase_if(Preparations, [&](const auto& Entry) {
					const auto Existing = Entry.lock();
					if (!Existing) return true;
					if (Existing->Generation == GetShaderReloadGeneration() && Existing->Epoch == PreparationEpoch.load()) return false;
					Retired.push_back(Existing);
					return true;
				});
				State = FindPreparationLocked(Types, Options);
				if (State && Priority < State->Priority)
				{
					State->Priority = Priority;
					State->Handle.SetPriority(Priority);
				}
				if (!State)
				{
					State = std::make_shared<FPreparedShaderMapState>(Options);
					State->Generation = GetShaderReloadGeneration();
					State->Epoch = PreparationEpoch.load();
					State->Priority = Priority;
					State->Types.assign(Types.begin(), Types.end());
					State->Handle = FShaderCompilingManager::Get().PrepareJobs(State->Options.VirtualShaderPath,
						State->Options, {.Priority = Priority}, [Weak = std::weak_ptr(State)](FShaderCompilerOutput Output) {
							if (const auto Owner = Weak.lock())
							{
								std::lock_guard ResultLock(Owner->Mutex);
								Owner->Output = std::move(Output);
							}
						});
					Preparations.push_back(State);
					bSubmit = true;
				}
			}
			for (const auto& Old : Retired) Old->Handle.RequestCancel();
			if (bSubmit) FShaderCompilingManager::Get().SubmitJobs(State->Handle);
			return State;
		}
	}
	auto FPreparedShaderMapState::IsPending() const -> bool
	{
		if (Generation != GetShaderReloadGeneration() || Epoch != PreparationEpoch.load()) return false;
		std::lock_guard Lock(Mutex);
		return !Output.has_value();
	}
	auto FShaderMapPreparation::Request(std::string_view Owner,
		std::initializer_list<std::string_view> Programs, EShaderBuildPriority Priority) -> FShaderMapPreparation
	{
		FShaderMapPreparation Result;
		Result.Priority = Priority;
		Result.Add(Owner, Programs);
		return Result;
	}

	auto FShaderMapPreparation::Add(std::string_view Owner,
		std::initializer_list<std::string_view> Names) -> void
	{
		const size_t FirstProgram = Programs.size();
		for (auto Name : Names) Programs.emplace_back(Owner, Name);
		Refresh(Generation != GetShaderReloadGeneration() || Epoch != PreparationEpoch.load() || !Error.empty()
			? 0 : FirstProgram);
	}

	auto FShaderMapPreparation::Refresh(size_t FirstProgram) -> void
	{
		if (FirstProgram == 0)
		{
			States.clear();
			Error.clear();
			Generation = GetShaderReloadGeneration();
			Epoch = PreparationEpoch.load();
		}
		if (Programs.empty()) return;
		if (GetShaderDataDomain() == EShaderDataDomain::Cooked) return;
		auto* Module = IShaderBuildModule::Get();
		if (!Module) { Error = "ShaderBuild is unavailable."; return; }
		for (size_t Index = FirstProgram; Index < Programs.size(); ++Index)
		{
			const auto& [Owner, Program] = Programs[Index];
			std::vector<const FShaderType*> Types;
			if (auto Result = GetShaderRuntimeRequestBuildTypes({.Owner = Owner, .Name = Program}, Types); !Result)
			{ Error = std::string(Result.error()); return; }
			std::ranges::sort(Types, {}, &FShaderType::GetName);
			FShaderCompileOptions Options(GetRuntimeShaderTarget());
			if (auto Result = BuildShaderMapCompileOptions(Types, Options); !Result)
			{ Error = std::string(Result.error()); return; }
			// Match the registered-type environment used by the Cook producer and
			// material fixed-stage compilation before publishing a preparation key.
			for (const auto* Type : Types)
				Type->ModifyCompilationEnvironment({Type, Type->GetVirtualShaderPath(), Type->GetEntryPoint(),
					Type->GetFrequency(), Options.Target}, Options);
			std::vector<FShaderMacroDefinition> Macros;
			if (auto Result = NormalizeShaderMacros(Options, Macros); !Result)
			{ Error = std::string(Result.error()); return; }
			Options.Macros = std::move(Macros);
			States.push_back(RequestPreparation(Types, Options, Priority));
		}
	}

	auto FShaderMapPreparation::Poll() -> FShaderMapQueryResult
	{
		if (Generation != GetShaderReloadGeneration() || Epoch != PreparationEpoch.load()) Refresh();
		if (!Error.empty()) return std::unexpected(Error);
		bool Ready = true;
		for (const auto& State : States)
		{
			std::lock_guard Lock(State->Mutex);
			if (!State->Output) { Ready = false; continue; }
			if (State->Output->Status == EShaderBuildStatus::Canceled) return {ERenderResourceAvailability::Canceled};
			if (!*State->Output) return std::unexpected(State->Output->Errors.empty()
				? std::string("Shader preparation failed.") : FormatShaderCompilerErrors(State->Output->Errors));
		}
		return {Ready ? ERenderResourceAvailability::Ready : ERenderResourceAvailability::Pending};
	}

	auto ClearShaderMapPreparations() -> void
	{
		InvalidateShaderMapPreparations();
		std::vector<std::shared_ptr<FPreparedShaderMapState>> Retired;
		{
			std::lock_guard Lock(PreparationMutex);
			for (const auto& Entry : Preparations) if (auto State = Entry.lock()) Retired.push_back(std::move(State));
			Preparations.clear();
		}
		for (const auto& State : Retired) State->Handle.RequestCancel();
		for (const auto& State : Retired) (void)State->Handle.Wait();
	}

	auto InvalidateShaderMapPreparations() -> void
	{
		++PreparationEpoch;
		FMaterialShaderMap::ReleaseFixedShaders();
	}

	auto InitializeShaderMapFromTypes(FShaderMapBase& Map,
		std::span<const FShaderType* const> ShaderTypes,
		const FShaderCompileOptions& CompileOptions) -> FShaderMapQueryResult
	{
		FShaderOperationResult Result;
		auto EffectiveCompileOptions = CompileOptions;
		if (!(Result = BuildShaderMapCompileOptions(ShaderTypes, EffectiveCompileOptions)))
		{
			Map.Reset();
			return Result;
		}

		std::vector<const FShaderType*> StableTypes(ShaderTypes.begin(), ShaderTypes.end());
		std::ranges::sort(StableTypes, {}, &FShaderType::GetName);
		std::vector<FShaderMacroDefinition> Macros;
		if (!(Result = NormalizeShaderMacros(EffectiveCompileOptions, Macros))) return Result;
		EffectiveCompileOptions.Macros = std::move(Macros);
		const bool bCaptureOnly = FPreparedShaderMapScope::IsActive() && !FPreparedShaderMapScope::AllowsAsyncRequests();
		if (!bCaptureOnly && !IShaderBuildModule::Get())
			return std::unexpected(std::string("ShaderBuild module is unavailable."));
		std::shared_ptr<const FPreparedShaderMapState> Prepared = !bCaptureOnly
			? RequestPreparation(StableTypes, EffectiveCompileOptions, EShaderBuildPriority::Normal)
			: FindPreparation(StableTypes, EffectiveCompileOptions);
		if (Prepared)
		{
			FRenderPipelinePreparationScope::RetainPreparation(Prepared);
			std::lock_guard Lock(Prepared->Mutex);
			if (Prepared->Output && *Prepared->Output)
			{
				FShaderCompilerOutput Output{.Status = EShaderBuildStatus::Ok};
				for (const auto* Type : ShaderTypes)
				{
					auto Found = std::ranges::find_if(Prepared->Output->CompiledShaders, [Type](const auto& Code) {
						return Code.SourceEntryPoint == Type->GetEntryPoint() && Code.Frequency == Type->GetFrequency();
					});
					if (Found == Prepared->Output->CompiledShaders.end())
						return std::unexpected(std::format("Material shader map is missing type '{}'.", Type->GetName()));
					Output.CompiledShaders.push_back(*Found);
				}
				return Map.Initialize(ShaderTypes, Output, EffectiveCompileOptions);
			}
			if (Prepared->Output)
			{
				if (Prepared->Output->Status == EShaderBuildStatus::Canceled) return {ERenderResourceAvailability::Canceled};
				return {ERenderResourceAvailability::Failed, FormatShaderCompilerErrors(Prepared->Output->Errors)};
			}
		}
		return {ERenderResourceAvailability::Pending};
	}

	auto InitializeShaderMapFromTypesSync(FShaderMapBase& Map,
		std::span<const FShaderType* const> ShaderTypes,
		const FShaderCompileOptions& CompileOptions) -> FShaderCompletion
	{
		if (IsInRenderingThread())
			return FShaderCompletion::Failure("Synchronous shader compilation is forbidden on the rendering thread.");
		if (FPreparedShaderMapScope::IsActive() && !FPreparedShaderMapScope::AllowsAsyncRequests())
			return FShaderCompletion::Failure("Synchronous shader compilation is forbidden during shader capture.");
		auto EffectiveCompileOptions = CompileOptions;
		if (auto Result = BuildShaderMapCompileOptions(ShaderTypes, EffectiveCompileOptions); !Result)
		{
			Map.Reset();
			return Result;
		}
		std::vector<FShaderMacroDefinition> Macros;
		if (auto Result = NormalizeShaderMacros(EffectiveCompileOptions, Macros); !Result) return Result;
		EffectiveCompileOptions.Macros = std::move(Macros);
		auto* Module = IShaderBuildModule::Get();
		if (!Module)
		{
			Map.Reset();
			return std::unexpected(std::string("ShaderBuild module is unavailable."));
		}
		FShaderCompilerOutput Output = FShaderCompilingManager::Get().CompileMountedSync(EffectiveCompileOptions.VirtualShaderPath, EffectiveCompileOptions);
		if (!Output)
		{
			Map.Reset();
			return {Output.Status, FormatShaderCompilerErrors(Output.Errors)};
		}

		return Map.Initialize(ShaderTypes, std::move(Output), EffectiveCompileOptions);
	}

}
