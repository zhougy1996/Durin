#pragma once

#include "CoreMinimal.h"
#include "RenderCoreAPI.h"
#include "RHIShaderParameters.h"
#include "RHIShaderBindingLayout.h"
#include "Hash/XxHash.h"

namespace Durin
{
	// Detached semantic metadata. Numeric descriptor allocation belongs to reflection.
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

	// Owns canonical fields independently of registration and C++ structure lifetimes.
	struct FShaderParameterSchema
	{
		uint32 Version = 2;
		FXxHash128 Identity{};
		std::vector<FShaderParameterField> Fields;
	};

	// Fails on invalid layout, cycles, or ambiguous qualified/emitted names.
	RENDERCORE_API auto BuildShaderParameterSchema(const FShaderParametersMetadata& Metadata)
		-> std::expected<FShaderParameterSchema, std::string>;
	RENDERCORE_API auto CanonicalizeShaderParameterSchema(FShaderParameterSchema Schema)
		-> std::expected<FShaderParameterSchema, std::string>;
}
