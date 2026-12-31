#pragma once

#include "DerivedDataBuildExecutionPrivate.h"
#include "ShaderBuildSession.h"
#include "ShaderSharedOutput.h"
#include "Shader/ShaderCompiledOutput.h"

namespace Durin::Testing
{
	inline auto WriteShaderOutput(const FShaderCompileOptions& Options, const FShaderCompilerResult& Product) -> DerivedData::FBuildOutput
	{
		using namespace DerivedData;
		FRequestOwner Owner;
		const auto Descriptor = GetShaderBuildDescriptor();
		const auto Definition = FBuildDefinitionBuilder(Descriptor.Name).Build().value();
		const auto Action = FBuildActionBuilder(Definition, Descriptor).Build().value();
		FBuildOutputBuilder Builder(Descriptor.OutputType, Descriptor.OutputSchema,
			{.MaximumTotalBytes = ShaderCompiledOutput::MaximumValueBytes});
		auto Context = DerivedData::Private::FBuildExecutionAccess::MakeContext(Action, {}, Builder, Owner);
		ShaderSharedOutput::Write(Context, Options, Product);
		return std::move(Builder).Build().value();
	}
}
