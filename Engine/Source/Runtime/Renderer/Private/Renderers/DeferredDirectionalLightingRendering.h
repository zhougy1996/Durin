#pragma once

#include "CoreMinimal.h"
#include "Renderers/SceneTextures.h"
#include "Renderers/SceneEnvironment.h"

#include "Renderers/SceneRenderResults.h"

#include "Renderers/AmbientOcclusionRendering.h"
#include "Renderers/ContactShadowVisibilityRendering.h"
#include "Renderers/DeferredDirectionalLightingRenderer.h"
#include "Renderers/DirectionalShadowRendering.h"
#include "RDG/RDGParameterStruct.h"

namespace Durin
{
	class FDefaultTextureResources;
	class FDeferredDirectionalLightingRenderer;
	class FDirectionalShadowRenderer;
	struct FCloudShadowGraphOutput;
	struct FSceneRenderTelemetry;
	struct FSceneView;

	#define DURIN_DEFERRED_LIGHTING_RESOURCES(Field) \
		Field(LocalLights, (std::optional<FRDGBufferAccess>), MakeRDGBufferAccessMetadata) \
		Field(DirectionalShadow, (std::optional<FRDGTextureParameter>), MakeRDGTextureReadMetadata) \
		Field(GBuffer, (std::array<std::optional<FRDGTextureParameter>, 3>), MakeRDGTextureReadMetadata) \
		Field(BasePassColor, (std::optional<FRDGTextureParameter>), MakeRDGTextureReadMetadata) \
		Field(ModelData, (std::optional<FRDGTextureParameter>), MakeRDGTextureReadMetadata) \
		Field(SceneDepth, (std::optional<FRDGTextureParameter>), MakeRDGTextureReadMetadata) \
		Field(AmbientOcclusion, (FAmbientOcclusionLightingParameters), MakeRDGNestedFieldMetadata) \
		Field(ContactVisibility, (std::optional<FRDGTextureParameter>), MakeRDGTextureReadMetadata) \
		Field(CloudShadowVisibility, (std::optional<FRDGTextureParameter>), MakeRDGTextureReadMetadata) \
		Field(DefaultWhite, (std::optional<FRDGTextureParameter>), MakeRDGTextureReadMetadata) \
		Field(DefaultShadowArray, (std::optional<FRDGTextureParameter>), MakeRDGTextureReadMetadata) \
		Field(EnvironmentIrradiance, (std::optional<FRDGTextureParameter>), MakeRDGTextureReadMetadata) \
		Field(EnvironmentPrefiltered, (std::optional<FRDGTextureParameter>), MakeRDGTextureReadMetadata) \
		Field(EnvironmentBrdfLut, (std::optional<FRDGTextureParameter>), MakeRDGTextureReadMetadata)
	DURIN_DECLARE_RDG_PARAMETERS(FDeferredDirectionalLightingPassResources, RENDERER_API, DURIN_DEFERRED_LIGHTING_RESOURCES);
	#undef DURIN_DEFERRED_LIGHTING_RESOURCES

	#define DURIN_DEFERRED_LIGHTING_INPUTS(Field) \
		Field(DirectionalShadow, (TRDGValueRead<FDirectionalShadowPassResult>), MakeRDGValueFieldMetadata) \
		Field(GBufferCompletion, (std::optional<TRDGValueRead<FGBufferPassResult>>), MakeRDGValueFieldMetadata) \
		Field(AmbientOcclusion, (std::optional<TRDGValueRead<FGroundTruthAmbientOcclusionPassResult>>), MakeRDGValueFieldMetadata) \
		Field(ContactShadow, (std::optional<TRDGValueRead<FContactShadowVisibilityPassResult>>), MakeRDGValueFieldMetadata) \
		Field(CloudShadow, (std::optional<TRDGValueRead<FVolumetricCloudShadowPassResult>>), MakeRDGValueFieldMetadata) \
		Field(Resources, (FDeferredDirectionalLightingPassResources), MakeRDGNestedFieldMetadata)
	DURIN_DECLARE_RDG_PARAMETERS(FDeferredLightingInputParameters, RENDERER_API, DURIN_DEFERRED_LIGHTING_INPUTS);
	#undef DURIN_DEFERRED_LIGHTING_INPUTS

