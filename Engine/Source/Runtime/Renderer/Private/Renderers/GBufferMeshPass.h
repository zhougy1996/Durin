#pragma once

#include "CoreMinimal.h"
#include "RendererAPI.h"

namespace Durin
{
	class FRHIVertexDeclaration;
	struct FMaterialPlanningPassIdentity;
	struct FMeshDrawDescription;
	struct FRenderResourceGeneration;

	namespace RendererPrivate
	{
		struct FMeshPassPipeline;

		RENDERER_API auto IsGBufferLayoutSupported(const FMaterialPlanningPassIdentity& Material, bool bModelData) -> bool;
		RENDERER_API auto ResolveGBufferPipeline(const FMeshDrawDescription& Draw, FRHIVertexDeclaration* Declaration,
			bool bModelData, const FRenderResourceGeneration& Generation) -> std::shared_ptr<const FMeshPassPipeline>;
	}
} // namespace Durin
