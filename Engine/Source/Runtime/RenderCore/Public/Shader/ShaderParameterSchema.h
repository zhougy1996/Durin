#pragma once

#include "CoreMinimal.h"
#include "RenderCoreAPI.h"
#include "RHIShaderParameters.h"
#include "RHIShaderBindingLayout.h"
#include "Hash/XxHash.h"

namespace Durin
{
	// Semantic leaf shared by registered layouts and material declaration composition.
	struct FShaderParameterField
	{
		std::string QualifiedName;
		std::string ShaderName;
		EShaderParameterMemberKind Kind = EShaderParameterMemberKind::Resource;
		EShaderParameterType Type = EShaderParameterType::UniformBuffer;
		uint32 ArraySize = 1;
		uint32 ValueSize = 0;
		bool bOptional = false;
		std::string ShaderType;
		std::string OwnerName;
		EShaderParameterBindingScope Scope = EShaderParameterBindingScope::Draw;
		FShaderStaticUniformMember StaticUniform;
		EShaderResourceShape ResourceShape = EShaderResourceShape::Unknown;
		uint32 ConstantBufferSize = 0;
		std::vector<FShaderConstantMember> ConstantMembers;
		auto MatchesLayout(const FShaderDescriptor& Descriptor) const -> bool;
		auto operator==(const FShaderParameterField&) const -> bool = default;
	};

	using FResolveShaderStaticUniform = bool (*)(FShaderParameterField&);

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
