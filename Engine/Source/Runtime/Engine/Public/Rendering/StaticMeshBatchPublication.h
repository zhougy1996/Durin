#pragma once

#include "CoreMinimal.h"

#include "EngineAPI.h"
#include "Materials/MaterialRenderProxy.h"
#include "Materials/MaterialRenderTypes.h"
#include "Rendering/MeshGeometryRecord.h"
#include "StaticMesh/StaticMeshLODSelection.h"

namespace Durin
{
	// A submitted batch captures one geometry segment and one material.
	struct FStaticMeshBatchInputs
	{
		FMeshGeometryRecord::FRef Geometry;
		uint32 SegmentIndex = 0;
		std::shared_ptr<const FMaterial> Material;
		TRefCountPtr<const FMaterialRenderProxy> MaterialRenderProxy;
		FMaterialRenderRepresentation Parameters;
	};

	// Resolve each requested proxy once per capture, including default substitution.
	class FStaticMeshBatchCaptureContext final
	{
		// Source batches own requests and default slots own fallback for the duration of capture.
		std::unordered_map<const FMaterialRenderProxy*, const FMaterialRenderProxy*> Materials;
	public:
		ENGINE_API auto ResolveMaterial(const FMaterialRenderProxy* Proxy) -> const FMaterialRenderProxy*;
	};
}
