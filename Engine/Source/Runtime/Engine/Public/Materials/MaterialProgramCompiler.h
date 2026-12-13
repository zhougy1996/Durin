#pragma once

#include "CoreMinimal.h"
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
	ENGINE_API auto GetMaterialShaderCompilationOptions(const FMaterialShaderVariant& Variant, const FMaterialStaticProperties& Properties,
		EMaterialDomain Domain, const FMaterialCompilerEnvironment& Environment) -> FShaderCompileOptions;
	inline auto GetDefaultMaterialShaderEntries() -> FMaterialShaderEntrySet { return SelectMaterialShaderEntries({}); }

	struct FMaterialCompilerEnvironment
	{
		FGuid BaseMaterialId;
		FXxHash128 ExpressionDependencies{};
		std::string CompilerIdentity;
		uint64 BuilderVersion = GetMaterialBuildVersion();
		uint32 AdapterVersion = GetMaterialCompileAdapterVersion();
		std::string Target = "vulkan-spirv-1.5";
		uint32 PassContractVersion = MaterialProgramFormatVersion;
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
		struct FNormalizationResult
		{
			bool bSucceeded = false;
			FModule IR;
			std::vector<FMaterialProgramDiagnostic> Diagnostics;
			std::vector<FSource> Sources;

			explicit operator bool() const { return bSucceeded; }
		};

		// Final compiler input: detached typed IR and its binding/environment contract.
		// Authored Program nodes, function call tables, and object references are absent.
		struct FCompilerInput
		{
			FModule IR;
			std::vector<FMaterialCompilerParameterDeclaration> Parameters;
			std::vector<FMaterialParameterCollectionLayout> Collections;
			FMaterialStaticProperties StaticProperties;
			FMaterialCompilerEnvironment Environment;
			std::vector<FSource> Sources;
		};
	}

	struct FMaterialProgramPreparationResult
	{
		bool bSucceeded = false;
		MIR::FModule IR;
		std::vector<FMaterialCompilerParameterDeclaration> ActiveParameters;
		std::vector<FMaterialParameterCollectionLayout> ActiveCollections;
		FMaterialRenderLayout Layout;
		FByteBuffer CanonicalBytes;
		FXxHash128 ConfigurationIdentity{};
		FXxHash128 MaterialIdentity{};
		FMaterialShaderMapId Identity;
		std::vector<FMaterialProgramDiagnostic> Diagnostics;
		std::vector<MIR::FSource> Sources;

		explicit operator bool() const { return bSucceeded; }
	};

	enum class EMaterialProgramStatus : uint8 { Ok, Error, Canceled };
	// Retained by authored shader maps so their stage requests can be rebuilt.
	struct FMaterialProgramTranslationData
	{
		MIR::FModule IR;
		FXxHash128 InputIdentity{};
		FXxHash128 ConfigurationIdentity{};
	};
	// Compilation and snapshot-specific bindings returned to the requesting compiler client.
	struct FMaterialCompilerResult
	{
		EMaterialQualityLevel Quality = EMaterialQualityLevel::High;
		ERHIFeatureLevel FeatureLevel = ERHIFeatureLevel::SM5;
		std::shared_ptr<const FMaterialShaderMap> ShaderMap;
		std::vector<FMaterialParameterCollectionLayout> ActiveCollections;
		EMaterialProgramStatus Status = EMaterialProgramStatus::Error;
		std::vector<FMaterialProgramDiagnostic> Diagnostics;
		ENGINE_API auto GetShaderMap() const -> const FMaterialShaderMap&;
		explicit operator bool() const { return Status == EMaterialProgramStatus::Ok; }
	};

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
		// Validates and normalizes the detached graph for the selected shader roots.
		ENGINE_API auto Normalize(const FCompilerInput& Input) -> FNormalizationResult;
		[[nodiscard]] ENGINE_API auto Validate(const FModule& IR,
			const FMaterialRenderLayout& Layout) -> FMaterialProgramValidationResult;
		[[nodiscard]] ENGINE_API auto Validate(const FModule& IR,
			std::span<const FMaterialCompilerParameterDeclaration> Parameters) -> FMaterialProgramValidationResult;

		[[nodiscard]] ENGINE_API auto EncodeCanonical(
			const FModule& IR,
			FByteBuffer& OutBytes) -> std::expected<void, std::string>;
	}

	[[nodiscard]] ENGINE_API auto PrepareMaterialProgram(const MIR::FCompilerInput& Input) -> FMaterialProgramPreparationResult;

	struct FMaterialSourceGenerationResult
	{
		bool bSucceeded = false;
		std::string Source;
		std::vector<FMaterialProgramDiagnostic> Diagnostics;
		explicit operator bool() const { return bSucceeded; }
	};

	// Generates whole-material source on request from an authored shader map.
	[[nodiscard]] ENGINE_API auto GenerateMaterialProgramSlang(const FMaterialShaderMap& Map) -> FMaterialSourceGenerationResult;

	[[nodiscard]] ENGINE_API auto ValidateMaterialShaderMap(
		const FMaterialShaderMap& Result) -> FMaterialLayoutValidationResult;
	[[nodiscard]] ENGINE_API auto ValidateMaterialCompilerResult(
		const FMaterialCompilerResult& Result) -> FMaterialLayoutValidationResult;
	// Aggregate authoring must be lowered by MIR::Normalize before source generation.
	[[nodiscard]] ENGINE_API auto GenerateMaterialProgramSlang(
		const MIR::FModule& IR, const FMaterialRenderLayout& Layout) -> FMaterialSourceGenerationResult;
	[[nodiscard]] ENGINE_API auto GenerateMaterialProgramSlang(
		const MIR::FModule& IR, const FMaterialRenderLayout& Layout,
		std::span<const FMaterialParameterCollectionLayout> Collections)
		-> FMaterialSourceGenerationResult;
	[[nodiscard]] ENGINE_API auto ValidateMaterialCompiledStages(
		std::span<const FShaderCode> Stages, const FMaterialRenderLayout& Layout,
		const FMaterialCompilerResourceLimits& Limits = {},
		std::span<const FMaterialParameterCollectionLayout> Collections = {},
		const FMaterialShaderEntrySet& RequiredEntries = GetDefaultMaterialShaderEntries())
		-> FMaterialLayoutValidationResult;
	[[nodiscard]] ENGINE_API auto ValidateMaterialCompiledStages(
		std::span<const FMaterialCompiledShader> Stages, const FMaterialRenderLayout& Layout,
		const FMaterialCompilerResourceLimits& Limits = {},
		std::span<const FMaterialParameterCollectionLayout> Collections = {},
		const FMaterialShaderEntrySet& RequiredEntries = GetDefaultMaterialShaderEntries())
		-> FMaterialLayoutValidationResult;
	[[nodiscard]] ENGINE_API auto GenerateMaterialProgramSlang(
		const MIR::FModule& IR) -> FMaterialSourceGenerationResult;
	namespace MIR
	{
		ENGINE_API auto Compile(const FCompilerInput& Input) -> FMaterialCompilerResult;
	}
}
