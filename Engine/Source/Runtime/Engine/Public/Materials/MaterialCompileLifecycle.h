#pragma once

#include "CoreMinimal.h"

#include "EngineAPI.h"

namespace Durin
{
	class DMaterialInterface;
	struct FMaterial;
	struct FMaterialResource;
	class FObjectCacheContext;

	enum class EMaterialShaderPrecompileMode : uint8
	{
		None,
		Background,
		Synchronous,
		Default = Background,
	};

#if DURIN_WITH_EDITOR
	ENGINE_API auto StartMaterialCompilerEnvironmentWarmup() -> void;

	// Editor policy for authored edits; explicit requests and loading bypass it.
	enum class EMaterialEditCompileMode : uint8
	{
		Immediate,
		Automatic,
		Manual,
	};

	ENGINE_API auto IsMaterialCompilationAcceptingRequests() -> bool;

	enum class EMaterialShaderReloadScope : uint8 { None, Changed, All };
	// Thread-safe reload notification; object discovery and requests remain GameThread-only.
	ENGINE_API auto NotifyMaterialShaderReload(EMaterialShaderReloadScope Scope) -> void;
	ENGINE_API auto RequestMaterialRecompile(
		DMaterialInterface& Material, FObjectCacheContext* Context = nullptr) -> bool;
#endif
}
