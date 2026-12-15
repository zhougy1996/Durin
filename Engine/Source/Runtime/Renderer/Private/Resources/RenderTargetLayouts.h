#pragma once

#include "CoreMinimal.h"

#include "RendererAPI.h"
#include "RHIResources.h"

namespace Durin::RenderTargetLayouts
{
	// Scene Color followed by the preserved scene depth attachment.
	RENDERER_API auto MakeSceneTargets() -> FRHIRenderTargetLayout;
	// Four stored color attachments plus D32 depth for the qualified opaque and
	// masked geometry transport.
	RENDERER_API auto MakeGBufferTargets(bool bModelData = false) -> FRHIRenderTargetLayout;
	RENDERER_API auto MakeDirectionalShadowDepth() -> FRHIRenderTargetLayout;
	RENDERER_API auto MakeScenePostProcessOutput(
		EPixelFormat OutputFormat = EPixelFormat::SRGBA8_UNORM,
		ERHIRenderTargetLoadAction LoadAction = ERHIRenderTargetLoadAction::Clear)
		-> FRHIRenderTargetLayout;
	// One cleared R8_UNORM contact-visibility target.
	RENDERER_API auto MakeContactVisibilityOutput() -> FRHIRenderTargetLayout;
	RENDERER_API auto MakeVolumetricCloudShadowOutput() -> FRHIRenderTargetLayout;
	// Cloud radiance/transmittance target and linear ping-pong scene composite.
	RENDERER_API auto MakeVolumetricCloudOutput() -> FRHIRenderTargetLayout;
	RENDERER_API auto MakeVolumetricCloudComposite() -> FRHIRenderTargetLayout;
	// One on-demand RGBA16_FLOAT target used only by GBuffer diagnostics.
	RENDERER_API auto MakeGBufferDebugOutput() -> FRHIRenderTargetLayout;
	RENDERER_API auto MakeDeferredDirectionalOutput() -> FRHIRenderTargetLayout;
	// One cleared R8_UNORM raw visibility target.
	RENDERER_API auto MakeGroundTruthAmbientOcclusionOutput()
		-> FRHIRenderTargetLayout;
	RENDERER_API auto MakeGraphHybridSceneBootstrap() -> FRHIRenderTargetLayout;
	RENDERER_API auto MakeGraphHybridDeferredOutput(bool bSampleDepthAttachment = false) -> FRHIRenderTargetLayout;
	RENDERER_API auto MakeGraphSceneColorDepthLoad() -> FRHIRenderTargetLayout;
	RENDERER_API auto MakeGraphSingleLayerWater() -> FRHIRenderTargetLayout;
	RENDERER_API auto MakeGraphSingleLayerWaterDepth() -> FRHIRenderTargetLayout;
	RENDERER_API auto MakeEditorAssistanceOutput(EPixelFormat OutputFormat = EPixelFormat::SRGBA8_UNORM)
		-> FRHIRenderTargetLayout;
} // namespace Durin::RenderTargetLayouts
