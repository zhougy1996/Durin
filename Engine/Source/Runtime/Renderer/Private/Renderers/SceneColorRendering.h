#pragma once

#include "CoreMinimal.h"
#include "Renderers/InstanceCullingDrawParams.h"

#include "Renderers/SceneRendererProfiling.h"

#include "Renderers/SceneRenderResults.h"

#include "Renderers/BaseSceneRendering.h"
#include "RDG/RDGParameterStruct.h"

namespace Durin
{
	class FStaticMeshRenderer;
	struct FSceneRenderTelemetry;

	#define DURIN_SCENE_COLOR_PASS_RESOURCES(Field) \
		Field(InstanceCulling, (FInstanceCullingDrawParams), MakeRDGNestedFieldMetadata) \
		Field(LocalLights, (std::optional<FRDGBufferAccess>), MakeRDGBufferAccessMetadata) \
		Field(SceneColorOutput, (FRDGColorAttachmentBinding), MakeRDGColorAttachmentBindingMetadata) \
		Field(SceneDepthOutput, (FRDGDepthStencilAttachmentBinding), MakeRDGDepthStencilAttachmentBindingMetadata)
	DURIN_DECLARE_RDG_PARAMETERS(FSceneColorPassResources, RENDERER_API, DURIN_SCENE_COLOR_PASS_RESOURCES);
	#undef DURIN_SCENE_COLOR_PASS_RESOURCES

	#define DURIN_SCENE_COLOR_PASS_PARAMETERS(Field) \
		Field(BaseScene, (TRDGValueRead<FSceneColorPassResult>), MakeRDGValueFieldMetadata) \
		Field(Completion, (TRDGValueWrite<FSceneColorPassResult>), MakeRDGValueFieldMetadata) \
		Field(Resources, (FSceneColorPassResources), MakeRDGNestedFieldMetadata)
	DURIN_DECLARE_RDG_PARAMETERS(FSceneColorPassParameters, RENDERER_API, DURIN_SCENE_COLOR_PASS_PARAMETERS);
	#undef DURIN_SCENE_COLOR_PASS_PARAMETERS

	struct FSceneColorFeatureInputs final
	{
		FSceneGeometryRecordInputs Record;
		const FSceneColorGraphOutput& BaseScene;
		FStaticMeshRenderer& StaticMeshes;
		FResolvedSceneResources& Resolved;
		FSceneRenderTelemetry& Telemetry;
		bool bDeferredSceneColor;
		ESceneRasterFailure Failure = ESceneRasterFailure::None;
	};

	inline constexpr std::string_view SceneColorPassName = "Scene.Color";
	auto AddSceneColorPasses(FRDGBuilder& Graph, const FSceneColorFeatureInputs& Inputs)
		-> FSceneColorGraphOutput;
} // namespace Durin
