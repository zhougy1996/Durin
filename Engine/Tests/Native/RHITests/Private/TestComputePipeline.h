#pragma once

#include "../../TestShaderCode.h"
#include "RHIResources.h"

namespace Durin
{
	// The initializer borrows the shader for the lifetime of the request input.
	struct FTestComputePipeline
	{
		explicit FTestComputePipeline(uint64 Id = 0)
			: Shader(MakeRefCount<FRHIShader>(Testing::MakeTestShaderCode(EShaderFrequency::Compute, {Id, 0}))) {}
		FShaderRHIRef Shader;
		FComputePipelineStateInitializer Initializer{.ComputeShader = Shader};
	};
}
