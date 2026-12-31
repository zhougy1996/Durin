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
		uint32 ValueSize = 0; // Zero for resource descriptors.
		bool bOptional = false;
		FShaderStaticUniformMember StaticUniform;
		EShaderResourceShape ResourceShape = EShaderResourceShape::Unknown;
		uint32 ConstantBufferSize = 0;
		uint64 ConstantLayoutHash = 0;
		auto MatchesLayout(const FShaderDescriptor& Descriptor) const -> bool;
		auto operator==(const FShaderParameterField&) const -> bool = default;
	};

	// Registered once. The traversal indexes canonical fields in target offset order.
	struct FRegisteredShaderParameters
	{
		struct FHostMember
		{
			uint32 Offset;
			uint32 MemberIndex;
		};
		FXxHash128 Identity;
		std::vector<FShaderParameterField> Fields;
		std::vector<FHostMember> Traversal;
	};

}
