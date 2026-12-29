#pragma once

#include "CoreMinimal.h"

#include "RendererAPI.h"
#include "RHIResources.h"

namespace Durin::RenderTargetLayouts
{
	// Scene Color followed by the preserved scene depth attachment.
	RENDERER_API auto MakeSceneTargets() -> FRHIRenderTargetLayout;
	RENDERER_API auto MakeGBufferTargets() -> FRHIRenderTargetLayout;
	RENDERER_API auto MakeDirectionalShadowDepth() -> FRHIRenderTargetLayout;
	RENDERER_API auto MakeScreenPassOutput(
		EPixelFormat OutputFormat,
		ERHIRenderTargetLoadAction LoadAction = ERHIRenderTargetLoadAction::Clear, uint8 Samples = 1)
		-> FRHIRenderTargetLayout;
	RENDERER_API auto MakeGraphHybridSceneBootstrap() -> FRHIRenderTargetLayout;
	RENDERER_API auto MakeGraphHybridDeferredOutput(bool bSampleDepthAttachment = false) -> FRHIRenderTargetLayout;
	RENDERER_API auto MakeGraphSceneColorDepthLoad() -> FRHIRenderTargetLayout;
	RENDERER_API auto MakeGraphSingleLayerWater() -> FRHIRenderTargetLayout;
	RENDERER_API auto MakeGraphSingleLayerWaterDepth() -> FRHIRenderTargetLayout;
	RENDERER_API auto MakeEditorAssistanceOutput(EPixelFormat OutputFormat = EPixelFormat::SRGBA8_UNORM)
		-> FRHIRenderTargetLayout;
} // namespace Durin::RenderTargetLayouts
