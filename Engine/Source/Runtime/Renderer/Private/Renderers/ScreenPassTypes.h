#pragma once

#include "CoreMinimal.h"

#include "RHIResources.h"
#include "Shader/GlobalShader.h"

namespace Durin
{
	class FPostProcessVertexShader;
}

namespace Durin::RendererPrivate
{
	template<typename PixelShaderType>
	struct TPreparedFullscreenPass
	{
		TShaderMapRef<FPostProcessVertexShader> VertexShader;
		TShaderMapRef<PixelShaderType> FragmentShader;
		// The initializer stores raw shader and vertex declaration pointers.
		FVertexDeclarationRHIRef VertexDeclaration;
		FGraphicsPipelineStateInitializer Pipeline;
	};
}
