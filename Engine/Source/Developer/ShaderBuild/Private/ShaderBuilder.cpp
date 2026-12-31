#include "ShaderBuilder.h"
#include "Threading/ThreadEvent.h"

namespace Durin
{
	auto FShaderBuilder::GetBuildVersion() const -> uint64 { return BuildService.GetBuildVersion(); }

	auto FShaderBuilder::GetCompilerEnvironmentIdentity() const -> const std::string&
	{
		return BuildService.GetCompilerEnvironmentIdentity();
	}

	auto FShaderBuilder::GetOrCompile(const FShaderCompileOptions& Options) -> FShaderCompilerResult
	{
		FShaderCompilerResult Output;
		FThreadEvent Done;
		CompileMounted(Options, {.bInlineExecution = true}, [&](auto Value) { Output = std::move(Value); Done.Trigger(); });
		Done.Wait();
		return Output;
	}

	auto FShaderBuilder::GetOrCompileGenerated(const FGeneratedShaderCompileRequest& Request,
		FShaderBuildRequestOptions Options) -> FShaderCompilerResult
	{
		Options.bInlineExecution = true;
		FThreadEvent Done;
		FShaderCompilerResult Output;
		CompileGenerated(Request, std::move(Options), [&](auto Result) { Output = std::move(Result); Done.Trigger(); });
		Done.Wait();
		return Output;
	}
}
