#pragma once

#include "CoreMinimal.h"
#include "BuildServiceBackendPrivate.h"
#include "CacheDispatchPrivate.h"
#include "ShaderBuildAPI.h"
#include "DerivedDataBuildSession.h"

#include "ShaderCompileUtilities.h"

namespace Durin
{
	namespace ShaderBuildPrivate
	{
		enum class EModuleCacheReset;
		struct FShaderCompilerState;
		auto MakeShaderCompilerState(std::function<void(std::string_view)> BeforeGeneratedCompile = {})
			-> std::shared_ptr<FShaderCompilerState>;
		// Call after draining builds that borrow this state.
		auto ResetShaderCompilerForTests(FShaderCompilerState& Compiler, EModuleCacheReset Modules) -> void;
	}
	inline constexpr uint32 ShaderCompileBuildFunctionVersion = 5;
	inline constexpr uint32 ShaderCompileConstantsSchemaVersion = 3;
	inline constexpr uint32 ShaderCompileOutputSchemaVersion = 8;
	SHADERBUILD_API auto GetShaderBuildDescriptor() -> DerivedData::FBuildFunctionDescriptor;
	using FShaderArtifactResolver = std::function<std::expected<std::shared_ptr<const FShaderSourceArtifacts>, std::string>()>;
	// Request data lives in constants/request input, never in the registered function.
	struct FShaderSessionRequest
	{
		DerivedData::FBuildDefinition Definition;
		std::shared_ptr<const DerivedData::IBuildInputResolver> Resolver;
	};
	// Validated recipe; definition encoding and resolver allocation are leader-only.
	struct FShaderSessionRecipe
	{
		FShaderVariantKey Variant;
		uint64 BuilderVersion = 0;
		std::vector<std::string> Roots;
		std::vector<FShaderPortableDependency> Dependencies;
		bool Generated = false;
		FShaderArtifactResolver Resolve;
	};
	SHADERBUILD_API auto PrepareShaderSessionRecipe(const FShaderCompileOptions& NormalizedOptions,
		const FShaderVariantKey& Variant, uint64 BuilderVersion, std::vector<FShaderPortableDependency> Dependencies,
		bool Generated, FShaderArtifactResolver Resolve) -> std::expected<FShaderSessionRecipe, std::string>;
	SHADERBUILD_API auto MakeShaderSessionRequest(const FShaderCompileOptions& NormalizedOptions,
		FShaderSessionRecipe Recipe, std::optional<std::string> GeneratedSource) -> std::expected<FShaderSessionRequest, std::string>;
	SHADERBUILD_API auto MakeShaderSessionRequest(const FShaderCompileOptions& Options,
		const FShaderVariantKey& Variant, uint64 BuilderVersion, std::vector<FShaderPortableDependency> Dependencies,
		std::optional<std::string> GeneratedSource, FShaderArtifactResolver Resolve)
		-> std::expected<FShaderSessionRequest, std::string>;
	// Adapts shader requests to DDC sessions with a supplied compiler state.
	class SHADERBUILD_API FShaderBuildService
	{
	public:
		explicit FShaderBuildService(std::function<void(std::string_view)> BeforeGeneratedCompile = {}, DerivedData::Private::FBuildBackendOptions Options = {});
		FShaderBuildService(std::shared_ptr<ShaderBuildPrivate::FShaderCompilerState> Compiler, DerivedData::Private::FBuildBackendOptions Options);
		~FShaderBuildService();
		auto GetBuildVersion() const -> uint64;
		auto GetCompilerEnvironmentIdentity() const -> const std::string&;
		auto GetProducerMicroseconds() const -> uint64;
		auto GetCacheMicroseconds() const -> uint64;
		auto Execute(FShaderSessionRequest Request, DerivedData::FBuildPolicy Policy = {})
			-> DerivedData::FBuildCompleteParams;
		auto Submit(FShaderSessionRequest Request, DerivedData::IRequestOwner& Owner, DerivedData::FBuildCompletionCallback Completion, DerivedData::FBuildPolicy Policy = {}) -> void;
		// Stops new submissions. Callers drain admitted requests through their owners.
		auto Close() -> void;

	private:
		struct FState;
		std::unique_ptr<FState> State;
	};
}
