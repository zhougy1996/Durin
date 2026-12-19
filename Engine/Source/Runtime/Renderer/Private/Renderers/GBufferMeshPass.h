#pragma once

#include "CoreMinimal.h"
#include "Renderers/MeshPassShaderBindings.h"
#include "RendererAPI.h"

namespace Durin
{
	class FRHIVertexDeclaration;
	struct FMeshDrawDescription;

	namespace RendererPrivate
	{
		RENDERER_API auto ResolveGBufferPipeline(const FMeshDrawDescription& Draw, FRHIVertexDeclaration* Declaration) -> FMeshPassShaderBindings;
	}
} // namespace Durin
