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

	BEGIN_RDG_PARAMETERS(FDeferredDirectionalLightingPassResources, RENDERER_API)
		RDG_PARAMETER_FIELD(LocalLights, (FRDGBufferAccess), MakeRDGBufferAccessMetadata)
		RDG_PARAMETER_FIELD(DirectionalShadow, (FRDGTextureParameter), MakeRDGTextureReadMetadata)
		RDG_PARAMETER_FIELD(GBuffer, (std::array<FRDGTextureParameter, 3>), MakeRDGTextureReadMetadata)
		RDG_PARAMETER_FIELD(BasePassColor, (FRDGTextureParameter), MakeRDGTextureReadMetadata)
		RDG_PARAMETER_FIELD(ModelData, (FRDGTextureParameter), MakeRDGTextureReadMetadata)
		RDG_PARAMETER_FIELD(SceneDepth, (FRDGTextureParameter), MakeRDGTextureReadMetadata)
		RDG_PARAMETER_FIELD(AmbientOcclusion, (FAmbientOcclusionLightingParameters), MakeRDGNestedFieldMetadata)
		RDG_PARAMETER_FIELD(ContactVisibility, (FRDGTextureParameter), MakeRDGTextureReadMetadata)
		RDG_PARAMETER_FIELD(CloudShadowVisibility, (FRDGTextureParameter), MakeRDGTextureReadMetadata)
		RDG_PARAMETER_FIELD(DefaultWhite, (FRDGTextureParameter), MakeRDGTextureReadMetadata)
		RDG_PARAMETER_FIELD(DefaultShadowArray, (FRDGTextureParameter), MakeRDGTextureReadMetadata)
		RDG_PARAMETER_FIELD(EnvironmentIrradiance, (FRDGTextureParameter), MakeRDGTextureReadMetadata)
		RDG_PARAMETER_FIELD(EnvironmentPrefiltered, (FRDGTextureParameter), MakeRDGTextureReadMetadata)
		RDG_PARAMETER_FIELD(EnvironmentBrdfLut, (FRDGTextureParameter), MakeRDGTextureReadMetadata)
	END_RDG_PARAMETERS();

	BEGIN_RDG_PARAMETERS(FDeferredLightingInputParameters, RENDERER_API)
		RDG_PARAMETER_FIELD(DirectionalShadow, (TRDGValueRead<FDirectionalShadowPassResult>), MakeRDGValueFieldMetadata)
		RDG_PARAMETER_FIELD(GBufferCompletion, (std::optional<TRDGValueRead<FGBufferPassResult>>), MakeRDGValueFieldMetadata)
		RDG_PARAMETER_FIELD(AmbientOcclusion, (std::optional<TRDGValueRead<FGroundTruthAmbientOcclusionPassResult>>), MakeRDGValueFieldMetadata)
		RDG_PARAMETER_FIELD(ContactShadow, (std::optional<TRDGValueRead<FContactShadowVisibilityPassResult>>), MakeRDGValueFieldMetadata)
		RDG_PARAMETER_FIELD(CloudShadow, (std::optional<TRDGValueRead<FVolumetricCloudShadowPassResult>>), MakeRDGValueFieldMetadata)
		RDG_PARAMETER_FIELD(Resources, (FDeferredDirectionalLightingPassResources), MakeRDGNestedFieldMetadata)
	END_RDG_PARAMETERS();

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

	BEGIN_RDG_PARAMETERS(FDeferredDirectionalLightingPassParameters, RENDERER_API)
		RDG_PARAMETER_FIELD(Inputs, (FDeferredLightingInputParameters), MakeRDGNestedFieldMetadata)
		RDG_PARAMETER_FIELD(Completion, (TRDGValueWrite<FIsolatedDeferredPassResult>), MakeRDGValueFieldMetadata)
		RDG_PARAMETER_FIELD(IsolatedDeferredOutput, (FRDGColorAttachmentParameter), MakeRDGAttachmentMetadata,
			ERHIRenderTargetLoadAction::Clear, ERHIRenderTargetStoreAction::Store, ERHIAccess::GraphicsShaderRead)
	END_RDG_PARAMETERS();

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
