#pragma once
#include "CoreMinimal.h"
#include "Materials/MaterialProgramCompiler.h"
#include "Materials/MaterialShaderMap.h"
#include "Shader/ShaderCompilerCore.h"
#include "Materials/MaterialCompileLifecycle.h"

namespace Durin { struct FResolvedMaterialShaders; struct FMaterialTranslationInput; struct FMaterialTranslatedProgram; class FShaderBuildHandle; }

namespace Durin
{
	// Consumer-owned data needed to install this translation for one base graph generation.
	struct FMaterialInstallData
	{
		std::vector<FMaterialCompilerParameterDeclaration> Parameters;
		std::vector<FMaterialParameterCollectionLayout> Collections;
		std::vector<MIR::FSource> Sources;
	};

	struct FMaterialCompileRequest
	{
		std::shared_ptr<FMaterialResource> Resource;
		std::shared_ptr<const FResolvedMaterialShaders> Selection;
		explicit FMaterialCompileRequest(std::shared_ptr<FMaterialResource> InResource,
			std::shared_ptr<const MIR::FCompilerInput> Input = {}, std::shared_ptr<const FResolvedMaterialShaders> Shaders = {})
			: Resource(std::move(InResource)), Selection(std::move(Shaders)), CompilerInput(std::move(Input)) {}
		std::shared_ptr<const MIR::FCompilerInput> CompilerInput;
		std::shared_ptr<const FMaterialTranslationInput> EncodedInput;

		bool bSingleFlightConsumer = false;
		bool bFromMaterialGraph = false;
		FMaterialShaderMapId ShaderMapId;
		FXxHash128 InputIdentity{};
		std::shared_ptr<const FMaterialShaderMap> ReusableTranslation;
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
		std::shared_ptr<const FResolvedMaterialShaders> Selection;
		std::shared_ptr<const FMaterialTranslationInput> EncodedInput;
	};
	ENGINE_API auto SetMaterialBuildCompletionHookForTests(std::function<void(EMaterialQualityLevel, bool)> Hook) -> void;
	struct FMaterialProgramCompileStats { uint64 Joins = 0; };
	ENGINE_API auto GetMaterialProgramCompileStatsForTests() -> FMaterialProgramCompileStats;
	ENGINE_API auto CompileMaterialInput(const MIR::FCompilerInput& Input) -> FMaterialBuildResult;

	ENGINE_API auto FinalizeMaterialShaderMap(FMaterialTranslatedProgram Translation,
		FShaderCompilerOutput Output) -> FMaterialCompilerResult;
}
