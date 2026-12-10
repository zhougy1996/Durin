#pragma once

#include "CoreMinimal.h"
#include "Renderers/SceneTextures.h"
#include "Renderers/SceneEnvironment.h"

#include "Renderers/AmbientOcclusionRendering.h"
#include "Renderers/ContactShadowVisibilityRendering.h"
#include "Renderers/DeferredDirectionalLightingRenderer.h"
#include "Renderers/DirectionalShadowRendering.h"
#include "RDG/RDGParameterStruct.h"

namespace Durin
{
	class FDeferredDirectionalLightingRenderer;
	class FDirectionalShadowRenderer;
	struct FCloudShadowGraphOutput;
	struct FSceneRenderTelemetry;
	struct FSceneView;

	BEGIN_RDG_PARAMETERS(FDeferredDirectionalLightingPassResources, RENDERER_API)
		RDG_PARAMETER_FIELD(LocalLighting, (FDeferredLocalLightParameters::FParameters), MakeRDGNestedFieldMetadata)
		RDG_PARAMETER_FIELD(Shadow, (FDeferredShadowParameters), MakeRDGNestedFieldMetadata)
		RDG_PARAMETER_FIELD(GBuffer, (FDeferredGBufferParameters), MakeRDGNestedFieldMetadata)
		RDG_PARAMETER_FIELD(AmbientOcclusion, (FDeferredAOParameters), MakeRDGNestedFieldMetadata)
		RDG_PARAMETER_FIELD(Visibility, (FDeferredVisibilityParameters), MakeRDGNestedFieldMetadata)
		RDG_PARAMETER_FIELD(Environment, (FDeferredEnvironmentParameters), MakeRDGNestedFieldMetadata)
	END_RDG_PARAMETERS();

	BEGIN_RDG_PARAMETERS(FDeferredDirectionalLightingPassParameters, RENDERER_API)
		RDG_PARAMETER_FIELD(Inputs, (FDeferredDirectionalLightingPassResources), MakeRDGNestedFieldMetadata)
		RDG_PARAMETER_FIELD(BasePass, (FDeferredBasePassColorParameters::FParameters), MakeRDGNestedFieldMetadata)
		RDG_PARAMETER_FIELD(RenderTargets, (FRenderTargetBindingSlots), MakeRDGNestedFieldMetadata)
	END_RDG_PARAMETERS();

	RENDERER_API auto CreateDeferredEnvironmentParameters(FRDGBuilder& Graph, const FSceneEnvironmentInputs& Inputs) -> FDeferredEnvironmentParameters;
	RENDERER_API auto CreateDeferredShadowParameters(FRDGBuilder& Graph, FRDGTextureRef Cascades, FRDGTextureRef Fallback,
		FRHISampler* ShadowSampler, FRHISampler* FallbackSampler) -> FDeferredShadowParameters;
	RENDERER_API auto CreateDeferredAOParameters(const FAmbientOcclusionGraphOutput& Output, FRDGTextureSRVRef WhiteView) -> FDeferredAOParameters;
	RENDERER_API auto CreateDeferredVisibilityParameters(FRDGBuilder& Graph, FRDGTextureRef Contact,
		FRDGTextureRef Cloud, FRDGTextureSRVRef WhiteView) -> FDeferredVisibilityParameters;
	RENDERER_API auto CreateDeferredGBufferSRVs(FRDGBuilder& Graph, const FGBufferTextures& Textures, FRDGTextureRef Depth) -> FDeferredGBufferParameters;
	RENDERER_API auto SelectDeferredLightingResources(const FDeferredDirectionalLightingPassResources& Resources, const FSceneView& View, const FRHIUniformBufferRange& Lighting)
		-> std::optional<FDeferredDirectionalLightingRenderer::FRenderParameters>;
	RENDERER_API auto SelectDeferredLightingResources(const FDeferredDirectionalLightingPassParameters& Pass, const FSceneView& View, const FSceneViewRenderOptions& Options, const FRHIUniformBufferRange& Lighting)
		-> std::optional<FDeferredDirectionalLightingRenderer::FRenderParameters>;

	struct FDeferredLightingGraphOutput final
	{
		FDeferredDirectionalLightingPassResources Inputs;
		FRDGTextureRef IsolatedLighting = nullptr;
	};

	struct FDeferredLightingFeatureInputs final
	{
		const FSceneView& View;
		const FSceneViewRenderOptions& Options;
		FRDGTextureRef DirectionalShadow;
		const FGBufferGraphOutput& GBuffer;
		const FAmbientOcclusionGraphOutput& AmbientOcclusion;
		const FContactShadowGraphOutput& ContactShadow;
		const FCloudShadowGraphOutput& CloudShadow;
		FDirectionalShadowRenderer& DirectionalShadowRenderer;
		FDeferredDirectionalLightingRenderer& Renderer;
		FResolvedSceneResources& Resolved;
		FSceneRenderTelemetry& Telemetry;
		FRDGTextureRef DefaultWhite = nullptr;
		FRDGTextureRef DefaultShadowArray = nullptr;
		FSceneEnvironmentInputs Environment;
		FSceneTextureExtent Extent;
		bool bIsolated = false;
		bool bOmitIsolatedLightingUniform = false;
	};

	inline constexpr std::string_view DeferredDirectionalLightingPassName = "Scene.DeferredDirectionalLighting";
	auto AddDeferredDirectionalLightingPasses(FRDGBuilder& Graph, FRHICommandListImmediate& Commands, const FDeferredLightingFeatureInputs& Inputs)
		-> FDeferredLightingGraphOutput;
} // namespace Durin
