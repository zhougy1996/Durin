#pragma once

#include "Shader/ShaderCookedLibrary.h"

namespace Durin { class FMemoryReader; class FMemoryWriter; }

namespace Durin::ShaderCompiledOutput
{
#if DURIN_WITH_EDITOR
	auto EncodeMetadata(const FShaderTargetIdentity& Target, std::span<const FShaderCode> Resources,
		FMemoryWriter& Writer) -> FShaderOperationResult;
#endif
	auto DecodeMetadata(FMemoryReader& Reader, const FShaderTargetIdentity& Target,
		std::vector<FShaderCode>& OutStages, uint32 MaxDescriptors) -> FShaderOperationResult;
}
