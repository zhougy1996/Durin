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
		ERHIBindingType Type = ERHIBindingType::UniformBuffer;
		uint32 ArraySize = 1;
		uint32 ValueSize = 0;
		bool bOptional = false;
		std::string ShaderType;
		std::string OwnerName;
		EShaderParameterBindingScope Scope = EShaderParameterBindingScope::Draw;
		uint32 ProviderIndex = 0;
		FShaderStaticUniformMember StaticUniform;
		EShaderResourceShape ResourceShape = EShaderResourceShape::Unknown;
		uint32 ConstantBufferSize = 0;
		std::vector<FShaderConstantMember> ConstantMembers;
		auto operator==(const FShaderParameterField&) const -> bool = default;
	};

	using FResolveShaderStaticUniform = bool (*)(FShaderParameterField&);

	// Registered once. The traversal indexes canonical fields in target offset order.
	struct FRegisteredShaderParameters
	{
		struct FHostMember
		{
			uint32 Offset;
			EShaderParameterType Type;
			uint32 MemberIndex;
		};
		FXxHash128 Identity;
		std::vector<FShaderParameterField> Fields;
		std::vector<FHostMember> Traversal;
	};

	// Validate the canonical path order and hash shader semantics, excluding host storage.
	RENDERCORE_API auto ComputeShaderParameterSignature(std::span<const FShaderParameterField> Fields)
		-> std::expected<FXxHash128, std::string>;
}
