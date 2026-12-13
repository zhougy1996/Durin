#pragma once

#include "CoreMinimal.h"
#include "Renderers/SingleLayerWaterPass.h"
#include "Renderers/ViewUniformBuffer.h"
#include "Renderers/SceneTextures.h"
#include "Renderers/BasePassRendering.h"
#include "Renderers/ScreenPassTexture.h"
#include "Renderers/InstanceCullingDrawParams.h"
#include "Renderers/MeshPipelineDescription.h"


#include "IRendererModule.h"

#include "Renderers/DeferredDirectionalLightingRendering.h"
#include "RDG/RDGParameterStruct.h"

namespace Durin
{
	struct FViewInfo;
	class FStaticMeshRenderer;
	struct FPreparedReceiverGeometry;

	struct FSceneGeometryRecordInputs final
	{
		const FViewInfo& View;
		const FPreparedReceiverGeometry& Receiver;
		const FInstanceCullingDrawParams* MeshPassParameters = nullptr;
	};

	auto CreateBasePassUniformBuffer(FRDGBuilder& Graph, const FResolvedSceneResources& Scene,
		std::initializer_list<RendererPrivate::EMeshPipelinePass> Passes) -> TRDGUniformBufferRef<FBasePassUniformParameters>;

	BEGIN_RDG_PARAMETERS(FBaseScenePassResources, RENDERER_API)
		RDG_PARAMETER_FIELD(View, (FViewUniformBufferRef), MakeViewUniformMetadata)
		RDG_PARAMETER_FIELD(SingleLayerWater, (FWaterPassUniformBufferRef), MakeWaterPassUniformMetadata)
		RDG_PARAMETER_FIELD(InstanceCulling, (FInstanceCullingDrawParams), MakeRDGNestedFieldMetadata)
		RDG_PARAMETER_FIELD(BasePass, (TRDGUniformBufferRef<FBasePassUniformParameters>), MakeBasePassUniformMetadata)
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
		FFullscreenGeometryResources& FullscreenGeometry;
		const FDeferredLightingResources& LightingResources;
		FStaticMeshRenderer& StaticMeshes;
		FResolvedSceneResources& Resolved;
		bool bDeferredSceneColor;
	};

	inline constexpr std::string_view BaseScenePassName = "Scene.Forward";
	inline constexpr std::string_view HybridBootstrapPassName = "Scene.HybridBootstrap";
	inline constexpr std::string_view ProductionDeferredPassName = "Scene.ProductionDeferred";
	auto AddBaseScenePasses(FRDGBuilder& Graph, FRHICommandListImmediate& Commands, const FBaseSceneFeatureInputs& Inputs)
		-> std::expected<FSceneColorGraphOutput, ERenderViewResult>;
} // namespace Durin
