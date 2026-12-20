#pragma once

#include "CoreMinimal.h"

#include "Renderers/DirectionalShadowView.h"
#include "Renderers/MeshRenderPreparationCommon.h"
#include "Renderers/MeshPipelineDescription.h"

namespace Durin::RendererPrivate
{
	inline auto MakeShadowRasterizerState(const FRasterizerStateInitializerRHI& Source)
		-> FRasterizerStateInitializerRHI
	{
		FRasterizerStateInitializerRHI Result = Source;
		Result.PolygonMode = ERHIPolygonMode::Fill;
		const bool bPreparedBias = Result.bEnableDepthBias;
		Result.bEnableDepthBias = true;
		if (!bPreparedBias)
		{
			Result.DepthBiasConstantFactor = DirectionalShadowDepthBiasConstant;
			Result.DepthBiasSlopeFactor = DirectionalShadowDepthBiasSlope;
			Result.DepthBiasClamp = DirectionalShadowDepthBiasClamp;
		}
		return Result;
	}
}
