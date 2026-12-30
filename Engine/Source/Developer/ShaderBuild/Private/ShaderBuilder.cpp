#include "ShaderBuilder.h"

namespace Durin
{
	FShaderBuilder::FShaderBuilder(std::shared_ptr<DerivedData::ICacheBackend> Cache)
		: BuildService(std::move(Cache)), SourceResolver(BuildService.GetCompilerEnvironmentIdentity())
	{
		InitializeAsync();
	}

	FShaderBuilder::~FShaderBuilder()
	{
		Close();
	}

	auto FShaderBuilder::GetBuildVersion() const -> uint64 { return BuildService.GetBuildVersion(); }

	auto FShaderBuilder::GetCompilerEnvironmentIdentity() const -> const std::string&
	{
		return BuildService.GetCompilerEnvironmentIdentity();
	}
}
