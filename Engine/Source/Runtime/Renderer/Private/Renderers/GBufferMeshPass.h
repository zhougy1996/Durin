#pragma once

#include "CoreMinimal.h"
#include "Renderers/MeshPassShaderBindings.h"
#include "RendererAPI.h"

namespace Durin
{
	class FRHIVertexDeclaration;
	struct FMaterialPlanningPassIdentity;
	struct FMeshDrawDescription;
	struct FRenderResourceGeneration;

	namespace RendererPrivate
	{


		RENDERER_API auto IsGBufferLayoutSupported(const FMaterialPlanningPassIdentity& Material, bool bModelData) -> bool;
		RENDERER_API auto ResolveGBufferPipeline(const FMeshDrawDescription& Draw, FRHIVertexDeclaration* Declaration,
			bool bModelData, const FRenderResourceGeneration& Generation) -> FMeshPassShaderBindings;
	}
} // namespace Durin
