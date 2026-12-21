#pragma once

#include "RHIResources.h"

namespace Durin
{
	// The initializer borrows the shader for the lifetime of the request input.
	struct FTestComputePipeline
	{
		FShaderRHIRef Shader = MakeRefCount<FRHIShader>(FRHIShaderDesc(EShaderFrequency::Compute, {}));
		FComputePipelineStateInitializer Initializer{.ComputeShader = Shader};
	};
}
