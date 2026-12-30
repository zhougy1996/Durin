#pragma once

#include "CoreMinimal.h"

#include "Shader/IShaderBuildModule.h"
#include "ShaderSourceResolver.h"
#include "ShaderBuildSession.h"

namespace Durin
{
	// Module-owned compiler/cache state. Close drains all admitted work.
	class FShaderBuilder
	{
	public:
		explicit FShaderBuilder(std::shared_ptr<DerivedData::ICacheBackend> Cache = {});

		~FShaderBuilder();

		auto GetBuildVersion() const -> uint64;

		auto GetCompilerEnvironmentIdentity() const -> const std::string&;

		auto Sources() -> FShaderSourceResolver& { return SourceResolver; }
		auto StartSourceTreeWarmup(std::string_view Path, FShaderCompileOptions Options) -> void;

		auto GetOrCompile(std::string_view VirtualShaderPath, const FShaderCompileOptions& Options) -> FShaderCompilerResult;
		auto CompileMounted(std::string_view VirtualShaderPath, const FShaderCompileOptions& CompileOptions,
			FShaderBuildRequestOptions Options, FShaderBuildCompletion Completion)
			-> FShaderBuildHandle;

		auto GetOrCompileGenerated(const FGeneratedShaderCompileRequest& Request)
			-> FShaderCompilerResult;
		auto CompileGenerated(FGeneratedShaderCompileRequest Request, FShaderBuildRequestOptions Options,
			FShaderBuildCompletion Completion) -> FShaderBuildHandle;
		auto Close() -> void;

	private:
		enum class ESourceKind { Mounted, Generated };
		struct FPreparedShaderBuild
		{
			FShaderCompileOptions Options;
			FShaderSessionRequest Request;
		};
		auto PrepareBuild(const std::shared_ptr<const FGeneratedShaderCompileRequest>& Request, ESourceKind Kind)
			-> std::expected<FPreparedShaderBuild, std::string>;
		auto CompileRequest(FGeneratedShaderCompileRequest Request, FShaderBuildRequestOptions Options,
			FShaderBuildCompletion Completion, ESourceKind SourceKind) -> FShaderBuildHandle;
		struct FAsyncState;
		std::shared_ptr<FAsyncState> Async;
		auto InitializeAsync() -> void;

		FShaderBuildService BuildService;
		FShaderSourceResolver SourceResolver;
	};
}
