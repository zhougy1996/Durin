#pragma once

#if DURIN_WITH_EDITOR
#include "CoreMinimal.h"

#include "Shader/ShaderDiagnostics.h"

#include "RHIDefinitions.h"
#include "RHIShaderBindingLayout.h"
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

	// Carries source identity, entry points, variants, and cache policy into compilation.
	struct FShaderCompileOptions
	{
		explicit FShaderCompileOptions(FShaderTargetIdentity InTarget) : Target(InTarget) {}
		FShaderTargetIdentity Target;
		// Mounted compilation reads its source path here. An empty path disables disk-backed caching for other inputs.
		std::string VirtualShaderPath;
		// Requested source-level entry points, such as `vertexMain` or `fragmentMain`.
		std::vector<std::string> EntryPoints;
		std::vector<EShaderFrequency> Frequencies;
		std::vector<FShaderMacroDefinition> Macros;
		std::map<std::string, FShaderStaticUniformMember> StaticUniforms;
		// Backend/compiler build identity. The compile service fills this before cache lookup.
		std::string CompilerEnvironment;
		std::shared_ptr<const FShaderSourceArtifacts> SourceArtifacts;
		bool bForceRecompile = false;
	};

	struct FShaderCodeBuilder;
	class FMemoryReader;
	class FMemoryWriter;

	// Only the resource allocation path projects a physical view into a compiler class.
	constexpr auto GetShaderResourceClass(ERHIBindingType Binding) -> EShaderParameterClass
	{
		switch (Binding)
		{
		case ERHIBindingType::UniformBuffer: return EShaderParameterClass::UniformBuffer;
		case ERHIBindingType::Sampler: return EShaderParameterClass::Sampler;
		case ERHIBindingType::Texture:
		case ERHIBindingType::BufferSRV:
		case ERHIBindingType::TexelBufferSRV: return EShaderParameterClass::SRV;
		case ERHIBindingType::StorageImage:
		case ERHIBindingType::BufferUAV:
		case ERHIBindingType::TexelBufferUAV: return EShaderParameterClass::UAV;
		}
		std::unreachable();
	}

	// A batch copy shares immutable allocations and code with every subscriber.
	class FShaderCompilerOutput
	{
	public:
		RENDERCORE_API static auto Finalize(FShaderCodeBuilder Input)
			-> std::expected<FShaderCompilerOutput, std::string>;
		RENDERCORE_API auto FinalizeMetalLibrary(FSharedByteBuffer Library) const
			-> std::expected<FShaderCompilerOutput, std::string>;
		auto GetShaderCode() const -> const FShaderCode& { return Shader; }
		RENDERCORE_API auto GetDescriptor(const FParameterAllocation& Allocation) const -> const FShaderDescriptor&;
		auto GetParameterMap() const -> const FShaderParameterMap& { return *Parameters; }
		auto GetOutputHash() const -> FXxHash128 { return OutputHash; }

		RENDERCORE_API auto WriteDescriptor(FMemoryWriter& Writer) const -> FShaderOperationResult;
		RENDERCORE_API static auto ReadDescriptor(FMemoryReader& Reader, FShaderCodeBuilder Input, FXxHash128 CodeHash)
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
		FShaderTargetIdentity Target;
		std::string VirtualPath;
		std::string Source;
		std::vector<std::string> EntryPoints;
		std::vector<EShaderFrequency> Frequencies;
		std::vector<FShaderMacroDefinition> Macros;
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

	// Explicit reload advances the generation observed by shader consumers.
	RENDERCORE_API auto GetShaderReloadGeneration() -> uint64;
	RENDERCORE_API auto AdvanceShaderReloadGeneration() -> uint64;
}
#endif
