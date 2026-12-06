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

	struct FDeferredLightingPersistentInputs final
	{
		FRDGTextureRef DirectionalShadow = nullptr;
		FRDGTextureRef White = nullptr;
		FRDGTextureRef ShadowArray = nullptr;
		FRDGTextureRef Irradiance = nullptr;
		FRDGTextureRef Prefiltered = nullptr;
		FRDGTextureRef BrdfLut = nullptr;
	};

	struct FDeferredLightingPolicy final
	{
		FDeferredLightingPersistentInputs PersistentAliases;
		FRHISampler* EnvironmentSampler = nullptr;
		FRHISampler* DirectionalShadowSampler = nullptr;
		bool bProduction = false;
	};

	BEGIN_RDG_PARAMETERS(FDeferredDirectionalLightingPassParameters, RENDERER_API)
		RDG_PARAMETER_FIELD(Inputs, (FDeferredDirectionalLightingPassResources), MakeRDGNestedFieldMetadata)
		RDG_PARAMETER_FIELD(IsolatedDeferredOutput, (FRDGColorAttachmentParameter), MakeRDGAttachmentMetadata,
			ERHIRenderTargetLoadAction::Clear, ERHIRenderTargetStoreAction::Store, ERHIAccess::GraphicsShaderRead)
	END_RDG_PARAMETERS();

	RENDERER_API auto SelectDeferredLightingResources(const FDeferredDirectionalLightingPassResources& Resources, const FDeferredLightingPolicy& Policy, const FSceneView& View, const FSceneViewRenderOptions& Options, const FRHIUniformBufferRange& Lighting)
		-> std::optional<FDeferredDirectionalLightingRenderer::FRenderParameters>;

	struct FDeferredLightingGraphOutput final
	{
		FDeferredDirectionalLightingPassResources Inputs;
		FDeferredLightingPolicy Policy;
		FRDGTextureRef DisplayColor = nullptr;
	};

	struct FDeferredLightingFeatureInputs final
	{
		const FSceneView& View;
		const FSceneViewRenderOptions& Options;
		FRDGTextureRef DirectionalShadow;
		const FGBufferGraphOutput& GBuffer;
		const FAmbientOcclusionLightingParameters& AmbientOcclusion;
		const FContactShadowGraphOutput& ContactShadow;
		const FCloudShadowGraphOutput& CloudShadow;
		FDefaultTextureResources& DefaultTextures;
		FDirectionalShadowRenderer& DirectionalShadowRenderer;
		FDeferredDirectionalLightingRenderer& Renderer;
		FResolvedSceneResources& Resolved;
		FSceneRenderTelemetry& Telemetry;
		FRDGTextureRef DefaultWhite = nullptr;
		FRDGTextureRef DefaultShadowArray = nullptr;
		FSceneEnvironmentInputs Environment;
		FSceneTextureExtent Extent;
		FDeferredLightingOutputs Outputs;
		bool bOmitIsolatedLightingUniform = false;
	};

	inline constexpr std::string_view DeferredDirectionalLightingPassName = "Scene.DeferredDirectionalLighting";
	auto AddDeferredDirectionalLightingPasses(FRDGBuilder& Graph, FRHICommandListImmediate& Commands, const FDeferredLightingFeatureInputs& Inputs)
		-> FDeferredLightingGraphOutput;
} // namespace Durin
