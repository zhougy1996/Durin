#pragma once

#include "CoreMinimal.h"
#include "Renderers/SceneTextures.h"
#include "Renderers/ViewUniformBuffer.h"
#include "Renderers/SceneEnvironment.h"

#include "Renderers/AmbientOcclusionRendering.h"
#include "Renderers/ContactShadowVisibilityRendering.h"
#include "Renderers/DeferredLighting.h"
#include "RDG/RDGParameterStruct.h"

namespace Durin
{
	struct FViewInfo;
	struct FCloudShadowGraphOutput;
	struct FSceneRenderTelemetry;
	struct FSceneViewRenderOptions;

	RENDERER_API auto CreateDeferredEnvironmentParameters(FRDGBuilder& Graph, const FSceneEnvironmentInputs& Inputs) -> FDeferredEnvironmentParameters;
	RENDERER_API auto CreateDeferredShadowParameters(FRDGBuilder& Graph, FRDGTextureRef Cascades, FRDGTextureRef Fallback,
		FRHISampler* ShadowSampler, FRHISampler* FallbackSampler) -> FDeferredShadowParameters;
	RENDERER_API auto CreateDeferredAOParameters(const FAmbientOcclusionGraphOutput& Output, FRDGTextureSRVRef WhiteView) -> FDeferredAOParameters;
	RENDERER_API auto CreateDeferredVisibilityParameters(FRDGBuilder& Graph, FRDGTextureRef Contact,
		FRDGTextureRef Cloud, FRDGTextureSRVRef WhiteView) -> FDeferredVisibilityParameters;
	RENDERER_API auto CreateDeferredGBufferSRVs(FRDGBuilder& Graph, const FGBufferTextures& Textures, FRDGTextureRef Depth) -> FDeferredGBufferParameters;
	struct FDeferredLightingGraphOutput final
	{
		FDeferredDirectionalLightingPassResources Inputs;
		FRDGTextureRef IsolatedLighting = nullptr;
	};

	struct FDeferredLightingFeatureInputs final
	{
		const FViewInfo& View;
		const FSceneViewRenderOptions& Options;
		const FAmbientOcclusionGraphOutput& AmbientOcclusion;
		const FContactShadowGraphOutput& ContactShadow;
		const FCloudShadowGraphOutput& CloudShadow;
		FFullscreenGeometryResources& FullscreenGeometry;
		const FDeferredLightingResources& LightingResources;
		FSceneRenderTelemetry& Telemetry;
		FSceneTextureExtent Extent;
	};

	inline constexpr std::string_view DeferredDirectionalLightingPassName = "Scene.DeferredDirectionalLighting";
	auto AddDeferredDirectionalLightingPasses(FRDGBuilder& Graph, FRHICommandListImmediate& Commands, const FDeferredLightingFeatureInputs& Inputs)
		-> FDeferredLightingGraphOutput;
} // namespace Durin
