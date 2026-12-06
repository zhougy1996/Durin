#pragma once

#include "CoreMinimal.h"

#include "Shader/ShaderCookedLibrary.h"

namespace Durin
{
	class FShaderBuilder;

	auto ProduceCookedShaderLibrary(
		FShaderBuilder& Builder,
		EShaderTargetPlatform TargetPlatform,
		EShaderTargetProfile TargetProfile,
		FByteBuffer& OutBytes,
		std::shared_ptr<const FShaderSourceArtifacts> Artifacts = {},
		const std::function<bool()>& IsCancelled = {},
		const FMaterialShaderCodeTable& MaterialCode = {}) -> FShaderCompletion;
}
