#pragma once

#include "Shader/ShaderCookedLibrary.h"

namespace Durin::ShaderCompiledOutput
{
#if DURIN_WITH_EDITOR
	auto EncodeMetadata(const FShaderTargetIdentity& Target, std::span<const FShaderRuntimeRequestMember> Members,
		const FShaderCompilerResult& Output, FByteBuffer& OutBytes) -> FShaderOperationResult;
#endif
	auto DecodeMetadata(FByteView Bytes, const FShaderTargetIdentity& Target,
		std::span<const FShaderRuntimeRequestMember> Members, std::vector<FShaderCode>& OutStages) -> FShaderOperationResult;
}
