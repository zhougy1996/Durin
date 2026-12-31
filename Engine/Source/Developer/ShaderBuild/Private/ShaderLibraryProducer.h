#pragma once

#include "CoreMinimal.h"

#include "Shader/IShaderBuildModule.h"

namespace Durin
{
	class FShaderBuilder;
	class FShaderSourceArtifacts;

	auto CompileLibraryShadersForCook(
		FShaderBuilder& Builder,
		EShaderTargetPlatform TargetPlatform, EShaderTargetProfile TargetProfile, FCompiledShaderMapSink OnCompiled,
		std::shared_ptr<const FShaderSourceArtifacts> Artifacts = {},
		const std::function<bool()>& IsCancelled = {}) -> FShaderCompletion;
}
