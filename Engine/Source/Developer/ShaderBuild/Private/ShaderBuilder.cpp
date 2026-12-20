#include "ShaderBuilder.h"

namespace Durin
{
	FShaderBuilder::FShaderBuilder()
		: FShaderBuilder(std::make_shared<FShaderBuildService>()) {}

	FShaderBuilder::FShaderBuilder(std::shared_ptr<FShaderBuildService> InService)
		: BuildService(std::move(InService)), CompilerEnvironmentIdentity(BuildService->GetCompilerEnvironmentIdentity())
	{
		InitializeAsync();
	}

	FShaderBuilder::~FShaderBuilder()
	{
		Close();
		FileFingerprintCache.Clear();
	}

	auto FShaderBuilder::GetBuildVersion() const -> uint64 { return BuildService->GetBuildVersion(); }

	auto FShaderBuilder::GetCompilerEnvironmentIdentity() const -> const std::string&
	{
		return CompilerEnvironmentIdentity;
	}
}
