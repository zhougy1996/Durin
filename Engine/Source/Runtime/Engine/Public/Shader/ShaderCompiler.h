#pragma once

#include "CoreMinimal.h"

#if DURIN_WITH_EDITOR
#include "EngineAPI.h"
#include "Shader/ShaderDiagnostics.h"

namespace Durin
{
	class FShaderMapBase;
	class FShaderType;
	struct FShaderTargetIdentity;

	// Blocking startup and tool compilation. The render thread cannot wait for shader jobs.
	ENGINE_API auto CompileShaderMapSync(FShaderMapBase& Map, std::span<const FShaderType* const> Types,
		const FShaderTargetIdentity& Target) -> FShaderCompletion;
}
#endif
