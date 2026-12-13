#pragma once

#include "CoreMinimal.h"

#include "EngineAPI.h"
#include "Materials/MaterialRenderProxy.h"

namespace Durin
{
	class DMaterialInterface;

	ENGINE_API auto GetDefaultMaterial() -> DMaterialInterface*;
	inline constexpr std::string_view DefaultMaterialPackagePath =
		"/Engine/Materials/DefaultMaterial";
	inline constexpr std::string_view DefaultMaterialObjectPath =
		"/Engine/Materials/DefaultMaterial.DefaultMaterial";

	// Engine-owned lifetime boundary for the authored default material. The
	// neutral fallback is prepared at startup; an empty fallback proxy means initialization
	// failed or shutdown has begun and callers must select ErrorMaterial.
	ENGINE_API auto InitializeDefaultMaterialService() -> bool;
	ENGINE_API auto ShutdownDefaultMaterialService() -> void;
	ENGINE_API auto GetDefaultMaterialRenderProxy() -> FMaterialRenderProxyRef;
	ENGINE_API auto QueryMeshMaterial_RenderThread(const FMaterialRenderProxyRef& Proxy) -> const FMaterialRenderData&;
	ENGINE_API auto GetFallbackMaterialRenderProxy_RenderThread(const FMaterialRenderProxy* Current) -> FMaterialRenderProxy*;
	ENGINE_API auto IsDefaultMaterialServiceAvailable() -> bool;
}
