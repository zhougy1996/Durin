#pragma once

#include "CoreMinimal.h"
#include "RHIFwd.h"
#include "RHIShaderBindingLayout.h"
#include "ShaderCore.h"
#include "ShaderFormatAPI.h"

namespace Durin
{
	struct FShaderStageBuilder : FShaderMetadata
	{
		FShaderTargetIdentity Target;
		EShaderCodeFormat CodeFormat = EShaderCodeFormat::Spirv15;
		FSharedByteBuffer Code;
	};

	// Transient producer input. Each name corresponds to one physical descriptor.
	struct FShaderCodeBuilder : FShaderStageBuilder
	{
		std::vector<std::string> ParameterNames;
	};
}

namespace Durin::ShaderFormat
{
	inline constexpr uint32 ShaderMetadataVersion = 1;
	inline constexpr uint64 MaximumMetadataBytes = 4096;
	// Finalize only after code generation, relocation and target translation.
	SHADERFORMAT_API auto ConstantLayoutHash(uint32 Size, std::span<const FShaderConstantMember> Members) -> uint64;
	SHADERFORMAT_API auto FinalizeShaderCode(FShaderStageBuilder Input) -> std::expected<FShaderCode, std::string>;
#if DURIN_WITH_EDITOR
	SHADERFORMAT_API auto FinalizeMetalLibrary(const FShaderCode& Source, FSharedByteBuffer Code)
		-> std::expected<FShaderCode, std::string>;
	SHADERFORMAT_API auto DecodeShaderCode(FShaderStageBuilder Input, FXxHash128 CodeHash, FXxHash128 Identity)
		-> std::expected<FShaderCode, std::string>;
#endif
	SHADERFORMAT_API auto DecodeShaderMetadata(FShaderStageBuilder Input, FXxHash128 CodeHash, FXxHash128 Identity)
		-> std::expected<FShaderCode, std::string>;
	// The archive has already verified the bytecode digest.
	SHADERFORMAT_API auto ResolveSharedShaderCode(const FShaderCode& Stage, FSharedByteBuffer Code) -> FShaderCode;
}
