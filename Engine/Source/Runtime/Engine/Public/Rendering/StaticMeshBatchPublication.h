#pragma once

#include "CoreMinimal.h"

#include "EngineAPI.h"
#include "Materials/MaterialRenderProxy.h"

namespace Durin
{
	// Deformation can flip the front face or prevent a single cull direction.
	struct FMeshDeformationRasterState
	{
		bool bReverseCulling = false;
		bool bOrientationChanging = false;
		bool operator==(const FMeshDeformationRasterState&) const = default;
	};

	// Resolve each requested proxy once per capture, including default substitution.
	class FStaticMeshBatchCaptureContext final
	{
		// Requests and fallback are stable for the duration of synchronous capture.
		std::unordered_map<const FMaterialRenderProxy*, const FMaterialRenderProxy*> Materials;
	public:
		ENGINE_API auto ResolveMaterial(const FMaterialRenderProxy* Proxy) -> const FMaterialRenderProxy*;
	};
}
