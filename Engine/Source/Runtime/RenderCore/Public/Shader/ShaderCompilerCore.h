#pragma once

#if DURIN_WITH_EDITOR
#include "CoreMinimal.h"

#include "Shader/ShaderDiagnostics.h"

#include "RHIDefinitions.h"
#include "RenderCoreAPI.h"
#include "ShaderCore.h"
#include "Shader/ShaderParameterMap.h"
#include "Hash/XxHash.h"

namespace Durin
{
	// Represents a shader preprocessor definition with an optional explicit value.
	struct FShaderMacroDefinition
	{
		auto operator==(const FShaderMacroDefinition&) const -> bool = default;
		FShaderMacroDefinition() = default;

		FShaderMacroDefinition(std::string_view InName)
			: Name(InName)
		{
		}

		FShaderMacroDefinition(std::string_view InName, std::string_view InValue)
			: Name(InName)
			, Value(InValue)
		{
		}

		auto HasValue() const -> bool
		{
			return Value.has_value();
		}

		std::string Name;
		std::optional<std::string> Value = std::nullopt;
	};

	// Owned, lexically normalized source paths used by a sealed compiler session.
	// A non-null artifact set disables filesystem fallback, including for imports.
	class FShaderSourceArtifacts
	{
	public:
		explicit FShaderSourceArtifacts(const std::map<std::string, FByteBuffer>& InFiles,
			std::vector<std::string> InSearchRoots = {})
			: Files(Adopt(InFiles)), SearchRoots(std::move(InSearchRoots)) {}
		explicit FShaderSourceArtifacts(std::map<std::string, FByteBuffer>&& InFiles,
			std::vector<std::string> InSearchRoots = {})
			: Files(Adopt(std::move(InFiles))), SearchRoots(std::move(InSearchRoots)) {}
		explicit FShaderSourceArtifacts(std::map<std::string, FSharedByteBuffer> InFiles,
			std::vector<std::string> InSearchRoots = {})
			: Files(std::move(InFiles)), SearchRoots(std::move(InSearchRoots)) {}
		auto GetFiles() const -> const std::map<std::string, FSharedByteBuffer>& { return Files; }
		auto GetSearchRoots() const -> const std::vector<std::string>& { return SearchRoots; }

	private:
		static auto Adopt(std::map<std::string, FByteBuffer> InFiles) -> std::map<std::string, FSharedByteBuffer>
		{
			std::map<std::string, FSharedByteBuffer> Result;
			for (auto& [Path, Bytes] : InFiles) Result.emplace(Path, FSharedByteBuffer::Take(std::move(Bytes)));
			return Result;
		}
		const std::map<std::string, FSharedByteBuffer> Files;
		const std::vector<std::string> SearchRoots;
	};

	// Only named declarations participate. Raw entry points have no signature.
	using FShaderParameterSignatures = std::map<std::pair<std::string, EShaderFrequency>, FXxHash128>;

	// Carries source identity, entry points, variants, and cache policy into compilation.
	struct FShaderCompileOptions
	{
		explicit FShaderCompileOptions(FShaderTargetIdentity InTarget) : Target(InTarget) {}
		FShaderTargetIdentity Target;
		// Stable cache identity resolved by the caller. Leave empty to disable disk-backed shader cache reads and writes.
		std::string VirtualShaderPath;
		// Requested source-level entry points, such as `vertexMain` or `fragmentMain`.
		std::vector<std::string> EntryPoints;
		std::vector<EShaderFrequency> Frequencies;
		std::vector<FShaderMacroDefinition> Macros;
		FShaderParameterSignatures ParameterSignatures;
		std::map<std::string, FShaderStaticUniformMember> StaticUniforms;
		// Backend/compiler build identity. The compile service fills this before cache lookup.
		std::string CompilerEnvironment;
		std::shared_ptr<const FShaderSourceArtifacts> SourceArtifacts;
		bool bForceRecompile = false;
	};

	struct FShaderCodeBuilder;
	struct FShaderStageBuilder;
	class FBinaryReader;
	class FBinaryWriter;

	// A batch copy shares immutable allocations and code with every subscriber.
	class FShaderCompilerOutput
	{
	public:
		RENDERCORE_API static auto Finalize(FShaderCodeBuilder Input)
			-> std::expected<FShaderCompilerOutput, std::string>;
		RENDERCORE_API auto FinalizeMetalLibrary(FSharedByteBuffer Library) const
			-> std::expected<FShaderCompilerOutput, std::string>;
		auto GetShaderCode() const -> const FShaderCode& { return Shader; }
		RENDERCORE_API auto BindParameters(std::initializer_list<std::span<const FShaderParameterField>> Owners) const
			-> std::expected<std::vector<FShaderBindingContent::FMember>, std::string>;
		auto GetParameterMap() const -> const FShaderParameterMap& { return *Parameters; }
		auto GetOutputHash() const -> FXxHash128 { return OutputHash; }

