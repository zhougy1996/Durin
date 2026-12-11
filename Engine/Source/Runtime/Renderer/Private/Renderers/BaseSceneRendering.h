#pragma once

#include "CoreMinimal.h"
#include "Renderers/SceneTextures.h"
#include "Renderers/ScreenPassTexture.h"
#include "Renderers/InstanceCullingDrawParams.h"
#include "Renderers/MeshPipelineDescription.h"

#include "Renderers/SceneRendererProfiling.h"

#include "IRendererModule.h"

#include "Renderers/DeferredDirectionalLightingRendering.h"
#include "RDG/RDGParameterStruct.h"

namespace Durin
{
	class FDefaultTextureResources;
	class FDeferredDirectionalLightingRenderer;
	class FDirectionalShadowRenderer;
	class FSkydomeMeshPass;
	class FStaticMeshRenderer;
	struct FPreparedEnvironment;
	struct FPreparedReceiverGeometry;

	struct FSceneGeometryRecordInputs final
	{
		const FSceneView& View;
		const FPreparedEnvironment* Environment = nullptr;
		const FPreparedReceiverGeometry& Receiver;
		bool bRequireEnvironmentTexture = false;
		const FInstanceCullingDrawParams* MeshPassParameters = nullptr;
	};

	auto GetMeshLocalLightsSRV(FRDGBuilder& Graph, const FResolvedSceneResources& Scene,
		std::initializer_list<RendererPrivate::EMeshPipelinePass> Passes) -> FRDGBufferSRVRef;

	BEGIN_RDG_PARAMETERS(FBaseScenePassResources, RENDERER_API)
		RDG_PARAMETER_FIELD(InstanceCulling, (FInstanceCullingDrawParams), MakeRDGNestedFieldMetadata)
		RDG_PARAMETER_FIELD(LocalLights, (FRDGBufferSRVRef), MakeMeshShaderBufferReadMetadata)
		RDG_PARAMETER_FIELD(DirectionalShadow, (FRDGTextureParameter), MakeRDGTextureReadMetadata)
		RDG_PARAMETER_FIELD(DefaultWhite, (FRDGTextureParameter), MakeRDGTextureReadMetadata)
		RDG_PARAMETER_FIELD(DefaultShadowArray, (FRDGTextureParameter), MakeRDGTextureReadMetadata)
		RDG_PARAMETER_FIELD(EnvironmentIrradiance, (FRDGTextureParameter), MakeRDGTextureReadMetadata)
		RDG_PARAMETER_FIELD(EnvironmentPrefiltered, (FRDGTextureParameter), MakeRDGTextureReadMetadata)
		RDG_PARAMETER_FIELD(EnvironmentBrdfLut, (FRDGTextureParameter), MakeRDGTextureReadMetadata)
		RDG_PARAMETER_FIELD(EnvironmentSky, (FRDGTextureParameter), MakeRDGTextureReadMetadata)
		RDG_PARAMETER_FIELD(RenderTargets, (FRenderTargetBindingSlots), MakeRDGNestedFieldMetadata)
	END_RDG_PARAMETERS();

	BEGIN_RDG_PARAMETERS(FProductionDeferredPassParameters, RENDERER_API)
		RDG_PARAMETER_FIELD(Inputs, (FDeferredDirectionalLightingPassResources), MakeRDGNestedFieldMetadata)
		RDG_PARAMETER_FIELD(RenderTargets, (FRenderTargetBindingSlots), MakeRDGNestedFieldMetadata)
	END_RDG_PARAMETERS();

	struct FSceneColorGraphOutput final
	{
		FScreenPassTexture Color;
		FRDGTextureRef Depth = nullptr;
	};

	struct FBaseSceneFeatureInputs final
	{
		FSceneGeometryRecordInputs Record;
		const FDeferredLightingGraphOutput& Deferred;
		const FSceneTextures& SceneTextures;
		bool bLoadSceneTextures = false;
		FRDGTextureRef DirectionalShadow;
		FDefaultTextureResources& DefaultTextures;
		FDirectionalShadowRenderer& DirectionalShadowRenderer;
		FDeferredDirectionalLightingRenderer& DeferredRenderer;
		FStaticMeshRenderer& StaticMeshes;
		FSkydomeMeshPass& SkyBox;
		FResolvedSceneResources& Resolved;
		FRDGTextureRef DefaultWhite = nullptr;
		FRDGTextureRef DefaultShadowArray = nullptr;
		FSceneEnvironmentInputs Environment;
		bool bDeferredSceneColor;
		bool bDisableLightVolumeDepthTest = false;
		bool bUseAttenuationSphereForSpotVolumes = false;
		ESceneRasterFailure Failure = ESceneRasterFailure::None;
	};

	inline constexpr std::string_view BaseScenePassName = "Scene.Forward";
	inline constexpr std::string_view HybridBootstrapPassName = "Scene.HybridBootstrap";
	inline constexpr std::string_view ProductionDeferredPassName = "Scene.ProductionDeferred";
	auto AddBaseScenePasses(FRDGBuilder& Graph, FRHICommandListImmediate& Commands, const FBaseSceneFeatureInputs& Inputs)
		-> std::expected<FSceneColorGraphOutput, ERenderViewResult>;
} // namespace Durin
