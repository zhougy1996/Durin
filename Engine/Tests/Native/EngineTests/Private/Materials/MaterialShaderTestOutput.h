#pragma once

#include "Materials/MaterialShaderMap.h"

namespace Durin::Testing
{
	inline auto StageCodeHashes(const FMaterialShaderMap& Map) -> std::vector<FXxHash128>
	{
		std::vector<FXxHash128> Result;
		for (const auto& Shader : Map.CompiledShaders) Result.push_back(Shader.Stage.GetCodeHash());
		return Result;
	}
}
