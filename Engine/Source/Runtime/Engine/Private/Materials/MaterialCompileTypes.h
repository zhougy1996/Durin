#pragma once
#include "CoreMinimal.h"
#include "Materials/MaterialProgramCompiler.h"
#include "Materials/MaterialShaderMap.h"
#include "Shader/ShaderCompilerCore.h"
#include "Materials/MaterialCompileLifecycle.h"

namespace Durin { struct FResolvedMaterialShaders; struct FMaterialTranslatedProgram; class FShaderBuildHandle; }

namespace Durin
{
	struct FMaterialCompileRequest
	{
		std::shared_ptr<FMaterialResource> Resource;
		std::shared_ptr<const FResolvedMaterialShaders> Selection;
		explicit FMaterialCompileRequest(std::shared_ptr<FMaterialResource> InResource,
			std::shared_ptr<const MIR::FCompilerInput> Input, std::shared_ptr<const FResolvedMaterialShaders> Shaders = {})
			: Resource(std::move(InResource)), Selection(std::move(Shaders)), CompilerInput(std::move(Input)) {}
		std::shared_ptr<const MIR::FCompilerInput> CompilerInput;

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
		std::vector<MIR::FSource> ExpressionSources;
		std::vector<FMaterialProgramDiagnostic> Diagnostics;
	};

	class FObjectCacheContext;

	namespace Private
	{
		struct FMaterialCompilationLifecycle
		{
			ENGINE_API static auto Invalidate(DMaterialInterface& Material) -> void;
			// Coalesces edits before compiler-input construction, using the root's policy.
			ENGINE_API static auto ScheduleEdit(DMaterialInterface& Material, FObjectCacheContext* Context = nullptr) -> void;
			ENGINE_API static auto Submit(
				DMaterialInterface& Material,
				MIR::FCompilerInput Input,
				FObjectCacheContext* Context = nullptr,
				std::shared_ptr<FMaterialResource> Resource = {}) -> bool;
			ENGINE_API static auto Admit(
				DMaterialInterface& Material,
				FMaterialCompileResult Result, FObjectCacheContext* Context = nullptr) -> bool;
			ENGINE_API static auto MarkCanceled(DMaterialInterface& Material) -> void;
			ENGINE_API static auto SubmitScheduledEdit(DMaterialInterface& Material) -> void;
			ENGINE_API static auto RequestCurrent(
				DMaterialInterface& Material, FObjectCacheContext* Context = nullptr) -> bool;
		private:
			friend class Durin::DMaterialInterface;
			friend struct Durin::FMaterial;
			static auto SubmitRequest(DMaterialInterface& Material, std::shared_ptr<FMaterialCompileRequest> Request,
				FObjectCacheContext* Context) -> bool;
			static auto ResetRequest(DMaterialInterface& Material, const std::shared_ptr<FMaterialResource>& Resource) -> void;
		};
	}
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
		std::vector<FMaterialTranslationSourceIndex> SourceIndices;
		bool RetainedHit = false;
		bool SingleFlight = false;
		explicit operator bool() const { return bool(Output); }
	};

	struct FMaterialProgramCompileOptions
	{
		std::function<bool()> IsCancellationRequested;
		std::shared_ptr<const FResolvedMaterialShaders> Selection;
		FXxHash128 InputIdentity{};
	};
	struct FMaterialProgramCompileStats { uint64 Joins = 0; };
	ENGINE_API auto GetMaterialProgramCompileStatsForTests() -> FMaterialProgramCompileStats;
	ENGINE_API auto CompileMaterialInput(const MIR::FCompilerInput& Input) -> FMaterialBuildResult;

	ENGINE_API auto FinalizeMaterialShaderMap(FMaterialTranslatedProgram Translation,
		FShaderCompilerOutput Output) -> FMaterialCompilerResult;
}
