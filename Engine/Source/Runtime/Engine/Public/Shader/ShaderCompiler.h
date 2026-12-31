#pragma once

#include "CoreMinimal.h"

#include "EngineAPI.h"
#if DURIN_WITH_EDITOR
#include "Shader/ShaderDiagnostics.h"
#endif

namespace Durin
{
	// Startup joins global jobs. Render-thread reloads leave the published map available.
	ENGINE_API void CompileGlobalShaderMap();

#if DURIN_WITH_EDITOR
	class FShaderMapBase;
	class FShaderType;
	struct FShaderTargetIdentity;

	// Blocking startup and tool compilation. The render thread cannot wait for shader jobs.
	ENGINE_API auto CompileShaderMapSync(FShaderMapBase& Map, std::span<const FShaderType* const> Types,
		const FShaderTargetIdentity& Target) -> FShaderCompletion;
#endif
}
