#pragma once

#include "CoreMinimal.h"
#include "RenderCoreAPI.h"
#include "Shader/ShaderParameterMetadata.h"
#include "RHIShaderBindingLayout.h"
#include "Hash/XxHash.h"

namespace Durin
{
	// Binding contract shared by registered fields and generated material resources.
	struct FShaderParameterField
	{
		std::string ShaderName;
		EShaderParameterType Type = EShaderParameterType::UniformBuffer;
		uint32 ArraySize = 1;
		uint32 HostOffset = 0; // Target-local. Generated material fields have no host storage.
		bool bOptional = false;
		FShaderStaticUniformMember StaticUniform;
		EShaderResourceShape ResourceShape = EShaderResourceShape::Unknown;
		uint32 ConstantBufferSize = 0;
		uint64 ConstantLayoutHash = 0;
		auto MatchesDescriptor(const FShaderDescriptor& Descriptor) const -> bool;
	};

	// Fields are ranked by emitted name. Host offsets do not contribute to identity.
	struct FRegisteredShaderParameters
	{
		FXxHash128 Identity;
		std::vector<FShaderParameterField> Fields;
	};

}
