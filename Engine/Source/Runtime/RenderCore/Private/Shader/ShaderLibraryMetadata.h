#pragma once

#include "Shader/ShaderCookedLibrary.h"

namespace Durin::ShaderCompiledOutput
{
#if DURIN_WITH_EDITOR
	auto EncodeMetadata(const FShaderTargetIdentity& Target, std::span<const FShaderCode> Resources,
		FByteBuffer& OutBytes) -> FShaderOperationResult;
#endif
	auto DecodeMetadata(FByteView Bytes, const FShaderTargetIdentity& Target,
		std::vector<FShaderCode>& OutStages) -> FShaderOperationResult;
}
