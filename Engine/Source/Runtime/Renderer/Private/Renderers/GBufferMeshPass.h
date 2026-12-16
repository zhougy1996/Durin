#pragma once

#include "CoreMinimal.h"
#include "Renderers/MeshPassShaderBindings.h"
#include "RendererAPI.h"

namespace Durin
{
	class FRHIVertexDeclaration;
	struct FMaterialStaticProperties;
	struct FMeshDrawDescription;

	namespace RendererPrivate
	{


		RENDERER_API auto IsGBufferLayoutSupported(const FMaterialStaticProperties& Material, bool bModelData) -> bool;
		RENDERER_API auto ResolveGBufferPipeline(const FMeshDrawDescription& Draw, FRHIVertexDeclaration* Declaration,
			bool bModelData) -> FMeshPassShaderBindings;
	}
} // namespace Durin
