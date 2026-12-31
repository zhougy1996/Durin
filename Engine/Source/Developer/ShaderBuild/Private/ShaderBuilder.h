#pragma once

#include "CoreMinimal.h"

#include "Shader/IShaderBuildModule.h"
#include "ShaderSourceResolver.h"
#include "ShaderBuildSession.h"
#include "Tasks/Task.h"

namespace Durin
{
	// The host ends submission before destruction. Accepted work drains here.
	class FShaderBuilder
	{
	public:
		explicit FShaderBuilder(std::shared_ptr<DerivedData::ICacheBackend> Cache = {});

		~FShaderBuilder();

		auto GetBuildVersion() const -> uint64;

		auto GetCompilerEnvironmentIdentity() const -> const std::string&;

		auto Sources() -> FShaderSourceResolver& { return SourceResolver; }
		auto StartSourceTreeWarmup(std::string_view Path, FShaderCompileOptions Options) -> void;

		auto GetOrCompile(const FShaderCompileOptions& Options) -> FShaderCompilerResult;
		auto CompileMounted(const FShaderCompileOptions& CompileOptions,
			FShaderBuildRequestOptions Options, FShaderBuildCompletion Completion)
			-> void;

		auto GetOrCompileGenerated(const FGeneratedShaderCompileRequest& Request,
			FShaderBuildRequestOptions Options = {})
			-> FShaderCompilerResult;
		auto CompileGenerated(FGeneratedShaderCompileRequest Request, FShaderBuildRequestOptions Options,
			FShaderBuildCompletion Completion) -> void;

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
			FShaderBuildCompletion Completion, ESourceKind SourceKind) -> void;
		struct FAsyncState;
		std::unique_ptr<FAsyncState> Async;

		FShaderBuildService BuildService;
		FShaderSourceResolver SourceResolver;
		Tasks::FTask SourceWarmup;
	};
}