		RENDERCORE_API auto WriteDescriptor(FBinaryWriter& Writer) const -> FShaderOperationResult;
		RENDERCORE_API static auto ReadDescriptor(FBinaryReader& Reader, FShaderStageBuilder Input, FXxHash128 CodeHash)
			-> std::expected<FShaderCompilerOutput, std::string>;
	private:
		FShaderCompilerOutput(FShaderCode Code, std::shared_ptr<const FShaderParameterMap> Map);
		FShaderCode Shader;
		std::shared_ptr<const FShaderParameterMap> Parameters;
		FXxHash128 OutputHash;
	};

	// Status and diagnostics apply to the entire ordered batch.
	struct FShaderCompilerResult
	{
		EShaderBuildStatus Status = EShaderBuildStatus::Error;
		std::vector<FShaderCompilerOutput> CompiledShaders;
		std::vector<FShaderCompilerError> Errors;

		explicit operator bool() const { return Status == EShaderBuildStatus::Ok; }
		RENDERCORE_API auto AddDiagnostics(std::string_view Messages) -> void;
		// Includes retained shared buffers; callers deduplicate shared storage separately.
		RENDERCORE_API auto GetRetainedSize() const -> uint64;
		auto AddError(std::string Message) -> void
		{ Status = EShaderBuildStatus::Error; CompiledShaders.clear(); AddDiagnostics(Message); }
		static auto Failure(std::string Message) -> FShaderCompilerResult
		{ FShaderCompilerResult Output; Output.AddError(std::move(Message)); return Output; }
	};

	struct FShaderSourceDependencyFingerprint
	{
		std::string VirtualPath;
		FXxHash128 ContentHash;

		auto operator==(const FShaderSourceDependencyFingerprint&) const
			-> bool = default;
	};

	struct FShaderSourceTreeDescription
	{
		auto operator==(const FShaderSourceTreeDescription&) const -> bool = default;
		std::string VirtualPath;
		FXxHash128 ContentHash;
		std::vector<std::string> EntryPoints;
		std::vector<EShaderFrequency> Frequencies;
		std::vector<FShaderMacroDefinition> Macros;
		// The verified tree declares every import available to the generated root.
		bool bCompleteClosure = false;
	};

	// Owns an in-memory generated root. The ShaderBuild module resolves imports,
	// compiles, reflects, and caches it without materializing authored source on disk.
	struct FGeneratedShaderCompileRequest
	{
		auto operator==(const FGeneratedShaderCompileRequest&) const -> bool = default;
		FShaderTargetIdentity Target;
		std::string VirtualPath;
		std::string Source;
		std::vector<std::string> EntryPoints;
		std::vector<EShaderFrequency> Frequencies;
		std::vector<FShaderMacroDefinition> Macros;
		FShaderParameterSignatures ParameterSignatures;
		std::map<std::string, FShaderStaticUniformMember> StaticUniforms;
		std::vector<std::string> AllowedImportVirtualPrefixes;
		std::shared_ptr<const FShaderSourceArtifacts> SourceArtifacts;
		bool bForceRecompile = false;
		// Optional caller-declared environment, verified against immutable source bytes.
		std::optional<FShaderSourceTreeDescription> ExpectedSourceTree;
		// Additional registered geometry roots join the same verified immutable closure.
		std::vector<FShaderSourceTreeDescription> AdditionalSourceTrees;
		uint64 MaximumOutputBytes = 256ull * 1024 * 1024;
	};

	// Produces value-owned compiler and reachable-source identity without
	// exposing physical cache paths to higher-level compilers.
	RENDERCORE_API auto BuildShaderSourceDependencyManifest(
		std::string_view VirtualShaderPath,
		const FShaderCompileOptions& Options,
		std::vector<FShaderSourceDependencyFingerprint>& OutDependencies) -> FShaderOperationResult;
	// Returns one stable fingerprint for the entire reachable source tree. The
	// ordinary shader dependency manifest is reused so warm calls only validate
	// persisted file metadata instead of parsing imports again.
	RENDERCORE_API auto BuildShaderSourceTreeFingerprint(
		std::string_view VirtualShaderPath,
		const FShaderCompileOptions& Options,
		FShaderSourceDependencyFingerprint& OutFingerprint) -> FShaderOperationResult;
	// Source-tree fingerprints are memoized within this generation. Explicit
	// shader reload advances it so the next request revalidates persisted state.
	RENDERCORE_API auto GetShaderReloadGeneration() -> uint64;
	RENDERCORE_API auto AdvanceShaderReloadGeneration() -> uint64;
}
#endif
