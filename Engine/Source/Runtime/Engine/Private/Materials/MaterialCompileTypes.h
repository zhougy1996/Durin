#pragma once
#include "CoreMinimal.h"
#include "Materials/MaterialProgramCompiler.h"
#include "Materials/MaterialShaderMap.h"
#include "Threading/Task.h"
#include "Shader/ShaderCompilerCore.h"
#include "Materials/MaterialCompileLifecycle.h"
#if DURIN_WITH_EDITOR
#include "DerivedDataRequestOwner.h"
#include "Threading/TaskRuntime.h"
#endif

namespace Durin { struct FResolvedMaterialShaders; struct FMaterialTranslationInput; struct FMaterialTranslatedProgram; class FShaderBuildHandle; }

namespace Durin
{
	// Detached input plus resource association captured on GameThread before dispatch.
	struct FMaterialCompileRequest
	{
		std::shared_ptr<FMaterialResource> Resource;
		std::shared_ptr<const MIR::FCompilerInput> CompilerInput;

		bool bSingleFlightConsumer = false;
		bool bFromMaterialGraph = false;
		FXxHash128 InputIdentity{};
		std::shared_ptr<const FMaterialShaderMap> ReusableTranslation;
		std::shared_ptr<const FResolvedMaterialShaders> Selection;
	};

	// Manager completion handoff; only the still-associated resource may install it.
	struct FMaterialCompileResult
	{
		std::shared_ptr<const FMaterialCompileRequest> Request;
		FMaterialStaticProperties StaticProperties;
		EMaterialProgramStatus Outcome = EMaterialProgramStatus::Error;
		FMaterialCompileCacheInfo CacheInfo;
		std::shared_ptr<const FMaterialShaderMap> CompiledShaderMap;
		std::shared_ptr<const FMaterialProgram> CookedProgram;
		std::vector<MIR::FSource> ExpressionSources;
		std::vector<FMaterialProgramDiagnostic> Diagnostics;
	};

}

namespace Durin::MaterialBuildPrivate
{
	inline auto MatchesDiagnosticOrigin(const MIR::FSource& Source, const FMaterialProgramDiagnostic& Diagnostic) -> bool
	{
		return Diagnostic.NodeId.IsValid() && Source.NodeId == Diagnostic.NodeId
			&& (!Diagnostic.PortId.IsValid() || Source.PortId == Diagnostic.PortId)
			&& Source.FunctionAssetPath == Diagnostic.FunctionAssetPath && Source.CallPath == Diagnostic.CallPath;
	}

	auto FindReusableTranslation(const FMaterialResource& Resource, const MIR::FCompilerInput& Input,
		FXxHash128 InputIdentity, const FMaterialCompilerEnvironment& Current, const FResolvedMaterialShaders& Selection)
		-> std::shared_ptr<const FMaterialShaderMap>;

	class FMaterialCompilation;
	using FMaterialProgramCompileHandle = std::shared_ptr<FMaterialCompilation>;

	struct FMaterialBuildResult
	{
		FMaterialCompilerResult Output;
		std::vector<FMaterialTranslationSource> Sources;
		bool RetainedHit = false;
		bool SingleFlight = false;
		explicit operator bool() const { return bool(Output); }
	};

	struct FMaterialProgramCompileOptions
	{
		std::function<bool()> IsCancellationRequested;
		std::shared_ptr<const FMaterialTranslationInput> EncodedInput;
		FMaterialProgramCompileHandle Request;
		std::shared_ptr<const FResolvedMaterialShaders> Selection;
	};
	ENGINE_API auto SetMaterialBuildCompletionHookForTests(std::function<void(EMaterialQualityLevel, bool)> Hook) -> void;
	struct FMaterialProgramCompileStats { uint64 Joins = 0; };
	ENGINE_API auto GetMaterialProgramCompileStatsForTests() -> FMaterialProgramCompileStats;
	ENGINE_API auto CompileMaterialInput(const MIR::FCompilerInput& Input) -> FMaterialBuildResult;

	// Request lifetime and scheduling state never become part of the published map.
	class FMaterialCompilation final
	{
	public:
		ENGINE_API FMaterialCompilation();
		ENGINE_API ~FMaterialCompilation();
		ENGINE_API static auto Compile(std::shared_ptr<const MIR::FCompilerInput> Input,
			FMaterialProgramCompileOptions Options,
			std::function<void(FMaterialBuildResult)> Completion)
			-> FMaterialProgramCompileHandle;
		ENGINE_API static auto Compile(const MIR::FCompilerInput& Input,
			FMaterialProgramCompileOptions Options,
			std::function<void(FMaterialBuildResult)> Completion)
			-> FMaterialProgramCompileHandle;
		FMaterialProgramIdentity ShaderMapId;
		auto GetShaderMapId() const -> FMaterialProgramIdentity
		{
#if DURIN_WITH_EDITOR
			std::lock_guard Lock(Mutex);
#endif
			return ShaderMapId;
		}
		Tasks::FCancellationToken Cancellation;
		std::function<bool()> IsCancellationRequested;
		std::mutex CancellationMutex;

		std::shared_ptr<const FMaterialShaderMap> PreviousShaderMap;
		bool bReusePreviousTranslation = false;
		std::shared_ptr<const FResolvedMaterialShaders> Selection;
		FMaterialProgramIdentity CanonicalIdentity;
		std::vector<std::shared_ptr<FMaterialCompileRequest>> CompilingMaterialDependencies;
		std::vector<std::shared_ptr<FMaterialResource>> CompletingResources;
		std::shared_ptr<const MIR::FCompilerInput> DiagnosticInput;
#if DURIN_WITH_EDITOR
		static auto Start(std::shared_ptr<FMaterialCompilation> ShaderMap) -> void;
		static auto ProcessTranslation(std::shared_ptr<FMaterialCompilation> ShaderMap, FMaterialTranslatedProgram Translation) -> void;
		static auto CompleteCompilation(std::shared_ptr<FMaterialCompilation> ShaderMap, FMaterialBuildResult Build) -> void;
		mutable std::mutex Mutex;
		std::shared_ptr<DerivedData::FRequestOwner> Owner;
		std::shared_ptr<DerivedData::FRequestOwner> BuildOwner;
		Tasks::FCancellationToken BuildCancellation;
		std::vector<std::shared_ptr<FMaterialCompilation>> CompileDependencies;
		std::shared_ptr<FShaderBuildHandle> ShaderJobs;
		std::shared_ptr<const MIR::FCompilerInput> Input;
		std::shared_ptr<const FMaterialTranslationInput> EncodedInput;
		std::vector<FMaterialTranslationSource> Sources;
		std::function<void(FMaterialBuildResult)> Completion;
		std::unique_ptr<FMaterialTranslatedProgram> Translation;
		bool SingleFlight = false;
		std::chrono::steady_clock::time_point CompilationBegin;
		bool ResultReady = false, Inline = false;
#endif
	};

	ENGINE_API auto FinalizeMaterialShaderMap(FMaterialTranslatedProgram Translation,
		FShaderCompilerOutput Output) -> FMaterialCompilerResult;
}
