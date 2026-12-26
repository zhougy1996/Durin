#pragma once

#include "RHIResources.h"
#include "ShaderCore.h"

namespace Durin::Testing
{
	// CPU-only shaders used by recording and scheduling tests never enter a native backend.
	inline auto MakeTestShaderCode(EShaderFrequency Frequency, FXxHash128 Hash,
		FShaderTargetIdentity Target = VulkanShaderTarget) -> FRHIShaderCreateDesc
	{
		auto Code = std::make_shared<FShaderCode>();
		Code->Frequency = Frequency;
		Code->CodeHash = Hash;
		Code->ShaderIdentity = Hash;
		Code->Target = Target;
		Code->CodeFormat = Target.OutputFormat;
		Code->BinaryEntryPoint = "main";
		if (Frequency == EShaderFrequency::Compute) Code->ComputeThreadGroupSize = {1, 1, 1};
		return FRHIShaderCreateDesc{std::move(Code)};
	}
}
