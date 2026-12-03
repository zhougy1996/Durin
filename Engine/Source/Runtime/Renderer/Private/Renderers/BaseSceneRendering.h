#pragma once

#include "CoreMinimal.h"
#include "Renderers/SceneTextures.h"
#include "Renderers/ScreenPassTexture.h"
#include "Renderers/InstanceCullingDrawParams.h"

#include "Renderers/SceneRendererProfiling.h"

#include "Renderers/SceneRenderResults.h"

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
	struct FSceneRenderTelemetry;

	struct FSceneGeometryRecordInputs final
	{
		const FSceneView& View;
		const FPreparedEnvironment* Environment = nullptr;
		const FPreparedReceiverGeometry& Receiver;
		bool bRequireEnvironmentTexture = false;
	};

	#define DURIN_BASE_SCENE_RESOURCE_FIELDS(Field) \
		Field(InstanceCulling, (FInstanceCullingDrawParams), MakeRDGNestedFieldMetadata) \
		Field(LocalLights, (std::optional<FRDGBufferAccess>), MakeRDGBufferAccessMetadata) \
		Field(DirectionalShadow, (std::optional<FRDGTextureParameter>), MakeRDGTextureReadMetadata) \
		Field(DefaultWhite, (std::optional<FRDGTextureParameter>), MakeRDGTextureReadMetadata) \
		Field(DefaultShadowArray, (std::optional<FRDGTextureParameter>), MakeRDGTextureReadMetadata) \
		Field(EnvironmentIrradiance, (std::optional<FRDGTextureParameter>), MakeRDGTextureReadMetadata) \
		Field(EnvironmentPrefiltered, (std::optional<FRDGTextureParameter>), MakeRDGTextureReadMetadata) \
		Field(EnvironmentBrdfLut, (std::optional<FRDGTextureParameter>), MakeRDGTextureReadMetadata) \
		Field(EnvironmentSky, (std::optional<FRDGTextureParameter>), MakeRDGTextureReadMetadata) \
		Field(SceneColorOutput, (std::optional<FRDGColorAttachmentBinding>), MakeRDGColorAttachmentBindingMetadata) \
		Field(SceneDepthOutput, (std::optional<FRDGDepthStencilAttachmentBinding>), MakeRDGDepthStencilAttachmentBindingMetadata)
	DURIN_DECLARE_RDG_PARAMETERS(FBaseScenePassResources, RENDERER_API, DURIN_BASE_SCENE_RESOURCE_FIELDS);
	#undef DURIN_BASE_SCENE_RESOURCE_FIELDS

	#define DURIN_BASE_SCENE_PASS_FIELDS(Field) \
		Field(GBufferCompletion, (std::optional<TRDGValueRead<FGBufferPassResult>>), MakeRDGValueFieldMetadata) \
		Field(Completion, (TRDGValueWrite<FSceneColorPassResult>), MakeRDGValueFieldMetadata) \
		Field(Resources, (FBaseScenePassResources), MakeRDGNestedFieldMetadata)
	DURIN_DECLARE_RDG_PARAMETERS(FBaseScenePassParameters, RENDERER_API, DURIN_BASE_SCENE_PASS_FIELDS);
	#undef DURIN_BASE_SCENE_PASS_FIELDS

	#define DURIN_PRODUCTION_DEFERRED_PASS_FIELDS(Field) \
		Field(Inputs, (FDeferredLightingInputParameters), MakeRDGNestedFieldMetadata) \
		Field(Predecessor, (TRDGValueRead<FSceneColorPassResult>), MakeRDGValueFieldMetadata) \
		Field(Completion, (TRDGValueWrite<FSceneColorPassResult>), MakeRDGValueFieldMetadata) \
		Field(SceneColorOutput, (FRDGColorAttachmentBinding), MakeRDGColorAttachmentBindingMetadata)
	DURIN_DECLARE_RDG_PARAMETERS(FProductionDeferredPassParameters, RENDERER_API, DURIN_PRODUCTION_DEFERRED_PASS_FIELDS);
	#undef DURIN_PRODUCTION_DEFERRED_PASS_FIELDS

	struct FSceneColorGraphOutput final
	{
		TRDGValueHandle<FSceneColorPassResult> Completion;
		FScreenPassTexture Color;
		FRDGTextureHandle Depth;
	};

	struct FBaseSceneFeatureInputs final
	{
		FSceneGeometryRecordInputs Record;
		const FDeferredLightingGraphOutput& Deferred;
		const FSceneTextures& SceneTextures;
		bool bLoadSceneTextures = false;
		const FDirectionalShadowGraphOutput& DirectionalShadow;
		FDefaultTextureResources& DefaultTextures;
		FDirectionalShadowRenderer& DirectionalShadowRenderer;
		FDeferredDirectionalLightingRenderer& DeferredRenderer;
		FStaticMeshRenderer& StaticMeshes;
		FSkydomeMeshPass& SkyBox;
		FResolvedSceneResources& Resolved;
		FSceneRenderTelemetry& Telemetry;
		std::optional<FRDGTextureHandle> DefaultWhite;
		std::optional<FRDGTextureHandle> DefaultShadowArray;
		FSceneEnvironmentInputs Environment;
		bool bDeferredSceneColor;
		ESceneRasterFailure Failure = ESceneRasterFailure::None;
	};

	inline constexpr std::string_view BaseScenePassName = "Scene.Forward";
	inline constexpr std::string_view HybridBootstrapPassName = "Scene.HybridBootstrap";
	inline constexpr std::string_view ProductionDeferredPassName = "Scene.ProductionDeferred";
	auto AddBaseScenePasses(FRDGBuilder& Graph, const FBaseSceneFeatureInputs& Inputs)
		-> FSceneColorGraphOutput;
} // namespace Durin
