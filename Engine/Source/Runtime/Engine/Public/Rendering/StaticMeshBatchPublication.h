#pragma once

#include "CoreMinimal.h"

#include "EngineAPI.h"
#include "Materials/MaterialRenderProxy.h"
#include "Materials/MaterialRenderTypes.h"
#include "Rendering/MeshGeometryRecord.h"
#include "StaticMesh/StaticMeshLODSelection.h"

namespace Durin
{
	// Deformation can flip the front face or prevent a single cull direction.
	struct FMeshDeformationRasterState
	{
		bool bReverseCulling = false;
		bool bOrientationChanging = false;
		bool operator==(const FMeshDeformationRasterState&) const = default;
	};

	// A submitted batch captures one geometry segment and one material.
	struct FStaticMeshBatchInputs
	{
		FMeshGeometryRecord::FRef Geometry;
		uint32 SegmentIndex = 0;
		std::shared_ptr<const FMaterial> Material;
		const FMaterialRenderProxy* MaterialRenderProxy = nullptr;
		FMaterialRenderRepresentation Parameters;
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