	struct FDeferredLightingPersistentInputs final
	{
		FRDGTextureHandle DirectionalShadow;
		FRDGTextureHandle White;
		FRDGTextureHandle ShadowArray;
		FRDGTextureHandle Irradiance;
		FRDGTextureHandle Prefiltered;
		FRDGTextureHandle BrdfLut;
	};

	struct FDeferredLightingPolicy final
	{
		FDeferredLightingPersistentInputs PersistentAliases;
		FRHISampler* EnvironmentSampler = nullptr;
		FRHISampler* DirectionalShadowSampler = nullptr;
		bool bProduction = false;
	};

	#define DURIN_DEFERRED_LIGHTING_PARAMETERS(Field) \
		Field(Inputs, (FDeferredLightingInputParameters), MakeRDGNestedFieldMetadata) \
		Field(Completion, (TRDGValueWrite<FIsolatedDeferredPassResult>), MakeRDGValueFieldMetadata) \
		Field(IsolatedDeferredOutput, (std::optional<FRDGColorAttachmentParameter>), MakeRDGAttachmentMetadata, \
			ERHIRenderTargetLoadAction::Clear, ERHIRenderTargetStoreAction::Store, ERHIAccess::GraphicsShaderRead)
	DURIN_DECLARE_RDG_PARAMETERS(FDeferredDirectionalLightingPassParameters, RENDERER_API, DURIN_DEFERRED_LIGHTING_PARAMETERS);
	#undef DURIN_DEFERRED_LIGHTING_PARAMETERS

	struct FDeferredLightingOutcomes final
	{
		FDirectionalShadowPassResult DirectionalShadow;
		FGBufferPassResult GBuffer;
		FGroundTruthAmbientOcclusionPassResult AmbientOcclusion;
		FContactShadowVisibilityPassResult ContactShadow;
		FVolumetricCloudShadowPassResult CloudShadow;
	};

	RENDERER_API auto ResolveDeferredLightingResources(const FRDGParameterResolver& Resolver, const FDeferredDirectionalLightingPassResources& Resources, const FDeferredLightingOutcomes& Outcomes, const FDeferredLightingPolicy& Policy, const FSceneView& View, const FSceneViewRenderOptions& Options, const FRHIUniformBufferRange& Lighting)
		-> std::optional<FDeferredDirectionalLightingRenderer::FRenderParameters>;

	// Resolves only the executing callback's original declared members.
	RENDERER_API auto ResolveDeferredLightingParameters(const FRDGParameterResolver& Resolver, const FDeferredLightingInputParameters& Inputs, const FDeferredLightingPolicy& Policy, const FSceneView& View, const FSceneViewRenderOptions& Options, const FRHIUniformBufferRange& Lighting)
		-> std::optional<FDeferredDirectionalLightingRenderer::FRenderParameters>;

	struct FDeferredLightingGraphOutput final
	{
		TRDGValueHandle<FIsolatedDeferredPassResult> Completion;
		FDeferredLightingInputParameters Inputs;
		FDeferredLightingPolicy Policy;
		FRDGTextureHandle Isolated;
	};

	struct FDeferredLightingFeatureInputs final
	{
		const FSceneView& View;
		const FSceneViewRenderOptions& Options;
		const FDirectionalShadowGraphOutput& DirectionalShadow;
		const FGBufferGraphOutput& GBuffer;
		const FAmbientOcclusionGraphOutput& AmbientOcclusion;
		const FContactShadowGraphOutput& ContactShadow;
		const FCloudShadowGraphOutput& CloudShadow;
		FDefaultTextureResources& DefaultTextures;
		FDirectionalShadowRenderer& DirectionalShadowRenderer;
		FDeferredDirectionalLightingRenderer& Renderer;
		FResolvedSceneResources& Resolved;
		FSceneRenderTelemetry& Telemetry;
		FRDGTextureHandle DefaultWhite;
		FRDGTextureHandle DefaultShadowArray;
		FSceneEnvironmentInputs Environment;
		FSceneTextureExtent Extent;
		FDeferredLightingOutputs Outputs;
	};

	inline constexpr std::string_view DeferredDirectionalLightingPassName = "Scene.DeferredDirectionalLighting";
	auto AddDeferredDirectionalLightingPasses(FRDGBuilder& Graph, const FDeferredLightingFeatureInputs& Inputs)
		-> FDeferredLightingGraphOutput;
} // namespace Durin
