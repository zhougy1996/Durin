#pragma once

#include "CoreMinimal.h"
#include "RHIDefinitions.h"
#include "ShaderCore.h"

#include "EngineAPI.h"
#include "Materials/MaterialCompilationConfiguration.h"
#include "Materials/MaterialIR.h"
#include "Materials/MaterialProgramTypes.h"
#include "Materials/MaterialFunctionTypes.h"
#include "Materials/MaterialTypes.h"
#include "Materials/MaterialParameterValues.h"
#include "Materials/MaterialCompiledLayout.h"
#include "Materials/MaterialCustomOutput.h"
#include "Shader/MaterialShaderIdentity.h"
#include "Shader/ShaderCompilerCore.h"
#include "Materials/MaterialShaderMap.h"

namespace Durin
{
	class DMaterialInterface;

	// Opaque producer identity; algorithm changes invalidate builds, not DMAT admission.
	ENGINE_API auto GetMaterialBuildVersion() -> uint64;
	ENGINE_API auto GetMaterialCompileAdapterVersion() -> uint32;
	ENGINE_API auto StartMaterialCompilerEnvironmentWarmup() -> void;
	inline constexpr uint32 MaterialProgramMaxShaderEntries = 64;
	struct FMaterialCompilerEnvironment;
	ENGINE_API auto SelectMaterialShaderEntries(const FMaterialStaticProperties& Properties,
		bool bIncludeEditorPasses = true, EMaterialDomain Domain = EMaterialDomain::Surface,
		const FMaterialCompilerEnvironment* Environment = nullptr) -> FMaterialShaderEntrySet;
	ENGINE_API auto GetMaterialCompiledEntryPoints() -> std::vector<std::string_view>;
	inline auto GetDefaultMaterialShaderEntries() -> FMaterialShaderEntrySet { return SelectMaterialShaderEntries({}); }

	struct FMaterialCompilerEnvironment
	{
		FGuid BaseMaterialId;
		FXxHash128 ExpressionDependencies{};
		std::string CompilerIdentity;
		uint64 BuilderVersion = GetMaterialBuildVersion();
		uint32 AdapterVersion = GetMaterialCompileAdapterVersion();
		FShaderTargetIdentity Target;
		uint32 PassContractVersion = MaterialPassContractVersion;
		bool bIncludeEditorPasses = true;
		EMaterialQualityLevel Quality = EMaterialQualityLevel::High;
		ERHIFeatureLevel FeatureLevel = ERHIFeatureLevel::SM5;
		std::vector<FMaterialStaticBoolValue> StaticBools;
		std::vector<FMaterialCompilerDependency> Dependencies;
		FMaterialCompilerResourceLimits ResourceLimits;

		auto operator==(const FMaterialCompilerEnvironment&) const
			-> bool = default;
	};

	namespace MIR
	{
		// Graph data is immutable once published and can outlive a shader source revision.
		struct FGraphSnapshot
		{
			FModule IR;
			std::vector<FMaterialCompilerParameterDeclaration> Parameters;
			std::vector<FMaterialParameterCollectionLayout> Collections;
			FMaterialStaticProperties StaticProperties;
		};

		// Owning value for detached callers. Workers receive graph and configuration separately.
		struct FCompilerInput : FGraphSnapshot
		{
			FMaterialCompilerEnvironment Environment;
		};
	}

	enum class EMaterialProgramStatus : uint8 { Ok, Error, Canceled };
	struct FMaterialCompilerSnapshot
	{
		MIR::FCompilerInput Input;
		std::vector<FMaterialFunctionOwnerStamp> FunctionOwners;
	};

	// Captured on the owning thread. A failed capture never publishes a payload.
	struct FMaterialCompilerSnapshotResult
	{
		std::optional<FMaterialCompilerSnapshot> Snapshot;
		std::vector<FMaterialProgramDiagnostic> Diagnostics;
		explicit operator bool() const { return Snapshot.has_value(); }
	};

	[[nodiscard]] ENGINE_API auto SnapshotMaterialCompilerInput(
		const DMaterialInterface& Material, FMaterialCompilerEnvironment Environment)
		-> FMaterialCompilerSnapshotResult;
	ENGINE_API auto AreMaterialFunctionOwnersCurrent(std::span<const FMaterialFunctionOwnerStamp> Owners) -> bool;

	[[nodiscard]] ENGINE_API auto BuildDefaultMaterialCompilerEnvironment(
		FMaterialCompilerEnvironment& OutEnvironment,
		std::optional<FShaderTargetIdentity> Target = std::nullopt)
		-> std::expected<void, std::string>;

	namespace MIR
	{
		[[nodiscard]] ENGINE_API auto Validate(const FModule& IR,
			std::span<const FMaterialCompilerParameterDeclaration> Parameters) -> FMaterialProgramValidationResult;
	}

	struct FMaterialSourceGenerationResult
	{
		bool bSucceeded = false;
		std::string Source;
		std::vector<FMaterialProgramDiagnostic> Diagnostics;
		explicit operator bool() const { return bSucceeded; }
	};

#if DURIN_WITH_EDITOR
	// Inspect only the displayed, current request. No shader jobs or publication.
	[[nodiscard]] ENGINE_API auto GenerateMaterialProgramSlang(const DMaterialInterface& Material,
		FMaterialShaderMapId Displayed) -> FMaterialSourceGenerationResult;
#endif

	[[nodiscard]] ENGINE_API auto ValidateMaterialShaderMap(
		const FMaterialShaderMap& Result) -> FMaterialLayoutValidationResult;
}
