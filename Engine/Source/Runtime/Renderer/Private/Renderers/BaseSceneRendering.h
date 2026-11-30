#pragma once

#include "CoreMinimal.h"
#include "Renderers/SceneTextures.h"
#include "Renderers/ScreenPassTexture.h"
#include "Renderers/InstanceCullingDrawParams.h"

#include "Renderers/SceneRendererProfiling.h"

#include "Renderers/SceneRenderResults.h"

#include "Renderers/DeferredDirectionalLightingRendering.h"
#include "RDG/RDGParameters.h"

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

	struct FBaseScenePassResources final
	{
		FInstanceCullingDrawParams InstanceCulling;
		std::optional<FRDGBufferAccess> LocalLights;
		std::optional<FRDGTextureParameter> DirectionalShadow;
		std::optional<FRDGTextureParameter> DefaultWhite;
		std::optional<FRDGTextureParameter> DefaultShadowArray;
		std::optional<FRDGTextureParameter> EnvironmentIrradiance;
		std::optional<FRDGTextureParameter> EnvironmentPrefiltered;
		std::optional<FRDGTextureParameter> EnvironmentBrdfLut;
		std::optional<FRDGTextureParameter> EnvironmentSky;
		std::optional<FRDGColorAttachmentBinding> SceneColorOutput;
		std::optional<FRDGDepthStencilAttachmentBinding> SceneDepthOutput;

		static RENDERER_API auto GetRDGParametersMetadata()
			-> const FRDGParametersMetadata*;
	};

	struct FBaseScenePassParameters final
	{
		std::optional<TRDGValueRead<FGBufferPassResult>> GBufferCompletion;
		std::optional<TRDGValueRead<FSceneColorPassResult>> Predecessor;
		TRDGValueWrite<FSceneColorPassResult> Completion;
		FBaseScenePassResources Resources;

		static RENDERER_API auto GetRDGParametersMetadata()
			-> const FRDGParametersMetadata*;
	};

	struct FProductionDeferredPassParameters final
	{
		FDeferredLightingInputParameters Inputs;
		TRDGValueRead<FSceneColorPassResult> Predecessor;
		TRDGValueWrite<FSceneColorPassResult> Completion;
		FRDGColorAttachmentBinding SceneColorOutput;
		static RENDERER_API auto GetRDGParametersMetadata() -> const FRDGParametersMetadata*;
	};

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
		const FSceneFeatureDecision& DeferredFeature;
		ESceneRasterFailure Failure = ESceneRasterFailure::None;
	};

	inline constexpr std::string_view BaseScenePassName = "Scene.Forward";
	inline constexpr std::string_view HybridBootstrapPassName = "Scene.HybridBootstrap";
	inline constexpr std::string_view ProductionDeferredPassName = "Scene.ProductionDeferred";
	inline constexpr std::string_view RetainedForwardPassName = "Scene.RetainedForward";
	auto AddBaseScenePasses(FRDGBuilder& Graph, const FBaseSceneFeatureInputs& Inputs)
		-> FSceneColorGraphOutput;
} // namespace Durin
